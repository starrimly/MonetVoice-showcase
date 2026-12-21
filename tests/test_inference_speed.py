"""Lightweight GPT-SoVITS adapter checks with no weights, CUDA, or sound devices."""
from pathlib import Path
import random
import sys
import threading
from types import SimpleNamespace
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "backend"))
from speech_plan import Reference
from speech_runtime import InferenceCancelled, PromptCache, interruptible_decode


class MelStyleEncoder:
    __module__ = "module.modules"
    training = False

    def __init__(self):
        self.calls = 0
        self.hooks = []

    def register_forward_pre_hook(self, fn):
        self.hooks.append(fn)
        return SimpleNamespace(remove=lambda: self.hooks.remove(fn))

    def forward(self, x, mask):
        self.calls += 1
        return SimpleNamespace(voice=x.voice, dtype=x.dtype, device=x.device)

    def __call__(self, x):
        mask = SimpleNamespace(shape=(1, 1, x.shape[-1]))
        for fn in self.hooks:
            fn(self, (x, mask))
        return self.forward(x, mask)


class SynthesizerTrn:
    __module__ = "module.models"
    training = False
    version = "v2"

    def __init__(self):
        self.ref_enc = MelStyleEncoder()


class ReferenceStyle(unittest.TestCase):
    def setUp(self):
        self.vits = SynthesizerTrn()
        self.pipe = SimpleNamespace(prompt_cache={"refer_spec": [], "aux_ref_audio_paths": []},
                                    vits_model=self.vits)
        self.ref = Reference(__file__, "", "zh", "default")
        self.spec = SimpleNamespace(shape=(1, 704, 100), voice="a", dtype="half", device="cuda")
        self.cache = PromptCache(self.pipe)
        self.cache.cache_style = True

    def render(self, ref, spec, rng):
        with self.cache.use(ref):
            if not self.pipe.prompt_cache["refer_spec"]:
                self.pipe.prompt_cache["refer_spec"] = [spec]
            style = self.vits.ref_enc(self.pipe.prompt_cache["refer_spec"][0])
            return style.voice, rng.random()

    def test_repeat_preserves_random_sequence_and_seeded_output(self):
        rng = random.Random(42)
        expected = [self.render(self.ref, self.spec, rng) for _ in range(3)]
        self.assertEqual(len(set(expected)), 3)
        self.assertEqual(self.vits.ref_enc.calls, 1)
        self.assertEqual((self.cache.style_hits, self.cache.style_misses), (2, 1))
        self.assertNotIn("forward", vars(self.vits.ref_enc))
        self.cache.cache_style = False
        rng = random.Random(42)
        self.assertEqual([self.render(self.ref, self.spec, rng) for _ in range(3)], expected)
        self.assertEqual(self.vits.ref_enc.calls, 4)

    def test_lru_switch_replaced_spectrum_and_weights(self):
        rng = random.Random()
        other = Reference(__file__, "", "en", "温柔")
        another = SimpleNamespace(**{**vars(self.spec), "voice": "b"})
        for ref, spec in [(self.ref, self.spec), (other, another), (self.ref, self.spec)]:
            self.assertEqual(self.render(ref, spec, rng)[0], spec.voice)
        self.assertEqual(self.vits.ref_enc.calls, 2)
        with self.cache.use(self.ref):
            self.pipe.prompt_cache["refer_spec"] = [another]
            self.assertEqual(self.vits.ref_enc(another).voice, "b")
        self.assertEqual(self.vits.ref_enc.calls, 3)
        self.vits.ref_enc = MelStyleEncoder()
        self.render(self.ref, another, rng)
        self.assertEqual(self.vits.ref_enc.calls, 1)
        self.cache.clear()
        self.render(self.ref, self.spec, rng)
        self.assertEqual(self.vits.ref_enc.calls, 2)

    def test_capture_excludes_training_auxiliary_and_other_models(self):
        for field, value in (("training", True), ("version", "other")):
            previous = getattr(self.vits, field)
            setattr(self.vits, field, value)
            with self.cache.use(self.ref):
                self.assertNotIn("forward", vars(self.vits.ref_enc))
            setattr(self.vits, field, previous)
        with self.cache.use(self.ref):
            self.pipe.prompt_cache["refer_spec"] = [self.spec, self.spec]
            for _ in range(2):
                self.vits.ref_enc(self.spec)
        self.assertEqual((self.cache.style_hits, self.cache.style_misses), (0, 0))
        self.assertEqual(self.vits.ref_enc.calls, 2)

    def test_cancel_before_reuse_does_not_skip_hook_or_leak_adapter(self):
        self.render(self.ref, self.spec, random.Random())
        event = threading.Event()
        with self.assertRaises(InferenceCancelled), self.cache.use(self.ref), interruptible_decode(self.pipe, event):
            event.set()
            self.vits.ref_enc(self.spec)
        self.assertFalse(self.vits.ref_enc.hooks)
        self.assertNotIn("forward", vars(self.vits.ref_enc))
        self.assertEqual(self.cache.style_hits, 0)
        self.render(self.ref, self.spec, random.Random())
        self.assertEqual(self.cache.style_hits, 1)
