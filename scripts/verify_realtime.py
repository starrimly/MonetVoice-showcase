"""P1–P4 hardware regression on an isolated, authenticated service. No microphone or internet."""
import argparse
import math
import statistics
from pathlib import Path
import json
import sys
import time
import uuid
from urllib.error import HTTPError
from urllib.request import urlopen

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent)]
from bench_stream import isolated_server, benchmark as benchmark_stream
from provider_benchmark import benchmark
from sdk.monetvoice import MonetVoice


def interrupt_many(client, count):
    # Stop after receiving the first sample while later clauses are still being synthesized.
    cancelled = []
    first_audio = []
    for i in range(count):
        rid = uuid.uuid4().hex
        start = time.perf_counter()
        with client._request("/tts/stream", {"character": "xishi", "request_id": rid, "seed": 42,
                "emotion": ["default", "开心", "温柔", "激动"][i % 4],
                "text": "今天终于见到你了，想和你分享一个好消息。还有好几句话等着说呢。"}) as resp:
            assert resp.headers["X-Request-Id"] == rid and resp.read(2)
            first_audio.append((time.perf_counter() - start) * 1000)
            ack = client.cancel_stream(rid)
            assert rid in ack["cancelled"], ack
        deadline = time.monotonic() + 10
        while client.health()["stats"]["active"] and time.monotonic() < deadline:
            time.sleep(.01)
        row = client._json("/diagnostics")["recent"][0]
        assert row["request_id"] == rid and row["status"] == "cancelled", row
        cancelled.append(row["cancel_ms"])
        if (i + 1) % 10 == 0:
            print("Interruptions", i + 1, "latest stop", cancelled[-1], flush=True)
    assert any(b"".join(client.stream("现在可以继续了。", "xishi")))
    for metric, series in (("first_pcm_ms", first_audio), ("cancel_ms", cancelled)):
        print(metric, "n", len(series), "median", round(statistics.median(series), 1),
              "p95", round(sorted(series)[math.ceil(len(series)*.95)-1], 1), "max", round(max(series), 1))


def verify(client, runs, interruptions):
    t = time.perf_counter
    health = client.health()
    print("Service", health["backend_version"], health["gpu_name"], health["versions"], health.get("acceleration"), flush=True)
    deadline = t() + 120
    while health["asr_mode"] == "loading" and t() < deadline:
        time.sleep(.3)
        health = client.health()
    assert health["asr_mode"] == "streaming", (health["asr_mode"], health["asr_error"])
    assert health["backend_version"] == "3.2.0"
    for path in ("/diagnostics", "/integrations/stats"):
        try:
            urlopen(client.base_url + path, timeout=5)
            raise AssertionError("Missing authentication")
        except HTTPError as err:
            assert err.code == 401
    roles = client.voices()
    svoice = next(v["key"] for v in roles if v["provider"] == "sapi" and "zh" in v["languages"])
    role = next(v for v in roles if v["key"] == "xishi")
    assert any(r["valid"] for r in role["references"])
    for key in [svoice, "xishi"]:
        client._json("/voice/switch", {"character": key})
        assert client.health()["current_character"] == key

    text = "今天见到你真好！今天辛苦了，早点休息吧。"
    pcm = b"".join(client.stream(text, "xishi"))
    assert pcm and any(pcm)
    pcm16 = b"".join(pcm[i:i + 2] for i in range(0, len(pcm), 4))
    # Let the recognizer see a new chunk every 100 ms, like the desktop client.
    started = t()
    def blocks():
        for pos in range(0, len(pcm16), 3200):
            end = min(pos + 3200, len(pcm16))
            time.sleep(max(0, started + end / 32000 - t()))
            yield pcm16[pos:end]
    first, last, partial = None, None, []
    for r in client.transcribe_stream(blocks()):
        if r["final"]:
            last = r
        elif r["text"]:
            if first is None:
                first = round(1000 * (t() - started), 1)
            partial.append(r["text"])
    tail = round(1000 * (t() - started - len(pcm16) / 32000), 1)
    print("Streaming ASR", dict(first_partial_ms=first, final_tail_ms=tail, updates=len(set(partial)), final=last), flush=True)
    assert partial and last and "今天" in last["text"] and "休息" in last["text"]
    probe = client.transcribe_stream([pcm16[:3200]])
    next(probe)
    probe.close()
    assert client.health()["asr_sessions"] == 0
    sid = uuid.uuid4().hex
    try:
        client._json(f"/asr/stream/{sid}?seq=2", pcm16[:3200], pcm=True)
        raise AssertionError("Out-of-order audio accepted")
    except HTTPError as err:
        assert err.code == 409

    # Interrupt a real GPU request, then exercise the next turn and the SDK job queue.
    rid = uuid.uuid4().hex
    stream = client.stream(text * 3, "xishi", request_id=rid)
    assert next(stream)
    start = t()
    stream.close()
    while client.health()["stats"]["active"] and t() - start < 10:
        time.sleep(.01)
    diagnostic = client._json("/diagnostics")
    stopped = next(item for item in diagnostic["recent"] if item["request_id"] == rid)
    assert stopped["status"] == "cancelled", stopped
    print("Cancel", stopped, flush=True)
    wav = client.synthesize("好的，换个话题吧。", "xishi")
    assert wav.startswith(b"RIFF") and len(wav) > 32000 and client.stats()["completed"] > 0
    print("SDK WAV", len(wav), flush=True)
    cast = client._json("/ebook/script", {"chapter_text": "春风拂面。小林说：“晚安。”",
        "character_map": {"小林": "xishi"}, "dialogue_voice": "ying", "narrator_voice": "ying"})
    print("Cast", cast, flush=True)
    assert "xishi" in json.dumps(cast)
    url = client.base_url.removesuffix("/api/v1")
    token = client._session_token()
    if runs:
        benchmark_stream(url, token, argparse.Namespace(runs=runs, voice="xishi",
            emotions="default,开心,温柔,激动", text="今天终于见到你了，想和你分享一个好消息。"))
        benchmark(url, token, ["xishi", svoice, "kokoro:3"], runs=min(4, runs))
        benchmark(url, token, ["kokoro:0"], runs=1, language="en")
    if interruptions:
        interrupt_many(client, interruptions)
    report = client._json("/diagnostics")
    assert all("text" not in r for r in report["recent"])
    print("Final stats", report["stats"], report.get("acceleration"), flush=True)
    if (HERE.parent / "build-release").is_dir():
        (HERE.parent / "build-release" / "diagnostics.json").write_text(json.dumps(report), encoding="utf-8")
    print("VERIFY_REALTIME_PASS", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runs", type=int, default=12)
    parser.add_argument("--interruptions", type=int, default=0)
    args = parser.parse_args()
    with isolated_server(HERE.parent / "backend") as (url, token):
        verify(MonetVoice(token, base_url=url), args.runs, args.interruptions)
