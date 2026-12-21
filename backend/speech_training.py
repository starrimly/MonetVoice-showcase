"""Local, language-specific prosody calibration. Records never contain source audio or transcripts."""
from collections import defaultdict
import json
import math
from pathlib import Path
import re
from statistics import median

FORMAT = "monetvoice.prosody.v1"
LANGUAGES = ("zh", "ja", "ko", "yue", "en")
EMOTIONS = ("default", "开心", "温柔", "悲伤", "激动", "愤怒", "平静")
LIMITS = {"speed_factor": (.78, 1.28), "fragment_interval": (.04, .42)}


def _bounded(name, value):
    low, high = LIMITS[name]
    return round(max(low, min(high, value)), 3)


def extract(path, text):
    """Measure articulation rate and internal pauses using 10 ms energy windows."""
    import numpy as np
    import soundfile
    units = re.findall(r"[A-Za-z]+(?:'[A-Za-z]+)?|[\u3040-\u30ff\u4e00-\u9fff\uac00-\ud7af0-9]", text)
    if not units:
        raise ValueError("标注文本为空")
    with soundfile.SoundFile(str(path)) as source:
        if not (8000 <= source.samplerate <= 96000 and 1 <= source.channels <= 2
                and .5 <= len(source) / source.samplerate <= 30):
            raise ValueError("请使用 0.5 至 30 秒、8 至 96 kHz 的单声道或双声道录音")
        stride = round(source.samplerate / 100)
        data = source.read(dtype="float32", always_2d=True).mean(axis=1)
    frames = data[:len(data) // stride * stride].reshape(-1, stride)
    rms = np.sqrt(np.mean(np.square(frames), axis=1))
    if not np.isfinite(rms).all() or np.max(rms) < .005:
        raise ValueError("录音过弱或无有效信号")
    voiced = np.flatnonzero(rms >= max(.003, np.percentile(rms, 95) * .08))
    if len(voiced) < 25:
        raise ValueError("有效发声时长太短")
    pauses = [round((b - a - 1) / 100, 3) for a, b in zip(voiced, voiced[1:]) if b - a > 10]
    seconds = (voiced[-1] - voiced[0] + 1) / 100 - sum(pauses)
    return float(len(units) / seconds), [float(x) for x in pauses]


def train_profiles(manifest):
    """Median neutral-normalized rate and pauses, fitted independently for each language."""
    data = defaultdict(list)
    validation = []
    seen = set()
    with Path(manifest).open(encoding="utf-8-sig") as source:
        for line_no, line in enumerate(source, 1):
            if not line.strip():
                continue
            try:
                row = json.loads(line)
                language, emotion = row["language"], row["emotion"]
                if language not in LANGUAGES or emotion not in EMOTIONS:
                    raise ValueError("无效的语言或情绪")
                split = row.get("split", "train")
                if split not in ("train", "validation"):
                    raise ValueError("split 应为 train 或 validation")
                path = (Path(manifest).parent / row["audio"]).resolve(strict=True)
                if path in seen:
                    raise ValueError("请勿重复使用同一录音")
                seen.add(path)
                rate, pauses = extract(path, row["text"])
                if split == "train":
                    data[language, emotion].append((rate, pauses))
                else:
                    validation.append((language, emotion, rate))
            except (KeyError, TypeError, ValueError, RuntimeError, OSError) as exc:
                raise ValueError(f"清单第 {line_no} 行无效 · {exc}") from exc
    if not data:
        raise ValueError("没有训练样本")
    profiles, base = {}, {}
    for (language, emotion), samples in sorted(data.items()):
        neutral = data.get((language, "default"), [])
        if len(neutral) < 2 or len(samples) < 2:
            raise ValueError(f"{language} 需要至少 2 条 default 及每种目标情绪至少 2 条训练样本")
        base[language] = median(r for r, _ in neutral)
        pauses = [p for _, gaps in samples for p in gaps]
        profile = dict(speed_factor=_bounded("speed_factor", median(r for r, _ in samples) / base[language]),
                       samples=len(samples), pauses=len(pauses))
        if pauses:
            profile["fragment_interval"] = _bounded("fragment_interval", median(pauses))
        profiles.setdefault(language, {})[emotion] = profile
    errors = []
    for language, emotion, rate in validation:
        if emotion not in profiles.get(language, {}):
            raise ValueError("验证集包含未训练的语言或情绪")
        observed = rate / base[language]
        errors.append(abs(profiles[language][emotion]["speed_factor"] - observed))
    return dict(schema=FORMAT, profiles=profiles, validation_count=len(errors),
                validation_rate_mae=round(sum(errors) / len(errors), 4) if errors else None)


def load_profiles(path):
    """Validate all values once at startup, before exposing any learned controls to inference."""
    if not Path(path).exists():
        return {}
    payload = json.loads(Path(path).read_text(encoding="utf-8-sig"))
    if not isinstance(payload, dict) or payload.get("schema") != FORMAT or not isinstance(payload.get("profiles"), dict):
        raise ValueError("错误的韵律配置格式")
    profiles = {}
    for language, group in payload["profiles"].items():
        if language not in LANGUAGES or not isinstance(group, dict):
            raise ValueError("错误的韵律配置语言")
        for emotion, row in group.items():
            if emotion not in EMOTIONS or not isinstance(row, dict) or "speed_factor" not in row:
                raise ValueError("错误的韵律配置情绪")
            values = {}
            for name, (low, high) in LIMITS.items():
                if name in row:
                    v = row[name]
                    if type(v) not in (float, int) or not math.isfinite(v) or not low <= v <= high:
                        raise ValueError(f"错误的韵律参数 {name}")
                    values[name] = v
            profiles.setdefault(language, {})[emotion] = values
    return profiles
