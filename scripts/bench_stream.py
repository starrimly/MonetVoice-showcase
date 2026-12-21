"""Benchmark HTTP PCM on an existing backend or an isolated local GPT-SoVITS process."""
import argparse
from contextlib import contextmanager
import json
import math
import os
from pathlib import Path
import secrets
import socket
import statistics
import subprocess
import sys
import tempfile
import time
from urllib.request import Request, urlopen


TEXT = "你好呀，今天天气真不错，这个实时流式语音的响应速度非常快，几乎不用等待就能直接自然开口说话了呢！"


def benchmark(url, token, args):
    def get(path):
        with urlopen(url + path, timeout=3) as response:
            return json.load(response)

    h = get("/api/v1/health")
    print("GPU", h["gpu_name"], "warm", h["warmed_up"], "VRAM (MiB)", h["vram_used_mb"])
    results = []
    emotions = args.emotions.split(",")
    for i in range(args.runs):
        body = dict(text=args.text, character=args.voice, emotion=emotions[i % len(emotions)],
                    first_chunk_chars=12, next_chunk_chars=34, seed=42, preempt=False)
        req = Request(url + "/api/v1/tts/stream", json.dumps(body).encode(),
                      {"Content-Type": "application/json", "X-Monet-Token": token})
        start = time.perf_counter()
        with urlopen(req, timeout=90) as response:
            assert response.headers.get("X-Sample-Rate") == "32000"
            pcm = response.read(2)
            first = (time.perf_counter() - start) * 1000
            pcm += response.read()
        elapsed = time.perf_counter() - start
        if not any(pcm) or len(pcm) % 2:
            raise RuntimeError("Expected non-silent complete 16-bit PCM")
        duration = len(pcm) / 64000
        rtf = elapsed / duration
        results.append((first, rtf))
        print(f"{i+1:2d} {body['emotion']:8} TTFA {first:.1f} ms | audio {duration:.2f} s | RTF {rtf:.3f}", flush=True)
    times, rtfs = zip(*results)
    h = get("/api/v1/health")
    print(f"n={len(times)} TTFA median {statistics.median(times):.1f} ms "
          f"p95 {sorted(times)[math.ceil(.95 * len(times)) - 1]:.1f} ms | RTF median {statistics.median(rtfs):.3f}")
    print("VRAM (MiB)", h["vram_used_mb"], "stats", h["stats"])


@contextmanager
def isolated_server(backend, python=sys.executable, *, on_start=None):
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    token = secrets.token_hex(16)
    env = dict(os.environ, MONETVOICE_AUTH_TOKEN=token, PYTHONUTF8="1", PYTORCH_CUDA_ALLOC_CONF="max_split_size_mb:128",
               HF_HUB_OFFLINE="1", TRANSFORMERS_OFFLINE="1", HF_HUB_DISABLE_TELEMETRY="1",
               MODELSCOPE_OFFLINE="1", NO_PROXY="127.0.0.1,localhost,::1")
    url = f"http://127.0.0.1:{port}"
    # GPT-SoVITS saves the last loaded weights into YAML even during initialization.
    bootstrap = """
import sys, os, shutil
def local_only(event, args):
    if event in ("socket.connect", "socket.getaddrinfo"):
        addr = args[1] if event == "socket.connect" else args[0]
        host = addr[0] if isinstance(addr, tuple) else addr
        if host not in ("127.0.0.1", "::1", "localhost", None):
            raise OSError("Only loopback connections are permitted in speech verification")
sys.addaudithook(local_only)
sys.path.insert(0, sys.argv[1])
import realtime_tts_server as srv
srv.TTS_YAML_PATH = shutil.copy2(srv.TTS_YAML_PATH, sys.argv[2])
srv.VOICE_CONFIG_PATH = shutil.copy2(srv.VOICE_CONFIG_PATH, sys.argv[2])
srv.audiobook_engine.AUDIOBOOK_OUT_ROOT = os.path.join(sys.argv[2], "books")
sys.argv = [sys.argv[0], "--port", sys.argv[3]]
srv.main()
"""
    with tempfile.TemporaryDirectory() as tmp, tempfile.TemporaryFile() as log:
        proc = subprocess.Popen([python, "-u", "-c", bootstrap, str(backend.resolve()), tmp, str(port)],
                                env=env, stdout=log, stderr=subprocess.STDOUT)
        try:
            if on_start:
                on_start(proc.pid)
            deadline = time.monotonic() + 300
            while time.monotonic() < deadline and proc.poll() is None:
                try:
                    with urlopen(url + "/api/v1/health", timeout=2) as response:
                        ready = json.load(response)["warmed_up"]
                except OSError:
                    ready = False
                if ready:
                    yield url, token
                    return
                time.sleep(.4)
            raise RuntimeError("Backend did not finish warmup")
        except Exception:
            log.seek(0)
            # Upstream inference also prints prompt transcripts. Keep them out of reports.
            lines = log.read().decode("utf-8", "replace").splitlines()
            for line in [x for x in lines if x.startswith(("[ASR]", "[MonetVoice]", "ERROR:",
                         "ImportError:", "TypeError:", "RuntimeError:", "AttributeError:", "NameError:"))][-12:]:
                print(line[:250], file=sys.stderr)
            raise
        finally:
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=15)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--runs", type=int, default=1)
    parser.add_argument("--voice")
    parser.add_argument("--text", default=TEXT)
    parser.add_argument("--emotions", default="default")
    parser.add_argument("--isolated", action="store_true", help="Run with the GPT-SoVITS runtime Python")
    parser.add_argument("--backend", type=Path, default=Path(__file__).resolve().parents[1] / "backend")
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")
    if args.isolated:
        with isolated_server(args.backend) as (url, token):
            benchmark(url, token, args)
    else:
        benchmark("http://127.0.0.1:9890", os.getenv("MONETVOICE_AUTH_TOKEN", ""), args)
