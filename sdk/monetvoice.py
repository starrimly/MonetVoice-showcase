"""Standard-library client for MonetVoice's authenticated localhost API (Python 3.9+)."""
import json
import os
from pathlib import Path
import time
from urllib.parse import quote, urlsplit
from urllib.request import HTTPRedirectHandler, Request, ProxyHandler, build_opener
import uuid


class _NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


class MonetVoice:
    def __init__(self, token=None, *, base_url="http://127.0.0.1:9890", client="python", timeout=90):
        parts = urlsplit(base_url)
        if (parts.scheme != "http" or parts.hostname not in ("127.0.0.1", "::1", "localhost")
                or parts.username or parts.password or parts.path.strip("/") or parts.query or parts.fragment):
            raise ValueError("MonetVoice SDK expects the local HTTP service")
        self.base_url = base_url.rstrip("/") + "/api/v1"
        self.client = client
        self.timeout = timeout
        self._token = token
        self._http = build_opener(ProxyHandler({}), _NoRedirect())

    def _session_token(self):
        if self._token is not None:
            return self._token
        if os.environ.get("MONETVOICE_AUTH_TOKEN"):
            return os.environ["MONETVOICE_AUTH_TOKEN"]
        root = os.environ.get("LOCALAPPDATA")
        if root:
            path = Path(root) / "MonetVoice" / "MonetVoice" / "engine.token"
            if path.is_file():
                return path.read_text(encoding="utf-8").strip()
        raise RuntimeError("Start the desktop app or supply MONETVOICE_AUTH_TOKEN")

    def _request(self, path, body=None, *, pcm=False, timeout=None, method=None):
        data = None if body is None else (body if pcm else json.dumps(body).encode())
        req = Request(self.base_url + path, data=data, method=method,
                      headers={"X-Monet-Token": self._session_token(),
                               "Content-Type": "application/octet-stream" if pcm else "application/json"})
        return self._http.open(req, timeout=timeout or self.timeout)

    def _json(self, path, body=None, **kwargs):
        with self._request(path, body, **kwargs) as response:
            return json.load(response)

    def health(self):
        return self._json("/health")

    def providers(self):
        return self._json("/providers")

    def voices(self):
        return self._json("/voices")["characters"]

    def stats(self):
        return self._json("/integrations/stats")

    def transcribe(self, pcm16k):
        """Recognize raw little-endian signed mono 16-bit PCM sampled at 16000 Hz."""
        if not pcm16k or len(pcm16k) % 2:
            raise ValueError("Incomplete PCM16 input")
        return self._json("/asr/transcribe", pcm16k, pcm=True)

    def transcribe_stream(self, chunks):
        """Yield ordered partial transcripts and one final result for a PCM16 utterance."""
        path = "/asr/stream/" + uuid.uuid4().hex
        sequence = 0
        complete = False
        try:
            for block in chunks:
                if not block:
                    continue
                if len(block) % 2 or len(block) > 512000:
                    raise ValueError("Each block must contain up to 16 s of complete PCM16 samples")
                item = self._json(f"{path}?seq={sequence}", block, pcm=True)
                sequence += 1
                yield item
            if sequence:
                result = self._json(f"{path}?seq={sequence}&final=true", b"", pcm=True)
                complete = True
                yield result
        finally:
            if sequence and not complete:
                try:
                    self._json(path, method="DELETE", timeout=2)
                except OSError:
                    pass

    def stream(self, text, character, *, emotion="default", language="auto", request_id=None):
        """Yield raw 32 kHz PCM16. Closing a generator cancels only its own request."""
        rid = request_id or uuid.uuid4().hex
        body = dict(text=text, character=character, emotion=emotion, language=language,
                    preempt=False, request_id=rid)
        with self._request("/tts/stream", body) as response:
            if response.status == 204:
                return
            if response.headers.get("X-Request-Id") != rid or response.headers.get("X-Sample-Rate") != "32000":
                raise RuntimeError("Unexpected streaming protocol")
            complete = False
            try:
                while True:
                    chunk = response.read(3200)
                    if not chunk:
                        complete = True
                        return
                    if len(chunk) % 2:
                        raise RuntimeError("Truncated PCM16 stream")
                    yield chunk
            finally:
                if not complete:
                    try:
                        self.cancel_stream(rid)
                    except OSError:
                        pass

    def cancel_stream(self, request_id):
        if not request_id:
            raise ValueError("An explicit request_id is required")
        return self._json("/tts/cancel", {"request_id": request_id}, timeout=2)

    @staticmethod
    def _path(job_id):
        if not job_id or not job_id.replace("_", "").isalnum():
            raise ValueError("Invalid job ID")
        return "/integrations/speech/" + quote(job_id, safe="")

    def submit(self, text, character, *, emotion="default", language="auto", speed_factor=None):
        job = self._json("/integrations/speech", dict(text=text, character=character, emotion=emotion,
                         language=language, speed_factor=speed_factor, client=self.client))
        return job["job_id"]

    def status(self, job_id):
        return self._json(self._path(job_id))

    def cancel(self, job_id):
        return self._json(self._path(job_id) + "/cancel", {})

    def audio(self, job_id):
        with self._request(self._path(job_id) + "/audio") as result:
            raw = result.read()
        if raw[:4] != b"RIFF" or raw[8:12] != b"WAVE":
            raise RuntimeError("Invalid WAV response")
        return raw

    def wait(self, job_id, timeout=120):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            job = self.status(job_id)
            if job["status"] not in ("queued", "running"):
                return job
            time.sleep(.2)
        raise TimeoutError(job_id)

    def synthesize(self, text, character, *, timeout=120, **options):
        """Return WAV bytes. Automatically release the job result or cancel on timeout."""
        job_id = self.submit(text, character, **options)
        try:
            job = self.wait(job_id, timeout)
            if job["status"] != "completed":
                raise RuntimeError(job.get("error", job["status"]))
            return self.audio(job_id)
        finally:
            try:
                self.cancel(job_id)
            except OSError:
                pass
