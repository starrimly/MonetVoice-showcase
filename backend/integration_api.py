"""Authenticated, bounded local WAV jobs for other desktop applications.

The caller chooses where to save the returned bytes. No arbitrary output path
or user-supplied executable is accepted by this API.
"""
from collections import Counter, OrderedDict
import io
import queue
import threading
import time
from typing import Optional
import uuid
import wave

from fastapi import HTTPException, Request
from fastapi.responses import Response
from pydantic import BaseModel, Field


class LocalSpeech(BaseModel):
    text: str = Field(min_length=1, max_length=600)
    character: str = Field(min_length=1, max_length=128)
    emotion: str = Field("default", max_length=32)
    language: str = Field("auto", pattern="^(auto|zh|ja|en|ko|yue)$")
    speed_factor: Optional[float] = Field(None, ge=0.5, le=2)
    client: str = Field("desktop", pattern=r"^[\w.-]{1,48}$")


class SpeechJobs:
    """One worker serializes external requests, sharing the normal background model gate."""
    def __init__(self, engine, request_cls, books, cache_limit=32 * 1024 * 1024):
        self._engine = engine
        self._request_cls = request_cls
        self._books = books
        self._cache_limit = cache_limit
        self._lock = threading.Lock()
        self._pending = queue.Queue(maxsize=8)
        self._jobs = OrderedDict()
        self._audio = OrderedDict()
        self._counts = Counter()
        self._worker = None

    def submit(self, payload):
        key = self._engine.aliases.get(payload.character, payload.character)
        if not payload.text.strip():
            raise HTTPException(400, "请提供朗读文本")
        if not self._engine.characters.get(key, {}).get("has_default_ref"):
            raise HTTPException(400, "后台 WAV 任务需要带默认录音的本地角色")
        rid = "app_" + uuid.uuid4().hex
        info = {"job_id": rid, "client": payload.client, "character": key,
                "status": "queued", "submitted_at": time.strftime("%Y-%m-%d %H:%M:%S"),
                "queue_ms": 0, "duration_ms": 0, "audio_sec": 0, "audio_available": False}
        req = self._request_cls(text=payload.text, character=key, emotion=payload.emotion,
                                language=payload.language, speed_factor=payload.speed_factor, preempt=False)
        with self._lock:
            try:
                self._pending.put_nowait((rid, req, time.monotonic()))
            except queue.Full:
                raise HTTPException(429, "本地语音队列已满，请稍后重试")
            self._jobs[rid] = info
            for stale in list(self._jobs):
                if len(self._jobs) <= 128:
                    break
                if self._jobs[stale]["status"] not in ("queued", "running"):
                    self._jobs.pop(stale)
                    self._audio.pop(stale, None)
            if not self._worker or not self._worker.is_alive():
                self._worker = threading.Thread(target=self._run, daemon=True, name="monetvoice-external")
                self._worker.start()
            return dict(info)

    def _lookup(self, rid):
        if rid not in self._jobs:
            raise HTTPException(404, "任务不存在或记录已过期")
        return self._jobs[rid]

    def status(self, rid):
        with self._lock:
            return dict(self._lookup(rid))

    def audio(self, rid):
        with self._lock:
            info = self._lookup(rid)
            if rid not in self._audio:
                if info["status"] == "completed":
                    raise HTTPException(410, "缓存已释放，请重新提交")
                raise HTTPException(409, "任务尚未生成有效音频")
            return self._audio[rid]

    def cancel(self, rid):
        with self._lock:
            info = self._lookup(rid)
            running = info["status"] == "running"
            if running or info["status"] == "queued":
                info.update(status="cancelled")
                self._counts["cancelled"] += 1
            elif rid in self._audio:
                self._audio.pop(rid)
                info["audio_available"] = False
            result = dict(info)
        if running:
            self._engine.requests.cancel(rid)
        return result

    def stats(self):
        with self._lock:
            live = Counter(info["status"] for info in self._jobs.values())
            counts = {name: self._counts[name] for name in ("completed", "cancelled", "failed")}
            counts.update(queued=live["queued"], running=live["running"],
                          cached_bytes=sum(map(len, self._audio.values())),
                          recent=[dict(item) for item in list(self._jobs.values())[-20:][::-1]])
        counts["books"] = self._books.recent_jobs()
        return counts

    def _produce(self, rid, req):
        out = io.BytesIO()
        with wave.open(out, "wb") as wav:
            wav.setparams((1, 2, 32000, 0, "NONE", "NONE"))
            for chunk in self._engine.stream_pcm(req, rid):
                if self.status(rid)["status"] == "cancelled":
                    return None
                if len(chunk) % 2:
                    raise ValueError("invalid PCM length")
                if out.tell() + len(chunk) + 44 > self._cache_limit:
                    raise ValueError("audio too long")
                wav.writeframesraw(chunk)
            if not wav.getnframes():
                raise ValueError("no audio")
        return out.getvalue()

    def _run(self):
        while True:
            rid, req, queued = self._pending.get()
            try:
                started = time.monotonic()
                with self._lock:
                    if rid not in self._jobs or self._jobs[rid]["status"] == "cancelled":
                        continue
                    info = self._jobs[rid]
                    info.update(status="running", queue_ms=round((started - queued) * 1000, 1))
                try:
                    audio = self._produce(rid, req)
                except Exception as exc:
                    # Only record error type. Request text and file paths are private.
                    with self._lock:
                        if info["status"] != "cancelled":
                            info.update(status="failed", error=type(exc).__name__,
                                        duration_ms=round((time.monotonic() - started) * 1000, 1))
                            self._counts["failed"] += 1
                    continue
                with self._lock:
                    if info["status"] == "cancelled":
                        continue
                    while self._audio and sum(map(len, self._audio.values())) + len(audio) > self._cache_limit:
                        stale, _ = self._audio.popitem(last=False)
                        self._jobs[stale]["audio_available"] = False
                    self._audio[rid] = audio
                    info.update(status="completed", audio_available=True,
                                duration_ms=round((time.monotonic() - started) * 1000, 1),
                                audio_sec=round((len(audio) - 44) / 64000, 3))
                    self._counts["completed"] += 1
            finally:
                # Do not retain the most recent text or evicted bytes while idle.
                req = audio = _ = None
                self._pending.task_done()


