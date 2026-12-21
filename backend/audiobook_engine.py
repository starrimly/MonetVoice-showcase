# -*- coding: utf-8 -*-
"""MonetVoice Audiobook & E-Book Engine.

Supports:
  - Multi-format parsing: TXT, MD, EPUB, DOCX, PDF, and Kindle 'My Clippings.txt'
  - Automatic chapter detection & clean paragraph extraction
  - Narrator vs. character dialogue & emotion script segmentation
  - Resumable background MP3 / M4B audiobook export via ffmpeg
"""
import hashlib
import html
import json
import os
import re
import subprocess
import tempfile
import threading
import time
import uuid
import wave
import xml.etree.ElementTree as ET
import zipfile
from typing import Dict, List, Optional, Tuple

from speech_plan import has_speech, split_realtime_clauses

GSV_ROOT = os.environ.get(
    "MONETVOICE_GSV_ROOT",
    r"C:\GPT-SoVITS-v2-240821",
)
FFMPEG_EXE = os.path.join(GSV_ROOT, "ffmpeg.exe")
AUDIOBOOK_OUT_ROOT = os.environ.get("MONETVOICE_AUDIOBOOK_DIR", os.path.join(os.path.expanduser("~"), "Audiobooks"))

_CHAPTER_RE = re.compile(
    r"^\s*(第[零一二三四五六七八九十百千万0-9]+[章节回卷集部].*|Chapter\s+\d+.*|CHAPTER\s+\d+.*|序章.*|楔子.*|尾声.*)\s*$"
)
_QUOTE_RE = re.compile(r"[“\"「『]([^“”\"「」『』\n]+)[”\"」』]")
_DIALOGUE_LINE = re.compile(r"^([^：:\n]{1,32})[：:]\s*(.+)$")
_EMOTION = re.compile(r"[\[【](开心|温柔|悲伤|激动|愤怒|平静|自然|default)[\]】]")
_SPEECH_VERB = re.compile(r"(?:说|道|问|答|喊|叫|吼|嚷|回应|低语|轻声|开口|[：:])")


def _read_text_auto_encoding(path: str) -> str:
    with open(path, "rb") as f:
        raw = f.read()
    for enc in ("utf-8-sig", "utf-8", "gb18030", "gbk", "utf-16"):
        try:
            return raw.decode(enc)
        except Exception:
            continue
    return raw.decode("utf-8", errors="ignore")


def _strip_html(raw_html: str) -> str:
    raw_html = re.sub(r"<(script|style)[^>]*>.*?</\1>", "", raw_html, flags=re.S | re.I)
    raw_html = re.sub(r"</?(p|div|br|h[1-6]|li|tr)[^>]*>", "\n", raw_html, flags=re.I)
    txt = html.unescape(re.sub(r"<[^>]+>", "", raw_html))
    lines = [re.sub(r"\s+", " ", ln).strip() for ln in txt.splitlines()]
    return "\n".join(ln for ln in lines if ln)


def _parse_epub(path: str) -> Tuple[str, List[dict]]:
    title = os.path.splitext(os.path.basename(path))[0]
    chapters: List[dict] = []
    with zipfile.ZipFile(path, "r") as zf:
        names = zf.namelist()
        opf_path = next((n for n in names if n.lower().endswith(".opf")), None)
        spine_files: List[str] = []
        if opf_path:
            opf_dir = os.path.dirname(opf_path)
            root = ET.fromstring(zf.read(opf_path))
            ns = {"opf": "http://www.idpf.org/2007/opf", "dc": "http://purl.org/dc/elements/1.1/"}
            t_el = root.find(".//dc:title", ns)
            if t_el is not None and t_el.text:
                title = t_el.text.strip()
            manifest = {}
            for item in root.findall(".//{*}manifest/{*}item"):
                iid = item.attrib.get("id")
                href = item.attrib.get("href")
                if iid and href:
                    manifest[iid] = os.path.normpath(os.path.join(opf_dir, href)).replace("\\", "/")
            for itemref in root.findall(".//{*}spine/{*}itemref"):
                idref = itemref.attrib.get("idref")
                if idref in manifest and manifest[idref] in names:
                    spine_files.append(manifest[idref])
        if not spine_files:
            spine_files = sorted(n for n in names if n.lower().endswith((".xhtml", ".html", ".htm")))

        for idx, fn in enumerate(spine_files):
            try:
                raw = zf.read(fn).decode("utf-8", errors="ignore")
                text = _strip_html(raw)
                if len(text) < 20:
                    continue
                first_line = text.splitlines()[0][:40]
                ch_title = first_line if len(first_line) <= 32 else f"第 {len(chapters) + 1} 章"
                chapters.append({"index": len(chapters), "title": ch_title, "text": text})
            except Exception:
                continue
    return title, chapters


