import argparse
import json
import os
from pathlib import Path
import sys

import tempfile
import time
import urllib.error
import urllib.request

sys.path.insert(0, str(Path(__file__).resolve().parent))
from bench_stream import isolated_server

ROOT = Path(os.getenv("MONETVOICE_GSV_ROOT", r"C:\GPT-SoVITS-v2-240821"))
BACKEND = Path(__file__).resolve().parents[1] / "backend"
BASE = TOKEN = ""


def http_json(method, path, payload=None, auth=True, timeout=60):
    url = BASE + path
    headers = {"Content-Type": "application/json"}
    if auth:
        headers["X-Monet-Token"] = TOKEN
    data = json.dumps(payload).encode("utf-8") if payload is not None else None
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return resp.status, json.loads(resp.read().decode("utf-8"))


def http_raw(method, path, payload=None, auth=False, timeout=90):
    url = BASE + path
    headers = {}
    if payload is not None:
        headers["Content-Type"] = "application/json"
    if auth:
        headers["X-Monet-Token"] = TOKEN
    data = json.dumps(payload).encode("utf-8") if payload is not None else None
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return resp.status, resp.headers, resp.read()


def main(samples=None):
    global BASE, TOKEN
    results = {}
    t0 = time.time()
    with isolated_server(BACKEND, str(ROOT / "runtime" / "python.exe")) as (BASE, TOKEN):
        code, health = http_json("GET", "/api/v1/health", auth=False)
        assert health and health.get("status") == "ready" and health.get("api_version") == "2.0", f"Unexpected health: {health}"
        results["health"] = {
            "ok": True,
            "api_version": health.get("api_version"),
            "gpu": health.get("gpu_name"),
            "vram_mb": health.get("vram_used_mb"),
            "startup_s": round(time.time() - t0, 2),
            "startup_ms": health["startup_ms"],
        }
        assert not health["warmup_error"] and health["startup_ms"]["total"] > 0
        assert health["funasr_state"] == "deferred" and not health["startup_ms"]["funasr_load"]

        # 2. SillyTavern OpenAI-compatible endpoints (no auth, localhost + CORS check)
        code, models = http_json("GET", "/v1/models", auth=False)
        assert code == 200 and any(m.get("id") == "gpt-sovits-v2" for m in models.get("data", []))
        code, voices = http_json("GET", "/v1/audio/voices", auth=False)
        assert code == 200 and len(voices.get("voices", [])) >= 7

        t_tts = time.time()
        code, hdrs, wav = http_raw(
            "POST",
            "/v1/audio/speech",
            payload={
                "model": "gpt-sovits-v2",
                "input": "*轻轻一笑* 主人，欢迎回到酒馆，今天想听什么故事呢？",
                "voice": "示例角色-开心",
                "response_format": "wav",
            },
            auth=False,
            timeout=120,
        )
        tts_ms = int((time.time() - t_tts) * 1000)
        assert code == 200 and wav[:4] == b"RIFF" and len(wav) > 32000, f"Bad WAV: code={code}, len={len(wav)}"
        results["sillytavern_speech"] = {
            "ok": True,
            "voice": "示例角色-开心",
            "wav_bytes": len(wav),
            "latency_ms": tts_ms,
            "voices_count": len(voices.get("voices", [])),
        }

        # 3. E-Book multi-role parser + script splitter
        sample_novel = r"C:\GPT-SoVITS-v2-240821\_sample_novel.txt"
        tmp_path = None
        if not os.path.exists(sample_novel):
            fd, tmp_path = tempfile.mkstemp(suffix=".txt", text=True)
            with os.fdopen(fd, "w", encoding="utf-8") as f:
                f.write("第一章 樱花下的约定\n\n春风拂过湖面。\n「好久不见啦！」示例角色笑着挥了挥手。\n「嗯，真开心能再次见到你。」旅人温柔地回答。\n")
            sample_novel = tmp_path

        code, ebook = http_json("POST", "/api/v1/ebook/parse", payload={"file_path": sample_novel}, auth=True)
        assert code == 200 and len(ebook.get("chapters", [])) >= 1, f"Bad ebook: {ebook}"
        ch0_text = ebook["chapters"][0].get("text", "")
        code, script = http_json(
            "POST",
            "/api/v1/ebook/script",
            payload={"chapter_text": ch0_text[:600], "narrator_voice": "xishi", "dialogue_voice": "ying"},
            auth=True,
        )
        assert code == 200 and len(script.get("segments", [])) >= 1
        results["ebook_workshop"] = {
            "ok": True,
            "title": ebook.get("title"),
            "chapters": len(ebook.get("chapters", [])),
            "ch0_segments": len(script.get("segments", [])),
        }
        if tmp_path and os.path.exists(tmp_path):
            os.remove(tmp_path)

        # 4. Voice Notification Center webhook + poll
        code, n_post = http_json(
            "POST",
            "/api/v1/notify/speak",
            payload={"title": "构建完成", "message": "MonetVoice v2.0 编译通过啦", "character": "xishi", "emotion": "开心"},
            auth=False,
        )
        assert code == 200 and n_post.get("ok")
        code, n_poll = http_json("GET", "/api/v1/notify/poll", auth=True)
        assert code == 200 and len(n_poll.get("items", [])) >= 1
        results["notify_center"] = {
            "ok": True,
            "polled_title": n_poll["items"][0].get("title"),
            "polled_character": n_poll["items"][0].get("character"),
        }

        # 5. Kindle KPW6 Companion Web Player
        code, hdrs, html_bytes = http_raw("GET", "/companion", auth=False)
        html_text = html_bytes.decode("utf-8", errors="ignore")
        assert code == 200 and "Kindle KPW6" in html_text
        results["kpw6_companion"] = {"ok": True, "html_bytes": len(html_bytes)}

        # 6. Realtime Streaming TTS (/api/v1/tts/stream) TTFA & PCM verification
        t_stream = time.time()
        stream_req = urllib.request.Request(
            BASE + "/api/v1/tts/stream",
            data=json.dumps({
                "text": "你好呀，实时流式语音与本地模型联调测试通过啦！",
                "character": "xishi",
                "emotion": "开心",
                "first_chunk_chars": 10,
                "preempt": True,
            }).encode("utf-8"),
            headers={"Content-Type": "application/json", "X-Monet-Token": TOKEN},
            method="POST",
        )
        ttfa_ms = None
        pcm_total = 0
        with urllib.request.urlopen(stream_req, timeout=90) as resp:
            assert resp.status == 200
            while True:
                chunk = resp.read(4096)
                if not chunk:
                    break
                if ttfa_ms is None:
                    ttfa_ms = int((time.time() - t_stream) * 1000)
                pcm_total += len(chunk)
        assert ttfa_ms is not None and pcm_total > 16000, f"Bad stream PCM: ttfa={ttfa_ms}, bytes={pcm_total}"
        results["realtime_tts_stream"] = {
            "ok": True,
            "ttfa_ms": ttfa_ms,
            "pcm_bytes": pcm_total,
            "audio_sec": round(pcm_total / (32000.0 * 2.0), 2),
        }

        # 7. Doctor 5-point self-check (including Ollama probe)
        code, doc = http_json("POST", "/api/v1/doctor", payload={"auto_fix": False}, auth=True)
        checks = doc.get("checks", [])
        assert code == 200 and doc.get("ok") is True and len(checks) >= 5, f"Unexpected doctor: {doc}"
        results["doctor"] = {
            "ok": doc.get("ok"),
            "checks_count": len(checks),
            "checks": [{ "name": c.get("name"), "ok": c.get("ok"), "detail": c.get("detail") } for c in checks],
        }

        # 8. Voice delete endpoint guardrails (non-destructive)
        guard_ok = False
        try:
            http_json("POST", "/api/v1/voice/delete", payload={"key": "edge:zh-CN-XiaoxiaoNeural"}, auth=True)
        except urllib.error.HTTPError as e:
            guard_ok = (e.code == 400)
        assert guard_ok, "Expected HTTP 400 when attempting to delete built-in Edge voice"
        notfound_ok = False
        try:
            http_json("POST", "/api/v1/voice/delete", payload={"key": "__nonexistent_v22__"}, auth=True)
        except urllib.error.HTTPError as e:
            notfound_ok = (e.code == 404)
        assert notfound_ok, "Expected HTTP 404 for unknown voice key"
        results["voice_delete_api"] = {"ok": True, "edge_guard_400": True, "unknown_404": True}

        # 9. Edit only the temporary copy of voice_config.json and verify the advertised capabilities.
        _, catalog = http_json("GET", "/api/v1/voices")
        voice = next(c for c in catalog["characters"] if c["key"] == "xishi")
        binding = {"character": "xishi", "emotion": "平静", "ref_wav": voice["default_ref_wav"],
                   "ref_text": voice["default_ref_text"], "prompt_lang": "zh"}
        try:
            http_json("POST", "/api/v1/voice/reference", binding, auth=False)
            raise AssertionError("Unauthenticated reference change")
        except urllib.error.HTTPError as exc:
            assert exc.code == 401
        assert http_json("POST", "/api/v1/voice/reference", binding)[1]["ok"]
        _, catalog = http_json("GET", "/api/v1/voices")
        assert "平静" in next(c for c in catalog["characters"] if c["key"] == "xishi")["emotions"]
        results["reference_binding"] = {"ok": True}

        # 10. A cancelled POST arriving late cannot stop a new turn. Verify an active cancel too.
        path = "/api/v1/tts/stream"
        req = {"character": "xishi", "text": "[开心]今天见到你真好！[温柔]今天辛苦了，早点休息。", "request_id": "late"}
        http_json("POST", "/api/v1/tts/cancel", {"request_id": "late"})
        assert http_raw("POST", path, req, auth=True)[0] == 204
        req["request_id"] = "active"
        started = urllib.request.Request(BASE + path, data=json.dumps(req).encode(),
                         headers={"Content-Type": "application/json", "X-Monet-Token": TOKEN})
        with urllib.request.urlopen(started, timeout=90) as stream:
            assert stream.headers["X-Request-Id"] == "active" and stream.read(2)
            t_cancel = time.perf_counter()
            _, ack = http_json("POST", "/api/v1/tts/cancel", {"request_id": "active"})
            ack_ms = round((time.perf_counter() - t_cancel) * 1000, 1)
            assert ack["cancelled"] == ["active"]
        req["request_id"] = "next"
        status, headers, pcm = http_raw("POST", path, req, auth=True)
        assert status == 200 and headers["X-Request-Id"] == "next" and len(pcm) % 2 == 0 and any(pcm)
        results["interrupt_and_resume"] = {"ok": True, "cancel_ack_ms": ack_ms}

        # 11. Use synthesized PCM only. This never opens a microphone.
        silent = urllib.request.Request(BASE + "/api/v1/asr/transcribe", data=bytes(6400),
                         headers={"Content-Type": "application/octet-stream", "X-Monet-Token": TOKEN})
        with urllib.request.urlopen(silent, timeout=15) as response:
            assert json.load(response)["text"] == ""
        _, passive = http_json("GET", "/api/v1/health")
        assert passive["funasr_state"] == "deferred" and not passive["startup_ms"]["funasr_load"]
        pcm16 = b"".join(pcm[i:i+2] for i in range(0, len(pcm), 4))
        if passive["asr_mode"] == "streaming":
            retry = urllib.request.Request(BASE + "/api/v1/asr/transcribe?recover_stream=true", data=pcm16,
                        headers={"Content-Type": "application/octet-stream", "X-Monet-Token": TOKEN})
            with urllib.request.urlopen(retry, timeout=45) as response:
                replay = json.load(response)
            assert replay["recovered"] and replay["text"] and replay["final"]
            _, after_replay = http_json("GET", "/api/v1/health")
            assert after_replay["funasr_state"] == "deferred" and not after_replay["asr_sessions"]
            results["replay_asr_ms"] = replay["asr_ms"]
        asr_req = urllib.request.Request(BASE + "/api/v1/asr/transcribe", data=pcm16,
                         headers={"Content-Type": "application/octet-stream", "X-Monet-Token": TOKEN})
        with urllib.request.urlopen(asr_req, timeout=90) as response:
            asr = json.load(response)
        assert asr["text"] and "开心" not in asr["text"] and "温柔" not in asr["text"], asr
        results["speech_roundtrip"] = asr
        _, loaded = http_json("GET", "/api/v1/health")
        assert loaded["funasr_state"] == "ready" and loaded["startup_ms"]["funasr_load"] > 0
        results["funasr_load_ms"] = loaded["startup_ms"]["funasr_load"]
        # 12. Exercise the real background encoder inside the temporary test library.
        for fmt in ("mp3", "m4b", "wav"):
            _, job = http_json("POST", "/api/v1/ebook/export", {
                "book_title": "合成测试", "narrator_voice": "xishi", "dialogue_voice": "xishi",
                "chapters": [{"title": "重逢", "text": "“今天见到你真好。”"}], "out_format": fmt})
            deadline = time.monotonic() + 60
            while job["status"] == "running" and time.monotonic() < deadline:
                time.sleep(.2)
                _, job = http_json("GET", "/api/v1/ebook/jobs/" + job["job_id"])
            assert job["status"] == "done" and len(job["files"]) == 1, job
            data = Path(job["files"][0]).read_bytes()
            assert len(data) > 4096
            assert {"mp3": data.startswith(b"ID3") or data[0] == 255,
                    "m4b": data[4:8] == b"ftyp", "wav": data[:4] == b"RIFF"}[fmt]
            results["export_" + fmt] = {"ok": True, "bytes": len(data)}
        # Two different GPU voices, a foreground interleave, and an identical export.
        payload = {"book_title": "双角色验证", "narrator_voice": "xishi", "dialogue_voice": "xishi",
                   "character_map": {"小林": "ying"}, "out_format": "wav",
                   "chapters": [{"title": "道别", "text": "夜深了。小林说：“明天再见。”"}]}
        for expected in (0, 1):
            _, job = http_json("POST", "/api/v1/ebook/export", payload)
            if not expected:
                _, _, reply = http_raw("POST", path, {"character": "xishi", "text": "晚上好。", "preempt": True}, auth=True)
                assert any(reply)
            deadline = time.monotonic() + 120
            while job["status"] == "running" and time.monotonic() < deadline:
                time.sleep(.2)
                _, job = http_json("GET", "/api/v1/ebook/jobs/" + job["job_id"])
            assert job["status"] == "done" and job["reused_chapters"] == expected, job
        _, diag = http_json("GET", "/api/v1/diagnostics")
        last_books = [r for r in diag["recent"] if r["request_id"].startswith("ab_")]
        assert {r["character"] for r in last_books[:2]} == {"xishi", "ying"}, last_books
        results["cast_resume"] = {"ok": True, "roles": 2, "reused": job["reused_chapters"]}
        if samples is not None:
            from verify_languages import check, MonetVoice
            check(MonetVoice(TOKEN, base_url=BASE), "xishi", samples)
        print("VERIFY_V2_PASS")
        print(json.dumps(results, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Local API, audio, and export regression")
    parser.add_argument("--samples", type=Path, help="Also verify and save multilingual WAV files here")
    main(parser.parse_args().samples)
