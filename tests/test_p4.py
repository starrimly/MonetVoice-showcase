"""P4 checks. Uses synthetic PCM and an ephemeral loopback port, no ML models or Internet."""
import io
import json
from pathlib import Path
import socket
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch
from urllib.error import HTTPError
import wave

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "backend"))
sys.path.insert(0, str(ROOT / "sdk"))
import audiobook_engine as books
from monetvoice import MonetVoice
from speech_runtime import Requests

try:
    import uvicorn
    from fastapi import FastAPI, HTTPException
    from fastapi.responses import Response
    from integration_api import install_integrations, LocalSpeech, SpeechJobs
except ImportError:
    uvicorn = None


class FakeEngine:
    def __init__(self):
        self.aliases = {"小明": "a"}
        self.characters = {key: {"has_default_ref": True, "emotions": {"default": {"ref_text": "测试"}}}
                           for key in ("a", "b", "n")}
        self.emotion_presets = {"default": {"speed_factor": 1.0}}
        self.profiles = {}
        self.requests = Requests()
        self.started = threading.Event()
        self.hold = False
        self.calls = []
        self.on_chunk = None

    def stream_pcm(self, req, rid):
        event = self.requests.begin(rid, preempt=False, foreground=False)
        try:
            self.calls.append(req.character)
            self.started.set()
            if self.hold and not event.wait(timeout=3):
                raise TimeoutError("simulated renderer")
            if event.is_set():
                raise RuntimeError("cancelled")
            if self.on_chunk:
                self.on_chunk()
            yield b"\x01\x00" * 1600
        finally:
            self.requests.finish(rid, event)


def wait_until(done, timeout=5):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if done():
            return
        time.sleep(.01)
    raise AssertionError("Timed out waiting for background task")


class ScriptTests(unittest.TestCase):
    def test_explicit_roles_and_emotions(self):
        text = "旁白：雨停了。\n小明：[开心]出门啦！[自然]我在门口。\n小雪：「好！」"
        values = books.build_chapter_script(text, "n", "other", {"小明": "a", "小雪": "b"})
        self.assertEqual([v["character"] for v in values], ["n", "a", "a", "b"])
        self.assertEqual([v["emotion"] for v in values], ["平静", "开心", "default", "default"])
        self.assertEqual([v["text"] for v in values], ["雨停了。", "出门啦！", "我在门口。", "好！"])

    def test_cues_and_unknown_speaker(self):
        text = "小明对小雪说：“快跑！”\n“好。”小雪答道。\n“嗯”\n「回去吧。」"
        mapping = {"小雪": "b", "雪": "c", "小明": "a"}
        for roles in (mapping, dict(reversed(list(mapping.items())))):
            values = books.build_chapter_script(text, "n", "other", roles)
            self.assertEqual([v["character"] for v in values], ["n", "a", "b", "n", "other", "other"])
            self.assertEqual(values[1]["emotion"], "激动")

    def test_long_paragraph(self):
        text = "词" * 900
        values = books.build_chapter_script("小明：" + text, "n", "other", {"小明": "a"})
        self.assertTrue(all(v["role"] == "小明" and len(v["text"]) <= 220 for v in values))
        self.assertEqual("".join(v["text"] for v in values), text)

    def test_reject_remote_endpoints_and_paths(self):
        for url in ("https://example.invalid", "http://localhost@example.invalid", "http://localhost/path"):
            with self.assertRaises(ValueError):
                MonetVoice(base_url=url)
        with self.assertRaises(ValueError):
            MonetVoice().status("../")


class ExportTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = patch.object(books, "AUDIOBOOK_OUT_ROOT", tmp.name)
        root.start()
        self.addCleanup(root.stop)
        self.manager = books.AudiobookJobManager()
        self.engine = FakeEngine()
        self.chapter = dict(index=5, title="桥", text="天亮了。\n小明：出门吧。\n小雪：好。")

    def export(self, wait=True, cast=None):
        job = self.manager.start_export(self.engine, SimpleNamespace, "../故事", [self.chapter],
                                        "n", "other", cast or {"小明": "a", "小雪": "b"}, "wav")
        if wait:
            wait_until(lambda: job["status"] != "running")
        return job

    def test_verified_resume_and_corruption(self):
        job = self.export()
        self.assertEqual(job["status"], "done", job["error"])
        self.assertEqual(self.engine.calls, ["n", "a", "b"])
        file = Path(job["files"][0])
        self.assertTrue(file.name.startswith("006_桥_"))
        self.assertEqual(file.parent.parent, Path(books.AUDIOBOOK_OUT_ROOT))
        self.assertEqual(self.export()["reused_chapters"], 1)
        self.assertEqual(len(self.engine.calls), 3)
        raw = file.read_bytes()
        file.write_bytes(raw[:-1] + b"\xff")
        self.assertEqual(self.export()["reused_chapters"], 0)
        self.assertEqual(file.read_bytes(), raw)
        self.assertEqual(self.export(cast={"小明": "b", "小雪": "a"})["reused_chapters"], 0)
        self.chapter["text"] += "明天再见。"
        self.assertEqual(self.export()["reused_chapters"], 0)
        self.engine.characters["a"]["emotions"]["default"]["ref_text"] = "新录音"
        self.assertEqual(self.export()["reused_chapters"], 0)
        self.engine.profiles["zh"] = {"default": {"top_k": 10}}
        self.assertEqual(self.export()["reused_chapters"], 0)
        self.assertEqual(self.export()["reused_chapters"], 1)
        self.engine.fast_mandarin = True
        self.assertEqual(self.export()["reused_chapters"], 0)
        self.assertEqual(self.export()["reused_chapters"], 1)
        self.assertNotIn("天亮了", json.dumps(self.manager.recent_jobs(), ensure_ascii=False))

    def test_cancel_mid_render(self):
        self.engine.hold = True
        job = self.export(wait=False)
        self.assertTrue(self.engine.started.wait(2))
        self.manager.cancel(job["job_id"])
        wait_until(lambda: job["status"] != "running", timeout=2)
        self.assertEqual(job["status"], "cancelled")
        self.assertEqual(list(Path(job["out_dir"]).iterdir()), [])

    def test_config_change_during_export(self):
        def change():
            self.engine.emotion_presets["default"]["speed_factor"] = 1.2
        self.engine.on_chunk = change
        job = self.export()
        self.assertEqual(job["status"], "error")
        self.assertEqual(list(Path(job["out_dir"]).iterdir()), [])