def _parse_docx(path: str) -> Tuple[str, List[dict]]:
    title = os.path.splitext(os.path.basename(path))[0]
    with zipfile.ZipFile(path, "r") as zf:
        xml_bytes = zf.read("word/document.xml")
    root = ET.fromstring(xml_bytes)
    paras = []
    for p in root.findall(".//{*}p"):
        runs = [t.text for t in p.findall(".//{*}t") if t.text]
        line = "".join(runs).strip()
        if line:
            paras.append(line)
    return _split_plain_into_chapters(title, "\n".join(paras))


def _parse_pdf(path: str) -> Tuple[str, List[dict]]:
    title = os.path.splitext(os.path.basename(path))[0]
    pages_text = []
    try:
        import fitz  # PyMuPDF
        doc = fitz.open(path)
        for page in doc:
            pages_text.append(page.get_text("text"))
        doc.close()
    except Exception:
        try:
            from pypdf import PdfReader
            reader = PdfReader(path)
            for page in reader.pages:
                pages_text.append(page.extract_text() or "")
        except Exception as e:
            raise RuntimeError(f"当前 Python 环境缺少 PyMuPDF/pypdf，暂无法解析 PDF ({e})，建议先另存为 TXT/EPUB/DOCX。")
    return _split_plain_into_chapters(title, "\n".join(pages_text))


def _parse_kindle_clippings(path: str) -> Tuple[str, List[dict]]:
    """Parse Kindle Paperwhite 6 (KPW6) My Clippings.txt grouped by book title."""
    raw = _read_text_auto_encoding(path)
    entries = raw.split("==========")
    books: Dict[str, List[str]] = {}
    for ent in entries:
        lines = [ln.strip() for ln in ent.strip().splitlines() if ln.strip()]
        if len(lines) < 3:
            continue
        book_name = lines[0].lstrip("\ufeff")
        body = " ".join(lines[2:])
        if len(body) >= 4:
            books.setdefault(book_name, []).append(body)
    chapters = []
    for idx, (bname, quotes) in enumerate(books.items()):
        text = f"书籍《{bname}》的 Kindle 书摘回顾。\n" + "\n".join(f"第{i+1}条：{q}" for i, q in enumerate(quotes))
        chapters.append({"index": idx, "title": bname[:40], "text": text})
    return "Kindle KPW6 书摘合集", chapters


def _split_plain_into_chapters(title: str, full_text: str) -> Tuple[str, List[dict]]:
    lines = [ln.strip() for ln in full_text.replace("\r\n", "\n").splitlines()]
    chapters: List[dict] = []
    cur_title = "正文"
    cur_buf: List[str] = []

    def flush():
        txt = "\n".join(ln for ln in cur_buf if ln).strip()
        if len(txt) >= 4:
            chapters.append({"index": len(chapters), "title": cur_title, "text": txt})

    for ln in lines:
        if not ln:
            continue
        if _CHAPTER_RE.match(ln) and len(ln) <= 45:
            flush()
            cur_title = ln
            cur_buf = []
        else:
            cur_buf.append(ln)
    flush()

    # If a long file had no explicit chapter headings, chunk every ~2500 chars
    if len(chapters) == 1 and len(chapters[0]["text"]) > 3500:
        big = chapters[0]["text"]
        chapters = []
        pos = 0
        while pos < len(big):
            end = min(len(big), pos + 2500)
            nl = big.find("\n", end)
            if nl != -1 and nl - end < 400:
                end = nl + 1
            seg = big[pos:end].strip()
            if seg:
                chapters.append({"index": len(chapters), "title": f"第 {len(chapters) + 1} 节", "text": seg})
            pos = end
    return title, chapters


