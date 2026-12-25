"""Temporary: which of gpunet.comp's steps Direct3D (its software device) works out otherwise than they are written."""
import ctypes
import importlib.util
import math
import os
import random
import re
import struct
import sys
from array import array

spec = importlib.util.spec_from_file_location("check", os.path.join(os.path.dirname(os.path.abspath(__file__)), "check-direct3d-shaders.py"))
check = importlib.util.module_from_spec(spec)
spec.loader.exec_module(check)

rnd = random.Random(7)
P = ctypes.c_void_p
U = ctypes.c_uint


def I(v):
    return struct.unpack("<f", struct.pack("<i", v))[0] if False else ("i", v)


def pack(values):
    return b"".join(struct.pack("<i", v[1]) if isinstance(v, tuple) else struct.pack("<f", v) for v in values)


def randoms(n, s=1.0):
    return array("f", (rnd.gauss(0, s) for _ in range(n)))


# ---- What the steps are to give.
def linear(a, b, c, N, In, Out, flags, row0, bias0):
    o = []
    for r in range(N):
        for j in range(Out):
            o.append((c[bias0 + j] if flags & 1 else 0.0) + sum(a[r * In + k] * b[(row0 + j) * In + k] for k in range(In)))
    return o


def conv(a, b, c, n, Cin, H, W, Cout, k, stride, pad, flags):
    Ho, Wo = (H + 2 * pad - k) // stride + 1, (W + 2 * pad - k) // stride + 1
    o = []
    for pic in range(n):
        for co in range(Cout):
            for y in range(Ho):
                for x in range(Wo):
                    s = c[co] if flags & 1 else 0.0
                    for ci in range(Cin):
                        for ky in range(k):
                            iy = y * stride - pad + ky
                            if not 0 <= iy < H:
                                continue
                            for kx in range(k):
                                ix = x * stride - pad + kx
                                if 0 <= ix < W:
                                    v = a[((pic * Cin + ci) * H + iy) * W + ix]
                                    if flags & 2:
                                        v = max(v, 0.0)
                                    s += v * b[((co * Cin + ci) * k + ky) * k + kx]
                    o.append(max(s, 0.0) if flags & 4 else s)
    return o, Ho, Wo


def norm(a, b, c, N, C, eps):
    o = []
    for r in range(N):
        row = a[r * C : (r + 1) * C]
        m = sum(row) / C
        k = 1 / math.sqrt(sum((v - m) ** 2 for v in row) / C + eps)
        o += [(v - m) * k * b[i] + c[i] for i, v in enumerate(row)]
    return o


def attend(q, k, v, B, T, heads, d, sB, sT, scale):
    o = [0.0] * len(q)
    for bb in range(B):
        for h in range(heads):
            for t in range(T):
                qb = bb * sB + t * sT + h * d
                s = [scale * sum(q[qb + j] * k[bb * sB + u * sT + h * d + j] for j in range(d)) for u in range(T)]
                m = max(s)
                e = [math.exp(x - m) for x in s]
                for j in range(d):
                    o[qb + j] = sum(e[u] * v[bb * sB + u * sT + h * d + j] for u in range(T)) / sum(e)
    return o


def gelu(x):
    return 0.5 * x * (1 + math.erf(x / math.sqrt(2)))


