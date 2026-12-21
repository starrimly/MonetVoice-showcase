"""Replay a recorded gap and two continuation lines over loopback, writing digital silence only."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import secrets
import subprocess
import threading
import time

ROOT = Path(__file__).resolve().parents[1]
# First two costs/durations were measured in the 3.1 interrupted-playback investigation.
# The last two are synthetic continuation lines. For merged requests, charge each line
# its proportional decode time, but pay the simulated per-request overhead once.
LINES = (("太好了！", 3480, 1120), ("这份努力终于有了回报。", 2963, 1500),
         ("给自己放个小假吧。", 1200, 2100), ("今晚早点休息。", 950, 1550))


class Replay(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        if self.headers.get("X-Monet-Token") != self.server.token:
            self.send_error(401)
            return
        payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        body = b"{}"
        if self.path == "/api/v1/tts/stream":
            parts = [p for p in LINES if p[0] in payload["text"]]
            if not parts or "".join(p[0] for p in parts) != payload["text"]:
                self.send_error(400)
                return
            cost = parts[0][1] + sum(int(.5 * p[1]) for p in parts[1:])
            time.sleep(cost / 1000.)
            body = b"\x00\x20\x00\xe0" * (16 * sum(p[2] for p in parts))
        elif self.path != "/api/v1/voice/prepare":
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def main():
    exe = next(p for p in (ROOT / "LiveConversationCheck.exe",
                           ROOT / "build-release" / "LiveConversationCheck.exe") if p.is_file())
    with ThreadingHTTPServer(("127.0.0.1", 0), Replay) as server:
        server.token = secrets.token_hex(16)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            output = subprocess.check_output(
                [str(exe), "--local-playback", str(server.server_port)],
                env=dict(os.environ, MONETVOICE_CHECK_TOKEN=server.token), timeout=150)
        finally:
            server.shutdown()
            thread.join()
    rows = [json.loads(line) for line in output.splitlines()]
    print(json.dumps(rows))
    assert len(rows) == 4 and all(abs(row["audio_sec"]-6.27) < .001 for row in rows)
    assert all(row["underrun_ms"] > 1000 for row in rows if not row["adaptive"]), "Gap was not detected"


if __name__ == "__main__":
    main()
