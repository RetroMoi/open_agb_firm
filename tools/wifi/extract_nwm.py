#!/usr/bin/env python3
"""Extract the AR6014 Wi-Fi firmware blobs from a Nintendo 3DS NWM .code file.

The NWM system module (title 00040130/00002D02, "NWM" normal mode) embeds the
Xtensa Wi-Fi firmware images referenced through an ARM11 literal pool. The
layout is documented by GBATEK ("3DS Files - Module NWM"): two known pool
variants ("newer" and "older"), each with a small pool (main images) and a
large pool (main images + database + stub). Pool addresses are NWM virtual
addresses; .code file offset = address - 0x10000.

Input: decrypted, decompressed NWM .code (ExeFS code binary; e.g. dumped with
GodMode9). The Nintendo firmware blobs are NOT part of this repository; this
tool only carves them out of the user's own console dump.

Output directory:
  stubdata.bin, stubcode.bin, database.bin,
  main_type1.bin, main_type4.bin, main_type5.bin (when present),
  manifest.txt (source sha256, pool layout/offset, blob sizes/sha256).

Usage: python3 extract_nwm.py <nwm.code> <out_dir>
"""

import hashlib
import os
import struct
import sys

FILE_BASE = 0x10000
MAIN_DST = 0x00524C00
DATABASE_DST = 0x0053FE18
STUBCODE_DST = 0x00527000
STUBDATA_SIZE = 0x38
STUBCODE_SIZE = 0x316
DATABASE_SIZE = 0x1E8
MAIN_MIN_SIZE = 0x400
MAIN_MAX_SIZE = 0x80000
POOL_MARKER2 = 0x000003ED


def u32(data, off):
    return struct.unpack_from('<I', data, off)[0]


def carve(data, end_addr, start_addr):
    if end_addr < start_addr or start_addr < FILE_BASE:
        return None
    start = start_addr - FILE_BASE
    end = end_addr - FILE_BASE
    if start < 0 or end > len(data) or start >= end:
        return None
    return data[start:end]


def parse_large_pools(data):
    """Yields (layout, pool_offset, dict of blobs) for every valid large pool."""
    offs = []
    pos = data.find(struct.pack('<I', MAIN_DST))
    while pos >= 0:
        offs.append(pos)
        pos = data.find(struct.pack('<I', MAIN_DST), pos + 1)

    for q in offs:
        # Newer large pool: MAIN_DST at pool+0x14, marker2 at +4.
        if q + 0x40 <= len(data) and u32(data, q + 4) == POOL_MARKER2 and \
           u32(data, q + 0x28) == DATABASE_DST and u32(data, q + 0x34) == STUBCODE_DST:
            spec = {
                'main_type1': (q + 0x08, q + 0x0C),
                'main_type4': (q + 0x10, q + 0x14),
                'main_type5': (q + 0x18, q + 0x1C),
                'database':   (q + 0x20, q + 0x24),
                'stubcode':   (q + 0x2C, q + 0x30),
                'stubdata':   (q + 0x38, q + 0x3C),
            }
            blobs = validate_pool(data, spec)
            if blobs is not None:
                yield 'newer', q, blobs
            continue

        # Older large pool: MAIN_DST at pool+0x18, marker2 at +0x48.
        if q + 0x4C <= len(data) and u32(data, q + 0x48) == POOL_MARKER2 and \
           u32(data, q + 0x0C) == DATABASE_DST and u32(data, q + 0x18) == STUBCODE_DST:
            spec = {
                'main_type5': (q + 0x04, q + 0x08),
                'database':   (q + 0x10, q + 0x14),
                'stubcode':   (q + 0x1C, q + 0x20),
                'stubdata':   (q + 0x24, q + 0x28),
                'main_type1': (q + 0x38, q + 0x3C),
                'main_type4': (q + 0x40, q + 0x44),
            }
            blobs = validate_pool(data, spec)
            if blobs is not None:
                yield 'older', q, blobs


def validate_pool(data, spec):
    blobs = {}
    for name, (end_off, start_off) in spec.items():
        blob = carve(data, u32(data, end_off), u32(data, start_off))
        if blob is None:
            return None
        blobs[name] = blob

    if len(blobs['stubdata']) != STUBDATA_SIZE:
        return None
    if len(blobs['stubcode']) != STUBCODE_SIZE:
        return None
    if len(blobs['database']) != DATABASE_SIZE:
        return None

    mains = 0
    for key in ('main_type1', 'main_type4', 'main_type5'):
        n = len(blobs.get(key, b''))
        if n and not (MAIN_MIN_SIZE <= n <= MAIN_MAX_SIZE):
            return None
        if n:
            mains += 1
    if mains == 0:
        return None
    return blobs


def extract(src_path, out_dir):
    with open(src_path, 'rb') as f:
        data = f.read()
    if len(data) < FILE_BASE + 0x100:
        raise RuntimeError('input too small to be an NWM .code: %d bytes' % len(data))

    found = []
    for layout, q, blobs in parse_large_pools(data):
        found.append((layout, q, blobs))
    if not found:
        raise RuntimeError('no valid NWM firmware pool found (newer/older large pool)')

    layout, q, blobs = found[0]
    os.makedirs(out_dir, exist_ok=True)
    out_names = {
        'stubdata': 'stubdata.bin',
        'stubcode': 'stubcode.bin',
        'database': 'database.bin',
        'main_type1': 'main_type1.bin',
        'main_type4': 'main_type4.bin',
        'main_type5': 'main_type5.bin',
    }
    lines = [
        'source=%s' % os.path.basename(src_path),
        'source_size=%d' % len(data),
        'source_sha256=%s' % hashlib.sha256(data).hexdigest(),
        'pool_layout=%s' % layout,
        'pool_offset=0x%X' % q,
    ]
    for key, fname in out_names.items():
        blob = blobs.get(key)
        if not blob:
            continue
        with open(os.path.join(out_dir, fname), 'wb') as f:
            f.write(blob)
        lines.append('%s %d %s' % (fname, len(blob), hashlib.sha256(blob).hexdigest()))
        print('%-16s %6d bytes  %s' % (fname, len(blob),
                                       hashlib.sha256(blob).hexdigest()[:16]))
    with open(os.path.join(out_dir, 'manifest.txt'), 'w') as f:
        f.write('\n'.join(lines) + '\n')
    print('layout=%s pool=0x%X -> %s' % (layout, q, out_dir))


def main(argv):
    if len(argv) != 3:
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    try:
        extract(argv[1], argv[2])
    except Exception as e:
        print('error: %s' % e, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