def parse_ebook(file_path: str) -> dict:
    if not os.path.isfile(file_path):
        raise FileNotFoundError(f"文件不存在: {file_path}")
    low = file_path.lower()
    base = os.path.basename(low)
    if "clippings" in base and low.endswith(".txt"):
        title, chapters = _parse_kindle_clippings(file_path)
    elif low.endswith(".epub"):
        title, chapters = _parse_epub(file_path)
    elif low.endswith(".docx"):
        title, chapters = _parse_docx(file_path)
    elif low.endswith(".pdf"):
        title, chapters = _parse_pdf(file_path)
    elif low.endswith((".txt", ".md")):
        title, chapters = _split_plain_into_chapters(
            os.path.splitext(os.path.basename(file_path))[0],
            _read_text_auto_encoding(file_path),
        )
    else:
        raise ValueError("支持格式：TXT / MD / EPUB / DOCX / PDF / Kindle My Clippings.txt")

    total_chars = sum(len(c["text"]) for c in chapters)
    return {
        "title": title,
        "path": file_path,
        "chapter_count": len(chapters),
        "total_chars": total_chars,
        "chapters": chapters,
    }


def _infer_emotion(seg: str) -> str:
    if "不开心" in seg:
        return "悲伤"
    if any(k in seg for k in ("哈哈", "笑道", "开心", "太好了", "微笑")):
        return "开心"
    if any(k in seg for k in ("怒道", "冷哼", "可恶", "滚", "生气")):
        return "愤怒"
    if any(k in seg for k in ("哭", "泪", "悲伤", "难过", "叹了口气", "抱歉")):
        return "悲伤"
    if any(k in seg for k in ("大喊", "震惊", "天哪", "快跑")) or seg.count("！") >= 2:
        return "激动"
    if any(k in seg for k in ("轻声", "温柔", "晚安", "低语")):
        return "温柔"
    return "default"


def _speaker(before, after, names):
    """Prefer the closest explicit speech cue. Never assign a role based on map order."""
    candidates = []
    left = re.split(r"[。！？!?；;]", before)[-1][-48:]
    right = re.split(r"[。！？!?；;]", after)[0][:48].lstrip("，, ")
    if names is None:
        return "角色"
    for match in names.finditer(left):
        name = match[0]
        cue = left[match.end():]
        # In “小青对小白说”, 小白 is the addressee even though it is closer to the quote.
        addressed = match.start() > 0 and left[match.start() - 1] in "对向朝跟冲给"
        if not addressed and (not cue or _SPEECH_VERB.search(cue)):
            candidates.append((0, len(cue), -len(name), name))
    match = names.match(right)
    if match and _SPEECH_VERB.search(right[match.end():]):
        candidates.append((1, 0, -len(match[0]), match[0]))
    return min(candidates)[-1] if candidates else "角色"


