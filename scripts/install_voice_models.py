"""Install optional CPU speech models locally. No modifications to the GPT-SoVITS runtime."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
from tempfile import TemporaryDirectory

import requests

MODELS = {
    "asr": ("sherpa-onnx-streaming-zipformer-zh-int8-2025-06-30",
            "5a2832047ea1f97dd0dc595b816c230c4bafad65cfc0341fa57517cadc50afd0"),
    "tts": ("kokoro-int8-multi-lang-v1_1",
            "259c9c8bc906d6078e4e0570421885dabb68b539c2f970fcbb890a58eeaf3e9c"),
}
ROOT = Path(os.environ.get("MONETVOICE_MODELS_ROOT", Path(__file__).resolve().parents[1] / "models"))
GSV = Path(os.environ.get("MONETVOICE_GSV_ROOT", r"C:\GPT-SoVITS-v2-240821"))


def download(url, destination, digest):
    # Short, retryable ranges keep the installer usable on networks with stalled long transfers.
    with requests.get(url, headers={"Range": "bytes=0-0"}, stream=True, timeout=(12, 20)) as probe:
        probe.raise_for_status()
        if probe.status_code == 200:
            with destination.open("wb") as out:
                for chunk in probe.iter_content(1024*1024):
                    out.write(chunk)
            total = 0
        else:
            total = int(probe.headers["Content-Range"].rsplit("/", 1)[1])
    if total:
        step = 2 * 1024 * 1024
        def get(pos):
            end = min(pos + step, total) - 1
            for attempt in range(5):
                try:
                    with requests.get(url, headers={"Range": f"bytes={pos}-{end}"}, timeout=(10, 35)) as response:
                        response.raise_for_status()
                        if (response.headers.get("Content-Range") != f"bytes {pos}-{end}/{total}"
                                or len(response.content) != end - pos + 1):
                            raise ValueError(f"Incomplete range {pos}-{end}")
                        part = destination.parent / str(pos)
                        part.write_bytes(response.content)
                        return part
                except (ValueError, requests.RequestException):
                    if attempt == 4:
                        raise
        with ThreadPoolExecutor(4) as pool, destination.open("wb") as out:
            for part in pool.map(get, range(0, total, step)):
                out.write(part.read_bytes())
                part.unlink()
    with destination.open("rb") as data:
        checksum = sha256()
        for chunk in iter(lambda: data.read(1024*1024), b""):
            checksum.update(chunk)
        if checksum.hexdigest() != digest:
            raise ValueError("Model download checksum mismatch")


def fetch(kind):
    name, digest = MODELS[kind]
    target = ROOT / name
    if target.exists():
        print("Already exists:", target)
        return
    url = f"https://github.com/k2-fsa/sherpa-onnx/releases/download/{kind}-models/{name}.tar.bz2"
    with TemporaryDirectory(dir=ROOT) as tmp:
        archive = Path(tmp) / "model.tar.bz2"
        download(url, archive, digest)
        print("Verified", name, flush=True)
        with tarfile.open(archive, "r:bz2") as tar:
            for entry in tar:
                if not entry.isfile():
                    continue
                path = (Path(tmp) / entry.name).resolve()
                if (Path(tmp) / name).resolve() not in path.parents:
                    raise ValueError("Unexpected archive path")
                path.parent.mkdir(exist_ok=True, parents=True)
                with tar.extractfile(entry) as data, path.open("wb") as out:
                    shutil.copyfileobj(data, out)
        try:
            (Path(tmp) / name).rename(target)
        except FileExistsError:
            if not target.is_dir():
                raise
        print("Installed:", target, flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--models-only", action="store_true")
    args = parser.parse_args()
    ROOT.mkdir(exist_ok=True, parents=True)
    if not args.models_only and not all((ROOT / "runtime" / item).exists() for item in (
            "sherpa_onnx-2.0.4.dist-info", "sherpa_onnx_core-2.0.4.dist-info", "Scripts/onnxruntime.dll")):
        subprocess.run([str(GSV / "runtime/python.exe"), "-m", "pip", "install", "--disable-pip-version-check",
                        "--only-binary=:all:", "--target", str(ROOT / "runtime"), "sherpa-onnx==2.0.4"], check=True)
    with ThreadPoolExecutor(2) as pool:
        list(pool.map(fetch, MODELS))
