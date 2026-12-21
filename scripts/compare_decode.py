"""Paired local GPU benchmark. Alternate the two decoders within one isolated process."""
import argparse
import contextlib
import io
import json
import math
from pathlib import Path
import shutil
import statistics
import sys
import tempfile
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "backend"))
import realtime_tts_server as server


def run(pairs, temp):
    server.TTS_YAML_PATH = shutil.copy2(server.TTS_YAML_PATH, temp)
    server.VOICE_CONFIG_PATH = shutil.copy2(server.VOICE_CONFIG_PATH, temp)
    engine = server.engine
    engine.init_pipeline()
    start = time.monotonic()
    while not engine.warmed_up and time.monotonic() - start < 180:
        time.sleep(.1)
    engine.switch_character("xishi")
    model = engine.tts.t2s_model.model
    wrapper = model.t2s_transformer
    if not isinstance(wrapper, server.gsv_accel.DecodeGraph):
        raise RuntimeError("This model does not support replay")
    results = {"native": [], "graph": []}
    def measure(key, i):
        model.t2s_transformer = wrapper if key == "graph" else wrapper.decoder
        req = server.StreamTTSRequest(character="xishi", text="今天终于见到你了，想和你分享一个好消息。",
            emotion=["default", "开心", "温柔", "激动"][i % 4], seed=42, first_chunk_chars=12)
        output = io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
            t0 = time.perf_counter()
            chunks = engine.stream_pcm(req, uuid.uuid4().hex)
            head = next(chunks)
            ttfa = 1000 * (time.perf_counter() - t0)
            pcm = head + b"".join(chunks)
            elapsed = time.perf_counter() - t0
        assert len(pcm) % 2 == 0 and any(pcm)
        return dict(ttfa_ms=round(ttfa, 1), rtf=round(elapsed / (len(pcm) / 64000), 3),
                    duration=round(len(pcm) / 64000, 2))
    for i in range(4):
        measure("graph", i)
    measure("native", 0)
    assert wrapper.steps and not wrapper.failure, wrapper.failure
    for i in range(pairs):
        for k in (("native", "graph") if (i % 2 == 0) != bool((i // 4) % 2) else ("graph", "native")):
            results[k].append(measure(k, i))
        print(i + 1, results["native"][-1], results["graph"][-1], flush=True)
    for key, items in results.items():
        def series(field):
            return sorted(item[field] for item in items)
        print("PAIRED", key, json.dumps(dict(n=len(items), median=statistics.median(series("ttfa_ms")),
              p95=series("ttfa_ms")[math.ceil(.95 * len(items)) - 1], rtf=statistics.median(series("rtf")))))
    print("CUDA Graph steps", wrapper.steps, "first relative error", wrapper.error_ratio)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pairs", type=int, default=12)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        run(args.pairs, temp)
