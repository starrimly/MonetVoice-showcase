"""Locate optional models without editing the external GPT-SoVITS installation."""
import os
from pathlib import Path
import sys

base = Path(__file__).resolve().parents[1]
MODELS_ROOT = Path(os.environ.get("MONETVOICE_MODELS_ROOT") or next(
    (parent / "models" for parent in (base, base.parent, base.parent.parent) if (parent / "models").is_dir()), base / "models"
)).resolve()
runtime = MODELS_ROOT / "runtime"
if runtime.is_dir() and str(runtime) not in sys.path:
    sys.path.insert(0, str(runtime))

# Resolve the native runtime shipped with this wheel before Windows searches
# PATH. Other apps on this machine also ship an older, incompatible DLL.
sherpa_error = ""
if os.name == "nt" and (runtime / "sherpa_onnx").is_dir():
    import ctypes
    try:
        _ort = ctypes.WinDLL(str(runtime / "Scripts" / "onnxruntime.dll"))
        _ort.OrtGetApiBase.restype = ctypes.POINTER(ctypes.c_void_p)
        _get_version = ctypes.WINFUNCTYPE(ctypes.c_char_p)(_ort.OrtGetApiBase()[1])
        sherpa_ort_version = _get_version().decode("ascii")
    except (AttributeError, OSError, ValueError) as exc:
        sherpa_error = f"无法加载 sherpa-onnx 配套 DLL: {exc}"