def cases():
    for N, In, Out, row0 in ((10, 20, 12, 12), (13, 64, 64, 0), (26, 384, 24, 24)):
        a, b, c = randoms(N * In), randoms((row0 + Out) * In, 0.05), randoms(row0 + Out, 0.1)
        want = linear(a, b, c, N, In, Out, 1, row0, row0)
        across, down = (Out + 7) // 8, (N + 7) // 8
        p = [I(N), I(In), I(Out), I(1), I(row0), I(row0), 0.0, 0.0, I(across), 0.0, 0.0, 0.0]
        yield f"3 linear {N}x{In}x{Out}", 3, N * Out, a, b, c, p, want
        yield f"13 linear tiled {N}x{In}x{Out}", 13, across * down * 64, a, b, c, p, want
    for n, Cin, H, W, Cout, k, stride, pad, flags in ((2, 5, 5, 7, 3, 3, 1, 1, 1), (2, 40, 3, 4, 6, 1, 1, 0, 1), (1, 3, 42, 56, 4, 14, 14, 0, 1), (1, 6, 9, 11, 4, 3, 1, 1, 6), (1, 4, 6, 6, 5, 3, 2, 1, 1)):
        a, b, c = randoms(n * Cin * H * W), randoms(Cout * Cin * k * k, 0.1), randoms(Cout, 0.1)
        want, Ho, Wo = conv(a, b, c, n, Cin, H, W, Cout, k, stride, pad, flags)
        tx, ty = (Wo + 7) // 8, (Ho + 7) // 8
        p = [I(Cin), I(H), I(W), I(Cout), I(k), I(stride), I(pad), I(flags), I(Ho), I(Wo), I(tx), I(ty)]
        yield f"0 convolution {n}x{Cin}x{H}x{W} by {k} step {stride}", 0, len(want), a, b, c, p, want
        if stride == 1:
            yield f"14 convolution tiled {n}x{Cin}x{H}x{W} by {k}", 14, n * Cout * tx * ty * 64, a, b, c, p, want
    for C in (7, 384):
        a, b, c = randoms(13 * C), randoms(C), randoms(C)
        yield f"4 layer norm of {C}", 4, 13, a, b, c, [0.0, I(C), 0.0, 0.0, 1e-6, 0.0, 0.0, 0.0], norm(a, b, c, 13, C, 1e-6)
    for d, heads in ((64, 6), (8, 8), (64, 1)):
        B, T = 2, 13
        C = heads * d
        q, k, v = randoms(B * T * C), randoms(B * T * C), randoms(B * T * C)
        yield f"5 attention {heads} heads of {d}", 5, B * T * heads, q, k, v, [I(B), I(T), I(heads), I(d), I(T * C), I(C), 0.0, 0.0, 1 / math.sqrt(d), 0.0, 0.0, 0.0], attend(q, k, v, B, T, heads, d, T * C, C, 1 / math.sqrt(d))
        yield f"5 attention {heads} heads of {d}, one buffer thrice", 5, B * T * heads, q, q, q, [I(B), I(T), I(heads), I(d), I(T * C), I(C), 0.0, 0.0, 1 / math.sqrt(d), 0.0, 0.0, 0.0], attend(q, q, q, B, T, heads, d, T * C, C, 1 / math.sqrt(d))
    a, b, c = randoms(960), randoms(960), randoms(24)
    six = lambda kind, x=1, y=0: [0.0, I(kind), I(x), I(y)]
    yield "6 a + b", 6, 960, a, b, None, six(0), [x + y for x, y in zip(a, b)]
    yield "6 a + a (one buffer twice)", 6, 960, a, a, None, six(0), [2 * x for x in a]
    yield "6 a + b c", 6, 960, a, b, c, six(1, 24), [x + y * c[i % 24] for i, (x, y) in enumerate(zip(a, b))]
    yield "6 gelu", 6, 960, a, None, None, six(2), [gelu(x) for x in a]
    wide = randoms(960, 6.0)
    yield "6 gelu, wide", 6, 960, wide, None, None, six(2), [gelu(x) for x in wide]
    yield "6 relu", 6, 960, a, None, None, six(3), [max(x, 0) for x in a]
    yield "6 geglu", 6, 480, a, None, None, six(4, 1, 48), [a[(i // 48) * 96 + i % 48] * gelu(a[(i // 48) * 96 + 48 + i % 48]) for i in range(480)]
    HW, C, n = 12, 10, 2
    a, b, c = randoms(n * C * HW), randoms(C), randoms((1 + HW) * C)
    yield "7 tokens", 7, n * C * (1 + HW), a, b, c, [0.0, I(HW), I(C), 0.0], [(b[ch] if t == 0 else a[(pic * C + ch) * HW + t - 1]) + c[t * C + ch] for pic in range(n) for t in range(1 + HW) for ch in range(C)]
    a = randoms(n * (1 + HW) * C)
    yield "8 picture of tokens", 8, n * C * HW, a, None, None, [0.0, I(HW), I(C), 0.0], [a[(pic * (1 + HW) + 1 + hw) * C + ch] for pic in range(n) for ch in range(C) for hw in range(HW)]


# ---- Direct3D 11's software device.
def method(obj, k, *types):
    table = ctypes.cast(ctypes.cast(obj, ctypes.POINTER(P))[0], ctypes.POINTER(P))
    f = ctypes.WINFUNCTYPE(ctypes.c_long, P, *types)(table[k])
    return lambda *args: f(obj, *args)


def blob_of(source, flags):
    library = ctypes.WinDLL("d3dcompiler_47")
    f = library.D3DCompile
    f.restype = ctypes.c_long
    f.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, P, P, ctypes.c_char_p, ctypes.c_char_p, U, U, ctypes.POINTER(P), ctypes.POINTER(P)]
    text = source.encode()
    code, said = P(), P()
    r = f(text, len(text), b"shader", None, None, b"main", b"cs_5_0", flags, 0, ctypes.byref(code), ctypes.byref(said))
    if r < 0:
        return None
    table = ctypes.cast(ctypes.cast(code, ctypes.POINTER(P))[0], ctypes.POINTER(P))
    where = ctypes.WINFUNCTYPE(P, P)(table[3])(code)
    size = ctypes.WINFUNCTYPE(ctypes.c_size_t, P)(table[4])(code)
    return ctypes.string_at(where, size)


class Device:
    def __init__(self):
        d3d = ctypes.WinDLL("d3d11")
        self.dev, self.ctx, level = P(), P(), U()
        r = d3d.D3D11CreateDevice(None, 5, None, 0, None, 0, 7, ctypes.byref(self.dev), ctypes.byref(level), ctypes.byref(self.ctx))
        print(f"device {r & 0xffffffff:#x}, level {level.value:#x}", flush=True)
        self.views = {}

    def shader(self, code):
        s = P()
        r = method(self.dev, 18, ctypes.c_char_p, ctypes.c_size_t, P, ctypes.POINTER(P))(code, len(code), None, ctypes.byref(s))
        return s if r >= 0 else None

    def buffer(self, data, usage=0, bind=0x80, cpu=0, misc=0x20):
        desc = (U * 6)(len(data), usage, bind, cpu, misc, 0)
        init = struct.pack("PII", ctypes.addressof(keep := ctypes.create_string_buffer(data, len(data))), 0, 0)
        b = P()
        r = method(self.dev, 3, P, ctypes.c_char_p, ctypes.POINTER(P))(ctypes.addressof(desc), init, ctypes.byref(b))
        assert r >= 0, hex(r & 0xFFFFFFFF)
        return b

    def view(self, b, size):
        desc = (U * 5)(39, 1, 0, size // 4, 1)
        v = P()
        r = method(self.dev, 8, P, P, ctypes.POINTER(P))(b, ctypes.addressof(desc), ctypes.byref(v))
        assert r >= 0, hex(r & 0xFFFFFFFF)
        return v

    def run(self, shader, uniforms, slots, out, groups):
        method(self.ctx, 69, P, P, U)(shader, None, 0)
        cb = self.buffer(uniforms, bind=4, misc=0)
        method(self.ctx, 71, U, U, P)(0, 1, ctypes.byref(cb))
        made, views = {}, []
        for data in slots:
            if id(data) not in made:
                made[id(data)] = (b := self.buffer(data), self.view(b, len(data)))
            views.append(made[id(data)][1])
        counts = (U * len(views))(*[0xFFFFFFFF] * len(views))
        method(self.ctx, 68, U, U, P, P)(0, len(views), (P * len(views))(*views), counts)
        method(self.ctx, 41, U, U, U)(groups, 1, 1)
        method(self.ctx, 68, U, U, P, P)(0, len(views), (P * len(views))(), counts)
        size = len(slots[out])
        staging = self.buffer(bytes(size), usage=3, bind=0, cpu=0x20000, misc=0)
        method(self.ctx, 47, P, P)(staging, made[id(slots[out])][0])
        mapped = (ctypes.c_byte * 24)()
        r = method(self.ctx, 14, P, U, U, U, P)(staging, 0, 1, 0, ctypes.addressof(mapped))
        assert r >= 0, hex(r & 0xFFFFFFFF)
        got = ctypes.string_at(struct.unpack_from("P", bytes(mapped))[0], size)
        method(self.ctx, 15, P, U)(staging, 0)
        return array("f", got)


def main():
    source = next(s for n, s, p in check.shaders() if n == "NetComp")
    every = list(cases())
    if sys.platform != "win32":
        print(len(every), "cases"); return
    d = Device()
    forms = {"as Qt compiles it": 0, "not optimized": 1 << 2, "strict": 1 << 13, "level 3": 1 << 15}
    compiled = {}
    for name, flags in forms.items():
        code = blob_of(source, flags)
        s = code and d.shader(code)
        print(name, "compiled" if code else "REFUSED", "made" if s else "NOT MADE", flush=True)
        if s:
            compiled[name] = s
    for n, text, profile in check.shaders():
        if profile == "cs_5_0":
            code = blob_of(text, 0)
            print(n, "made" if code and d.shader(code) else "NOT MADE", flush=True)
    dummies = [bytes(256), bytes(260), bytes(264)]  # (each its own buffer)
    for name, op, threads, a, b, c, p, want in every:
        groups = (threads + 63) // 64
        u = pack([I(op), I(threads), I(groups * 64), 0.0] + p)
        u += bytes(256 - len(u))
        by = {id(x): x.tobytes() + bytes(-len(x) * 4 % 16) for x in (a, b, c) if x is not None}
        out = bytes((len(want) * 4 + 15) // 16 * 16)
        slots = [by[id(c)] if c is not None else dummies[0], by[id(a)], by[id(b)] if b is not None else dummies[1], out]
        span = max(want) - min(want)
        said = []
        for form, s in compiled.items():
            got = d.run(s, u, slots, 3, groups)
            off = [abs(g - w) if math.isfinite(g) else math.inf for g, w in zip(got, want)]
            worst = max(off)
            bad = [i for i, x in enumerate(off) if not x <= 1e-4 * span]
            said.append(f"{worst / span:.2g}" + (f" ({len(bad)} of {len(want)}, first {bad[:6]})" if bad else ""))
        print(f"{name}: " + " | ".join(said), flush=True)


main()
