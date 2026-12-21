"""Trusted in-process TTS plug-ins. Every provider emits 32 kHz mono signed little-endian PCM."""
import asyncio
from functools import lru_cache
from importlib import metadata, util
import os
from pathlib import Path
import sys

from speech_plan import detect_language, parameters, plan_speech
from speech_runtime import PriorityGate, token_layer


@lru_cache(None)
def package_version(package):
    try:
        return metadata.version(package)
    except metadata.PackageNotFoundError:
        return ""


class Provider:
    """Register at startup. Listing a provider must not load weights or contact a network."""
    online = False
    reason = ""
    gate = None

    def __init__(self, key, name, version, languages, features):
        self.id, self.name, self.version = key, name, version
        self.languages, self.features = languages, features

    def voices(self):
        raise NotImplementedError

    def describe(self):
        return dict(id=self.id, name=self.name, version=self.version, online=self.online,
                    available=not self.reason, reason=self.reason, languages=self.languages,
                    features=self.features, voices=self.voices() if not self.reason else [])

    def prepare(self, key):
        """Optional blocking warm-up when a voice is explicitly selected."""

    def model_name(self, key):
        return key

    def stream(self, request, event):
        """Return an async iterator. Stop yielding as soon as event.is_set()."""
        raise NotImplementedError


class Registry:
    def __init__(self):
        self.plugins = {}

    def register(self, plugin):
        if not plugin.id or ":" in plugin.id or plugin.id in self.plugins:
            raise ValueError("重复或无效的语音引擎标识")
        self.plugins[plugin.id] = plugin

    def describe(self):
        return [p.describe() for p in self.plugins.values()]

    def resolve(self, key, requested=None, language="auto"):
        provider_id = key.split(":", 1)[0] if ":" in key else "gsv"
        if requested and requested != provider_id:
            raise ValueError("引擎与音色不匹配")
        provider = self.plugins.get(provider_id)
        if provider is None:
            raise LookupError("未找到语音引擎")
        if provider.reason:
            raise RuntimeError(provider.reason)
        voice = next((v for v in provider.voices() if v["key"] == key), None)
        if voice is None:
            raise LookupError("未找到音色，请刷新音色库")
        if language != "auto" and language not in voice.get("languages", provider.languages):
            raise ValueError("所选引擎或音色不支持该语言")
        return provider, voice

    async def stream(self, provider, request, event, fallback_key=None):
        event.character = request.character
        event.emotion = request.emotion
        event.provider = provider.id
        event.language = detect_language(request.text, request.language)
        try:
            async for chunk in provider.stream(request, event):
                if event.is_set():
                    return
                if chunk:
                    yield event.audio(chunk)
            if event.pcm_bytes or event.is_set():
                return
            raise RuntimeError("模型未输出有效语音")
        except Exception as exc:
            # No automatic network use, mid-sentence replay or substitution of a local voice.
            if event.is_set():
                return
            if event.pcm_bytes or not provider.online or not fallback_key:
                raise
            event.fallback = f"{provider.id} → gsv ({type(exc).__name__})"
        fallback, _ = self.resolve(fallback_key, "gsv", request.language)
        local = request.model_copy(update={"character": fallback_key, "provider": "gsv"})
        async for chunk in self.stream(fallback, local, event):
            yield chunk


class GSVProvider(Provider):
    def __init__(self, engine):
        super().__init__("gsv", "GPT-SoVITS", "v2", ["zh", "en", "ja", "ko", "yue"],
                         ["reference", "emotion", "prompt_cache", "speed"])
        self.engine = engine
        self.gate = engine.lock

    @property
    def reason(self):
        if not self.engine.ready:
            return "GPT-SoVITS 正在加载"
        return "" if self.engine.characters else "未配置本地角色"

    def describe(self):
        info = super().describe()
        if token_layer(self.engine.tts) is not None:
            info["features"] = self.features + ["token_cancel"]
        return info

    def voices(self):
        return [dict(key=key, name=c.get("name", key), has_default_ref=c["has_default_ref"])
                for key, c in self.engine.characters.items()]

    def model_name(self, key):
        c = self.engine.characters.get(key, {})
        return " + ".join(os.path.basename(c[k]) for k in ("gpt", "sovits") if c.get(k))

    def prepare(self, key):
        self.engine.switch_character(key)

    def stream(self, request, event):
        from starlette.concurrency import iterate_in_threadpool
        return iterate_in_threadpool(self.engine.render(request, event))


class EdgeProvider(Provider):
    online = True

    def __init__(self, voices, renderer):
        super().__init__("edge", "Edge Neural", "远端版本未公开", ["zh", "en", "ja", "yue"],
                         ["speed", "local_fallback"])
        self.renderer = renderer
        self.items = [dict(key=v["key"], name=v["name"],
                           languages=["yue" if v["voice"].startswith("zh-HK") else v["voice"][:2]])
                      for v in voices]
        if not util.find_spec("av") or not util.find_spec("aiohttp"):
            self.reason = "缺少 PyAV 或 aiohttp"

    def voices(self):
        return self.items

    def stream(self, request, event):
        return self.renderer(request, event)


class ClauseProvider(Provider):
    """Adapt synchronous speech APIs to the streaming protocol without blocking FastAPI."""
    def __init__(self, *args, presets):
        super().__init__(*args)
        self.gate = PriorityGate()
        self.presets = presets
        self.profiles = {}
        self.items = []

    def voices(self):
        return self.items

    def render(self, key, clause, speed, event):
        raise NotImplementedError

    def _clause(self, key, clause, speed, event):
        with self.gate.slot(event) as acquired:
            if acquired:
                with event.measure("infer_ms"):
                    return self.render(key, clause, speed, event)

    async def stream(self, request, event):
        clauses = plan_speech(request.text, request.emotion, request.first_chunk_chars,
                              request.next_chunk_chars, request.presegmented)
        for clause in clauses:
            if event.is_set():
                return
            language = detect_language(clause.text, request.language)
            learned = self.profiles.get(language, {}).get(clause.emotion)
            speed = parameters(self.presets(), clause, {"speed_factor": request.speed_factor}, learned)["speed_factor"]
            chunk = await asyncio.to_thread(self._clause, request.character, clause, speed, event)
            if event.is_set():
                return
            if not chunk or not any(chunk):
                raise RuntimeError("音色未输出有效语音")
            yield chunk


