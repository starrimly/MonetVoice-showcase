"""Text and expression planning shared by the local and remote renderers (no ML imports)."""
from dataclasses import dataclass
from functools import lru_cache
import os
import re
from typing import List, Mapping, Optional

STRONG = "。！？!?…\n"
SOFT = "，、；：,;:—–"
CLOSERS = "”’」』】）》\"'"
TAG = re.compile(r"\[(开心|温柔|悲伤|激动|愤怒|平静|自然|default)\]|【(开心|温柔|悲伤|激动|愤怒|平静|自然|default)】")
DEFAULTS = dict(top_k=15, top_p=1.0, temperature=1.0, repetition_penalty=1.35,
                fragment_interval=0.12, speed_factor=1.0)


def clean_text(text: str) -> str:
    text = re.sub(r"[*_\x60~#]+", "", text.replace("\r\n", "\n").replace("\r", "\n"))
    return re.sub(r"[^\S\n]+", " ", text).strip()


def has_speech(text: str) -> bool:
    return bool(re.search(r"[\u4e00-\u9fff\u3040-\u30ff\uac00-\ud7afA-Za-z0-9]", text))


def detect_language(text: str, requested="auto", fallback="zh") -> str:
    # Cantonese and Mandarin share Han characters. An explicit choice wins.
    if requested != "auto":
        return requested
    for pattern, language in ((r"[\uac00-\ud7af]", "ko"), (r"[\u3040-\u30ff]", "ja"),
                              (r"[\u4e00-\u9fff]", "zh"), (r"[A-Za-z]", "en")):
        if re.search(pattern, text):
            return language
    return fallback


@lru_cache(maxsize=256)
def _duration(path, mtime_ns, size):
    import soundfile
    return soundfile.info(path).duration


def reference_inventory(character):
    result = []
    for name, slot in (character.get("emotions") or {}).items():
        if not slot or not slot.get("ref_wav"):
            continue
        path = slot["ref_wav"]
        try:
            stat = os.stat(path)
            seconds = _duration(path, stat.st_mtime_ns, stat.st_size)
        except (OSError, ImportError, RuntimeError, ValueError):
            seconds = 0.
        result.append(dict(emotion=name, file=os.path.basename(path),
                           language=slot.get("prompt_lang") or character.get("prompt_lang") or "zh",
                           duration_sec=round(seconds, 3), valid=3 <= seconds <= 10))
    return result


def split_realtime_clauses(text: str, first_chunk_target: int = 12, next_chunk_target: int = 34) -> List[str]:
    """Keep a short lead-in, prefer punctuation, and avoid splitting numbers and English words."""
    text = clean_text(text)
    result = []
    pos, n = 0, len(text)
    while pos < n:
        first = not result
        target = max(6, first_chunk_target) if first else max(18, next_chunk_target)
        limit = min(n, pos + target + (8 if first else 16))
        strong, soft, space = [], [], []
        for i in range(pos, limit):
            ch = text[i]
            if ch == "\n":
                strong.append(i + 1)
                break
            if i + 1 - pos < (4 if first else 12):
                continue
            if ch in ".,:" and i and i + 1 < n and text[i-1].isdigit() and text[i+1].isdigit():
                continue
            if ch in STRONG or (ch == "." and (i + 1 == n or text[i+1].isspace())):
                strong.append(i + 1)
            elif ch in SOFT:
                soft.append(i + 1)
            elif ch.isspace():
                space.append(i + 1)
        if n - pos <= target and "\n" not in text[pos:]:
            cut = n
        elif first and soft and soft[0] <= pos + target and (not strong or strong[0] > pos + target):
            cut = soft[0]
        elif strong:
            cut = strong[0]
        elif soft:
            cut = soft[0] if first else min(soft, key=lambda k: abs(k - pos - target))
        elif n <= limit:
            cut = n
        elif space:
            cut = min(space, key=lambda k: abs(k - pos - target))
        else:
            cut = pos + target
            # A hard cut inside a token can make "3.14" or "GPT-SoVITS" unintelligible.
            def token(c):
                return c.isascii() and (c.isalnum() or c in ".-,:/")
            while cut < min(n, limit + 16) and token(text[cut-1]) and token(text[cut]):
                cut += 1
        while cut < n and text[cut] in STRONG + CLOSERS:
            cut += 1
        part = text[pos:cut].strip()
        if has_speech(part):
            result.append(part)
        pos = cut
    if len(result) > 1 and len(result[-1]) < 4:
        tail = result.pop()
        separator = " " if result[-1][-1].isascii() and tail[0].isascii() else ""
        result[-1] += separator + tail
    return result


