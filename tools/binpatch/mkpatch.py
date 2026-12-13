#!/usr/bin/env python3
# Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
# mkpatch.py SRC DST OUT: a patch that turns SRC into DST (applied by ps4-binpatch).
# Format: "PS4BPAT1", u64 dst size, then records (u64 offset, u32 length, bytes)
# written over SRC cut or grown to the DST size. Only for files whose bytes line up
# (a driver patched in place), so it stays small.
import struct, sys
src = open(sys.argv[1], 'rb').read(); dst = open(sys.argv[2], 'rb').read()
recs = []; i = 0; n = len(dst)
while i < n:
    if i < len(src) and src[i] == dst[i]:
        i += 1; continue
    j = i
    while j < n and not (j < len(src) and src[j] == dst[j] and src[j:j+16] == dst[j:j+16]):
        j += 1
    recs.append((i, dst[i:j])); i = j
with open(sys.argv[3], 'wb') as f:
    f.write(b'PS4BPAT1' + struct.pack('<Q', n))
    for o, b in recs:
        f.write(struct.pack('<QI', o, len(b)) + b)
print(len(recs), 'records,', sum(len(b) for _, b in recs), 'bytes')
