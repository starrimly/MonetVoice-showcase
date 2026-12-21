"""Incremental CPU speech recognition over ordered, authenticated PCM chunks."""
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
import asyncio
from importlib.util import find_spec
import os
from pathlib import Path
import re
import threading
import time

from fastapi import HTTPException, Request

from model_paths import MODELS_ROOT, sherpa_error
from startup_runtime import dialogue_priority

MODEL_ID = "sherpa-onnx-streaming-zipformer-zh-int8-2025-06-30"
RATE = 16000


class BatchAsr:
    """Keep the optional, much larger FunASR stack out of the streaming path."""
    def __init__(self, models):
        self.path = Path(models) / "speech_paraformer-large_asr_nat-zh-cn-16k-common-vocab8404-pytorch"
        self.vad = self.path.parent / "speech_fsmn_vad_zh-cn-16k-common-pytorch"
        self.punc = self.path.parent / "punc_ct-transformer_zh-cn-common-vocab272727-pytorch"
        self.model = None
        self.lock = threading.Lock()
        self.infer_lock = threading.Lock()
        self.load_ms = 0.
        self.error = ""
        self.state = "deferred" if self.installed(self.path) and find_spec("funasr") else "missing"

    @staticmethod
    def installed(path):
        return (path / "model.pt").is_file() and (path / "config.yaml").is_file()

    def get(self):
        # Serialize first-use initialization. Loading optional components must never
        # result in a model identifier being resolved against a remote registry.
        with self.lock:
            if self.model is not None:
                return self.model
            if not self.installed(self.path):
                self.state = "missing"
                self.error = "本机缺少完整的 Paraformer-Large 模型"
                return None
            self.state = "loading"
            start = time.perf_counter()
            try:
                from funasr import AutoModel
                kwargs = dict(model=str(self.path), device="cpu", ncpu=2,
                              disable_update=True, disable_pbar=True)
                if self.installed(self.vad):
                    kwargs["vad_model"] = str(self.vad)
                if self.installed(self.punc):
                    kwargs["punc_model"] = str(self.punc)
                self.model = AutoModel(**kwargs)
                self.error = ""
            except Exception as exc:
                self.error = type(exc).__name__
                print(f"[MonetVoice] FunASR load failed: {self.error}")
            finally:
                self.load_ms = round((time.perf_counter() - start) * 1000, 2)
                self.state = "ready" if self.model is not None else "error"
            return self.model

    def transcribe(self, raw):
        import numpy as np
        start = time.perf_counter()
        # Filter silence before importing or constructing the fallback model.
        pcm = np.frombuffer(raw, dtype="<i2").astype(np.float32) / 32768.0
        pcm -= float(np.mean(pcm))
        peak = float(np.max(np.abs(pcm)))
        if peak < .005:
            return {"text": "", "asr_ms": round((time.perf_counter() - start) * 1000, 1)}
        pcm = np.clip(pcm * (.85 / max(peak, .02)), -1., 1.)
        model = self.get()
        if model is None:
            raise HTTPException(503, "整句 FunASR 不可用 · " + self.error)
        try:
            with self.infer_lock:
                result = model.generate(input=pcm, batch_size_s=30)
        except Exception as exc:
            raise HTTPException(500, "整句识别失败 · " + type(exc).__name__) from exc
        text = ""
        if isinstance(result, list) and result and isinstance(result[0], dict):
            text = str(result[0].get("text", "")).strip()
        return {"text": text, "asr_ms": round((time.perf_counter() - start) * 1000, 1)}


@dataclass
class Session:
    stream: object
    seen: int = 0
    sequence: int = 0
    touched: float = field(default_factory=time.monotonic)
    peak: float = 0.0
    quiet_samples: int = 0


