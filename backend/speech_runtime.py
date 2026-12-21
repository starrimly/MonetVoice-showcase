"""Single-engine lifetime helpers. Shared state is either locked here or owned by the GPU lock."""
from collections import OrderedDict, deque
from contextlib import contextmanager
from copy import deepcopy
import json
import math
import inspect
import os
import tempfile
import threading
import time


def bind_phoneme_version(pipeline, *, fast_mandarin=False):
    """Use the loaded SoVITS vocabulary for both prompt and output in the 240821 runtime."""
    frontend = pipeline.text_preprocessor
    extract = frontend.segment_and_extract_feature_for_text
    param = inspect.signature(extract).parameters.get("version")
    if param is None or param.default != "v1":
        return

    # TTS.run omits version on prompts and preprocess() passes its v1 default on
    # non-fragment output. Read the config on every call, including after a switch.
    def extract_current(text, language, version=None):
        vocab = pipeline.configs.version
        if vocab == "v1" and language.removeprefix("all_") in ("ko", "yue", "auto_yue"):
            raise ValueError("当前角色的 v1 权重不支持韩语或粤语")
        # The native Mandarin frontend avoids running the separate G2PW network
        # on the CPU. Only use it when all of its symbol IDs match the new vocab.
        if fast_mandarin and language in ("zh", "all_zh") and vocab == "v2":
            vocab = "v1"
        return extract(text, language, version=vocab)

    frontend.segment_and_extract_feature_for_text = extract_current


class SpeechEvent(threading.Event):
    """One trace per admitted synthesis. Never retain text, reference paths or exception messages."""
    def __init__(self, request_id, foreground):
        super().__init__()
        self.request_id = request_id
        self.turn_id = None
        self.foreground = foreground
        self.started = time.perf_counter()
        self.cancelled_at = None
        self.provider = self.character = self.emotion = self.language = ""
        self.fallback = self.error = ""
        self.queue_ms = self.infer_ms = self.ttfa_ms = self.switch_ms = 0.0
        self.pcm_bytes = 0

    def set(self):
        if self.cancelled_at is None:
            self.cancelled_at = time.perf_counter()
        super().set()

    def audio(self, chunk):
        if not self.pcm_bytes:
            self.ttfa_ms = 1000 * (time.perf_counter() - self.started)
        self.pcm_bytes += len(chunk)
        return chunk

    @contextmanager
    def measure(self, field):
        start = time.perf_counter()
        try:
            yield
        finally:
            setattr(self, field, getattr(self, field) + (time.perf_counter() - start) * 1000)

    def record(self):
        now = time.perf_counter()
        duration = self.pcm_bytes / 64000
        seconds = now - self.started
        status = "error" if self.error else ("cancelled" if self.is_set() else "completed")
        return dict(time=time.strftime("%Y-%m-%d %H:%M:%S"), request_id=self.request_id, turn_id=self.turn_id,
                    provider=self.provider, character=self.character, emotion=self.emotion,
                    language=self.language, foreground=self.foreground, status=status,
                    ttfa_ms=round(self.ttfa_ms, 1), queue_ms=round(self.queue_ms, 1),
                    switch_ms=round(self.switch_ms, 1), infer_ms=round(self.infer_ms, 1),
                    cancel_ms=round((now - self.cancelled_at) * 1000, 1) if self.cancelled_at else 0.,
                    total_ms=round(seconds * 1000, 1), audio_sec=round(duration, 3),
                    rtf=round(seconds / duration, 3) if duration else 0.,
                    fallback=self.fallback, error=self.error)


class PriorityGate:
    """FIFO within a priority. Release after every clause to let live speech pass exports."""
    def __init__(self):
        self._condition = threading.Condition()
        self._live = deque()
        self._jobs = deque()
        self._busy = False

    @property
    def waiting(self):
        with self._condition:
            return len(self._live) + len(self._jobs)

    @contextmanager
    def slot(self, event=None):
        ticket = object()
        start = time.perf_counter()
        live = event is None or event.foreground
        line = self._live if live else self._jobs
        with self._condition:
            line.append(ticket)
            try:
                while self._busy or line[0] != ticket or (not live and self._live):
                    if event and event.is_set():
                        break
                    self._condition.wait(.02)
                acquired = not (event and event.is_set())
                if acquired:
                    self._busy = True
            finally:
                line.remove(ticket)
                self._condition.notify_all()
                if event:
                    event.queue_ms += (time.perf_counter() - start) * 1000
        try:
            yield acquired
        finally:
            if acquired:
                with self._condition:
                    self._busy = False
                    self._condition.notify_all()


