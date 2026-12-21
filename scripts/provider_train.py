"""Fit local speech rate and pause profiles from labeled recordings."""
import argparse
import json
import os
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "backend"))
from speech_training import load_profiles, train_profiles


def write_profiles(payload, path, replace=False):
    path = Path(path).resolve()
    if path.exists() and not replace:
        raise FileExistsError("文件已存在，请更换输出路径或明确使用 --replace")
    path.parent.mkdir(parents=True, exist_ok=True)
    temp = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent, delete=False) as stream:
            temp = Path(stream.name)
            json.dump(payload, stream, ensure_ascii=False, indent=2)
            stream.flush()
            os.fsync(stream.fileno())
        load_profiles(temp)
        os.replace(temp, path)
    finally:
        if temp is not None:
            temp.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path, nargs="?", help="UTF-8 JSONL with audio, text, language, emotion, optional split")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--check", type=Path, help="Validate an existing profile without changing it")
    parser.add_argument("--replace", action="store_true")
    args = parser.parse_args()
    if args.check:
        if not args.check.is_file() or not load_profiles(args.check):
            parser.error("没有有效的韵律配置")
        print(args.check.read_text(encoding="utf-8"))
        return
    if not args.manifest or not args.output:
        parser.error("Training requires a manifest and --output")
    if args.manifest.resolve() == args.output.resolve() or args.output.suffix.lower() != ".json":
        parser.error("Choose a separate .json output")
    result = train_profiles(args.manifest)
    write_profiles(result, args.output, args.replace)
    print(json.dumps(result, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