@dataclass(frozen=True)
class Clause:
    text: str
    emotion: str


def plan_speech(text: str, emotion: str, first: int, following: int, presegmented: bool = False) -> List[Clause]:
    """Explicit tags persist up to the next tag. A streamed LLM clause is already segmented."""
    result = []
    start = 0
    for match in list(TAG.finditer(text)) + [None]:
        segment = clean_text(text[start:match.start() if match else len(text)])
        if has_speech(segment):
            if presegmented and len(segment) <= 72 and "\n" not in segment:
                parts = [segment]
            else:
                parts = split_realtime_clauses(segment, following if result else first, following)
            result.extend(Clause(part, emotion) for part in parts)
        if match:
            emotion = match.group(1) or match.group(2)
            if emotion == "自然":
                emotion = "default"
            start = match.end()
    return result


def parameters(presets: Mapping, clause: Clause, overrides: Mapping, learned=None) -> dict:
    """Manual values > measured language profile > emotion preset > built-in defaults."""
    values = dict(DEFAULTS)
    for source in (presets.get("default"), presets.get(clause.emotion), learned, overrides):
        if source:
            values.update({k: source[k] for k in DEFAULTS if source.get(k) is not None})
    # GPT-SoVITS v2 adds silence even on the last fragment. Keep continuations connected.
    if overrides.get("fragment_interval") is None:
        last = clause.text.rstrip(CLOSERS)[-1:]
        if last in SOFT:
            values["fragment_interval"] = min(0.12, values["fragment_interval"] * .55)
        elif last not in STRONG + ".":
            values["fragment_interval"] = min(.04, values["fragment_interval"])
    return values


def dialogue_edges(samples, rate, pause):
    """Preserve breaths and interior pauses. Shorten excess near-silence only at outer edges."""
    import numpy as np
    width = rate // 200  # 5 ms windows
    if width < 1 or len(samples) < rate // 4:
        return samples
    frames = np.asarray(samples[:len(samples)//width*width], dtype=np.float32).reshape(-1, width)
    # The vocoder emits signed PCM16. Protect low energy consonants and isolated transients.
    voiced = (np.mean(frames ** 2, axis=1) > 48 ** 2) | (np.max(np.abs(frames), axis=1) > 200)
    indices = np.flatnonzero(voiced)
    if len(indices) < 10:
        return samples
    start = min(rate // 4, max(0, int(indices[0]) * width - int(.04 * rate)))
    end = (int(indices[-1]) + 1) * width + int((pause + .045) * rate)
    # Keep the final partial window if it contains sound.
    tail = samples[len(frames)*width:]
    if len(tail) and np.any(np.abs(np.asarray(tail, dtype=np.float32)) > 48):
        end = len(samples)
    end = max(end, len(samples) - int(.40 * rate))
    return samples[start:end]


def valid_slots(character: Mapping) -> List[str]:
    return [name for name, slot in (character.get("emotions") or {}).items()
            if slot and slot.get("ref_wav") and os.path.isfile(slot["ref_wav"])]


@dataclass(frozen=True)
class Reference:
    path: str
    text: str
    language: str
    slot: str


def reference(character: Mapping, emotion: str, custom_path: Optional[str] = None,
              custom_text: Optional[str] = None, custom_lang: Optional[str] = None) -> Reference:
    language = character.get("prompt_lang") or "zh"
    if custom_path:
        if not os.path.isfile(custom_path):
            raise ValueError("自定义参考音频不存在，请重新选择或清空路径")
        return Reference(custom_path, (custom_text or "").strip(), custom_lang or language, "custom")
    slots = character.get("emotions") or {}
    for name in (emotion, "default"):
        slot = slots.get(name) or {}
        path = slot.get("ref_wav")
        if path and os.path.isfile(path):
            return Reference(path, (slot.get("ref_text") or "").strip(), slot.get("prompt_lang") or language, name)
    raise ValueError("此角色缺少可用的参考音频，请先在语音调优中绑定录音")