def build_chapter_script(
    chapter_text: str,
    narrator_voice: str = "xishi",
    dialogue_voice: str = "ying",
    character_map: Optional[Dict[str, str]] = None,
) -> List[dict]:
    """Support explicit script lines and quoted dialogue in prose."""
    cmap = {k.strip(): v for k, v in (character_map or {}).items() if k.strip() and v}
    names = re.compile("|".join(map(re.escape, sorted(cmap, key=len, reverse=True)))) if cmap else None
    segments: List[dict] = []

    def append(role, text, emotion):
        key = narrator_voice if role == "旁白" else cmap.get(role, dialogue_voice)
        cursor = 0
        for match in list(_EMOTION.finditer(text)) + [None]:
            part = text[cursor:match.start() if match else len(text)].strip()
            if has_speech(part):
                parts = split_realtime_clauses(part, 160, 180) if len(part) > 220 else [part]
                for line in parts:
                    segments.append({"role": role, "character": key, "emotion": emotion, "text": line})
            if match:
                emotion = "default" if match[1] == "自然" else match[1]
                cursor = match.end()

    for para in chapter_text.splitlines():
        para = para.strip()
        if not para:
            continue
        line = _DIALOGUE_LINE.match(para)
        if line and (line[1].strip() in cmap or line[1].strip() == "旁白"):
            role = line[1].strip()
            text = line[2].strip()
            quoted = _QUOTE_RE.fullmatch(text)
            append(role, quoted[1] if quoted else text, "平静" if role == "旁白" else _infer_emotion(text))
            continue
        pos = 0
        for m in _QUOTE_RE.finditer(para):
            before = para[pos : m.start()].strip()
            if before:
                append("旁白", before, "平静")
            after = re.split(r'[“"「『]', para[m.end():m.end() + 48], maxsplit=1)[0]
            role = _speaker(before, after, names)
            mood = _infer_emotion(m[1])
            if mood == "default":
                mood = _infer_emotion(before[-10:] if before else after[:10])
            append(role, m[1], mood)
            pos = m.end()
        tail = para[pos:].strip()
        if tail:
            append("旁白", tail, "平静")
    return segments


class _ExportCancelled(Exception):
    pass


def _check_cancelled(stop):
    if stop and stop.is_set():
        raise _ExportCancelled()