class StreamingAsr:
    """One decoder thread owns all native streams. A single in-flight chunk per client is sufficient."""
    def __init__(self, path=None):
        self.path = Path(path or os.getenv("MONETVOICE_ASR_ROOT") or MODELS_ROOT / MODEL_ID)
        self.decoder = None
        self.sessions = {}
        self.pool = ThreadPoolExecutor(max_workers=1, thread_name_prefix="asr-zipformer")
        self.partial_ms = self.final_ms = self.finals = 0
        self.version = ""
        self.error = ""
        self.loading = True
        self.load_ms = 0.
        self._init_lock = threading.Lock()
        self._initializer = None

    def start_loading(self):
        if self._initializer is None:
            self._initializer = self.pool.submit(self.load)

    def load(self):
        with self._init_lock:
            if self.decoder is not None or self.error:
                return
            start = time.perf_counter()
            try:
                if not (self.path / "tokens.txt").is_file():
                    raise FileNotFoundError("未安装流式模型，回退到整句 FunASR")
                if sherpa_error:
                    raise RuntimeError(sherpa_error)
                import sherpa_onnx
                def part(prefix):
                    return str(next(self.path.glob(prefix + "*.onnx")))
                self.decoder = sherpa_onnx.OnlineRecognizer.from_transducer(
                    tokens=str(self.path / "tokens.txt"), encoder=part("encoder"),
                    decoder=part("decoder"), joiner=part("joiner"), num_threads=2,
                    sample_rate=RATE, feature_dim=80, decoding_method="greedy_search", provider="cpu")
                self.version = sherpa_onnx.__version__
                print(f"[ASR] {self.path.name} / sherpa-onnx {self.version} CPU")
            except Exception as exc:
                self.error = f"{type(exc).__name__}: {str(exc)[:160]}"
                print("[ASR] streaming unavailable:", self.error)
            finally:
                self.load_ms = round(1000 * (time.perf_counter() - start), 2)
                self.loading = False

    def status(self):
        return {"asr_mode": "streaming" if self.decoder else ("loading" if self.loading else "batch"),
                "asr_model": self.path.name if self.decoder else "Paraformer-Large",
                "asr_version": self.version, "asr_error": self.error,
                "asr_load_ms": self.load_ms,
                "asr_partial_ms": self.partial_ms, "asr_final_ms": self.final_ms,
                "asr_sessions": len(self.sessions), "asr_finals": self.finals}

    def expire(self):
        now = time.monotonic()
        for sid in [k for k, s in self.sessions.items() if now - s.touched > 30]:
            self.sessions.pop(sid, None)

    def process(self, sid, seq, raw, final):
        if self.decoder is None:
            raise HTTPException(503, "流式识别未就绪，请使用整句识别")
        if len(raw) % 2 or (not raw and not final) or len(raw) > 2 * RATE * 16:
            raise HTTPException(400, "无效的单声道 16 kHz PCM16 音频块")
        import numpy as np
        t0 = time.perf_counter()
        self.expire()
        s = self.sessions.get(sid)
        if s is None:
            if seq != 0:
                raise HTTPException(409, "识别会话不存在或已过期")
            if len(self.sessions) >= 8:
                raise HTTPException(429, "流式识别会话数达到上限")
            s = self.sessions[sid] = Session(self.decoder.create_stream())
        if seq != s.sequence:
            raise HTTPException(409, f"应发送第 {s.sequence} 块音频")
        if s.seen + len(raw) > 2 * RATE * 30:
            self.sessions.pop(sid, None)
            raise HTTPException(413, "每次识别最长 30 秒")
        try:
            if raw:
                pcm = np.frombuffer(raw, dtype="<i2").astype(np.float32) / 32768.0
                amplitude = np.abs(pcm)
                s.peak = max(s.peak, float(np.max(amplitude)))
                # Only count a contiguous near-silent suffix. Never trim speech
                # or rely on a client's estimate of the trailing silence.
                tail = amplitude[-6400:]
                voiced = np.flatnonzero(tail > .002)
                s.quiet_samples = (len(tail) - 1 - int(voiced[-1]) if voiced.size else
                                   min(6400, s.quiet_samples + len(tail)))
                s.stream.accept_waveform(RATE, pcm)
                s.seen += len(raw)
            if final:
                # Count silence already consumed during VAD towards the 400 ms
                # lookahead. Keep 100 ms of padding even on a silent tail.
                pad = max(1600, 6400 - s.quiet_samples)
                s.stream.accept_waveform(RATE, np.zeros(pad, dtype=np.float32))
                s.stream.input_finished()
            with dialogue_priority(len(raw) <= 2 * RATE):
                while self.decoder.is_ready(s.stream):
                    self.decoder.decode_stream(s.stream)
            text = self.decoder.get_result(s.stream).strip() if s.peak >= .005 else ""
            s.sequence += 1
            s.touched = time.monotonic()
        except Exception:
            self.sessions.pop(sid, None)
            raise
        ms = round(1000 * (time.perf_counter() - t0), 2)
        if final:
            self.sessions.pop(sid, None)
            self.final_ms = ms
            self.finals += 1
        else:
            self.partial_ms = ms
        return {"utterance_id": sid, "seq": seq, "final": final, "text": text, "asr_ms": ms,
                "audio_ms": s.seen // 32, "model": self.path.name}

    def install(self, app, verify):
        @app.on_event("startup")
        async def init():
            self.start_loading()
            async def reap():
                while True:
                    await asyncio.sleep(15)
                    await asyncio.get_running_loop().run_in_executor(self.pool, self.expire)
            self.reaper = asyncio.create_task(reap())

        @app.on_event("shutdown")
        async def stop():
            self.reaper.cancel()
            self.pool.shutdown(wait=False, cancel_futures=True)

        @app.post("/api/v1/asr/stream/{sid}")
        async def receive(sid: str, request: Request, seq: int, final: bool = False):
            verify(request)
            if not re.fullmatch("[a-zA-Z0-9_-]{1,64}", sid) or seq < 0:
                raise HTTPException(400, "无效的会话或序号")
            raw = bytearray()
            async for block in request.stream():
                if len(raw) + len(block) > 2 * RATE * 16:
                    raise HTTPException(413, "音频块过大")
                raw.extend(block)
            return await asyncio.get_running_loop().run_in_executor(self.pool, self.process, sid, seq, raw, final)

        @app.delete("/api/v1/asr/stream/{sid}")
        async def cancel(sid: str, request: Request):
            verify(request)
            def remove():
                return self.sessions.pop(sid, None) is not None
            return {"cancelled": await asyncio.get_running_loop().run_in_executor(self.pool, remove)}
