"""Repeatable end-to-end latency comparison on the same local service and text."""
import argparse
from contextlib import nullcontext
import json
import math
import os
from pathlib import Path
import statistics
import sys
import time
from urllib.parse import urlsplit
from urllib.request import Request, urlopen

SAMPLES = {
    "zh": "你好呀，今天过得怎么样？",
    "en": "Hello, how was your day?",
    "ja": "こんにちは、今日はどうでしたか？",
    "ko": "안녕하세요, 오늘 하루는 어땠어요?",
    "yue": "你好呀，今日過得點呀？",
}


def measure(base, token, voice, language):
    body = dict(text=SAMPLES[language], character=voice, language=language, preempt=False, seed=42)
    request = Request(base + "/api/v1/tts/stream", json.dumps(body).encode(),
                      {"Content-Type": "application/json", "X-Monet-Token": token})
    start = time.perf_counter()
    with urlopen(request, timeout=120) as response:
        if response.headers.get("X-Sample-Rate") != "32000" or response.headers.get("X-Channels") != "1":
            raise RuntimeError("Expected 32 kHz mono PCM")
        first = response.read(2)
        first_ms = (time.perf_counter() - start) * 1000
        pcm = first + response.read()
        actual = response.headers.get("X-Speech-Provider")
        if actual != (voice.split(":")[0] if ":" in voice else "gsv"):
            raise RuntimeError("Voice changed during benchmark")
    elapsed = time.perf_counter() - start
    if len(pcm) % 2 or not any(pcm):
        raise RuntimeError("Expected non-silent PCM")
    duration = len(pcm) / 64000
    return dict(ttfa_ms=round(first_ms, 1), audio_sec=round(duration, 3), rtf=round(elapsed / duration, 3))


def benchmark(url, token, voices, runs=3, language="zh"):
    if runs < 1 or not voices:
        raise ValueError("At least one voice and run are required")
    if urlsplit(url).hostname not in ("127.0.0.1", "::1", "localhost"):
        raise ValueError("Only local services can be benchmarked")
    base = url.rstrip("/")
    with urlopen(base + "/api/v1/providers", timeout=5) as response:
        providers = json.load(response)["providers"]
    allowed = {v["key"]: p for p in providers if p["available"] and not p["online"]
               for v in p["voices"] if language in v.get("languages", p["languages"])}
    results = []
    for voice in voices:
        if voice not in allowed:
            raise ValueError(f"Unavailable local voice for {language}: {voice}")
        provider = allowed[voice]
        first = measure(base, token, voice, language)
        warm = [measure(base, token, voice, language) for _ in range(runs)]
        times = sorted(row["ttfa_ms"] for row in warm)
        result = dict(provider=provider["id"], version=provider["version"], language=language,
                      voice=voice, initial=first, runs=warm, ttfa_p50_ms=statistics.median(times),
                      ttfa_p95_ms=times[math.ceil(.95 * runs) - 1],
                      rtf_median=statistics.median(r["rtf"] for r in warm))
        results.append(result)
        print(json.dumps(result, ensure_ascii=False), flush=True)
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--voices", nargs="+", required=True, help="Local voice keys from /api/v1/providers")
    parser.add_argument("--runs", type=int, default=3, help="Measured runs after the initial sample")
    parser.add_argument("--language", choices=SAMPLES, default="zh")
    parser.add_argument("--url", default="http://127.0.0.1:9890")
    parser.add_argument("--isolated", action="store_true", help="Run with GPT-SoVITS runtime Python")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.isolated:
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from bench_stream import isolated_server
        server = isolated_server(Path(__file__).resolve().parents[1] / "backend")
    else:
        server = nullcontext((args.url, os.getenv("MONETVOICE_AUTH_TOKEN", "")))
    with server as (url, token):
        results = benchmark(url, token, args.voices, args.runs, args.language)
    if args.output:
        args.output.write_text(json.dumps(results, ensure_ascii=False, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
