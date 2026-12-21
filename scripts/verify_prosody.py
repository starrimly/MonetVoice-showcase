"""End-to-end CLI training check using synthetic Windows speech only. Never activates profiles."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import wave

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "backend"))
from speech_plan import Clause, parameters
from speech_providers import SapiProvider
from speech_training import load_profiles

TEXT = {
    "zh": ["我们走到河边，看见一片荷花。", "阳光洒在窗台上，小猫伸了个懒腰。", "欢迎你回来，今天见到你真好。"],
    "en": ["We went to the river, and saw a field of flowers.",
           "In the morning sunshine, a small cat stretched out.",
           "Welcome home, it's good to see you again."],
}


def verify(folder):
    provider = SapiProvider(lambda: {})
    lines = []
    for lang, texts in TEXT.items():
        voice = next(v["key"] for v in provider.voices() if lang in v["languages"])
        for emotion, speed in (("default", 1.0), ("开心", 1.2), ("温柔", .8)):
            for i, text in enumerate(texts):
                path = folder / f"clip-{len(lines)}.wav"
                pcm = provider.render(voice, Clause(text, emotion), speed, threading.Event())
                assert any(pcm)
                with wave.open(str(path), "wb") as wav:
                    wav.setparams((1, 2, 32000, 0, "NONE", ""))
                    wav.writeframes(pcm)
                lines.append(json.dumps(dict(text=text, emotion=emotion, language=lang, audio=path.name,
                    split="train" if i < 2 else "validation"), ensure_ascii=False))
    source = folder / "标注.jsonl"
    source.write_text("\n".join(lines), encoding="utf-8")
    output = folder / "韵律.json"
    command = [sys.executable, "-X", "utf8", str(HERE / "provider_train.py")]
    trained = json.loads(subprocess.check_output(command + [str(source), "--output", str(output)]))
    checked = json.loads(subprocess.check_output(command + ["--check", str(output)]))
    assert trained == checked and trained["validation_count"] == 6
    profiles = load_profiles(output)
    for lang, group in profiles.items():
        rates = [parameters({}, Clause("测试。", e), {}, group[e])["speed_factor"] for e in ("温柔", "default", "开心")]
        assert rates[0] < rates[1] < rates[2], rates
        print(lang, rates)
    print("VERIFY_PROSODY_PASS", len(lines), "clips,", trained["validation_count"],
          "held out, rate MAE", trained["validation_rate_mae"])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        verify(Path(tmp))
