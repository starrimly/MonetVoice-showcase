# -*- coding: utf-8 -*-
"""MonetVoice HTTP API and GPT-SoVITS v2 adapter. Single-process, clause-streamed PCM."""
import time
_BOOT = time.perf_counter()
import argparse
import asyncio
import gc
import json
import os
os.environ.setdefault("TQDM_DISABLE", "1")
# Leave CPU capacity for the microphone, incremental recognition and UI.
os.environ.setdefault("OMP_NUM_THREADS", "2")
os.environ.setdefault("MKL_NUM_THREADS", "2")
import re
import sys
import threading
import uuid
from typing import Dict, List, Optional

import uvicorn
from fastapi import FastAPI, HTTPException, Request
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import FileResponse, HTMLResponse, JSONResponse, Response, StreamingResponse
from pydantic import BaseModel, Field
from starlette.background import BackgroundTask

_THIS_DIR = os.path.dirname(os.path.abspath(__file__))
if _THIS_DIR not in sys.path:
    sys.path.insert(0, _THIS_DIR)
import audiobook_engine  # noqa: E402
from speech_plan import (clean_text as _clean_text, has_speech as _has_speakable_chars,
                         detect_language, dialogue_edges, parameters, plan_speech, reference, reference_inventory, valid_slots)
from speech_runtime import (InferenceCancelled, PriorityGate, PromptCache, Requests, SpeechEvent, bind_phoneme_version,
                            interruptible_decode, update_config)
import model_paths
from model_paths import MODELS_ROOT
from startup_runtime import IdleGpu, dialogue_priority
from speech_training import load_profiles
from speech_providers import (EdgeProvider, GSVProvider, KokoroProvider, Registry,
                              SapiProvider, package_version)

# ---------------------------------------------------------------------------
# Bootstrap GPT-SoVITS v2 path
# ---------------------------------------------------------------------------
DEFAULT_GSV_ROOT = r"C:\GPT-SoVITS-v2-240821"
GSV_ROOT = os.environ.get("MONETVOICE_GSV_ROOT", DEFAULT_GSV_ROOT)

if not os.path.isdir(GSV_ROOT):
    raise RuntimeError(f"GPT-SoVITS directory not found: {GSV_ROOT}")

os.chdir(GSV_ROOT)
if GSV_ROOT not in sys.path:
    sys.path.insert(0, GSV_ROOT)
gsv_pkg = os.path.join(GSV_ROOT, "GPT_SoVITS")
if gsv_pkg not in sys.path:
    sys.path.insert(0, gsv_pkg)

torch = gsv_accel = None


def _elapsed_ms(start):
    return round(1000 * (time.perf_counter() - start), 2)

SAMPLE_RATE = 32000
VOICE_CONFIG_PATH = os.path.join(GSV_ROOT, "voice_config.json")
TTS_YAML_PATH = os.path.join(GSV_ROOT, "GPT_SoVITS", "configs", "tts_infer.yaml")