def install_integrations(app, engine, request_cls, verify, books):
    jobs = SpeechJobs(engine, request_cls, books)

    def authorize(request):
        if not request.client or request.client.host not in ("127.0.0.1", "::1", "localhost"):
            raise HTTPException(403, "只接受本机应用")
        verify(request)

    @app.post("/api/v1/integrations/speech", status_code=202)
    def submit_speech(req: LocalSpeech, request: Request):
        authorize(request)
        return jobs.submit(req)

    @app.get("/api/v1/integrations/speech/{job_id}")
    def speech_status(job_id: str, request: Request):
        authorize(request)
        return jobs.status(job_id)

    @app.post("/api/v1/integrations/speech/{job_id}/cancel")
    def cancel_speech(job_id: str, request: Request):
        authorize(request)
        return jobs.cancel(job_id)

    @app.get("/api/v1/integrations/speech/{job_id}/audio")
    def download_speech(job_id: str, request: Request):
        authorize(request)
        return Response(content=jobs.audio(job_id), media_type="audio/wav",
                        headers={"Cache-Control": "no-store"})

    @app.get("/api/v1/integrations/stats")
    def integration_stats(request: Request):
        authorize(request)
        return jobs.stats()

    @app.post("/api/v1/ebook/jobs/{job_id}/cancel")
    def cancel_export(job_id: str, request: Request):
        authorize(request)
        job = books.cancel(job_id)
        if job is None:
            raise HTTPException(404, "未找到导出任务")
        return job
