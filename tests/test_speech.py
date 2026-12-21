"""Run with python -m unittest discover -s tests. No model, network or audio device required."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
import wave
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "backend"))
import audiobook_engine
from speech_plan import Clause, Reference, parameters, plan_speech, reference, split_realtime_clauses, valid_slots
from speech_runtime import (InferenceCancelled, PromptCache, Requests, bind_phoneme_version,
                            interruptible_decode, update_config)


class Planning(unittest.TestCase):
    def test_dialogue_edges_preserve_breaths_and_internal_pause(self):
        import numpy as np
        from speech_plan import dialogue_edges
        rate = 32000
        tone = np.full(3200, 256, dtype=np.int16)
        breath = np.full(960, 64, dtype=np.int16)
        spoken = np.concatenate((breath, tone, np.zeros(8200, np.int16), tone, breath))
        data = np.pad(spoken, (4800, 13440))
        shortened = dialogue_edges(data, rate, .12)
        self.assertIn(spoken.tobytes(), shortened.tobytes())
        self.assertLess(len(shortened), len(data))
        self.assertGreaterEqual(len(shortened), len(spoken) + rate * .16)
        self.assertGreater(len(dialogue_edges(data, rate, .2)), len(shortened))
        self.assertEqual(dialogue_edges(np.zeros(rate, np.int16), rate, .12).size, rate)
        last = np.append(data, np.int16(300))
        self.assertEqual(dialogue_edges(last, rate, .12)[-1], 300)

    def test_prompt_and_target_follow_active_vocab(self):
        from types import SimpleNamespace
        def extract(text, language, version="v1"):
            return language, version
        front = SimpleNamespace(segment_and_extract_feature_for_text=extract)
        configs = SimpleNamespace(version="v2")
        bind_phoneme_version(SimpleNamespace(configs=configs, text_preprocessor=front))
        self.assertEqual(front.segment_and_extract_feature_for_text("你好", "yue"), ("yue", "v2"))
        self.assertEqual(front.segment_and_extract_feature_for_text("안녕", "ko", "v1"), ("ko", "v2"))
        configs.version = "v1"
        self.assertEqual(front.segment_and_extract_feature_for_text("你好", "zh"), ("zh", "v1"))
        with self.assertRaises(ValueError):
            front.segment_and_extract_feature_for_text("你好", "yue")
        configs.version = "v2"
        front.segment_and_extract_feature_for_text = extract
        bind_phoneme_version(SimpleNamespace(configs=configs, text_preprocessor=front), fast_mandarin=True)
        self.assertEqual(front.segment_and_extract_feature_for_text("早上好", "zh"), ("zh", "v1"))
        self.assertEqual(front.segment_and_extract_feature_for_text("早晨", "yue"), ("yue", "v2"))

    def test_cancel_during_new_prompt_drops_partial_cache_and_removes_hook(self):
        from types import SimpleNamespace
        import threading
        hooks = []
        def attach(hook):
            hooks.append(hook)
            return SimpleNamespace(remove=lambda: hooks.remove(hook))
        pipeline = SimpleNamespace(prompt_cache={"features": None},
                                   bert_model=SimpleNamespace(register_forward_pre_hook=attach))
        cache = PromptCache(pipeline)
        ref = Reference(__file__, "早晨", "yue", "")
        event = threading.Event()
        with self.assertRaises(InferenceCancelled), cache.use(ref), interruptible_decode(pipeline, event):
            pipeline.prompt_cache["features"] = "incomplete"
            event.set()
            hooks[0](None, ())
        self.assertFalse(hooks)
        with cache.use(ref):
            self.assertIsNone(pipeline.prompt_cache["features"])
        self.assertEqual(cache.misses, 2)

    def test_first_pause_and_continuation(self):
        text = "今天终于见到你了，想和你分享一个好消息。"
        self.assertEqual(split_realtime_clauses(text), ["今天终于见到你了，", "想和你分享一个好消息。"])
        self.assertEqual(plan_speech(text, "default", 10, 34, True), [Clause(text, "default")])

    def test_emotions_persist_and_reset(self):
        plan = plan_speech("[开心]真好！见到你啦！【温柔】晚安。[自然]明早见。", "平静", 6, 34)
        self.assertEqual("".join(c.text for c in plan), "真好！见到你啦！晚安。明早见。")
        self.assertEqual([c.emotion for c in plan[-2:]], ["温柔", "default"])
        self.assertTrue(all(c.emotion == "开心" for c in plan[:-2]))

    def test_numbers_words_and_line_breaks(self):
        for token in ("3.14159", "12,345.67", "GPT-SoVITS"):
            parts = split_realtime_clauses("测试文本有" + token + "这是一段需要测试分句正确性的文本" * 3, 6, 18)
            self.assertTrue(any(token in part for part in parts), parts)
        self.assertEqual(split_realtime_clauses("我们出发吧\n明天早上见"), ["我们出发吧", "明天早上见"])
        self.assertEqual(plan_speech("[温柔] ！！？", "开心", 6, 18), [])

    def test_invalid_target_terminates(self):
        self.assertEqual("".join(split_realtime_clauses("字" * 123, -8, 0)), "字" * 123)

    def test_precedence_and_pause(self):
        presets = {"default": {"top_k": 10, "temperature": .8}, "开心": {"temperature": 1.1}}
        auto = parameters(presets, Clause("你好，", "开心"), {})
        self.assertEqual((auto["temperature"], auto["top_k"]), (1.1, 10))
        self.assertLess(auto["fragment_interval"], parameters(presets, Clause("你好。", "开心"), {})["fragment_interval"])
        manual = parameters(presets, Clause("继续", "开心"), {"temperature": .75, "fragment_interval": .19})
        self.assertEqual((manual["temperature"], manual["fragment_interval"]), (.75, .19))

    def test_reference_and_fallback(self):
        voice = {"prompt_lang": "ja", "emotions": {"default": {"ref_wav": __file__},
                 "温柔": {"ref_wav": __file__, "prompt_lang": "zh"}, "悲伤": {"ref_wav": None}}}
        self.assertEqual(valid_slots(voice), ["default", "温柔"])
        self.assertEqual(reference(voice, "悲伤"), Reference(__file__, "", "ja", "default"))
        self.assertEqual(reference(voice, "温柔").language, "zh")
        self.assertEqual(reference(voice, "温柔", __file__, " test ", "en").text, "test")
        with self.assertRaises(ValueError):
            reference({}, "开心")


class Chapters(unittest.TestCase):
    def test_wav_and_punctuation(self):
        script = audiobook_engine.build_chapter_script("“你好呀”。")
        self.assertEqual([s["text"] for s in script], ["你好呀"])
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "book.wav"
            audiobook_engine._write_chapter(str(path), iter([bytes(1000), bytes(280)]))
            with wave.open(str(path), "rb") as wav:
                self.assertEqual((wav.getnframes(), wav.getframerate(), wav.getnchannels()), (640, 32000, 1))

    def test_failed_chapter_not_published(self):
        def broken_stream():
            yield bytes(64000)
            raise RuntimeError("cancelled")

        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "book.wav"
            with self.assertRaises(RuntimeError):
                audiobook_engine._write_chapter(str(path), broken_stream())
            with patch.object(audiobook_engine, "FFMPEG_EXE", "missing"), self.assertRaises(FileNotFoundError):
                audiobook_engine._write_chapter(str(path.with_suffix(".mp3")), [bytes(32000)])
            self.assertEqual(list(path.parent.iterdir()), [])


class Lifetime(unittest.TestCase):
    def test_prefetch_borrows_only_free_slots_and_discards_partial_text(self):
        class Dummy:
            def __init__(self):
                self.prompt_cache = {"ref_audio_path": None, "phones": None}

            def set_ref_audio(self, path):
                self.prompt_cache["ref_audio_path"] = path

        pipeline = Dummy()
        before = pipeline.prompt_cache
        cache = PromptCache(pipeline, 1)
        first = Reference(__file__, "你好", "zh", "")
        other = Reference(__file__, "再见", "zh", "")
        self.assertTrue(cache.prime_audio(first))
        self.assertIs(pipeline.prompt_cache, before)
        self.assertFalse(cache.prime_audio(first))
        self.assertFalse(cache.prime_audio(other))
        with self.assertRaises(InferenceCancelled), cache.use(first):
            self.assertEqual(pipeline.prompt_cache["ref_audio_path"], __file__)
            pipeline.prompt_cache["phones"] = [13]
            raise InferenceCancelled()
        with cache.use(first):
            self.assertIsNone(pipeline.prompt_cache["phones"])
            pipeline.prompt_cache["phones"] = [9, 10]
        with self.assertRaises(InferenceCancelled), cache.use(first):
            raise InferenceCancelled()
        with cache.use(first):
            self.assertEqual(pipeline.prompt_cache["phones"], [9, 10])

    def test_preemption_and_late_cancel(self):
        reg = Requests()
        book = reg.begin("book", False, foreground=False)
        first = reg.begin("old", True)
        new = reg.begin("new", True)
        self.assertTrue(first.is_set())
        reg.cancel("old")
        self.assertFalse(new.is_set() or book.is_set())
        reg.cancel("late")
        self.assertTrue(reg.begin("late", True).is_set())
        self.assertFalse(new.is_set())
        self.assertEqual(reg.cancel("new")["cancelled"], ["new"])
        self.assertTrue(new.is_set())
        self.assertFalse(book.is_set())

    def test_duplicate_does_not_destroy_owner(self):
        reg = Requests()
        old = reg.begin("r", True)
        with self.assertRaises(ValueError):
            reg.begin("r", True)
        self.assertFalse(old.is_set())
        reg.finish("r", old)
        current = reg.begin("r", True)
        reg.finish("r", old)
        self.assertFalse(current.is_set())
        self.assertEqual(reg.cancel()["cancelled"], ["r"])

    def test_lru_isolation_and_invalidation(self):
        class Pipeline:
            prompt_cache = {"refer_spec": []}
        pipeline = Pipeline()
        cache = PromptCache(pipeline, 2)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "ref.wav"
            path.write_bytes(b"a")
            a, b, c = [Reference(str(path), text, lang, "") for text, lang in
                       (("a", "zh"), ("a", "ja"), ("c", "zh"))]
            for ref in [a, b]:
                with cache.use(ref):
                    self.assertFalse(pipeline.prompt_cache["refer_spec"])
                    pipeline.prompt_cache["refer_spec"].append(ref.language)
            with cache.use(a):
                self.assertEqual(pipeline.prompt_cache["refer_spec"], ["zh"])
            with cache.use(c):
                pass
            with cache.use(b):
                self.assertFalse(pipeline.prompt_cache["refer_spec"])
            self.assertEqual((cache.hits, cache.misses), (1, 4))
            path.write_bytes(b"longer")
            with cache.use(b):
                pass
            self.assertEqual(cache.misses, 5)
            with self.assertRaises(RuntimeError), cache.use(b):
                raise RuntimeError()
            with cache.use(b):
                pass
            self.assertEqual(cache.misses, 6)

    def test_atomic_write_failure_leaves_original(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "voice_config.json"
            path.write_text('{"old": true}', encoding="utf-8")
            with patch("speech_runtime.os.replace", side_effect=OSError), self.assertRaises(OSError):
                update_config(str(path), lambda data: data.clear())
            self.assertEqual(json.loads(path.read_text()), {"old": True})
            self.assertEqual(list(path.parent.iterdir()), [path])
            update_config(str(path), lambda data: data.update(new=True))
            self.assertEqual(json.loads(path.read_text()), {"old": True, "new": True})


if __name__ == "__main__":
    unittest.main()
