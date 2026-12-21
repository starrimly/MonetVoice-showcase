"""Optional fixed-window replay for the single-stream v2 semantic decoder.

The model's own transform, sampling, EOS checks and cancellation hook remain in
place. No code, config or weights in the external installation are modified.
"""
import os
import threading

import torch

# No unrelated CUDA launches from the idle timer during graph capture.
capture_lock = threading.Lock()


class DecodeGraph:
    capacity = 768

    def __init__(self, decoder):
        self.decoder = decoder
        self.graph = None
        self.valid = 0
        self.failure = ""
        self.steps = 0
        self.error_ratio = None

    def process_prompt(self, *args, **kwargs):
        self.valid = 0
        return self.decoder.process_prompt(*args, **kwargs)

    def _body(self):
        # The decoder mutates its cache lists. Give it new lists on every invocation.
        out, new_keys, new_values = self.decoder.decode_next_token(
            self.input, self.keys.copy(), self.values.copy(), self.mask, False)
        for target, source in zip(self.keys + self.values, new_keys + new_values):
            target.copy_(source[:, 1:])
        return out

    def _capture(self, x, keys, values, mask):
        if torch.cuda.mem_get_info()[0] < 384 * 1024**2:
            raise RuntimeError("可用显存不足，跳过 CUDA Graph")
        self.input = torch.zeros_like(x)
        self.mask = mask.new_ones((*mask.shape[:-1], self.capacity))
        self.mask[..., -1] = False
        def alloc(items):
            return [t.new_zeros((1, self.capacity - 1, t.shape[-1])) for t in items]
        self.keys, self.values = alloc(keys), alloc(values)
        side = torch.cuda.Stream()
        side.wait_stream(torch.cuda.current_stream())
        with torch.cuda.stream(side):
            for _ in range(3):
                self._body()
        torch.cuda.current_stream().wait_stream(side)
        graph = torch.cuda.CUDAGraph()
        with torch.cuda.graph(graph, stream=side):
            self.output = self._body()
        self.graph = graph

    def _start(self, keys, values):
        length = keys[0].size(1)
        for target, source in zip(self.keys + self.values, keys + values):
            target.zero_()
            target[:, -length:].copy_(source)

    def _step(self, x, mask):
        self.input.copy_(x)
        self.mask.fill_(True)
        self.mask[..., -mask.size(-1):].copy_(mask)
        self.graph.replay()
        return self.output

    def _disable(self, reason):
        self.failure = str(reason).splitlines()[0][:140] or "CUDA Graph unavailable"
        self.graph = None
        for attr in ("keys", "values", "input", "output", "mask"):
            setattr(self, attr, None)
        print("[MonetVoice] v2 eager fallback:", self.failure)

    def decode_next_token(self, x, k_cache, v_cache, attn_mask=None, torch_sdpa=True):
        supported = (not self.failure and not torch_sdpa and x.is_cuda and x.shape[:2] == (1, 1)
                     and attn_mask is not None and attn_mask.dtype == torch.bool
                     and attn_mask.size(-1) < self.capacity and k_cache[0].size(1) > 0)
        if not supported:
            if self.valid:
                # Exceeding the window switches to the unpadded native cache. No context truncation.
                k_cache = [v[:, -self.valid:].clone() for v in self.keys]
                v_cache = [v[:, -self.valid:].clone() for v in self.values]
                self.valid = 0
            return self.decoder.decode_next_token(x, k_cache, v_cache, attn_mask, torch_sdpa)
        if self.graph is None:
            native = self.decoder.decode_next_token(x, k_cache.copy(), v_cache.copy(), attn_mask, False)
            try:
                with capture_lock:
                    self._capture(x, k_cache, v_cache, attn_mask)
                self._start(k_cache, v_cache)
                out = self._step(x, attn_mask)
                diff = (out.float() - native[0].float()).norm() / native[0].float().norm().clamp(min=1.e-6)
                self.error_ratio = float(diff.item())
                if not 0 <= self.error_ratio <= .01:
                    raise RuntimeError(f"首步数值误差过大 ({self.error_ratio})")
                print(f"[MonetVoice] Captured CUDA decode graph, relative error {self.error_ratio:.5f}")
            except Exception as exc:
                self._disable(exc)
                return native
        else:
            if not self.valid:
                self._start(k_cache, v_cache)
            out = self._step(x, attn_mask)
        self.steps += 1
        self.valid = attn_mask.size(-1)
        # GSV prunes finished sequences by assigning empty tensors into
        # the lists at EOS. Never let that replace the captured storage.
        return out, self.keys.copy(), self.values.copy()


def install(pipeline):
    if os.getenv("MONETVOICE_CUDA_GRAPH", "1") == "0" or not torch.cuda.is_available():
        return
    model = getattr(getattr(pipeline, "t2s_model", None), "model", None)
    decoder = getattr(model, "t2s_transformer", None)
    if decoder is None or type(decoder).__name__ != "T2STransformer":
        return
    if all(hasattr(decoder, method) for method in ("process_prompt", "decode_next_token")):
        model.t2s_transformer = DecodeGraph(decoder)


def status(pipeline):
    model = getattr(getattr(pipeline, "t2s_model", None), "model", None)
    decoder = getattr(model, "t2s_transformer", None)
    if not isinstance(decoder, DecodeGraph):
        return {"mode": "eager"}
    return {"mode": "cuda_graph" if decoder.graph else ("eager" if decoder.failure else "pending"),
            "steps": decoder.steps, "error": decoder.failure, "relative_error": decoder.error_ratio}
