"""Local, process-cold startup benchmark with no inference API or external access."""
import argparse
import json
from pathlib import Path
import sys
import time

import psutil

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent)]
from bench_stream import isolated_server
from sdk.monetvoice import MonetVoice


def measure(backend, settle, resume):
    started = time.perf_counter()
    ids = []
    with isolated_server(backend.resolve(), on_start=ids.append) as (url, token):
        proc = psutil.Process(ids[0])
        client = MonetVoice(token, base_url=url)
        while True:
            status = client.health()
            if status["asr_mode"] != "loading":
                break
            if time.perf_counter() - started >= 240:
                raise RuntimeError("ASR load timeout")
            time.sleep(.1)
        assert status["asr_mode"] == "streaming" and status["warmed_up"]
        ready = time.perf_counter() - started
        proc.cpu_percent()
        time.sleep(settle)
        cpu = proc.cpu_percent()
        mem = proc.memory_info()
        info = client.health()
        wake = {}
        if resume:
            assert info["keep_warm_mode"] == "adaptive" and not info["keep_warm"]
            before = time.perf_counter()
            response = client.stream("我还在听。", "xishi")
            first = next(response)
            ttfa = round(1000 * (time.perf_counter() - before), 1)
            assert any(first + b"".join(response))
            time.sleep(.5)
            assert client.health()["keep_warm"]
            wake = dict(wake_first_ms=ttfa, wake_ok=True)
        print(json.dumps(dict(backend=backend.parent.name, ready_s=round(ready, 2), idle_s=settle,
              rss_mib=round(mem.rss / 2**20), peak_rss_mib=round(mem.peak_wset / 2**20),
              private_mib=round(mem.private / 2**20), gpu_allocated_mib=info["vram_used_mb"],
              cpu_core_pct=cpu, threads=proc.num_threads(), keep_warm=info["keep_warm"],
              funasr=info.get("funasr_state", "legacy"), startup_ms=info.get("startup_ms", {}), **wake)), flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--backend", type=Path, default=HERE.parent / "backend")
    parser.add_argument("--settle", type=int, default=15)
    parser.add_argument("--runs", type=int, default=1)
    parser.add_argument("--resume", action="store_true", help="Check idle GPU park and first real local TTS after wake")
    args = parser.parse_args()
    for _ in range(args.runs):
        measure(args.backend, max(50 if args.resume else 1, args.settle), args.resume)
