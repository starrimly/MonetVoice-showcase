"""Compare deterministic short-utterance GPU synthesis in two isolated local servers."""
import hashlib
import json
import os
from pathlib import Path
import statistics
import sys
import time

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent)]
from bench_stream import isolated_server
from sdk.monetvoice import MonetVoice


def measure(enabled):
    os.environ["MONETVOICE_GSV_STYLE_CACHE"] = str(int(enabled))
    recordings, times = [], []
    with isolated_server(Path(__file__).resolve().parents[1] / "backend") as (url, token):
        client = MonetVoice(token, base_url=url)
        for i in range(8):
            mood = ("温柔", "开心")[i % 2]
            req = dict(text=("今天辛苦啦。" if i % 2 == 0 else "太棒了，恭喜你！"), character="xishi",
                       emotion=mood, language="zh", seed=42, presegmented=True, preempt=False)
            start = time.perf_counter()
            with client._request("/tts/stream", req) as response:
                pcm = response.read()
            assert len(pcm) % 2 == 0 and any(pcm)
            elapsed = round(1000 * (time.perf_counter() - start), 2)
            recordings.append(hashlib.sha256(pcm).hexdigest())
            if i >= 2:
                times.append(elapsed)
        stats = client.health()["stats"]
        print(json.dumps(dict(enabled=enabled, hits=stats["style_hits"], misses=stats["style_misses"],
                              ms=times, median_ms=statistics.median(times))), flush=True)
        assert bool(stats["style_hits"]) == enabled
    return recordings


if __name__ == "__main__":
    off = measure(False)
    on = measure(True)
    print("Identical PCM",sum(a == b for a, b in zip(off, on)), "/", len(off))
    if on != off:
        raise RuntimeError("Fixed-seed PCM differs between processes. Inspect repeatability.")
