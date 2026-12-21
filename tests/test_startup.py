"""Offline startup and fallback checks. No GPU, voice model, network or playback required."""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, call, patch

from fastapi import HTTPException

BACKEND = Path(__file__).resolve().parents[1] / "backend"
sys.path.insert(0, str(BACKEND))
from startup_runtime import IdleGpu, dialogue_priority
from streaming_asr import BatchAsr


class Startup(unittest.TestCase):
    @patch("startup_runtime._kernel")
    def test_dialogue_priority_preserves_worker_on_cancellation(self, kernel):
        kernel.GetCurrentThread.return_value = 4
        kernel.GetThreadPriority.return_value = 0
        with dialogue_priority(False):
            kernel.GetCurrentThread.assert_not_called()
        with self.assertRaises(InterruptedError), dialogue_priority(True):
            kernel.SetThreadPriority.assert_called_once_with(4, 1)
            raise InterruptedError()
        self.assertEqual(kernel.SetThreadPriority.call_args_list, [call(4, 1), call(4, 0)])
        kernel.SetThreadPriority.reset_mock()
        kernel.GetThreadPriority.return_value = -1
        with dialogue_priority(True):
            kernel.SetThreadPriority.assert_not_called()

    def test_api_import_and_passive_doctor_do_not_load_models(self):
        # Use a clean interpreter because other tests already import numpy.
        check = """
import sys
sys.path.insert(0, sys.argv[1])
import realtime_tts_server as server
assert not ({"torch", "sherpa_onnx", "funasr", "gsv_accel"} & sys.modules.keys())
from fastapi.testclient import TestClient
client = TestClient(server.app, headers={"X-Monet-Token": "offline"})
assert client.post("/api/v1/doctor?live=false").status_code == 200
assert client.post("/api/v1/asr/transcribe", content=bytes(3200)).json()["text"] == ""
health = client.get("/api/v1/health").json()
assert health["funasr_state"] == "missing"
assert health["startup_ms"]["imports"] > 0
assert health["startup_ms"]["funasr_load"] == 0
assert not ({"torch", "sherpa_onnx", "funasr", "gsv_accel"} & sys.modules.keys())
from unittest.mock import Mock
server.asr_runtime.decoder = object()
server.asr_runtime.process = Mock(return_value={"text":"ok"})
def recover():
    return client.post("/api/v1/asr/transcribe?recover_stream=true", content=b"\\x00\\x40"*3200)
assert recover().json()["recovered"]
assert server.asr_runtime.process.call_args.args[1:] == (0, b"\\x00\\x40"*3200, True)
assert server.batch_asr.load_ms == 0
server.asr_runtime.process.side_effect = RuntimeError()
server.batch_asr.transcribe = Mock(return_value={"text":"fallback"})
assert recover().json()["text"] == "fallback"
server.batch_asr.transcribe.assert_called_once()
"""
        with tempfile.TemporaryDirectory() as tmp:
            env = dict(os.environ, MONETVOICE_GSV_ROOT=tmp, MONETVOICE_MODELS_ROOT=tmp,
                       MONETVOICE_AUTH_TOKEN="offline")
            subprocess.run([sys.executable, "-c", check, str(BACKEND)], env=env,
                           check=True, timeout=60)

    def test_idle_gpu_parks_and_wakes_after_activity(self):
        self.assertEqual(IdleGpu("0").mode, "off")
        self.assertEqual(IdleGpu("always").mode, "always")
        policy = IdleGpu("1", idle_seconds=45)
        pulse = Mock()
        waits = []

        def on_wait(timeout):
            waits.append(timeout)
            if timeout is None:
                policy.touch()
            if len(waits) >= 3:
                policy.stop()

        with patch("startup_runtime.time.monotonic", side_effect=[0, 0, 46, 50, 50]), \
                patch.object(policy._wake, "wait", side_effect=on_wait):
            policy.touch()
            policy.run(pulse)
        self.assertEqual(waits, [.3, None, .3])
        self.assertEqual(pulse.call_count, 2)
        self.assertFalse(policy.active)


class BatchFallback(unittest.TestCase):
    voiced = b"\x00\x30\x00\xd0" * 1600

    def test_missing_fallback_returns_503_without_import(self):
        with tempfile.TemporaryDirectory() as tmp:
            model = BatchAsr(tmp)
            self.assertEqual(model.state, "missing")
            with self.assertRaises(HTTPException) as exc:
                model.transcribe(self.voiced)
            self.assertEqual(exc.exception.status_code, 503)
            self.assertEqual(model.load_ms, 0)

    def test_first_voiced_request_loads_once(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = BatchAsr(tmp).path
            path.mkdir()
            for name in ("model.pt", "config.yaml"):
                (path / name).touch()
            with patch("streaming_asr.find_spec", return_value=True):
                model = BatchAsr(tmp)
            self.assertEqual(model.state, "deferred")
            factory = Mock()
            factory.AutoModel.return_value.generate.return_value = [{"text": "你好"}]
            self.assertEqual(model.transcribe(bytes(3200))["text"], "")
            self.assertEqual(model.transcribe(b"\x10\x00" * 1600)["text"], "")
            self.assertEqual(model.state, "deferred")
            with patch.dict(sys.modules, {"funasr": factory}):
                with ThreadPoolExecutor(2) as pool:
                    responses = list(pool.map(model.transcribe, [self.voiced, self.voiced]))
            self.assertEqual([r["text"] for r in responses], ["你好", "你好"])
            self.assertEqual(model.state, "ready")
            factory.AutoModel.assert_called_once()
            kwargs = factory.AutoModel.call_args.kwargs
            self.assertTrue(kwargs["disable_update"])
            self.assertEqual(kwargs["device"], "cpu")
            self.assertNotIn("vad_model", kwargs)
            self.assertNotIn("punc_model", kwargs)
