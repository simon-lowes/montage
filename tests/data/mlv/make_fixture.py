#!/usr/bin/env python3
# Writes compressed-frames.bin: three frames of a 96 x 48 14-bit Bayer mosaic as a Magic Lantern Video file
# compressed after recording stores them, made with Python's lzma module, an encoder independent of
# Montage's decoder. First the frames compressed with LZMA, then the same frames delta-encoded (each the difference
# from the frame before, offset by half the range and wrapped round) and compressed. Each is stored as a 32-bit
# little-endian byte count, then the frame's data as the VIDF block holds it: its size uncompressed (32-bit little
# endian), the five LZMA property bytes, then the LZMA data. Last, a block of sound compressed the same way (as an AUDF
# block holds it): 2000 frames of 16-bit stereo, a sawtooth on the left and its inverse on the right.
import lzma
import struct
import sys

W, H, BPP = 96, 48, 14


def value(x, y, f):
    # (the test's pattern: in blocks of four by four, so it compresses)
    return 2048 + ((x // 4) * 53 + (y // 4) * 29 + f * 97) % 8000


def pack(samples):
    # Samples most significant bit first in little-endian 16-bit words, as Canon's raw buffer holds them.
    out = bytearray()
    acc, have = 0, 0
    for s in samples:
        acc = (acc << BPP) | s
        have += BPP
        while have >= 16:
            out += struct.pack('<H', (acc >> (have - 16)) & 0xFFFF)
            have -= 16
            acc &= (1 << have) - 1
    if have:
        out += struct.pack('<H', (acc << (16 - have)) & 0xFFFF)
    return bytes(out)


def stored(raw):
    alone = lzma.compress(raw, format=lzma.FORMAT_ALONE)
    # FORMAT_ALONE: 5 property bytes, an 8-byte size, then the data.
    data = struct.pack('<I', len(raw)) + alone[:5] + alone[13:]
    return struct.pack('<I', len(data)) + data


frames = [[value(x, y, f) for y in range(H) for x in range(W)] for f in range(3)]
out = bytearray()
for f in frames:
    out += stored(pack(f))
prev = [0] * (W * H)
for f in frames:
    delta = [((1 << (BPP - 1)) + v - r) & ((1 << BPP) - 1) for v, r in zip(f, prev)]
    out += stored(pack(delta))
    prev = f
sound = bytearray()
for i in range(2000):
    v = ((i * 37) % 2000 - 1000) * 8
    sound += struct.pack('<hh', v, -v)
out += stored(bytes(sound))
with open(sys.argv[1] if len(sys.argv) > 1 else 'compressed-frames.bin', 'wb') as fh:
    fh.write(out)