class InferenceCancelled(BaseException):
    """v2 catches Exception by unloading both models. Cancellation must bypass that path."""


def token_layer(pipeline):
    model = getattr(getattr(pipeline, "t2s_model", None), "model", None)
    return getattr(model, "ar_predict_layer", None)


@contextmanager
def interruptible_decode(pipeline, event):
    """Attach only while owning the pipeline. Unsupported versions stop between clauses."""
    def check(_module, _inputs):
        if event.is_set():
            raise InferenceCancelled()
    model = getattr(getattr(pipeline, "t2s_model", None), "model", None)
    bert = getattr(pipeline, "bert_model", None)
    encoder = getattr(getattr(bert, "bert", None), "encoder", None)
    vocoder = getattr(pipeline, "vits_model", None)
    hooks = []
    try:
        check(None, None)
        # Text features can take longer than one token, especially under CPU load.
        for layer in (bert, *getattr(encoder, "layer", ()),
                      getattr(model, "ar_text_embedding", None), token_layer(pipeline),
                      getattr(vocoder, "ref_enc", None), getattr(vocoder, "enc_p", None),
                      getattr(vocoder, "flow", None), getattr(vocoder, "dec", None)):
            attach = getattr(layer, "register_forward_pre_hook", None)
            if attach:
                hooks.append(attach(check))
        yield
    finally:
        for hook in hooks:
            if hook is not None:
                hook.remove()


class Requests:
    """Foreground preemption must never silently truncate an export or a bridge call."""
    def __init__(self):
        self._lock = threading.Lock()
        self._active = {}
        # A Qt abort can reach the cancel endpoint before the corresponding POST.
        self._cancelled = OrderedDict()
        self._recent = deque(maxlen=200)
        self._ttfa = deque(maxlen=200)
        self._stats = dict(total_requests=0, completed=0, cancelled=0, errors=0, fallbacks=0,
                           last_ttfa_ms=0., last_rtf=0., last_audio_sec=0., last_infer_ms=0.,
                           last_queue_ms=0., last_cancel_ms=0., last_switch_ms=0.)

    def stats(self):
        with self._lock:
            times = sorted(self._ttfa)
            def percentile(p):
                return times[math.ceil(p * len(times)) - 1] if times else 0.
            return dict(self._stats, active=len(self._active), ttfa_p50_ms=percentile(.50),
                        ttfa_p95_ms=percentile(.95))

    def recent(self):
        with self._lock:
            return list(reversed(self._recent))

    def cancel(self, request_id=None):
        with self._lock:
            targets = [request_id] if request_id else list(self._active)
            cancelled = []
            for rid in targets:
                if rid in self._active:
                    self._active[rid][0].set()
                    cancelled.append(rid)
                else:
                    self._cancelled[rid] = time.monotonic() + 60
                    if len(self._cancelled) > 256:
                        self._cancelled.popitem(last=False)
            return {"cancelled": cancelled}

    def begin(self, request_id, preempt, foreground=True):
        with self._lock:
            if request_id in self._active:
                raise ValueError("Duplicate active request ID")
            event = SpeechEvent(request_id, foreground)
            self._stats["total_requests"] += 1
            if self._cancelled.pop(request_id, 0) > time.monotonic():
                event.set()
            elif preempt and foreground:
                for previous, interactive in self._active.values():
                    if interactive:
                        previous.set()
            self._active[request_id] = (event, foreground)
            return event

    def finish(self, request_id, event):
        with self._lock:
            if self._active.get(request_id, (None,))[0] is event:
                self._active.pop(request_id)
                row = event.record()
                self._recent.append(row)
                self._stats["errors" if row["status"] == "error" else row["status"]] += 1
                self._stats["fallbacks"] += int(bool(row["fallback"]))
                if row["status"] == "cancelled":
                    self._stats["last_cancel_ms"] = row["cancel_ms"]
                if row["status"] == "completed" and event.pcm_bytes:
                    self._ttfa.append(row["ttfa_ms"])
                    for key in ("ttfa_ms", "rtf", "audio_sec", "queue_ms", "infer_ms", "switch_ms"):
                        self._stats["last_" + key] = row[key]
                event.set()


