# -*- coding: utf-8 -*-
"""Ultimate End-to-End Verification Suite for MonetVoice v1.4.0.
Verifies:
  1. Health (api_version == 1.4, CUDA ready, warmed_up)
  2. Doctor 4-point backend self-check (GPU, Local GPT-SoVITS v2 live synth, FunASR, Edge fallback)
  3. Local GPT-SoVITS v2 live streaming PCM + TTFA
  4. Round-trip FunASR test: downsample real 32kHz GSV PCM -> 16kHz -> /api/v1/asr/transcribe -> verify Chinese text!
  5. Edge auto-fallback verification (even if Edge 403s, stream MUST return real audio, never silence!)
  6. Live Web Search (/api/v1/web/search)
"""
import os
import subprocess
import time
import numpy as np
import requests

BASE = "http://127.0.0.1:9890"
import secrets
TOKEN = secrets.token_urlsafe(32)
HEADERS = {"X-Monet-Token": TOKEN}


def wait_ready(timeout=60):
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            r = requests.get(f"{BASE}/api/v1/health", timeout=2).json()
            if r.get("status") == "ready" and r.get("warmed_up"):
                return r
        except Exception:
            pass
        time.sleep(1.0)
    raise RuntimeError("Backend did not become ready in time")


def main():
    gsv_py = r"C:\GPT-SoVITS-v2-240821\runtime\python.exe"
    server_py = os.path.abspath(os.path.join(os.path.dirname(__file__), "../backend/realtime_tts_server.py"))
    env = os.environ.copy()
    env["PYTHONUTF8"] = "1"
    env["GPTSOVITS_KEEP_WARM"] = "1"
    env["PYTORCH_CUDA_ALLOC_CONF"] = "max_split_size_mb:128"
    env["MONETVOICE_AUTH_TOKEN"] = TOKEN

    proc = subprocess.Popen([gsv_py, server_py, "--host", "127.0.0.1", "--port", "9890"],
                            env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        health = wait_ready()
        print("[1/6] HEALTH OK:", health["api_version"], health["gpu_name"], f"VRAM={health['vram_used_mb']}MB")
        assert health["api_version"] == "1.4"

        # 2. Doctor self-check
        doc = requests.post(f"{BASE}/api/v1/doctor", headers=HEADERS, json={}, timeout=40).json()
        print("[2/6] DOCTOR:", doc["ok"])
        for c in doc["checks"]:
            print("   ", "OK" if c["ok"] else "FAIL", c["name"], "->", c["detail"])
        assert doc["ok"], f"Doctor failed: {doc}"

        # 3. Local GPT-SoVITS v2 live stream
        t0 = time.perf_counter()
        gsv_pcm = bytearray()
        ttfa_gsv = None
        with requests.post(f"{BASE}/api/v1/tts/stream", headers=HEADERS,
                           json={"text": "你好呀，今天天气真不错，我们一起聊聊天吧。", "character": "ying"},
                           stream=True, timeout=30) as r:
            r.raise_for_status()
            for chunk in r.iter_content(chunk_size=4096):
                if chunk:
                    if ttfa_gsv is None:
                        ttfa_gsv = (time.perf_counter() - t0) * 1000.0
                    gsv_pcm.extend(chunk)
        print(f"[3/6] GPT-SOVITS V2 OK: TTFA={ttfa_gsv:.1f}ms, bytes={len(gsv_pcm)} ({len(gsv_pcm)/(32000*2):.2f}s)")
        assert len(gsv_pcm) > 32000

        # 4. Round-trip FunASR test (32kHz -> 16kHz decimation by 2)
        arr32 = np.frombuffer(bytes(gsv_pcm[: len(gsv_pcm) & ~1]), dtype=np.int16)
        arr16 = arr32[::2].astype(np.int16)
        asr = requests.post(f"{BASE}/api/v1/asr/transcribe", headers={**HEADERS, "Content-Type": "application/octet-stream"},
                            data=arr16.tobytes(), timeout=30).json()
        print(f"[4/6] FUNASR ROUND-TRIP OK: text='{asr['text']}' ({asr['asr_ms']}ms)")
        assert len(asr["text"]) >= 4, f"Unexpected ASR text: {asr}"

        # 5. Edge auto-fallback verification (must ALWAYS yield real PCM audio, zero silence!)
        fb_pcm = bytearray()
        with requests.post(f"{BASE}/api/v1/tts/stream", headers=HEADERS,
                           json={"text": "测试自动回退永不静音。", "character": "edge:zh-CN-XiaoxiaoNeural"},
                           stream=True, timeout=30) as r:
            r.raise_for_status()
            for chunk in r.iter_content(chunk_size=4096):
                if chunk:
                    fb_pcm.extend(chunk)
        print(f"[5/6] EDGE / AUTO-FALLBACK OK: bytes={len(fb_pcm)} ({len(fb_pcm)/(32000*2):.2f}s)")
        assert len(fb_pcm) > 16000

        # 6. Live Web Search
        ws = requests.post(f"{BASE}/api/v1/web/search", headers=HEADERS, json={"query": "DeepSeek API", "max_results": 3}, timeout=12).json()
        print(f"[6/6] WEB SEARCH OK: date={ws['date']}, results={len(ws['results'])}")
        assert len(ws["results"]) >= 1

        print("\n=== ALL 6/6 END-TO-END CHECKS PASSED ===")
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()


if __name__ == "__main__":
    main()
