"""Local-only GPT-SoVITS and real silent output. Optionally add bounded low-priority CPU work."""
import argparse
import json
import os
from pathlib import Path
import statistics
import subprocess
import sys
import time
from urllib.parse import urlsplit

import psutil

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path[:0] = [str(HERE), str(ROOT)]
from bench_stream import isolated_server
from sdk.monetvoice import MonetVoice


def run(args):
    exe = next(p for p in (ROOT / "LiveConversationCheck.exe",
                           ROOT / "build-release" / "LiveConversationCheck.exe") if p.is_file())
    with isolated_server(ROOT / "backend") as (url, token):
        client = MonetVoice(token, base_url=url)
        # Warm both references so the first case doesn't also pay for encoder initialization.
        for emotion in ("开心", "温柔"):
            with client._request("/tts/stream", dict(text="早上好。", character="xishi", emotion=emotion,
                                 seed=42, presegmented=True)) as response:
                assert any(response.read())
        tasks = []
        runner = None
        try:
            for _ in range(args.workers):
                tasks.append(subprocess.Popen(
                    [sys.executable, "-c", "import time\nend=time.monotonic()+75\nwhile time.monotonic()<end: sum(range(30000))"],
                    creationflags=subprocess.BELOW_NORMAL_PRIORITY_CLASS | subprocess.CREATE_NO_WINDOW))
            psutil.cpu_percent()
            runner = subprocess.Popen([str(exe), "--local-playback", str(urlsplit(url).port)],
                                      env=dict(os.environ, MONETVOICE_CHECK_TOKEN=token), stdout=subprocess.PIPE)
            started = time.monotonic()
            samples = []
            while runner.poll() is None:
                samples.append(psutil.cpu_percent(interval=.25))
                if time.monotonic() - started > 150:
                    raise TimeoutError("Local playback test stalled")
            rows = [json.loads(line) for line in runner.stdout.read().splitlines()]
            if runner.returncode or len(rows) != 4:
                raise RuntimeError("Incomplete local playback check")
        finally:
            for task in tasks + ([runner] if runner else []):
                if task.poll() is None:
                    task.terminate()
                task.wait(timeout=10)
        health = client.health()
        output = dict(workers=args.workers, seconds=round(time.monotonic()-started,2),
                      cpu_median=statistics.median(samples), cpu_min=min(samples), cpu_max=max(samples),
                      style_hits=health["stats"]["style_hits"], cases=rows)
        print(json.dumps(output, ensure_ascii=False), flush=True)
        if args.output:
            args.output.write_text(json.dumps(output, ensure_ascii=False, indent=2),encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--workers", type=int, choices=range(min(8,(os.cpu_count() or 1)//2)+1), default=0)
    parser.add_argument("--output", type=Path)
    run(parser.parse_args())