class PromptCache:
    """Bounded LRU of GPT-SoVITS v2 prompt dictionaries. Use only inside the model lock."""
    def __init__(self, pipeline, capacity=4):
        self.pipeline = pipeline
        self.capacity = max(1, capacity)
        self._blank = deepcopy(pipeline.prompt_cache)
        self._entries = OrderedDict()
        self.hits = self.misses = 0
        self.cache_style = os.getenv("MONETVOICE_GSV_STYLE_CACHE", "1") == "1"
        self.style_hits = self.style_misses = 0

    def clear(self):
        self._entries.clear()
        self.pipeline.prompt_cache = deepcopy(self._blank)

    @staticmethod
    def _key(ref):
        stat = os.stat(ref.path)
        return (os.path.normcase(os.path.abspath(ref.path)), stat.st_mtime_ns, stat.st_size, ref.text, ref.language)

    def prime_audio(self, ref):
        """Fill only spare slots. The normal GSV frontend still owns prompt text processing."""
        key = self._key(ref)
        if key in self._entries or len(self._entries) >= self.capacity:
            return False
        previous = self.pipeline.prompt_cache
        self.pipeline.prompt_cache = deepcopy(self._blank)
        try:
            self.pipeline.set_ref_audio(ref.path)
            self._entries[key] = self.pipeline.prompt_cache
        finally:
            self.pipeline.prompt_cache = previous
        return True

    @contextmanager
    def _reuse_style(self):
        """Reuse only the deterministic single-reference representation of the 240821 vocoder.

        Its decode() builds the same full-length mask from the saved spectrum on every
        clause, then calls ref_enc before sampling new noise. Scope the adapter to this
        instance and the current lock owner. No decoder output or random state is cached.
        """
        vits = getattr(self.pipeline, "vits_model", None)
        encoder = getattr(vits, "ref_enc", None)
        if (not self.cache_style or type(vits).__name__ != "SynthesizerTrn"
                or type(vits).__module__ != "module.models"
                or type(encoder).__name__ != "MelStyleEncoder"
                or type(encoder).__module__ != "module.modules"
                or getattr(vits, "version", None) not in ("v1", "v2")
                or vits.training or encoder.training or "forward" in vars(encoder)):
            yield
            return
        original = encoder.forward

        def encode(x, mask=None):
            cache = self.pipeline.prompt_cache
            specs = cache.get("refer_spec")
            if (not isinstance(specs, list) or len(specs) != 1 or cache.get("aux_ref_audio_paths")
                    or mask is None or x.shape[0] != 1 or x.shape[-1] != specs[0].shape[-1]
                    or mask.shape != (1, 1, x.shape[-1]) or encoder.training):
                return original(x, mask)
            saved = cache.get("_monet_style")
            if (saved is not None and saved[0] is encoder and saved[1] is specs[0]
                    and saved[2].device == x.device and saved[2].dtype == x.dtype):
                self.style_hits += 1
                return saved[2]
            style = original(x, mask)
            self.style_misses += 1
            cache["_monet_style"] = (encoder, specs[0], style)
            return style

        encoder.forward = encode
        try:
            yield
        finally:
            del encoder.forward

    @contextmanager
    def use(self, ref):
        key = self._key(ref)
        cached = key in self._entries
        if cached:
            self.hits += 1
            self.pipeline.prompt_cache = self._entries.pop(key)
        else:
            self.misses += 1
            if len(self._entries) >= self.capacity:
                self._entries.popitem(last=False)
            self.pipeline.prompt_cache = deepcopy(self._blank)
        complete = cached and (not ref.text or self.pipeline.prompt_cache.get("phones") is not None)
        try:
            with self._reuse_style():
                yield
        except InferenceCancelled:
            # BERT can now be interrupted partway through encoding a new prompt.
            if complete:
                self._entries[key] = self.pipeline.prompt_cache
            else:
                self.pipeline.prompt_cache = deepcopy(self._blank)
            raise
        except BaseException:
            # v2 mutates the cache in stages and may reload weights on an inference error.
            self.clear()
            raise
        else:
            self._entries[key] = self.pipeline.prompt_cache


def update_config(path, mutate):
    """Serialize read-modify-replace transactions at the caller, including the subsequent reload."""
    with open(path, encoding="utf-8-sig") as source:
        config = json.load(source)
    result = mutate(config)
    tmp_path = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=os.path.dirname(path),
                                         prefix=".monetvoice-", delete=False) as output:
            tmp_path = output.name
            json.dump(config, output, ensure_ascii=False, indent=2)
            output.flush()
            os.fsync(output.fileno())
        os.replace(tmp_path, path)
    finally:
        if tmp_path and os.path.exists(tmp_path):
            os.unlink(tmp_path)
    return result