@unittest.skipUnless(uvicorn, "requires FastAPI and Uvicorn in the bundled backend Python")
class IntegrationTests(unittest.TestCase):
    def setUp(self):
        self.engine = FakeEngine()
        self.books = SimpleNamespace(recent_jobs=lambda: [], cancel=lambda job_id: None)

    def test_queue_and_scoped_cancel(self):
        self.engine.hold = True
        jobs = SpeechJobs(self.engine, SimpleNamespace, self.books)
        payload = LocalSpeech(text="一条测试", character="a")
        first = jobs.submit(payload)
        self.assertTrue(self.engine.started.wait(2))
        others = [jobs.submit(payload) for _ in range(8)]
        with self.assertRaises(HTTPException) as error:
            jobs.submit(payload)
        self.assertEqual(error.exception.status_code, 429)
        self.assertEqual(jobs.cancel(others[0]["job_id"])["status"], "cancelled")
        self.assertEqual(jobs.status(first["job_id"])["status"], "running")
        self.engine.hold = False
        jobs.cancel(first["job_id"])
        wait_until(lambda: jobs.stats()["completed"] == 7)
        self.assertEqual(jobs.stats()["cancelled"], 2)
        self.assertEqual(jobs.stats()["failed"], 0)
        self.assertEqual(len(self.engine.calls), 8)

    def test_wav_eviction(self):
        jobs = SpeechJobs(self.engine, SimpleNamespace, self.books, cache_limit=4000)
        payload = LocalSpeech(text="缓存", character="a")
        first, second = [jobs.submit(payload)["job_id"] for _ in range(2)]
        wait_until(lambda: jobs.stats()["completed"] == 2)
        self.assertFalse(jobs.status(first)["audio_available"])
        self.assertTrue(jobs.status(second)["audio_available"])
        with self.assertRaises(HTTPException) as error:
            jobs.audio(first)
        self.assertEqual(error.exception.status_code, 410)

    def test_sdk_round_trip(self):
        app = FastAPI()
        cancelled = []
        asr_closed = []

        @app.post("/api/v1/asr/stream/{sid}")
        def asr(sid: str, seq: int, final: bool = False):
            return {"utterance_id": sid, "seq": seq, "final": final, "text": "你好"}

        @app.delete("/api/v1/asr/stream/{sid}")
        def end_asr(sid: str):
            asr_closed.append(sid)
            return {"cancelled": True}

        def verify(request):
            if request.headers.get("X-Monet-Token") != "test":
                raise HTTPException(401)

        @app.post("/api/v1/tts/stream")
        def stream(body: dict):
            return Response(b"\x01\x00" * 3200, headers={"X-Sample-Rate": "32000",
                                                        "X-Request-Id": body["request_id"]})

        @app.post("/api/v1/tts/cancel")
        def cancel(body: dict):
            cancelled.append(body["request_id"])
            return {"cancelled": cancelled}

        install_integrations(app, self.engine, SimpleNamespace, verify, self.books)
        sock = socket.socket()
        self.addCleanup(sock.close)
        sock.bind(("127.0.0.1", 0))
        base = "http://127.0.0.1:" + str(sock.getsockname()[1])
        server = uvicorn.Server(uvicorn.Config(app, log_level="error", lifespan="off", ws="none"))
        worker = threading.Thread(target=server.run, kwargs={"sockets": [sock]}, daemon=True)
        worker.start()
        try:
            wait_until(lambda: server.started)
            with self.assertRaises(HTTPError) as denied:
                MonetVoice("wrong", base_url=base).stats()
            self.assertEqual(denied.exception.code, 401)
            denied.exception.close()
            client = MonetVoice("test", base_url=base, timeout=3)
            with self.assertRaises(HTTPError) as invalid:
                client.submit("角色不存在", "missing")
            self.assertEqual(invalid.exception.code, 400)
            invalid.exception.close()
            audio = client.synthesize("文本不进入任务记录", "小明", emotion="温柔")
            with wave.open(io.BytesIO(audio)) as wav:
                self.assertEqual((wav.getframerate(), wav.getnchannels(), wav.getnframes()), (32000, 1, 1600))
            stats = client.stats()
            self.assertEqual(stats["completed"], 1)
            self.assertEqual(stats["cached_bytes"], 0)
            self.assertEqual(stats["recent"][0]["character"], "a")
            self.assertNotIn("文本不进入任务记录", json.dumps(stats, ensure_ascii=False))
            chunks = client.stream("打断测试", "a", request_id="demo")
            self.assertEqual(len(next(chunks)), 3200)
            chunks.close()
            self.assertEqual(cancelled, ["demo"])
            utterance = list(client.transcribe_stream([bytes(3200), bytes(3200)]))
            self.assertEqual([(item["seq"], item["final"]) for item in utterance],
                             [(0, False), (1, False), (2, True)])
            partials = client.transcribe_stream([bytes(3200)])
            sid = next(partials)["utterance_id"]
            partials.close()
            self.assertEqual(asr_closed, [sid])
        finally:
            server.should_exit = True
            worker.join(3)


if __name__ == "__main__":
    unittest.main()