def apply_edge_fade(pcm_i16, fade_in_ms: float = 20.0, fade_out_ms: float = 12.0, sr: int = SAMPLE_RATE):
    """Remove DC offset / initial VITS transient click and apply silky cosine edge fades."""
    import numpy as np
    n = len(pcm_i16)
    if n <= 32:
        return pcm_i16
    x = pcm_i16.astype(np.float32) / 32768.0
    # 1) Remove DC offset cleanly
    x -= float(np.mean(x))
    # 2) Soft peak normalization to prevent int16 wrap-around crackle
    peak = float(np.max(np.abs(x)))
    if peak > 0.95:
        x *= (0.92 / peak)
    # 3) Cosine fade-in / fade-out
    fin = min(int(sr * fade_in_ms / 1000.0), n // 3)
    fout = min(int(sr * fade_out_ms / 1000.0), n // 3)
    if fin > 4:
        t = np.linspace(0.0, np.pi * 0.5, fin, dtype=np.float32)
        x[:fin] *= np.sin(t)
    if fout > 4:
        t = np.linspace(0.0, np.pi * 0.5, fout, dtype=np.float32)
        x[-fout:] *= np.cos(t)
    return np.clip(x * 32767.0, -32767.0, 32767.0).astype(np.int16)


# ---------------------------------------------------------------------------
# Curated Ultra-Natural Neural Voices (Edge TTS -> 32kHz Int16 Mono PCM)
# Zero VRAM, ~180-280ms TTFA, studio-grade human prosody
# ---------------------------------------------------------------------------
EDGE_VOICES = [
    {"key": "edge:zh-CN-XiaoxiaoNeural", "name": "晓晓 · 超拟真温暖女声 [中] (推荐)", "voice": "zh-CN-XiaoxiaoNeural"},
    {"key": "edge:zh-CN-XiaoyiNeural", "name": "晓伊 · 超拟真灵动女声 [中]", "voice": "zh-CN-XiaoyiNeural"},
    {"key": "edge:zh-CN-YunxiNeural", "name": "云希 · 超拟真阳光男声 [中]", "voice": "zh-CN-YunxiNeural"},
    {"key": "edge:zh-CN-YunjianNeural", "name": "云健 · 超拟真磁性男声 [中]", "voice": "zh-CN-YunjianNeural"},
    {"key": "edge:zh-CN-YunyangNeural", "name": "云扬 · 超拟真播音男声 [中]", "voice": "zh-CN-YunyangNeural"},
    {"key": "edge:zh-TW-HsiaoChenNeural", "name": "晓臻 · 超拟真温柔女声 [繁中]", "voice": "zh-TW-HsiaoChenNeural"},
    {"key": "edge:zh-HK-HiuMaanNeural", "name": "晓曼 · 自然粤语女声 [粤]", "voice": "zh-HK-HiuMaanNeural"},
    {"key": "edge:ja-JP-NanamiNeural", "name": "七海 · 自然日语女声 [日]", "voice": "ja-JP-NanamiNeural"},
    {"key": "edge:ja-JP-KeitaNeural", "name": "圭太 · 自然日语男声 [日]", "voice": "ja-JP-KeitaNeural"},
    {"key": "edge:en-US-AriaNeural", "name": "Aria · 自然英语女声 [英]", "voice": "en-US-AriaNeural"},
    {"key": "edge:en-US-GuyNeural", "name": "Guy · 自然英语男声 [英]", "voice": "en-US-GuyNeural"},
]
_EDGE_VOICE_MAP = {v["key"]: v["voice"] for v in EDGE_VOICES}

_EDGE_EMOTION_RATE = {
    "default": 0,
    "平静": -5,
    "开心": 7,
    "温柔": -7,
    "激动": 12,
    "悲伤": -12,
    "愤怒": 9,
}


_TRUSTED_CLIENT_TOKEN = os.environ.get("MONETVOICE_EDGE_TOKEN", "").strip()
_SEC_MS_GEC_VERSION = "1-130.0.2849.68"


def _gen_sec_ms_gec() -> str:
    """Compute Microsoft Edge Neural Sec-MS-GEC token (prevents HTTP 403 on older edge-tts)."""
    import hashlib
    ticks = time.time() + 11644473600.0
    ticks -= ticks % 300.0
    ticks = int(ticks * 1e7)
    raw = f"{ticks}{_TRUSTED_CLIENT_TOKEN}".encode("ascii")
    return hashlib.sha256(raw).hexdigest().upper()


async def _fetch_edge_mp3_clause(text: str, voice_id: str, rate_str: str, cancel_ev: threading.Event) -> bytes:
    """Direct aiohttp Edge Neural WebSocket synthesizer with 2025/2026 Sec-MS-GEC auth."""
    import aiohttp
    from xml.sax.saxutils import escape as xml_escape

    conn_id = uuid.uuid4().hex
    req_id = uuid.uuid4().hex
    sec_gec = _gen_sec_ms_gec()
    ws_url = (
        f"wss://speech.platform.bing.com/consumer/speech/synthesize/readaloud/edge/v1"
        f"?TrustedClientToken={_TRUSTED_CLIENT_TOKEN}"
        f"&Sec-MS-GEC={sec_gec}&Sec-MS-GEC-Version={_SEC_MS_GEC_VERSION}"
        f"&ConnectionId={conn_id}"
    )
    ws_headers = {
        "Pragma": "no-cache",
        "Cache-Control": "no-cache",
        "Origin": "chrome-extension://jdiccldimpdaibmpdkjnbmckianbfold",
        "User-Agent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/130.0.0.0 Safari/537.36 Edg/130.0.0.0",
        "Accept-Encoding": "gzip, deflate, br",
        "Accept-Language": "zh-CN,zh;q=0.9,en;q=0.8",
    }
    ts = time.strftime("%a %b %d %Y %H:%M:%S GMT+0000 (Coordinated Universal Time)", time.gmtime())
    cfg_msg = (
        f"X-Timestamp:{ts}\r\n"
        f"Content-Type:application/json; charset=utf-8\r\n"
        f"Path:speech.config\r\n\r\n"
        f'{{"context":{{"synthesis":{{"audio":{{"metadataoptions":{{"sentenceBoundaryEnabled":"false","wordBoundaryEnabled":"false"}},"outputFormat":"audio-24khz-48kbitrate-mono-mp3"}}}}}}}}\r\n'
    )
    ssml = (
        f"<speak version='1.0' xmlns='http://www.w3.org/2001/10/synthesis' xml:lang='zh-CN'>"
        f"<voice name='{voice_id}'><prosody pitch='+0Hz' rate='{rate_str}' volume='+0%'>"
        f"{xml_escape(text)}</prosody></voice></speak>"
    )
    ssml_msg = (
        f"X-RequestId:{req_id}\r\n"
        f"Content-Type:application/ssml+xml\r\n"
        f"X-Timestamp:{ts}Z\r\n"
        f"Path:ssml\r\n\r\n{ssml}"
    )

    mp3_buf = bytearray()
    timeout = aiohttp.ClientTimeout(total=15)
    async with aiohttp.ClientSession(timeout=timeout) as session:
        async with session.ws_connect(ws_url, headers=ws_headers) as ws:
            await ws.send_str(cfg_msg)
            await ws.send_str(ssml_msg)
            async for msg in ws:
                if cancel_ev.is_set():
                    break
                if msg.type == aiohttp.WSMsgType.BINARY:
                    data = msg.data
                    if len(data) < 2:
                        continue
                    hdr_len = int.from_bytes(data[:2], "big")
                    hdr = data[2 : 2 + hdr_len]
                    if b"Path:audio" in hdr:
                        mp3_buf.extend(data[2 + hdr_len :])
                elif msg.type == aiohttp.WSMsgType.TEXT:
                    if "Path:turn.end" in msg.data:
                        break
                elif msg.type in (aiohttp.WSMsgType.CLOSED, aiohttp.WSMsgType.ERROR):
                    break
    return bytes(mp3_buf)


async def stream_edge_pcm(req_data: "StreamTTSRequest", cancel_ev: threading.Event):
    """Stream Edge Neural TTS decoded in real-time to 32kHz Int16 Mono PCM via PyAV."""
    import io
    import av
    import numpy as np

    voice_id = _EDGE_VOICE_MAP.get(req_data.character or "", "zh-CN-XiaoxiaoNeural")
    clauses = plan_speech(req_data.text, req_data.emotion, req_data.first_chunk_chars,
                          req_data.next_chunk_chars, req_data.presegmented)
    for clause in clauses:
        if cancel_ev.is_set():
            break
        lang = detect_language(clause.text, req_data.language)
        learned = engine.profiles.get(lang, {}).get(clause.emotion, {})
        rate = req_data.speed_factor or learned.get("speed_factor")
        rate_pct = round((rate - 1) * 100) if rate else _EDGE_EMOTION_RATE.get(clause.emotion, 0)
        rate_str = f"{max(-45, min(60, rate_pct)):+d}%"
        with cancel_ev.measure("infer_ms"):
            mp3_bytes = await _fetch_edge_mp3_clause(clause.text, voice_id, rate_str, cancel_ev)
        if cancel_ev.is_set():
            return
        if not mp3_bytes:
            raise RuntimeError("Edge 未返回音频")
        try:
            container = av.open(io.BytesIO(mp3_bytes), format="mp3")
            resampler = av.audio.resampler.AudioResampler(format="s16", layout="mono", rate=SAMPLE_RATE)
            pcm_parts = []
            for frame in container.decode(audio=0):
                for rframe in resampler.resample(frame):
                    arr = rframe.to_ndarray()
                    pcm_parts.append(arr.reshape(-1).astype(np.int16))
            for rframe in resampler.resample(None):
                pcm_parts.append(rframe.to_ndarray().reshape(-1).astype(np.int16))
            container.close()
            if not pcm_parts:
                raise RuntimeError("Edge 解码结果为空")
            pcm = apply_edge_fade(np.concatenate(pcm_parts), fade_in_ms=10.0, fade_out_ms=10.0, sr=SAMPLE_RATE)
            yield pcm.tobytes()
        except Exception as e:
            raise RuntimeError("Edge 音频解码失败") from e


# ---------------------------------------------------------------------------
# Engine State & Voice Manager
# ---------------------------------------------------------------------------
class RealtimeTTSEngine:
    def __init__(self) -> None:
        self.lock = PriorityGate()
        self.tts = None
        self.ready = False
        self.warmed_up = False
        self.warmup_error = ""
        self.idle_gpu = IdleGpu("0")
        self.startup_ms = dict(imports=0., torch_import=0., gsv_import=0., voice_config=0.,
                               tts_load=0., tts_warmup=0., ready=0., total=0.)

        self.emotion_presets: Dict[str, dict] = {}
        self.characters: Dict[str, dict] = {}
        self.aliases: Dict[str, str] = {}
        self.current_char_key: Optional[str] = None
        self.current_gpt: Optional[str] = None
        self.current_sovits: Optional[str] = None

        self.requests = Requests()
        self.config_lock = threading.RLock()
        self.prompts = None
        self._preparing = threading.Lock()
        self.prepared_references = 0

        # A background job can change resident weights without changing the user's selection.
        self.selected_voice = None
        self.profile_error = ""
        try:
            self.profiles = load_profiles(os.getenv("MONETVOICE_PROSODY_PATH", MODELS_ROOT / "prosody.json"))
        except (OSError, ValueError, OverflowError) as exc:
            self.profiles = {}
            self.profile_error = type(exc).__name__

    def load_voice_config(self) -> None:
        with self.config_lock:
            self._reload_config()

    def _reload_config(self) -> None:
        fallback = {
            "default": {
                "top_k": 15,
                "top_p": 1.0,
                "temperature": 1.0,
                "repetition_penalty": 1.35,
                "fragment_interval": 0.12,
                "speed_factor": 1.0,
            }
        }
        new_presets = dict(fallback)
        new_characters: Dict[str, dict] = {}
        new_aliases: Dict[str, str] = {}
        if not os.path.isfile(VOICE_CONFIG_PATH):
            self.emotion_presets = new_presets
            self.characters = new_characters
            self.aliases = new_aliases
            return
        with open(VOICE_CONFIG_PATH, "r", encoding="utf-8-sig") as f:
            cfg = json.load(f)
        presets = cfg.get("emotion_presets")
        if isinstance(presets, dict) and presets:
            new_presets = presets
        if "default" not in new_presets:
            new_presets["default"] = fallback["default"]

        for key, c in (cfg.get("characters") or {}).items():
            gpt_ok = bool(c.get("gpt") and os.path.isfile(c["gpt"]))
            sovits_ok = bool(c.get("sovits") and os.path.isfile(c["sovits"]))
            default_emo = (c.get("emotions") or {}).get("default") or {}
            ref_wav = default_emo.get("ref_wav")
            ref_ok = bool(ref_wav and os.path.isfile(ref_wav))
            if not (gpt_ok and sovits_ok):
                continue
            new_characters[key] = {
                **c,
                "has_default_ref": ref_ok,
            }
            for alias in [c.get("name")] + list(c.get("aliases") or []):
                if alias:
                    new_aliases[str(alias)] = key
        # Atomic reference swap to avoid concurrent reader race
        self.emotion_presets = new_presets
        self.characters = new_characters
        self.aliases = new_aliases
        if self.current_char_key and self.current_char_key not in new_characters:
            self.current_char_key = next((k for k, c in new_characters.items() if c["has_default_ref"]), None)
        if self.selected_voice and ":" not in self.selected_voice and self.selected_voice not in new_characters:
            self.selected_voice = self.current_char_key

    def init_pipeline(self) -> None:
        global torch, gsv_accel
        started = time.perf_counter()
        import torch
        import gsv_accel
        cuda = torch.cuda.is_available()
        if cuda:
            torch.backends.cuda.matmul.allow_tf32 = True
            torch.backends.cudnn.allow_tf32 = True
            # Dynamic sentence lengths otherwise trigger repeated convolution searches.
            torch.backends.cudnn.benchmark = os.environ.get("MONETVOICE_CUDNN_BENCHMARK") == "1"
        self.startup_ms["torch_import"] = _elapsed_ms(started)
        started = time.perf_counter()
        from GPT_SoVITS.TTS_infer_pack.TTS import TTS, TTS_Config
        self.startup_ms["gsv_import"] = _elapsed_ms(started)
        started = time.perf_counter()
        self.load_voice_config()
        tts_cfg = TTS_Config(TTS_YAML_PATH)
        tts_cfg.device = torch.device("cuda" if cuda else "cpu")
        tts_cfg.is_half = cuda
        self.startup_ms["voice_config"] = _elapsed_ms(started)
        started = time.perf_counter()

        # Keep the external GPT-SoVITS installation read-only during switches.
        tts_cfg.save_configs = lambda *args, **kwargs: None
        self.tts = TTS(tts_cfg)
        from text.symbols import symbols as base_symbols
        from text.symbols2 import symbols as extended_symbols
        self.fast_mandarin = (os.getenv("MONETVOICE_G2PW", "0") != "1"
                              and extended_symbols[:len(base_symbols)] == base_symbols)
        bind_phoneme_version(self.tts, fast_mandarin=self.fast_mandarin)
        gsv_accel.install(self.tts)
        self.prompts = PromptCache(self.tts)
        self.current_gpt = tts_cfg.t2s_weights_path
        self.current_sovits = tts_cfg.vits_weights_path

        # Match currently loaded weights to a character key
        for k, c in self.characters.items():
            if (
                os.path.normcase(c["gpt"]) == os.path.normcase(self.current_gpt or "")
                and os.path.normcase(c["sovits"]) == os.path.normcase(self.current_sovits or "")
            ):
                self.current_char_key = k
                break
        if self.current_char_key is None and self.characters:
            # Prefer first character with a valid default ref_wav
            for k, c in self.characters.items():
                if c.get("has_default_ref"):
                    self.current_char_key = k
                    break

        # Disable per-call gc.collect + cuda.empty_cache churn for ultra-low latency
        self._orig_empty_cache = self.tts.empty_cache
        self.tts.empty_cache = lambda: None

        self.selected_voice = self.current_char_key
        self.idle_gpu = IdleGpu(os.getenv("GPTSOVITS_KEEP_WARM", "1") if cuda else "0")
        self.startup_ms["tts_load"] = _elapsed_ms(started)
        self.startup_ms["ready"] = _elapsed_ms(_BOOT)
        self.ready = True

        threading.Thread(target=self._run_boot_warmup, name="tts-warmup", daemon=True).start()

    def _start_keep_warm(self) -> None:
        if self.idle_gpu.mode == "off":
            return
        buffers = None

        def pulse():
            nonlocal buffers
            if self.requests.stats()["active"]:
                return
            # Use fixed tensors to avoid changing sampling RNG state and allocator churn.
            with gsv_accel.capture_lock, torch.inference_mode():
                if buffers is None:
                    matrix = torch.ones((256, 256), device="cuda", dtype=torch.float16)
                    buffers = matrix, torch.empty_like(matrix)
                torch.mm(buffers[0], buffers[0], out=buffers[1])
                torch.cuda.current_stream().synchronize()

        self.idle_gpu.touch()
        threading.Thread(target=self.idle_gpu.run, args=(pulse,), name="gpu-idle", daemon=True).start()

    def _run_boot_warmup(self) -> None:
        started = time.perf_counter()
        try:
            key = self.current_char_key
            if not self.characters.get(key, {}).get("has_default_ref"):
                self.warmup_error = "未配置默认参考录音"
                return
            with self.lock.slot():
                self._ensure_weights_locked(key)
                ref = reference(self.characters[key], "default")
                with self.prompts.use(ref), torch.inference_mode():
                    for _ in self.tts.run({
                        "text": "你好。", "text_lang": "zh", "ref_audio_path": ref.path,
                        "prompt_text": ref.text, "prompt_lang": ref.language,
                        "text_split_method": "cut0", "batch_size": 1, "split_bucket": False,
                        "return_fragment": False, "fragment_interval": 0.08, "parallel_infer": True,
                    }):
                        pass
            print("[MonetVoice] TTS boot warmup completed.")
        except Exception as e:
            self.warmup_error = type(e).__name__
            print(f"[MonetVoice] Warmup skipped: {e}")
        finally:
            self.startup_ms["tts_warmup"] = _elapsed_ms(started)
            self.startup_ms["total"] = _elapsed_ms(_BOOT)
            self.warmed_up = True
            self._start_keep_warm()

    def prepare_references(self, key):
        """Overlap local audio encoding with speech input, without changing the active voice."""
        if not self.warmed_up or not self._preparing.acquire(blocking=False):
            return 0
        prepared = 0
        try:
            event = SpeechEvent("prime", foreground=False)
            for mood in ("default", "开心", "温柔", "激动"):
                if self.requests.stats()["active"] or self.lock.waiting:
                    break
                with self.lock.slot(event) as acquired:
                    if not acquired or key != self.current_char_key or self.requests.stats()["active"]:
                        break
                    try:
                        ref = reference(self.characters.get(key, {}), mood)
                        with torch.inference_mode():
                            if self.prompts.prime_audio(ref):
                                prepared += 1
                                self.prepared_references += 1
                    except Exception as exc:
                        # The next real request uses the ordinary validation and error path.
                        print(f"[MonetVoice] Reference preparation skipped: {type(exc).__name__}")
                        break
        finally:
            self._preparing.release()
        return prepared

    def resolve_character(self, voice: Optional[str]) -> str:
        v = (voice or "").strip()
        if v in self.characters:
            return v
        if v in self.aliases:
            return self.aliases[v]
        if self.current_char_key and self.current_char_key in self.characters:
            return self.current_char_key
        if self.characters:
            return next(iter(self.characters))
        raise HTTPException(status_code=503, detail="No usable characters in voice_config.json")

    def _ensure_weights_locked(self, char_key: str) -> None:
        c = self.characters[char_key]
        gpt = c["gpt"]
        sovits = c["sovits"]
        change_gpt = os.path.normcase(gpt) != os.path.normcase(self.current_gpt or "")
        change_sovits = os.path.normcase(sovits) != os.path.normcase(self.current_sovits or "")
        changed = change_gpt or change_sovits
        if changed:
            self.prompts.clear()
        if change_gpt:
            self.tts.init_t2s_weights(gpt)
            gsv_accel.install(self.tts)
            self.current_gpt = gpt
        if change_sovits:
            self.tts.init_vits_weights(sovits)
            self.current_sovits = sovits
        self.current_char_key = char_key
        if changed:
            gc.collect()
            if torch.cuda.is_available():
                torch.cuda.empty_cache()

    def switch_character(self, char_key: str) -> dict:
        key = self.resolve_character(char_key)
        t0 = time.perf_counter()
        with self.lock.slot():
            self._ensure_weights_locked(key)
            self.idle_gpu.touch()
        elapsed_ms = (time.perf_counter() - t0) * 1000.0
        return {"character": key, "name": self.characters[key].get("name", key), "switch_ms": round(elapsed_ms, 1)}

    def stream_pcm(self, req_data: "StreamTTSRequest", request_id: str):
        """Background/local bridge consumer. Interactive requests use the same renderer."""
        event = self.requests.begin(request_id, preempt=False, foreground=False)
        event.turn_id = req_data.turn_id
        try:
            if req_data.character and req_data.character not in self.characters and req_data.character not in self.aliases:
                raise ValueError("本地任务需要有效的 GPT-SoVITS 角色")
            event.provider = "gsv"
            event.character = self.resolve_character(req_data.character)
            event.emotion = req_data.emotion
            event.language = detect_language(req_data.text, req_data.language)
            for pcm in self.render(req_data, event):
                yield event.audio(pcm)
            if event.is_set():
                raise RuntimeError("语音任务已取消")
        except Exception as exc:
            if not event.is_set():
                event.error = type(exc).__name__
            raise
        except GeneratorExit:
            event.set()
            raise
        finally:
            self.requests.finish(request_id, event)

    def render(self, req, event):
        plan = plan_speech(req.text, req.emotion, req.first_chunk_chars, req.next_chunk_chars, req.presegmented)
        if not plan:
            raise HTTPException(400, "请输入可朗读的文字")
        key = self.resolve_character(req.character)
        overrides = req.model_dump(exclude_none=True)
        for clause in plan:
            if event.is_set():
                return
            # One inference per critical section. Never hold the GPU across a socket write.
            with self.lock.slot(event) as acquired:
                if not acquired or event.is_set():
                    return
                character = self.characters.get(key)
                if character is None:
                    raise HTTPException(404, "音色已移除，请重新选择")
                try:
                    ref = reference(character, clause.emotion, req.ref_audio_path, req.prompt_text, req.prompt_lang)
                except ValueError as exc:
                    raise HTTPException(400, str(exc)) from exc
                with event.measure("switch_ms"):
                    self._ensure_weights_locked(key)
                if event.is_set():
                    return
                language = detect_language(clause.text, req.language, req.text_lang or "zh")
                learned = self.profiles.get(language, {}).get(clause.emotion)
                params = parameters(self.emotion_presets, clause, overrides, learned)
                inputs = {
                    **params, "text": clause.text,
                    "text_lang": language,
                    "ref_audio_path": ref.path, "prompt_text": ref.text, "prompt_lang": ref.language,
                    "text_split_method": "cut0", "batch_size": 1, "split_bucket": False,
                    "return_fragment": False, "seed": req.seed, "parallel_infer": True,
                }
                try:
                    live_cuda = bool(req.turn_id and event.foreground and torch.cuda.is_available())
                    with dialogue_priority(live_cuda), event.measure("infer_ms"), self.prompts.use(ref), torch.inference_mode(), \
                            interruptible_decode(self.tts, event):
                        # Consume v2 to completion: on failure it can yield silence before raising.
                        frames = list(self.tts.run(inputs))
                except InferenceCancelled:
                    return
                except torch.cuda.OutOfMemoryError as exc:
                    gc.collect()
                    torch.cuda.empty_cache()
                    raise HTTPException(503, "显存不足，请关闭其他占用显存的任务") from exc
                finally:
                    self.idle_gpu.touch()
            if event.is_set():
                return
            pcm = bytearray()
            for sr, samples in frames:
                if sr != SAMPLE_RATE:
                    raise RuntimeError(f"Unexpected PCM sample rate: {sr}")
                if samples is not None and len(samples):
                    if req.presegmented and req.turn_id and event.foreground and req.fragment_interval is None:
                        samples = dialogue_edges(samples, sr, params["fragment_interval"])
                    pcm.extend(apply_edge_fade(samples, fade_in_ms=12.0, sr=sr).tobytes())
            if not pcm or not any(pcm):
                raise RuntimeError("模型未输出有效语音，请检查文本和参考录音")
            yield bytes(pcm)


# ---------------------------------------------------------------------------
# FastAPI App
# ---------------------------------------------------------------------------
BACKEND_VERSION = "3.2.0"
app = FastAPI(title="MonetVoice Realtime Speech", version=BACKEND_VERSION)
app.add_middleware(
    CORSMiddleware,
    allow_origin_regex=r"^https?://(127\.0\.0\.1|localhost)(:\d+)?$",
    allow_methods=["GET", "POST", "OPTIONS"],
    allow_headers=["*"],
)
AUTH_TOKEN = os.environ.get("MONETVOICE_AUTH_TOKEN", "").strip()
_ALLOWED_AUDIO_EXTS = {".wav", ".mp3", ".flac", ".ogg"}


def _verify_token(request: Request) -> None:
    if not AUTH_TOKEN or request.headers.get("X-Monet-Token", "").strip() != AUTH_TOKEN:
        raise HTTPException(status_code=401, detail="Unauthorized local token")


engine = RealtimeTTSEngine()


@app.on_event("shutdown")
async def stop_idle_gpu():
    engine.idle_gpu.stop()


providers = Registry()
providers.register(GSVProvider(engine))
providers.register(KokoroProvider(MODELS_ROOT, lambda: engine.emotion_presets))
providers.register(SapiProvider(lambda: engine.emotion_presets))
if _TRUSTED_CLIENT_TOKEN:
    providers.register(EdgeProvider(EDGE_VOICES, stream_edge_pcm))
for plugin_id in ("sapi", "kokoro"):
    providers.plugins[plugin_id].profiles = engine.profiles


class StreamTTSRequest(BaseModel):
    text: str
    request_id: Optional[str] = Field(None, pattern=r"^[a-zA-Z0-9_-]{1,64}$")
    turn_id: Optional[str] = Field(None, max_length=64, pattern=(
        r"(?i)^(?:[0-9a-f]{32}|[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})$"))
    presegmented: bool = False
    character: Optional[str] = None
    provider: Optional[str] = None
    language: str = Field("auto", pattern="^(auto|zh|ja|ko|en|yue)$")
    emotion: str = "default"
    text_lang: str = "zh"
    prompt_lang: Optional[str] = Field(None, pattern="^(zh|ja|ko|en|yue)$")
    ref_audio_path: Optional[str] = None
    prompt_text: Optional[str] = None
    speed_factor: Optional[float] = Field(None, ge=0.5, le=2)
    temperature: Optional[float] = Field(None, gt=0, le=2)
    top_k: Optional[int] = Field(None, ge=1, le=100)
    top_p: Optional[float] = Field(None, gt=0, le=1)
    repetition_penalty: Optional[float] = Field(None, gt=0, le=3)
    fragment_interval: Optional[float] = Field(None, ge=0, le=2)
    first_chunk_chars: int = Field(12, ge=1, le=120)
    next_chunk_chars: int = Field(34, ge=1, le=240)
    seed: int = -1
    preempt: bool = True


class SwitchVoiceRequest(BaseModel):
    character: str


class CancelRequest(BaseModel):
    request_id: Optional[str] = Field(None, pattern=r"^[a-zA-Z0-9_-]{1,64}$")


def resolve_provider(character, requested=None, language="auto"):
    if character:
        key = engine.aliases.get(character, character) if character not in engine.characters else character
    else:
        # Omitting a voice can never opt a local client into remote synthesis.
        key = engine.selected_voice or engine.current_char_key or ""
        if key.startswith("edge:") or requested == "gsv":
            key = engine.current_char_key or ""
    try:
        return providers.resolve(key, requested, language)
    except ValueError as exc:
        raise HTTPException(400, str(exc)) from exc
    except LookupError as exc:
        raise HTTPException(404, str(exc)) from exc
    except RuntimeError as exc:
        raise HTTPException(503, str(exc)) from exc


@app.get("/api/v1/health")
def health():
    vram_used_mb = 0.0
    vram_total_mb = 0.0
    gpu_name = "CPU"
    if torch is not None and torch.cuda.is_available():
        gpu_name = torch.cuda.get_device_name(0)
        vram_used_mb = round(torch.cuda.memory_allocated(0) / (1024 * 1024), 1)
        vram_total_mb = round(torch.cuda.get_device_properties(0).total_memory / (1024 * 1024), 1)
    selected = engine.selected_voice or engine.current_char_key or ""
    plugin = providers.plugins.get(selected.split(":")[0] if ":" in selected else "gsv",
                                   providers.plugins["gsv"])
    asr = asr_runtime.status()
    if asr["asr_mode"] == "batch":
        asr["asr_version"] = package_version("funasr")
    vocab = getattr(getattr(engine.tts, "configs", None), "version", "")
    fast = getattr(engine, "fast_mandarin", False) or vocab == "v1"
    return {
        "status": "ready" if engine.ready else "loading",
        "api_version": "2.0",
        "backend_version": BACKEND_VERSION,
        "mandarin_frontend": ("pypinyin" if fast else "G2PW") if vocab else "",
        "resident_sovits_version": vocab,
        "acceleration": gsv_accel.status(engine.tts) if gsv_accel else {"mode": "pending"},
        "provider_id": plugin.id, "provider_name": plugin.name, "provider_version": plugin.version,
        "model_name": plugin.model_name(selected),
        "prosody_languages": sorted(engine.profiles), "prosody_error": engine.profile_error,
        "versions": {"python": sys.version.split()[0], "torch": torch.__version__ if torch else "",
                     "cuda": (torch.version.cuda or "") if torch else "", "fastapi": package_version("fastapi"),
                     "pypinyin": package_version("pypinyin"),
                     "funasr": package_version("funasr"), "onnxruntime": package_version("onnxruntime"),
                     "sherpa_onnx": package_version("sherpa-onnx"),
                     "sherpa_ort": getattr(model_paths, "sherpa_ort_version", "")},
        "asr_available": asr["asr_mode"] == "streaming" or batch_asr.state in ("ready", "deferred"),
        "funasr_state": batch_asr.state, "funasr_error": batch_asr.error,
        "startup_ms": {**engine.startup_ms, "streaming_asr": asr_runtime.load_ms,
                       "funasr_load": batch_asr.load_ms},
        **asr,
        "st_requests": _st_request_count,
        "warmed_up": engine.warmed_up,
        "warmup_error": engine.warmup_error,
        "keep_warm": engine.idle_gpu.active,
        "keep_warm_mode": engine.idle_gpu.mode,
        "keep_warm_idle_sec": engine.idle_gpu.idle_seconds,
        "sample_rate": SAMPLE_RATE,
        "gpu_name": gpu_name,
        "vram_used_mb": vram_used_mb,
        "vram_total_mb": vram_total_mb,
        "current_character": selected,
        "resident_gsv_character": engine.current_char_key,
        "stats": {**engine.requests.stats(),
                  "waiting": sum(p.gate.waiting for p in providers.plugins.values() if p.gate),
                  "references_prepared": engine.prepared_references,
                  "style_cache": bool(engine.prompts and engine.prompts.cache_style),
                  "style_hits": engine.prompts.style_hits if engine.prompts else 0,
                  "style_misses": engine.prompts.style_misses if engine.prompts else 0,
                  "prompt_hits": engine.prompts.hits if engine.prompts else 0,
                  "prompt_misses": engine.prompts.misses if engine.prompts else 0},
    }


@app.get("/api/v1/providers")
def list_providers():
    return {"providers": providers.describe()}


@app.get("/api/v1/diagnostics")
def diagnostics(request: Request):
    _verify_token(request)
    return {**health(), **list_providers(), "recent": engine.requests.recent()}


@app.get("/api/v1/voices")
def list_voices():
    engine.load_voice_config()
    chars = []
    for k, c in engine.characters.items():
        emos = valid_slots(c)
        chars.append(
            {
                "key": k,
                "provider": "gsv", "languages": providers.plugins["gsv"].languages,
                "references": reference_inventory(c),
                "name": f"{c.get('name', k)} · 本地克隆",
                "has_default_ref": c.get("has_default_ref", False),
                "emotions": emos,
                "default_ref_wav": ((c.get("emotions") or {}).get("default") or {}).get("ref_wav") or "",
                "default_ref_text": ((c.get("emotions") or {}).get("default") or {}).get("ref_text") or "",
            }
        )
    for provider in providers.describe():
        if provider["id"] == "gsv" or not provider["available"]:
            continue
        for voice in provider["voices"]:
            chars.append({**voice, "provider": provider["id"], "references": [],
                          "languages": voice.get("languages", provider["languages"]),
                          "has_default_ref": True, "emotions": list(engine.emotion_presets),
                          "default_ref_wav": "", "default_ref_text": ""})
    return {
        "current_character": engine.selected_voice or engine.current_char_key or next(
            (k for k, c in engine.characters.items() if c["has_default_ref"]), next(iter(engine.characters), "")
        ),
        "characters": chars,
        "emotion_presets": engine.emotion_presets,
    }


@app.post("/api/v1/voice/prepare")
def prepare_voice(req: SwitchVoiceRequest, request: Request):
    _verify_token(request)
    return {"prepared": engine.prepare_references(req.character)}


@app.post("/api/v1/voice/switch")
def switch_voice(req: SwitchVoiceRequest, request: Request):
    _verify_token(request)
    provider, voice = resolve_provider(req.character)
    started = time.perf_counter()
    try:
        provider.prepare(voice["key"])
    except Exception as exc:
        raise HTTPException(503, f"模型准备失败 · {type(exc).__name__}") from exc
    engine.selected_voice = voice["key"]
    return {"character": voice["key"], "name": voice["name"], "provider": provider.id,
            "switch_ms": round((time.perf_counter() - started) * 1000, 1)}


@app.post("/api/v1/tts/cancel")
async def cancel_tts(req: CancelRequest, request: Request):
    _verify_token(request)
    return engine.requests.cancel(req.request_id)


# ---------------------------------------------------------------------------
# Local Zero-VRAM CPU FunASR (Paraformer-Large) for Real-Time Mic Voice Chat
# ---------------------------------------------------------------------------
from streaming_asr import BatchAsr, StreamingAsr

asr_runtime = StreamingAsr()
asr_runtime.install(app, _verify_token)
batch_asr = BatchAsr(os.path.join(GSV_ROOT, "tools", "asr", "models"))


@app.post("/api/v1/asr/transcribe")
async def asr_transcribe(request: Request, recover_stream: bool = False):
    _verify_token(request)
    raw = bytearray()
    async for part in request.stream():
        if len(raw) + len(part) > 16000 * 2 * 60:
            raise HTTPException(413, "整句语音最长 60 秒")
        raw.extend(part)
    if len(raw) % 2:
        raise HTTPException(400, "16-bit PCM 必须包含偶数字节")
    if not raw or len(raw) < 1600:
        return {"text": "", "asr_ms": 0.0}
    # A lost HTTP chunk doesn't mean the loaded decoder is unusable. Replay
    # short turns once as a fresh, final stream on the decoder's own worker.
    # Explicit batch requests and long recordings retain the FunASR path.
    if recover_stream and asr_runtime.decoder is not None and len(raw) <= 16000 * 2 * 16:
        try:
            replay = await asyncio.get_running_loop().run_in_executor(
                asr_runtime.pool, asr_runtime.process, uuid.uuid4().hex, 0, raw, True)
            if replay["text"]:
                return {**replay, "recovered": True}
        except Exception as exc:
            print(f"[ASR] Replay unavailable: {type(exc).__name__}, using batch ASR")
    return await asyncio.to_thread(batch_asr.transcribe, raw)


class WebSearchRequest(BaseModel):
    query: str
    max_results: int = 4


@app.post("/api/v1/web/search")
async def web_search(req: WebSearchRequest, request: Request):
    """Lightweight, zero-API-key real-time web search for any LLM provider."""
    _verify_token(request)
    q = (req.query or "").strip()
    if not q:
        return {"results": [], "date": time.strftime("%Y-%m-%d")}
    import html
    import httpx

    headers = {
        "User-Agent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/128.0.0.0 Safari/537.36",
        "Accept-Language": "zh-CN,zh;q=0.9,en;q=0.8",
    }
    results = []
    # Try Bing HTML search first (fast & reliable in CN/JP/global), fallback to DuckDuckGo HTML
    try:
        async with httpx.AsyncClient(timeout=5.0, follow_redirects=True) as client:
            r = await client.get("https://cn.bing.com/search", params={"q": q, "count": str(req.max_results + 2)}, headers=headers)
            if r.status_code == 200:
                blocks = re.findall(r'<li class="b_algo"[^>]*>(.*?)</li>', r.text, re.S)
                for blk in blocks:
                    tm = re.search(r'<h2[^>]*><a[^>]*href="([^"]+)"[^>]*>(.*?)</a>', blk, re.S)
                    sm = re.search(r'<p[^>]*>(.*?)</p>', blk, re.S)
                    if not tm:
                        continue
                    title = html.unescape(re.sub(r"<[^>]+>", "", tm.group(2))).strip()
                    snippet = html.unescape(re.sub(r"<[^>]+>", "", sm.group(1))).strip() if sm else ""
                    if title and (snippet or len(title) > 4):
                        results.append({"title": title, "snippet": snippet[:220], "url": tm.group(1)})
                    if len(results) >= req.max_results:
                        break
    except Exception:
        pass

    if not results:
        try:
            async with httpx.AsyncClient(timeout=5.0, follow_redirects=True) as client:
                r = await client.post("https://html.duckduckgo.com/html/", data={"q": q}, headers=headers)
                if r.status_code == 200:
                    titles = re.findall(r'class="result__a"[^>]*href="([^"]+)"[^>]*>(.*?)</a>', r.text, re.S)
                    snips = re.findall(r'class="result__snippet"[^>]*>(.*?)</(?:a|div)>', r.text, re.S)
                    for idx, (url, t_raw) in enumerate(titles[: req.max_results]):
                        title = html.unescape(re.sub(r"<[^>]+>", "", t_raw)).strip()
                        snippet = html.unescape(re.sub(r"<[^>]+>", "", snips[idx])).strip() if idx < len(snips) else ""
                        if title:
                            results.append({"title": title, "snippet": snippet[:220], "url": url})
        except Exception:
            pass

    return {"results": results, "date": time.strftime("%Y-%m-%d")}


async def _watch_disconnect(request, event):
    # StreamingResponse watches the socket only after the first successful inference.
    while not event.is_set():
        if await request.is_disconnected():
            event.set()
            return
        await asyncio.sleep(.04)


def _record_stream_failure(event, exc):
    if isinstance(exc, (asyncio.CancelledError, GeneratorExit)):
        event.set()
    elif not event.is_set():
        event.error = f"HTTP {exc.status_code}" if isinstance(exc, HTTPException) else type(exc).__name__


@app.post("/api/v1/tts/stream")
async def tts_stream(req: StreamTTSRequest, request: Request):
    _verify_token(request)
    if not engine.ready:
        raise HTTPException(503, "TTS engine is still loading")
    provider, voice = resolve_provider(req.character, req.provider, req.language)
    req = req.model_copy(update={"character": voice["key"], "provider": provider.id})
    if not _has_speakable_chars(req.text):
        raise HTTPException(400, "请输入可朗读的文字")
    if req.ref_audio_path:
        if provider.id != "gsv":
            raise HTTPException(400, "只有 GPT-SoVITS 支持自定义参考录音")
        ext = os.path.splitext(req.ref_audio_path)[1].lower()
        if ext not in _ALLOWED_AUDIO_EXTS or not os.path.isfile(req.ref_audio_path):
            raise HTTPException(400, "参考音频无效，请重新选择")
    request_id = req.request_id or uuid.uuid4().hex
    try:
        event = engine.requests.begin(request_id, req.preempt)
        event.turn_id = req.turn_id
    except ValueError as exc:
        raise HTTPException(409, str(exc)) from exc
    local_key = engine.current_char_key
    if not engine.characters.get(local_key, {}).get("has_default_ref"):
        local_key = next((k for k, c in engine.characters.items() if c["has_default_ref"]), None)
    chunks = providers.stream(provider, req, event, local_key)
    watcher = asyncio.create_task(_watch_disconnect(request, event))
    try:
        # Delay the 200 status until generation really succeeds; never send JSON as PCM.
        first = await chunks.__anext__()
    except StopAsyncIteration:
        engine.requests.finish(request_id, event)
        return Response(status_code=204)
    except BaseException as exc:
        _record_stream_failure(event, exc)
        engine.requests.finish(request_id, event)
        if isinstance(exc, HTTPException) or not isinstance(exc, Exception):
            raise
        print(f"[MonetVoice] Inference failed: {type(exc).__name__} ({request_id})")
        raise HTTPException(500, "合成失败，请检查模型、参考音频与引擎日志") from exc
    finally:
        watcher.cancel()
        await asyncio.gather(watcher, return_exceptions=True)

    async def stream():
        try:
            if not event.is_set():
                yield first
            async for chunk in chunks:
                yield chunk
        except BaseException as exc:
            _record_stream_failure(event, exc)
            raise
        finally:
            engine.requests.finish(request_id, event)
            await chunks.aclose()

    headers = {"X-Sample-Rate": str(SAMPLE_RATE), "X-Channels": "1", "X-Sample-Format": "s16le",
               "X-Request-Id": request_id, "X-Speech-Provider": event.provider,
               "X-Speech-Fallback": "1" if event.fallback else "0", "Cache-Control": "no-cache"}
    return StreamingResponse(stream(), media_type="application/octet-stream", headers=headers,
                             background=BackgroundTask(engine.requests.finish, request_id, event))


class RegisterVoiceRequest(BaseModel):
    key: str
    name: str
    gpt_path: str
    sovits_path: str
    ref_wav: str
    ref_text: str


@app.post("/api/v1/voice/register")
def register_voice(req: RegisterVoiceRequest, request: Request):
    """Register a downloaded GPT-SoVITS v2 community character into voice_config.json."""
    _verify_token(request)
    key = re.sub(r"[^A-Za-z0-9_\-]", "", (req.key or "").strip())
    if not key:
        raise HTTPException(status_code=400, detail="角色英文 Key 不能为空（仅字母/数字/下划线）")
    for label, p in [("GPT权重(.ckpt)", req.gpt_path), ("SoVITS权重(.pth)", req.sovits_path), ("参考音频(.wav)", req.ref_wav)]:
        if not p or not os.path.isfile(p):
            raise HTTPException(status_code=400, detail=f"{label} 文件不存在: {p}")
    validate_ref(req.ref_wav)
    if not req.gpt_path.lower().endswith(".ckpt") or not req.sovits_path.lower().endswith(".pth"):
        raise HTTPException(400, "仅支持 GPT .ckpt 与 SoVITS .pth 权重")
    character = {
        "name": req.name.strip() or key,
        "aliases": [],
        "gpt": req.gpt_path,
        "sovits": req.sovits_path,
        "emotions": {
            "default": {"ref_wav": req.ref_wav, "ref_text": req.ref_text.strip()},
            "开心": {"ref_wav": None, "ref_text": ""},
            "悲伤": {"ref_wav": None, "ref_text": ""},
            "愤怒": {"ref_wav": None, "ref_text": ""},
            "激动": {"ref_wav": None, "ref_text": ""},
        },
    }
    def register(cfg):
        chars = cfg.setdefault("characters", {})
        if key in chars:
            raise HTTPException(409, "角色 Key 已存在，请换一个名称")
        chars[key] = character
        return {"ok": True, "key": key, "name": character["name"]}
    return edit_voices(register)


def edit_voices(mutate):
    with engine.config_lock:
        result = update_config(VOICE_CONFIG_PATH, mutate)
        engine.load_voice_config()
        return result


def validate_ref(path):
    import soundfile
    if os.path.splitext(path)[1].lower() not in _ALLOWED_AUDIO_EXTS or not os.path.isfile(path):
        raise HTTPException(400, "请选择有效的音频文件")
    try:
        duration = soundfile.info(path).duration
    except Exception as exc:
        raise HTTPException(400, "无法读取录音，请转为 WAV 后重试") from exc
    if not 3 <= duration <= 10:
        raise HTTPException(400, f"参考录音应为 3 至 10 秒，当前为 {duration:.2f} 秒")


class EmotionReferenceRequest(BaseModel):
    character: str
    emotion: str
    ref_wav: str
    ref_text: str = ""
    prompt_lang: str = Field("zh", pattern="^(zh|ja|en|ko|yue)$")


@app.post("/api/v1/voice/reference")
def bind_reference(req: EmotionReferenceRequest, request: Request):
    _verify_token(request)
    validate_ref(req.ref_wav)

    def bind(cfg):
        character = cfg.get("characters", {}).get(req.character)
        if not character or req.character not in engine.characters:
            raise HTTPException(404, "请选择有效的本地角色")
        if req.emotion not in engine.emotion_presets:
            raise HTTPException(400, "未知情绪预设")
        slots = character.setdefault("emotions", {})
        slots[req.emotion] = {**(slots.get(req.emotion) or {}), "ref_wav": os.path.abspath(req.ref_wav),
                              "ref_text": req.ref_text.strip(), "prompt_lang": req.prompt_lang}
        return {"ok": True, "character": req.character, "emotion": req.emotion}
    return edit_voices(bind)


class DeleteVoiceRequest(BaseModel):
    key: str


@app.post("/api/v1/voice/delete")
def delete_voice(req: DeleteVoiceRequest, request: Request):
    """Remove a user-registered character from voice_config.json (keeps files on disk)."""
    _verify_token(request)
    key = (req.key or "").strip()
    if not key or key.startswith("edge:"):
        raise HTTPException(status_code=400, detail="内置 Edge 云端音色不可移除")
    if not os.path.isfile(VOICE_CONFIG_PATH):
        raise HTTPException(status_code=404, detail="voice_config.json 不存在")
    def remove(cfg):
        chars = cfg.get("characters") or {}
        if key not in chars:
            raise HTTPException(404, f"未找到角色: {key}")
        if len(chars) <= 1:
            raise HTTPException(400, "至少需要保留一个本地角色模型")
        del chars[key]
        return {"ok": True, "deleted": key}
    return edit_voices(remove)


@app.post("/api/v1/doctor")
async def run_doctor(request: Request, live: bool = True):
    """Skip the GPU probe during automatic startup diagnostics."""
    _verify_token(request)
    checks = []

    # 1. GPU / CUDA
    cuda_ok = torch is not None and torch.cuda.is_available()
    vram_mb = round(torch.cuda.memory_allocated(0) / (1024 * 1024), 1) if cuda_ok else 0.0
    checks.append({
        "name": "GPU / CUDA 加速引擎",
        "ok": cuda_ok and engine.ready,
        "detail": f"{torch.cuda.get_device_name(0)} (已用 {vram_mb} MB · 保活={'开' if engine.idle_gpu.active else '关'})" if cuda_ok else "CUDA 不可用，已回退 CPU",
    })

    # 2. Local GPT-SoVITS v2 live synthesis & characters probe
    engine.load_voice_config()
    valid_chars = [c.get("name", k) for k, c in engine.characters.items() if c.get("has_default_ref")]
    gsv_ok = bool(engine.ready and valid_chars)
    gsv_detail = f"{len(valid_chars)} 个角色有默认参考录音，启动检查跳过额外合成"
    if live:
        t0 = time.perf_counter()
        try:
            key = engine.current_char_key
            if not engine.characters.get(key, {}).get("has_default_ref"):
                key = next((k for k, c in engine.characters.items() if c.get("has_default_ref")), None)
            probe_req = StreamTTSRequest(text="你好，实时语音自检正常。", character=key)

            def probe():
                return sum(len(chunk) for chunk in engine.stream_pcm(probe_req, "doctor_" + uuid.uuid4().hex))

            got_bytes = await asyncio.to_thread(probe)
            gsv_ok = got_bytes > 8000
            gsv_detail = f"{len(valid_chars)} 个可用本地角色 · 合成 {got_bytes // 1024} KB PCM ({round((time.perf_counter()-t0)*1000)} ms)"
        except Exception as e:
            gsv_ok = False
            gsv_detail = f"合成异常: {e}"
    checks.append({"name": "本地 GPT-SoVITS v2 实时流式合成", "ok": gsv_ok, "detail": gsv_detail})

    # 3. Never page in the fallback just to check a working streaming recognizer.
    mode = asr_runtime.status()["asr_mode"]
    if mode == "batch" and live:
        await asyncio.to_thread(batch_asr.get)
    batch_label = {"ready": "就绪", "deferred": "首次整句识别时加载", "loading": "正在加载",
                   "missing": "未安装", "error": "加载失败"}[batch_asr.state]
    stream_label = {"streaming": "Zipformer 已就绪", "loading": "Zipformer 正在加载",
                    "batch": "流式模型不可用，使用整句识别"}[mode]
    checks.append({
        "name": "本地 CPU 麦克风识别",
        "ok": mode == "streaming" or batch_asr.state in ("ready", "deferred"),
        "detail": f"{stream_label} · 整句 FunASR {batch_label}",
    })

    # 4. Optional engines are discovered offline. A missing add-on is not a core failure.
    for plugin in providers.describe():
        if plugin["id"] == "gsv":
            continue
        detail = plugin["reason"] or f"{plugin['version']} · {len(plugin['voices'])} 个音色"
        if plugin["online"]:
            detail += " · 未发送测试文本，首包前失败会尝试本地角色"
        checks.append({"name": plugin["name"] + " (可选)", "ok": plugin["available"],
                       "optional": True, "detail": detail})
    if engine.profiles or engine.profile_error:
        checks.append({"name": "情绪韵律配置", "ok": not engine.profile_error, "optional": True,
                       "detail": engine.profile_error or "、".join(sorted(engine.profiles))})

    all_ok = all(c["ok"] for c in checks if not c.get("optional"))
    if not live:
        return {"ok": all_ok, "checks": checks}

    # 5. Optional Local Ollama probe (manual checks only)
    ollama_host = os.environ.get("OLLAMA_HOST", "127.0.0.1:11434").strip()
    if not ollama_host.startswith("http"):
        ollama_base = "http://" + ollama_host
    else:
        ollama_base = ollama_host.rstrip("/")
    ollama_detail = f"未检测到运行中的本地 Ollama ({ollama_host})；如需离线模型请先启动 ollama serve"
    try:
        import httpx
        async with httpx.AsyncClient(timeout=1.8) as client:
            r = await client.get(ollama_base + "/api/tags")
            if r.status_code == 200:
                models = [m.get("name", "") for m in (r.json().get("models") or []) if m.get("name")]
                if models:
                    ollama_detail = f"已在线，发现 {len(models)} 个本地模型: {', '.join(models[:4])}"
                else:
                    ollama_detail = "已在线，但尚未拉取模型（可执行 ollama pull qwen2.5:7b）"
    except Exception:
        pass
    checks.append({"name": "本地 Ollama 模型服务 (可选)", "ok": True, "detail": ollama_detail})

    return {"ok": all_ok, "checks": checks}


# ---------------------------------------------------------------------------
# SillyTavern (酒馆) OpenAI-Compatible TTS API (Zero Extra VRAM!)
# Endpoint: http://127.0.0.1:9890/v1/audio/speech
# ---------------------------------------------------------------------------
_st_request_count = 0
_notify_queue: List[dict] = []
_notify_lock = threading.Lock()
_ab_manager = audiobook_engine.AudiobookJobManager()


class OpenAISpeechRequest(BaseModel):
    model: str = "tts-1"
    input: str = ""
    voice: str = "xishi"
    response_format: str = "wav"
    speed: float = 1.0


def _pcm_to_wav_bytes(pcm_bytes: bytes, sr: int = SAMPLE_RATE) -> bytes:
    import io
    import wave as _wave
    buf = io.BytesIO()
    with _wave.open(buf, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(pcm_bytes)
    return buf.getvalue()


@app.get("/v1/models")
def openai_models():
    return {"object": "list", "data": [{"id": "tts-1", "object": "model"}, {"id": "gpt-sovits-v2", "object": "model"}]}


@app.get("/v1/audio/voices")
def openai_voices():
    engine.load_voice_config()
    items = []
    for k, c in engine.characters.items():
        if c.get("has_default_ref"):
            items.append({"id": k, "name": c.get("name", k), "emotions": list(engine.emotion_presets.keys())})
    return {"voices": items}


@app.post("/v1/audio/speech")
def openai_speech_sillytavern(req: OpenAISpeechRequest, request: Request):
    """OpenAI-compatible TTS for SillyTavern (酒馆).
    Accepts voice syntax: '示例角色', 'xishi', '示例角色-开心', '柊白亚', '荧-温柔', etc.
    Shares the exact same RTX 3050 GPT-SoVITS v2 instance as MonetVoice (0 extra VRAM).
    """
    global _st_request_count
    # Localhost-only guard
    client_host = (request.client.host if request.client else "") or ""
    if client_host not in ("127.0.0.1", "::1", "localhost", ""):
        raise HTTPException(status_code=403, detail="SillyTavern bridge only allows localhost")

    _st_request_count += 1
    raw_text = re.sub(r"\*[^*]{1,120}\*", " ", req.input or "")
    text = _clean_text(raw_text)
    if not text or not _has_speakable_chars(text):
        # Return 0.25s clean silence so SillyTavern never pops an error dialog
        return Response(content=_pcm_to_wav_bytes(bytes(int(SAMPLE_RATE * 0.25) * 2)), media_type="audio/wav")

    v = (req.voice or "xishi").strip()
    emo = "default"
    if "-" in v:
        head, tail = v.rsplit("-", 1)
        if tail in engine.emotion_presets:
            v, emo = head, tail
    char_key = engine.resolve_character(v)

    stream_req = StreamTTSRequest(
        text=text,
        character=char_key,
        emotion=emo,
        speed_factor=max(0.6, min(1.5, float(req.speed or 1.0))),
        preempt=False,
    )
    pcm = bytearray()
    for chunk in engine.stream_pcm(stream_req, f"st_{uuid.uuid4().hex[:8]}"):
        pcm.extend(chunk)
    if not pcm:
        pcm.extend(bytes(int(SAMPLE_RATE * 0.2) * 2))
    wav_bytes = _pcm_to_wav_bytes(bytes(pcm))

    if (req.response_format or "wav").lower() == "mp3" and os.path.isfile(audiobook_engine.FFMPEG_EXE):
        import subprocess as _sp
        proc = _sp.run(
            [audiobook_engine.FFMPEG_EXE, "-y", "-f", "wav", "-i", "pipe:0", "-f", "mp3", "-b:a", "128k", "pipe:1"],
            input=wav_bytes,
            stdout=_sp.PIPE,
            stderr=_sp.DEVNULL,
            check=False,
        )
        if proc.stdout:
            return Response(content=proc.stdout, media_type="audio/mpeg")
    return Response(content=wav_bytes, media_type="audio/wav")


# ---------------------------------------------------------------------------
# System Voice Notification Center (Webhook -> Qt6 Tray Toast + Voice Alert)
# ---------------------------------------------------------------------------
class NotifySpeakRequest(BaseModel):
    title: str = "MonetVoice 语音通知"
    message: str
    character: Optional[str] = None
    emotion: str = "温柔"
    priority: str = "normal"


@app.post("/api/v1/notify/speak")
def enqueue_notification(req: NotifySpeakRequest, request: Request):
    client_host = (request.client.host if request.client else "") or ""
    if client_host not in ("127.0.0.1", "::1", "localhost", ""):
        _verify_token(request)
    item = {
        "id": uuid.uuid4().hex[:8],
        "ts": time.strftime("%H:%M:%S"),
        "title": req.title,
        "message": req.message,
        "character": req.character or (engine.current_char_key or "xishi"),
        "emotion": req.emotion or "温柔",
        "priority": req.priority,
    }
    with _notify_lock:
        _notify_queue.append(item)
        if len(_notify_queue) > 30:
            _notify_queue.pop(0)
    return {"ok": True, "queued": item}


@app.get("/api/v1/notify/poll")
def poll_notifications():
    with _notify_lock:
        items = list(_notify_queue)
        _notify_queue.clear()
    return {"items": items}


# ---------------------------------------------------------------------------
# E-Book & Multi-Role Audiobook Workshop + Kindle KPW6 Companion Player
# ---------------------------------------------------------------------------
class EbookParseRequest(BaseModel):
    file_path: str


class EbookScriptRequest(BaseModel):
    chapter_text: str
    narrator_voice: str = "xishi"
    dialogue_voice: str = "ying"
    character_map: Optional[Dict[str, str]] = None


class EbookExportRequest(BaseModel):
    book_title: str
    chapters: List[dict]
    narrator_voice: str = "xishi"
    dialogue_voice: str = "ying"
    character_map: Optional[Dict[str, str]] = None
    out_format: str = Field("mp3", pattern="^(mp3|m4b|wav)$")


@app.post("/api/v1/ebook/parse")
def api_ebook_parse(req: EbookParseRequest, request: Request):
    _verify_token(request)
    try:
        return audiobook_engine.parse_ebook(req.file_path)
    except Exception as e:
        raise HTTPException(status_code=400, detail=str(e))


@app.post("/api/v1/ebook/script")
def api_ebook_script(req: EbookScriptRequest, request: Request):
    _verify_token(request)
    segs = audiobook_engine.build_chapter_script(
        req.chapter_text, req.narrator_voice, req.dialogue_voice, req.character_map
    )
    return {"segments": segs}


@app.post("/api/v1/ebook/export")
def api_ebook_export(req: EbookExportRequest, request: Request):
    _verify_token(request)
    for key in [req.narrator_voice, req.dialogue_voice, *(req.character_map or {}).values()]:
        local_key = engine.aliases.get(key, key)
        if not engine.characters.get(local_key, {}).get("has_default_ref"):
            raise HTTPException(400, f"导出需要带有默认录音的本地角色：{key}")
    return _ab_manager.start_export(
        engine,
        StreamTTSRequest,
        req.book_title,
        req.chapters,
        req.narrator_voice,
        req.dialogue_voice,
        req.character_map,
        req.out_format,
    )


@app.get("/api/v1/ebook/jobs/{job_id}")
def api_ebook_job_status(job_id: str):
    job = _ab_manager.jobs.get(job_id)
    if not job:
        raise HTTPException(status_code=404, detail="Job not found")
    return job


@app.get("/api/v1/ebook/library")
def api_ebook_library():
    return {"root": audiobook_engine.AUDIOBOOK_OUT_ROOT, "books": _ab_manager.list_exported_books()}


@app.get("/companion", response_class=HTMLResponse)
def companion_player_page():
    """Kindle KPW6 Companion Web Audio Player (mobile/PC browser friendly)."""
    from html import escape
    from urllib.parse import quote
    books = _ab_manager.list_exported_books()
    rows = []
    for b in books:
        items_html = "".join(
            f"<div style='margin:8px 0'><div>{escape(f)}</div>"
            f"<audio controls preload='none' style='width:100%' src='/companion/audio/{quote(b['book'], safe='')}/{quote(f, safe='')}'></audio></div>"
            for f in b["files"]
        )
        rows.append(f"<section style='background:#fff;border-radius:16px;padding:16px;margin:12px 0;box-shadow:0 2px 8px rgba(0,0,0,.06)'><h3>{escape(b['book'])}</h3>{items_html}</section>")
    body = "".join(rows) if rows else "<p style='color:#666'>尚未导出有声书。在 MonetVoice「有声书工坊」导出一章后刷新本页即可伴随 Kindle 同步听书。</p>"
    return f"""<!doctype html><html lang='zh-CN'><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>
<title>MonetVoice · Kindle 伴随听书</title></head>
<body style='font-family:system-ui,sans-serif;background:#F6F9FC;color:#191C20;max-width:680px;margin:0 auto;padding:20px'>
<h2 style='color:#3F5F85'>MonetVoice · Kindle KPW6 伴随听书台</h2>{body}</body></html>"""


@app.get("/companion/audio/{book}/{filename}")
def companion_audio_file(book: str, filename: str):
    from pathlib import Path
    root = Path(audiobook_engine.AUDIOBOOK_OUT_ROOT).resolve()
    full = (root / book / filename).resolve()
    if (full.parent.parent != root or full.parent.name != book or full.name != filename
            or full.suffix.lower() not in (".mp3", ".m4b", ".wav") or not full.is_file()):
        raise HTTPException(status_code=404, detail="Audio file not found")
    return FileResponse(full)


from integration_api import install_integrations
install_integrations(app, engine, StreamTTSRequest, _verify_token, _ab_manager)
engine.startup_ms["imports"] = _elapsed_ms(_BOOT)


def main() -> None:
    parser = argparse.ArgumentParser(description="MonetVoice Realtime GPT-SoVITS Engine")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=9890)
    args = parser.parse_args()

    if not AUTH_TOKEN:
        print("[MonetVoice] 未设置 MONETVOICE_AUTH_TOKEN，受保护接口不可用。")
    # Overlap CPU-only Zipformer startup with the independent Torch / GSV imports.
    asr_runtime.start_loading()
    print(f"[MonetVoice] Initializing GPT-SoVITS v2 from {GSV_ROOT} ...")
    engine.init_pipeline()
    print(f"[MonetVoice] Engine ready on http://{args.host}:{args.port}")
    uvicorn.run(app, host=args.host, port=args.port, log_level="warning")


if __name__ == "__main__":
    main()
