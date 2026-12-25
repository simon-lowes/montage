#!/usr/bin/env python3
"""Compiles the GPU compositor's baked shaders (src/render/shaders/GpuShaders.inc) with Direct3D's own compiler, as Qt does
when Montage starts on Windows. It needs neither a build nor a graphics device, so a shader Direct3D refuses is known in a
minute rather than at the end of the Windows build (test_gpu_shaders checks the same there, on the shaders as built).

  python scripts/check-direct3d-shaders.py             compile them (Windows)
  python scripts/check-direct3d-shaders.py --write DIR  write their HLSL into DIR (any system)
"""
import ctypes
import os
import re
import sys
import time
import zlib

BAKED = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "render", "shaders", "GpuShaders.inc")
# What only a shader of that kind says in its HLSL, and the kind's profile (shader model 5.0, as Qt asks for it).
KINDS = ((b"SV_Target", "ps_5_0"), (b"SV_Position", "vs_5_0"), (b"[numthreads", "cs_5_0"))
# How many a device of feature level 11.0, which is what Qt asks for, lets a compute shader have.
MOST_BOUND = 8


def hlsl_of(baked):
    """The HLSL in a baked shader (Qt's: a length, then zlib; each source in it a length, then its text), and its profile."""
    data = zlib.decompress(baked[4:])
    for word, profile in KINDS:
        at = data.find(word)
        if at < 0:
            continue
        for start in range(at, 3, -1):
            size = int.from_bytes(data[start - 4 : start], "big")
            if start + size > at and start + size <= len(data) and size < len(data):
                text = data[start : start + size]
                if all(b >= 32 or b in (9, 10, 13) for b in text.rstrip(b"\0")):
                    return text.rstrip(b"\0").decode("utf-8"), profile
    raise SystemExit("a baked shader holds no HLSL")


def shaders():
    with open(BAKED, encoding="ascii") as f:
        text = f.read()
    for m in re.finditer(r"unsigned char k(\w+)Qsb\[\] = \{(.*?)\};", text, re.S):
        yield (m[1], *hlsl_of(bytes(int(b, 16) for b in re.findall(r"0x([0-9a-f]{2})", m[2]))))


def compile_with_direct3d(source, profile):
    """Whether it compiled, and what the compiler said."""
    library = ctypes.WinDLL("d3dcompiler_47")
    pointer = ctypes.c_void_p
    compiler = library.D3DCompile
    compiler.restype = ctypes.c_long
    compiler.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, pointer, pointer, ctypes.c_char_p, ctypes.c_char_p,
                         ctypes.c_uint, ctypes.c_uint, ctypes.POINTER(pointer), ctypes.POINTER(pointer)]
    text = source.encode("utf-8")
    code, messages = pointer(), pointer()
    result = compiler(text, len(text), b"shader", None, None, b"main", profile.encode(), 0, 0, ctypes.byref(code), ctypes.byref(messages))
    said = ""
    if messages:
        # (ID3DBlob: after IUnknown's three, GetBufferPointer and GetBufferSize)
        table = ctypes.cast(ctypes.cast(messages, ctypes.POINTER(pointer))[0], ctypes.POINTER(pointer))
        where = ctypes.WINFUNCTYPE(pointer, pointer)(table[3])(messages)
        size = ctypes.WINFUNCTYPE(ctypes.c_size_t, pointer)(table[4])(messages)
        said = ctypes.string_at(where, size).rstrip(b"\0").decode("utf-8", "replace")
    return result >= 0 and bool(code), said


def bound_for_writing(source):
    """How many buffers and pictures a compute shader has bound for writing (Qt binds those it only reads so too)."""
    return len(set(re.findall(r"register\((u\d+)", source)))


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--write":
        os.makedirs(sys.argv[2], exist_ok=True)
        for name, source, profile in shaders():
            with open(os.path.join(sys.argv[2], f"{name}.{profile}.hlsl"), "w", encoding="utf-8", newline="\n") as f:
                f.write(source)
        return 0
    if len(sys.argv) != 1:
        print(__doc__, file=sys.stderr)
        return 2
    refused = 0
    for name, source, profile in shaders():
        began = time.monotonic()
        ok, said = compile_with_direct3d(source, profile)
        print(f"{name} ({profile}): {'compiled' if ok else 'REFUSED'} in {time.monotonic() - began:.1f} s", flush=True)
        if bound_for_writing(source) > MOST_BOUND:
            refused += 1
            print(f"  it has {bound_for_writing(source)} buffers and pictures; a Direct3D 11.0 device takes {MOST_BOUND}")
            continue
        if ok:
            continue
        refused += 1
        lines = source.split("\n")
        errors = [line for line in said.splitlines() if "error" in line]
        for line in errors or said.splitlines()[:40]:
            print("  " + line)
            at = re.search(r"\((\d+),", line)
            if at and int(at[1]) <= len(lines):
                print("    " + lines[int(at[1]) - 1].strip())
    return 1 if refused else 0


if __name__ == "__main__":
    sys.exit(main())
