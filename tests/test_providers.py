"""Run on CPU with unittest discover -s tests -p test_providers.py."""
from concurrent.futures import ThreadPoolExecutor
from importlib.util import find_spec
import json
from pathlib import Path
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
import wave

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "backend"))
sys.path.insert(0, str(ROOT / "scripts"))
from speech_plan import Clause, detect_language, parameters, plan_speech, reference_inventory
from speech_providers import Provider, Registry
from speech_runtime import PriorityGate, SpeechEvent, InferenceCancelled, Requests, interruptible_decode
from speech_training import load_profiles, train_profiles
from provider_train import write_profiles


class FakeRequest(SimpleNamespace):
    def model_copy(self, update):
        return FakeRequest(**{**vars(self), **update})


class FakeProvider(Provider):
    def __init__(self, online=False, partial=False):
        super().__init__("edge" if online else "gsv", "Test", "0", ["zh", "en"], [])
        self.online = online
        self.partial = partial

    def voices(self):
        return [dict(key="edge:a" if self.online else "test", name="Test")]

    async def stream(self, req, event):
        if self.online:
            if self.partial:
                yield b"\x01\x00"
            raise TimeoutError("must not be logged")
        yield b"\x02\x00"


class Routing(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        self.registry = Registry()
        self.cloud = FakeProvider(online=True)
        self.registry.register(FakeProvider())
        self.registry.register(self.cloud)
        self.event = SpeechEvent("id", True)
        self.req = FakeRequest(character="edge:a", text="秘密文本", language="auto", emotion="default")

    def test_lookup(self):
        with self.assertRaises(ValueError):
            self.registry.register(self.cloud)
        with self.assertRaises(ValueError):
            self.registry.resolve("edge:a", "gsv")
        with self.assertRaises(ValueError):
            self.registry.resolve("test", language="ko")
        with self.assertRaises(LookupError):
            self.registry.resolve("other:1")

    async def test_fallback_only_before_first_byte(self):
        data = [x async for x in self.registry.stream(self.cloud, self.req, self.event, "test")]
        self.assertEqual(data, [b"\x02\x00"])
        record = self.event.record()
        self.assertEqual(record["provider"], "gsv")
        self.assertIn("TimeoutError", record["fallback"])
        self.assertNotIn("must not", str(record))
        self.assertNotIn(self.req.text, str(record))

    async def test_no_replay_or_fallback_after_cancel(self):
        self.cloud.partial = True
        data = []
        with self.assertRaises(TimeoutError):
            async for chunk in self.registry.stream(self.cloud, self.req, self.event, "test"):
                data.append(chunk)
        self.assertEqual(data, [b"\x01\x00"])
        self.event.set()
        chunks = self.registry.stream(self.cloud, self.req, self.event, "test")
        self.assertEqual([x async for x in chunks], [])


class Scheduling(unittest.TestCase):
    def test_counts_are_idempotent(self):
        requests = Requests()
        for idx in range(205):
            key = str(idx)
            e = requests.begin(key, False)
            e.audio(bytes(6400))
            e.ttfa_ms = idx
            requests.finish(key, e)
            requests.finish(key, e)
        e = requests.begin("cancel", False)
        requests.cancel("cancel")
        requests.finish("cancel", e)
        e = requests.begin("bad", False)
        e.error = "ValueError"
        requests.finish("bad", e)
        stats = requests.stats()
        self.assertEqual(len(requests.recent()), 200)
        self.assertEqual((stats["total_requests"], stats["completed"], stats["errors"],
                          stats["cancelled"], stats["active"]), (207, 205, 1, 1, 0))
        self.assertEqual((stats["ttfa_p50_ms"], stats["ttfa_p95_ms"]), (104, 194))

    def test_scheduling_order_and_cancel(self):
        gate = PriorityGate()
        observed = []

        def append(event):
            with gate.slot(event) as ok:
                if ok:
                    observed.append(event.request_id)

        def wait_count(count):
            deadline = time.monotonic() + 2
            while time.monotonic() < deadline and gate.waiting != count:
                time.sleep(.002)
            self.assertEqual(gate.waiting, count)

        with ThreadPoolExecutor(3) as pool:
            with gate.slot():
                jobs = [pool.submit(append, SpeechEvent("book", False))]
                wait_count(1)
                jobs.append(pool.submit(append, SpeechEvent("live", True)))
                wait_count(2)
                cancelled = SpeechEvent("discard", True)
                jobs.append(pool.submit(append, cancelled))
                wait_count(3)
                cancelled.set()
                wait_count(2)
            for job in jobs:
                job.result(timeout=2)
        self.assertEqual(observed, ["live", "book"])

    def test_decoder_hook_always_detaches(self):
        event = threading.Event()
        handles = []

        def attach(callback):
            handles.append(callback)
            return SimpleNamespace(remove=handles.clear)
        layer = SimpleNamespace(register_forward_pre_hook=attach)
        pipeline = SimpleNamespace(t2s_model=SimpleNamespace(model=SimpleNamespace(ar_predict_layer=layer)))
        with self.assertRaises(InferenceCancelled):
            with interruptible_decode(pipeline, event):
                handles[0](None, ())
                event.set()
                handles[0](None, ())
        self.assertEqual(handles, [])

    def test_language_detection(self):
        self.assertEqual(detect_language("안녕하세요"), "ko")
        self.assertEqual(detect_language("今日は"), "ja")
        self.assertEqual(detect_language("你好呀", "yue"), "yue")
        self.assertEqual(plan_speech("안녕하세요", "default", 12, 32)[0].text, "안녕하세요")


@unittest.skipUnless(find_spec("numpy") and find_spec("soundfile"), "needs numpy and soundfile")
class Training(unittest.TestCase):
    def test_calibration_and_application(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            manifest = folder / "examples.jsonl"
            with manifest.open("w", encoding="utf-8") as stream:
                for i, n in enumerate((8000, 8000, 6400, 6400, 6400)):
                    filename = folder / f"clip{i}.wav"
                    with wave.open(str(filename), "wb") as audio:
                        audio.setparams((1, 2, 8000, 0, "NONE", "not compressed"))
                        sound = b"\x00\x40\x00\xc0" * (n // 2)
                        audio.writeframes(sound + bytes(3200) + sound)
                    row = dict(audio=filename.name, language="zh", emotion="default" if i < 2 else "开心",
                               text="今天真开心", split="train" if i < 4 else "validation")
                    stream.write(json.dumps(row) + "\n")
            result = train_profiles(manifest)
            self.assertAlmostEqual(result["validation_rate_mae"], 0.)
            self.assertEqual(result["validation_count"], 1)
            path = folder / "profiles.json"
            write_profiles(result, path)
            with self.assertRaises(FileExistsError):
                write_profiles(result, path)
            profile = load_profiles(path)["zh"]["开心"]
            self.assertEqual(profile, {"speed_factor": 1.25, "fragment_interval": .2})
            clause = Clause("你好。", "开心")
            self.assertEqual(parameters({}, clause, {}, profile)["speed_factor"], 1.25)
            self.assertEqual(parameters({}, clause, {"speed_factor": .9}, profile)["speed_factor"], .9)
            refs = reference_inventory({"emotions": {"开心": {"ref_wav": str(filename)}}})
            self.assertEqual(refs[0]["file"], filename.name)
            self.assertFalse(refs[0]["valid"])
            self.assertNotIn(str(folder), str(refs))
            result["profiles"]["zh"]["开心"]["speed_factor"] = 3.5
            with self.assertRaises(ValueError):
                write_profiles(result, path, replace=True)
            self.assertEqual(load_profiles(path)["zh"]["开心"], profile)
