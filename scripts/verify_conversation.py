"""Measure real Qt speech turns. Only explicit --use-opencode-go sends synthetic transcripts."""
import argparse
import json
import math
import os
from pathlib import Path
import statistics
import subprocess
import sys
import tempfile
from urllib.parse import urlsplit

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path[:0] = [str(HERE), str(ROOT)]
from bench_stream import isolated_server
from sdk.monetvoice import MonetVoice

PLANS = {
    "probe": ["complete"],
    "compare": ["complete"] * 4,
    "live": ["complete", "complete", "llm", "tts", "playing", "complete", "playing", "complete"],
    "barge": ["llm", "tts", "playing", "complete"],
    "repeat": ["complete", "complete", "complete"],
}
TEXT = ["我今天考试通过了。", "今天上班好累呀。"]


def stimulus(client, text):
    # Use the same local voice for all speakers. No microphone and no external speech API.
    with client._request("/tts/stream", dict(character="xishi", provider="gsv", language="zh",
                         text=text, seed=42, preempt=False, presegmented=True)) as response:
        assert response.headers["X-Speech-Provider"] == "gsv"
        pcm = np.frombuffer(response.read(), "<i2")
    data = np.rint(pcm[:len(pcm)//320*320].reshape(-1, 2).astype(np.float32).mean(1)).astype("<i2")
    frames = data.reshape(-1, 160)
    rms = np.sqrt(np.mean((frames.astype(np.float32) / 32768.) ** 2, axis=1))
    voiced = np.flatnonzero(rms >= .019)
    assert len(voiced) > 20 and np.diff(voiced).max() < 46, "stimulus must be one utterance"
    start = next(i for i in voiced if i + 1 in voiced)
    return frames[start:voiced[-1]+1].tobytes()


def run(args):
    plan = PLANS[args.plan]
    exe = (args.exe or next((p for p in [ROOT / "LiveConversationCheck.exe",
             ROOT / "build-release" / "LiveConversationCheck.exe"] if p.is_file()), None))
    if not exe or not exe.is_file():
        raise SystemExit("Build LiveConversationCheck first")
    with tempfile.TemporaryDirectory() as temp, isolated_server(ROOT / "backend") as (url, token):
        client = MonetVoice(token, base_url=url)
        health = client.health()
        assert health["asr_mode"] == "streaming" and not health.get("warmup_error")
        print("Startup", health.get("startup_ms"), health.get("funasr_state"), flush=True)
        files = []
        for i, text in enumerate(TEXT[:len(plan)]):
            path = Path(temp) / f"voice{i}.pcm"
            path.write_bytes(stimulus(client, text))
            files.append(str(path))
        env = dict(os.environ, MONETVOICE_CHECK_TOKEN=token, MONETVOICE_COMPARE="1" if args.plan == "compare" else "0")
        command = [str(exe.resolve()), "--use-opencode-go", str(urlsplit(url).port), ",".join(plan), *files]
        result = subprocess.run(command, env=env, stdout=subprocess.PIPE, timeout=100 * len(plan) + 30)
        rows = []
        topics = []
        info = {}
        for line in result.stdout.splitlines():
            item = json.loads(line)
            print(json.dumps(item, ensure_ascii=False), flush=True)
            if "phase" in item:
                rows.append(item)
            if "topic_ok" in item:
                topics.append(item["topic_ok"])
            if "model" in item:
                info = item
        if result.returncode:
            raise SystemExit("Live check did not finish. See the last recorded step.")
        assert [row["phase"] for row in rows] == plan
        diag = client._json("/diagnostics")
        completed = [r for r in rows if r["phase"] == "complete"]
        for row in rows:
            tagged = [r for r in diag["recent"] if r["turn_id"] == row["turn_id"]]
            assert all(r["provider"] == "gsv" and not r["fallback"] for r in tagged)
            if row["phase"] == "llm":
                assert not tagged
            if row["phase"] == "tts":
                assert tagged and any(r["status"] == "cancelled" for r in tagged), tagged
            if row["phase"] in ("complete", "playing"):
                assert any(r["audio_sec"] > 0 and r["status"] == "completed" for r in tagged)
            row["tts"] = [{k: r[k] for k in ("status", "ttfa_ms", "cancel_ms", "emotion", "audio_sec")}
                          for r in reversed(tagged)]
        assert any(r["emotion"] != "default" for row in completed for r in row["tts"]), "missing emotion"
        summary = {}
        for key in ("partial_ms", "asr_ms", "llm_first_ms", "llm_setup_ms", "llm_wait_ms", "llm_body_ms",
                    "clause_audio_ms", "audio_write_ms", "underrun_ms", "first_token_ms", "first_clause_ms", "first_audio_ms",
                    "playback_ms", "stop_to_write_ms", "barge_ms"):
            values = sorted(r[key] for r in (rows if key == "barge_ms" else completed) if key in r)
            if values:
                summary[key] = {"n":len(values), "median":statistics.median(values),
                                "p95":values[math.ceil(.95 * len(values))-1], "max":max(values)}
        report = dict(turns=rows, summary=summary, startup_ms=health.get("startup_ms"),
                      backend_version=health.get("backend_version"), style_hits=diag["stats"].get("style_hits", 0),
                      model=info.get("model"), device=info.get("output"), topic_matches=sum(topics),
                      references_prepared=diag["stats"].get("references_prepared", 0),
                      funasr_state=diag.get("funasr_state"), provider="opencode_go",
                      output="digital silence", input="synthetic 16 kHz mono PCM")
        if args.output:
            args.output.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")
        print("SUMMARY", json.dumps(summary), flush=True)
        print("LIVE_CONVERSATION_PASS", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--use-opencode-go", action="store_true", required=True,
                        help="Allow short API calls via the currently selected OpenCode Go account")
    parser.add_argument("--exe", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--plan", choices=PLANS, default="probe")
    run(parser.parse_args())
