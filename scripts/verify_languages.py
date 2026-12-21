"""Synthesize repeatable local multilingual samples. No external TTS or audio playback."""
import argparse
import json
from pathlib import Path
import sys
import wave
from urllib.error import HTTPError
import numpy as np

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent)]
from bench_stream import isolated_server
from sdk.monetvoice import MonetVoice

CASES = [
    ("zh", "natural", "今天见到你真好！今天辛苦了，早点休息吧。"),
    ("zh", "expressive", "[开心]今天见到你真好！[温柔]今天辛苦了，早点休息吧。"),
    ("en", "hello", "Hello, it's good to see you again."),
    ("ja", "hello", "こんにちは、また会えてうれしいです。"),
    ("ko", "hello", "안녕하세요, 다시 만나서 반가워요."),
    ("yue", "hello", "你好呀，今日過得點呀？"),
]


def check(client, key, samples):
    assert any(c["key"] == key and c["provider"] == "gsv" for c in client.voices())
    health = client.health()
    print("SoVITS", health["resident_sovits_version"], "Mandarin", health["mandarin_frontend"],
          "pypinyin", health["versions"]["pypinyin"])
    failures = []
    outputs = {}
    for lang, tag, text in CASES:
        try:
            with client._request("/tts/stream", dict(character=key, language=lang, text=text,
                                                     seed=42, preempt=False, first_chunk_chars=10)) as response:
                assert response.headers["X-Speech-Provider"] == "gsv"
                pcm = response.read()
            values = np.frombuffer(pcm, "<i2").astype(np.float32) / 32768.
            assert len(values) >= 8000 and np.max(np.abs(values)) > .01
            assert pcm not in outputs, f"Identical audio for {lang}/{tag} and {outputs.get(pcm)}"
            outputs[pcm] = (lang, tag)
            print(lang, tag, round(len(values) / 32000, 3), "seconds", flush=True)
            if samples:
                samples.mkdir(exist_ok=True, parents=True)
                path = samples / f"v3-{lang}-{tag}.wav"
                with wave.open(str(path), "wb") as wav:
                    wav.setparams((1, 2, 32000, 0, "NONE", ""))
                    wav.writeframes(pcm)
        except HTTPError as exc:
            print(lang, exc.code, json.load(exc), flush=True)
            failures.append(lang)
    assert not failures, failures
    print("VERIFY_LANGUAGES_PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--voice", default="xishi")
    parser.add_argument("--samples", type=Path, help="Directory for six WAV files")
    args = parser.parse_args()
    with isolated_server(HERE.parent / "backend") as (url, token):
        check(MonetVoice(token, base_url=url), args.voice, args.samples)
