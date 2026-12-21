"""Scheduling and idle GPU policy. No model or CUDA imports here."""
from contextlib import contextmanager
import os
import threading
import time


def _thread_api():
    if os.name != "nt" or os.getenv("MONETVOICE_DIALOGUE_PRIORITY") == "0":
        return None
    import ctypes
    kernel = ctypes.WinDLL("kernel32")
    kernel.GetCurrentThread.restype = ctypes.c_void_p
    kernel.GetThreadPriority.argtypes = [ctypes.c_void_p]
    kernel.SetThreadPriority.argtypes = [ctypes.c_void_p, ctypes.c_int]
    return kernel


_kernel = _thread_api()


@contextmanager
def dialogue_priority(enabled):
    """Boost only a normal worker doing interactive decoding. Never span network I/O."""
    if not enabled or _kernel is None:
        yield
        return
    thread = _kernel.GetCurrentThread()
    # THREAD_PRIORITY_NORMAL -> THREAD_PRIORITY_ABOVE_NORMAL, once per clause.
    changed = _kernel.GetThreadPriority(thread) == 0 and _kernel.SetThreadPriority(thread, 1)
    try:
        yield
    finally:
        if changed:
            _kernel.SetThreadPriority(thread, 0)


class IdleGpu:
    def __init__(self, setting="1", idle_seconds=45):
        self.mode = ("always" if setting == "always" else
                     "adaptive" if setting in ("1", "adaptive") else "off")
        self.idle_seconds = idle_seconds if self.mode == "adaptive" else 0
        self.active = False
        self._deadline = 0.
        self._wake = threading.Event()
        self._stopped = False

    def touch(self):
        if self.mode != "off":
            self._deadline = time.monotonic() + self.idle_seconds
            self._wake.set()

    def stop(self):
        self._stopped = True
        self._wake.set()

    def run(self, pulse):
        """Sleep indefinitely after the idle deadline until another GPT-SoVITS request."""
        try:
            while not self._stopped:
                self._wake.clear()
                if self._stopped:
                    break
                self.active = self.mode == "always" or time.monotonic() < self._deadline
                if self.active:
                    pulse()
                self._wake.wait(.3 if self.active else None)
        except Exception as exc:
            self.mode = "off"
            print(f"[MonetVoice] GPU keep-warm disabled: {type(exc).__name__}")
        finally:
            self.active = False
