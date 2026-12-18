#!/usr/bin/env python3
# Writes lzma-long.bin: three megabytes (3 << 20 bytes) of a pattern compressed with Python's lzma module (an encoder
# independent of Montage's decoder), stored as compressed-frames.bin stores each frame: its size uncompressed (32-bit
# little endian), the five LZMA property bytes, then the LZMA data. Byte i of the pattern is
# ((i // 4) * 7 + (i // 4096) * 13) % 251: it packs to far less than a sixty-fourth of its size, so a decoder that
# grows its output as it goes has to grow it several times.
import lzma
import struct
import sys

N = 3 << 20
raw = bytes(((i // 4) * 7 + (i // 4096) * 13) % 251 for i in range(N))
alone = lzma.compress(raw, format=lzma.FORMAT_ALONE)
# FORMAT_ALONE: 5 property bytes, an 8-byte size, then the data.
data = struct.pack('<I', len(raw)) + alone[:5] + alone[13:]
with open(sys.argv[1] if len(sys.argv) > 1 else 'lzma-long.bin', 'wb') as f:
    f.write(data)