class KokoroProvider(ClauseProvider):
    """One lazily loaded CPU session shared by all Kokoro speakers."""
    def __init__(self, models_root, presets):
        from model_paths import sherpa_error
        super().__init__("kokoro", "Kokoro INT8", "v1.1", ["zh", "en"],
                         ["speed", "cpu", "int8"], presets=presets)
        self.session = None
        self.path = Path(os.getenv("MONETVOICE_KOKORO_ROOT", models_root / "kokoro-int8-multi-lang-v1_1"))
        required = ("model.int8.onnx", "tokens.txt", "voices.bin", "lexicon-us-en.txt", "lexicon-zh.txt")
        if sherpa_error:
            self.reason = sherpa_error
        elif not util.find_spec("sherpa_onnx"):
            self.reason = "未安装 sherpa-onnx"
        elif not all((self.path / name).exists() for name in required):
            self.reason = "未找到完整的 Kokoro v1.1 INT8 模型"
        else:
            for sid in range(103):
                description = "英文女声" if sid < 3 else ("中文女声" if sid < 58 else "中文男声")
                self.items.append(dict(key=f"kokoro:{sid}", name=f"Kokoro · {description} {sid:02}"))

    def model_name(self, key):
        return f"{self.path.name} · {key}"

    def _load(self):
        if self.session is not None:
            return
        import sherpa_onnx as sherpa
        root = self.path
        kokoro = sherpa.OfflineTtsKokoroModelConfig(
            model=str(root / "model.int8.onnx"), voices=str(root / "voices.bin"),
            tokens=str(root / "tokens.txt"),
            lexicon=",".join(str(root / name) for name in ("lexicon-us-en.txt", "lexicon-zh.txt")))
        fst = ",".join(str(root / f) for f in ("phone-zh.fst", "date-zh.fst", "number-zh.fst")
                       if (root / f).is_file())
        threads = min(8, max(1, int(os.environ.get("MONETVOICE_KOKORO_THREADS", "2"))))
        config = sherpa.OfflineTtsConfig(
            model=sherpa.OfflineTtsModelConfig(kokoro=kokoro, num_threads=threads, provider="cpu"),
            rule_fsts=fst, max_num_sentences=1)
        if not config.validate():
            raise RuntimeError("Kokoro 模型校验失败")
        self.session = sherpa.OfflineTts(config)

    def prepare(self, key):
        with self.gate.slot():
            self._load()

    def render(self, key, clause, speed, event):
        import numpy as np
        from scipy.signal import resample_poly
        self._load()
        if event.is_set():
            return
        sid = int(key.split(":")[1])
        audio = self.session.generate(clause.text, sid=sid, speed=speed,
                                      callback=lambda samples, progress: int(not event.is_set()))
        if event.is_set() or not len(audio.samples):
            return
        samples = resample_poly(np.asarray(audio.samples, dtype=np.float32), 32000, audio.sample_rate)
        return np.clip(samples * 32767, -32768, 32767).astype("<i2").tobytes()


def _sapi_voices():
    from win32com.client import Dispatch
    voices = Dispatch("SAPI.SpVoice").GetVoices()
    items = []
    for voice in voices:
        lang = int(voice.GetAttribute("Language").split(";")[0], 16) & 1023
        language = {4: "zh", 9: "en", 17: "ja", 18: "ko"}.get(lang)
        if language:
            key = "sapi:" + voice.Id.split("\\")[-1]
            items.append(dict(key=key, name=voice.GetDescription() + " · Windows", languages=[language]))
    return items


def _sapi_pcm(key, text, speed, event):
    from win32com.client import Dispatch
    synth = Dispatch("SAPI.SpVoice")
    synth.Voice = next(v for v in synth.GetVoices() if "sapi:" + v.Id.split("\\")[-1] == key)
    out = Dispatch("SAPI.SpMemoryStream")
    out.Format.Type = 30  # SAFT32kHz16BitMono
    synth.AllowAudioOutputFormatChangesOnNextSet = False
    synth.AudioOutputStream = out
    synth.Rate = max(-10, min(10, round(10 * (speed - 1))))
    synth.Speak(text, 17)  # async + SVSFIsNotXML
    while not synth.WaitUntilDone(15):
        if event.is_set():
            synth.Speak("", 3)
            return
    return bytes(out.GetData())


def _in_com(fn, *args):
    import pythoncom
    pythoncom.CoInitialize()
    try:
        return fn(*args)
    finally:
        pythoncom.CoUninitialize()


class SapiProvider(ClauseProvider):
    def __init__(self, presets):
        super().__init__("sapi", "Windows SAPI", str(sys.getwindowsversion().build) if sys.platform == "win32" else "",
                         [], ["speed", "cpu"], presets=presets)
        try:
            self.items = _in_com(_sapi_voices) if sys.platform == "win32" else []
            self.languages = sorted({v["languages"][0] for v in self.items})
            if not self.items:
                self.reason = "未检测到受支持的 Windows 语音"
        except Exception as exc:
            self.reason = "SAPI 不可用 · " + type(exc).__name__

    def render(self, key, clause, speed, event):
        return _in_com(_sapi_pcm, key, clause.text, speed, event)