def _write_chapter(out_file, chunks, stop=None, before_publish=None):
    """Keep only one PCM chunk in memory. Never expose an unfinished chapter as resumable."""
    fmt = os.path.splitext(out_file)[1].lower()
    if fmt not in (".wav", ".mp3", ".m4b"):
        raise ValueError("不支持的音频格式")
    if fmt != ".wav" and not os.path.isfile(FFMPEG_EXE):
        raise FileNotFoundError("找不到 ffmpeg.exe，请选择 WAV 或检查运行时目录")
    with tempfile.TemporaryDirectory(dir=os.path.dirname(out_file)) as tmp:
        wav = os.path.join(tmp, "source.wav")
        with wave.open(wav, "wb") as wf:
            wf.setnchannels(1)
            wf.setsampwidth(2)
            wf.setframerate(32000)
            for chunk in chunks:
                _check_cancelled(stop)
                if len(chunk) % 2:
                    raise ValueError("章节音频不完整")
                wf.writeframesraw(chunk)
            _check_cancelled(stop)
            if not wf.getnframes():
                raise ValueError("章节没有可朗读的内容")
        result = wav
        if fmt != ".wav":
            result = os.path.join(tmp, "output" + fmt)
            codec = "libmp3lame" if fmt == ".mp3" else "aac"
            subprocess.run([FFMPEG_EXE, "-y", "-i", wav, "-c:a", codec, "-b:a", "128k", result],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
            if os.path.getsize(result) == 0:
                raise RuntimeError("音频编码结果为空")
        if before_publish:
            before_publish()
        _check_cancelled(stop)
        os.replace(result, out_file)


def _file_version(path):
    if not path:
        return None
    try:
        st = os.stat(path)
        return [os.path.abspath(path), st.st_size, st.st_mtime_ns]
    except OSError:
        return [path, None]


def _chapter_fingerprint(engine, segments, fmt):
    """Include resolved roles, prompt data, file revisions, and inference presets in resume identity."""
    characters = getattr(engine, "characters", {})
    aliases = getattr(engine, "aliases", {})
    voices = {}
    for key in {s["character"] for s in segments}:
        voice = characters.get(aliases.get(key, key)) or {}
        refs = voice.get("emotions") or {}
        voices[key] = {
            "language": voice.get("prompt_lang"),
            "gpt": _file_version(voice.get("gpt")),
            "sovits": _file_version(voice.get("sovits")),
            "refs": {name: [slot, _file_version((slot or {}).get("ref_wav"))] for name, slot in refs.items()},
        }
    payload = {"version": 3, "segments": segments, "voices": voices,
               "fast_mandarin": getattr(engine, "fast_mandarin", False),
               "cuda_graph_requested": os.getenv("MONETVOICE_CUDA_GRAPH", "1") != "0",
               "format": fmt, "presets": getattr(engine, "emotion_presets", {}),
               "profiles": getattr(engine, "profiles", {})}
    return hashlib.sha256(json.dumps(payload, sort_keys=True, ensure_ascii=False).encode()).hexdigest()


def _digest(path):
    h = hashlib.sha256()
    with open(path, "rb") as file:
        for block in iter(lambda: file.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def _resumable(path, fingerprint):
    try:
        with open(path + ".json", encoding="utf-8") as file:
            metadata = json.load(file)
        return (isinstance(metadata, dict) and metadata.get("fingerprint") == fingerprint
                and os.path.getsize(path) == metadata.get("bytes") and _digest(path) == metadata.get("digest"))
    except (ValueError, OSError):
        return False


def _publish_metadata(path, fingerprint):
    data = {"fingerprint": fingerprint, "bytes": os.path.getsize(path), "digest": _digest(path)}
    with tempfile.TemporaryDirectory(dir=os.path.dirname(path)) as tmp:
        sidecar = os.path.join(tmp, "metadata.json")
        with open(sidecar, "w", encoding="utf-8") as file:
            json.dump(data, file)
        os.replace(sidecar, path + ".json")


class AudiobookJobManager:
    """Background resumable MP3/M4B audiobook synthesizer."""

    def __init__(self) -> None:
        self.jobs: Dict[str, dict] = {}
        self._lock = threading.Lock()
        self._export_lock = threading.Lock()
        self._stops = {}
        self._active = {}
        os.makedirs(AUDIOBOOK_OUT_ROOT, exist_ok=True)

    def cancel(self, job_id):
        with self._lock:
            job = self.jobs.get(job_id)
            active = self._active.get(job_id)
            if job_id in self._stops and job["status"] == "running":
                self._stops[job_id].set()
                job["current_chapter"] = "正在停止导出"
            result = dict(job) if job else None
        if active:
            registry, request_id = active
            registry.cancel(request_id)
        return result

    def recent_jobs(self):
        with self._lock:
            fields = ("job_id", "book", "format", "status", "done_chapters", "total_chapters",
                      "reused_chapters", "created_at", "duration_ms")
            return [{k: self.jobs[key].get(k) for k in fields} for key in list(self.jobs)[-20:][::-1]]

    def list_exported_books(self) -> List[dict]:
        os.makedirs(AUDIOBOOK_OUT_ROOT, exist_ok=True)
        books = []
        for entry in sorted(os.listdir(AUDIOBOOK_OUT_ROOT)):
            bdir = os.path.join(AUDIOBOOK_OUT_ROOT, entry)
            if not os.path.isdir(bdir):
                continue
            files = sorted(f for f in os.listdir(bdir) if f.lower().endswith((".mp3", ".m4b", ".wav")))
            if files:
                books.append({"book": entry, "files": files})
        return books

    def start_export(
        self,
        tts_engine,
        stream_req_cls,
        book_title: str,
        chapters: List[dict],
        narrator_voice: str,
        dialogue_voice: str,
        character_map: Optional[Dict[str, str]] = None,
        out_format: str = "mp3",
    ) -> dict:
        job_id = uuid.uuid4().hex[:10]
        safe_book = re.sub(r'[\\/:*?"<>|\x00-\x1f]+', "_", book_title)[:72].strip(" .") or "未命名有声书"
        out_dir = os.path.join(AUDIOBOOK_OUT_ROOT, safe_book)
        os.makedirs(out_dir, exist_ok=True)

        job = {
            "job_id": job_id,
            "book": safe_book,
            "out_dir": out_dir,
            "format": out_format,
            "status": "running",
            "total_chapters": len(chapters),
            "done_chapters": 0,
            "current_chapter": "等待导出",
            "reused_chapters": 0,
            "created_at": time.strftime("%Y-%m-%d %H:%M:%S"),
            "duration_ms": 0,
            "files": [],
            "error": "",
        }
        stop = threading.Event()
        with self._lock:
            for old_id in list(self.jobs):
                if len(self.jobs) < 100:
                    break
                if old_id not in self._stops:
                    self.jobs.pop(old_id)
            self.jobs[job_id] = job
            self._stops[job_id] = stop

        def render_segments(segments):
            for seg in segments:
                _check_cancelled(stop)
                req = stream_req_cls(text=seg["text"], character=seg["character"],
                                     emotion=seg["emotion"], preempt=False)
                produced = False
                request_id = "ab_" + uuid.uuid4().hex
                with self._lock:
                    _check_cancelled(stop)
                    if hasattr(tts_engine, "requests"):
                        self._active[job_id] = (tts_engine.requests, request_id)
                try:
                    for chunk in tts_engine.stream_pcm(req, request_id):
                        _check_cancelled(stop)
                        if chunk:
                            produced = True
                            yield chunk
                except Exception:
                    _check_cancelled(stop)
                    raise
                finally:
                    with self._lock:
                        self._active.pop(job_id, None)
                _check_cancelled(stop)
                if not produced:
                    raise ValueError("语音片段为空，已停止本章导出")
                yield bytes(int(32000 * 0.25) * 2)

        def worker():
            started = time.perf_counter()
            locked = False
            try:
                if not chapters:
                    raise ValueError("书籍没有可导出的章节")
                while not locked:
                    _check_cancelled(stop)
                    locked = self._export_lock.acquire(timeout=0.1)
                for idx, ch in enumerate(chapters):
                    _check_cancelled(stop)
                    ch_title = ch.get("title") or f"ch{idx+1:03d}"
                    job["current_chapter"] = ch_title
                    safe_ch = re.sub(r'[\\/:*?"<>|\x00-\x1f]+', "_", ch_title)[:48]
                    chapter_index = int(ch.get("index", idx)) + 1
                    segs = build_chapter_script(
                        ch.get("text", ""),
                        narrator_voice=narrator_voice,
                        dialogue_voice=dialogue_voice,
                        character_map=character_map,
                    )
                    fingerprint = _chapter_fingerprint(tts_engine, segs, out_format)
                    name = f"{chapter_index:03d}_{safe_ch}_{fingerprint[:12]}.{out_format}"
                    out_file = os.path.join(out_dir, name)
                    if _resumable(out_file, fingerprint):
                        job["reused_chapters"] += 1
                    else:
                        def validate_config():
                            if _chapter_fingerprint(tts_engine, segs, out_format) != fingerprint:
                                raise ValueError("本章合成期间角色配置发生变化，请再次导出")

                        _write_chapter(out_file, render_segments(segs), stop, validate_config)
                        _publish_metadata(out_file, fingerprint)
                    job["files"].append(out_file)
                    job["done_chapters"] = idx + 1

                _check_cancelled(stop)
                reused = job["reused_chapters"]
                job["current_chapter"] = f"全部章节导出完成 · 已复用 {reused} 章"
                job["status"] = "done"
            except _ExportCancelled:
                job["current_chapter"] = "已取消，完成的章节已保留"
                job["status"] = "cancelled"
            except Exception as e:
                job["error"] = str(e)
                job["status"] = "error"
            finally:
                if locked:
                    self._export_lock.release()
                with self._lock:
                    self._stops.pop(job_id, None)
                    self._active.pop(job_id, None)
                    job["duration_ms"] = round((time.perf_counter() - started) * 1000, 1)

        threading.Thread(target=worker, daemon=True).start()
        return job
