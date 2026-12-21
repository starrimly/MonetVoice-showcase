from pathlib import Path
import sys
import tempfile
import time
import unittest
import numpy as np
from fastapi import HTTPException

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "backend"))
from streaming_asr import StreamingAsr


class Decoder:
    def create_stream(self):
        return type(self)()

    def accept_waveform(self, rate, pcm):
        assert rate == 16000
        self.received = getattr(self, "received", 0) + len(pcm)
        self.ready = True

    def input_finished(self):
        self.final = True

    def is_ready(self, stream):
        return stream.ready

    def decode_stream(self, stream):
        stream.ready = False

    def get_result(self, stream):
        return "今天见" if getattr(stream, "final", False) else "今天"


class StreamingTest(unittest.TestCase):
    def setUp(self):
        self.asr = StreamingAsr()
        self.asr.decoder = Decoder()
        self.frame = np.full(1600, 1000, dtype="<i2").tobytes()

    def tearDown(self):
        self.asr.pool.shutdown()

    def test_order_and_flush(self):
        process = self.asr.process
        self.assertEqual(process("test", 0, self.frame, False)["text"], "今天")
        for seq in (0, 3):
            with self.assertRaises(HTTPException) as e:
                process("test", seq, self.frame, False)
            self.assertEqual(e.exception.status_code, 409)
        result = process("test", 1, b"", True)
        self.assertEqual(result["audio_ms"], 100)
        self.assertEqual(result["text"], "今天见")
        self.assertEqual(self.asr.status()["asr_finals"], 1)
        self.assertFalse(self.asr.sessions)

    def test_final_padding_credits_only_contiguous_silence(self):
        for n, voiced_again, expected in ((0, False, 6400), (3200, False, 3200),
                                           (7200, False, 1600), (7200, True, 6400)):
            self.asr.process("pad", 0, self.frame + bytes(n * 2), False)
            stream = self.asr.sessions["pad"].stream
            end = self.frame if voiced_again else b""
            self.asr.process("pad", 1, end, True)
            self.assertEqual(stream.received, 1600 + n + len(end) // 2 + expected)

    def test_silence_bad_frames_and_ttl(self):
        process = self.asr.process
        for invalid in (b"", b"x", bytes(512002)):
            with self.assertRaises(HTTPException) as e:
                process("test", 0, invalid, False)
            self.assertEqual(e.exception.status_code, 400)
        self.assertEqual(process("test", 0, bytes(3200), True)["text"], "")
        for i in range(8):
            process(str(i), 0, self.frame, False)
        with self.assertRaises(HTTPException) as full:
            process("new", 0, self.frame, False)
        self.assertEqual(full.exception.status_code, 429)
        self.asr.sessions["3"].touched = time.monotonic() - 40
        process("new", 0, self.frame, False)
        self.assertNotIn("3", self.asr.sessions)
        self.asr.sessions["new"].seen = 959000
        with self.assertRaises(HTTPException) as long:
            process("new", 1, self.frame, True)
        self.assertEqual(long.exception.status_code, 413)
        self.assertNotIn("new", self.asr.sessions)

    def test_missing_model(self):
        with tempfile.TemporaryDirectory() as tmp:
            a = StreamingAsr(tmp)
            a.load()
            self.assertEqual(a.status()["asr_mode"], "batch")
            with self.assertRaises(HTTPException) as e:
                a.process("test", 0, self.frame, False)
            self.assertEqual(e.exception.status_code, 503)
            a.pool.shutdown()
