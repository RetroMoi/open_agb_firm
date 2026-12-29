#!/usr/bin/env python3
"""Synthetic tests for tools/wifi/extract_nwm.py (NWM .code -> Wi-Fi blobs).

Builds fake NWM .code images containing the documented ARM11 literal-pool
layouts (GBATEK "newer large pool" and "older large pool"), runs the extractor
and checks every carved blob byte-for-byte, plus failure on non-NWM input.
"""

import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
EXTRACT = os.path.join(HERE, 'extract_nwm.py')
sys.path.insert(0, HERE)
import extract_nwm as ex

FILE_BASE = 0x10000
MAIN_DST = 0x524C00
DB_DST = 0x53FE18
STUBCODE_DST = 0x527000
MARKER2 = 0x3ED

LAYOUT = {
    'stubdata': 0x38,
    'stubcode': 0x316,
    'database': 0x1E8,
    'main_type1': 0xFD3,
    'main_type4': 0xA053,
    'main_type5': 0x78F6,
}


def make_blobs():
    out = {}
    seed = 1
    for name, size in LAYOUT.items():
        b = bytearray(size)
        for i in range(size):
            seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
            b[i] = (seed >> 16) & 0xFF
        out[name] = bytes(b)
    return out


def build_image(layout, pool_off=0x180):
    blobs = make_blobs()
    image = bytearray([0xAA] * 0x30000)
    # Place blobs at distinct file offsets.
    file_off = {
        'stubdata': 0x1000,
        'stubcode': 0x2000,
        'database': 0x2400,
        'main_type1': 0x4000,
        'main_type4': 0x7000,
        'main_type5': 0x14000,
    }
    for name, off in file_off.items():
        image[off:off + len(blobs[name])] = blobs[name]

    def addr(name):
        return FILE_BASE + file_off[name]

    def end(name):
        return addr(name) + len(blobs[name])

    def put32(off, val):
        struct.pack_into('<I', image, off, val)

    p = pool_off
    if layout == 'newer':
        # Large pool: 0x524C00 at pool+0x14, marker2 at +0x18.
        q = p + 0x14
        put32(q, MAIN_DST)
        put32(q + 4, MARKER2)
        put32(q + 8, end('main_type1')); put32(q + 12, addr('main_type1'))
        put32(q + 16, end('main_type4')); put32(q + 20, addr('main_type4'))
        put32(q + 24, end('main_type5')); put32(q + 28, addr('main_type5'))
        put32(q + 32, end('database')); put32(q + 36, addr('database'))
        put32(q + 40, DB_DST)
        put32(q + 44, end('stubcode')); put32(q + 48, addr('stubcode'))
        put32(q + 52, STUBCODE_DST)
        put32(q + 56, end('stubdata')); put32(q + 60, addr('stubdata'))
    elif layout == 'older':
        # Large pool: 0x524C00 at pool+0x18, marker2 at +0x60.
        q = p + 0x18
        put32(q, MAIN_DST)
        put32(q + 4, end('main_type5')); put32(q + 8, addr('main_type5'))
        put32(q + 12, DB_DST)
        put32(q + 16, end('database')); put32(q + 20, addr('database'))
        put32(q + 24, STUBCODE_DST)
        put32(q + 28, end('stubcode')); put32(q + 32, addr('stubcode'))
        put32(q + 36, end('stubdata')); put32(q + 40, addr('stubdata'))
        put32(q + 44, 0); put32(q + 48, 0); put32(q + 52, 0)
        put32(q + 56, end('main_type1')); put32(q + 60, addr('main_type1'))
        put32(q + 64, end('main_type4')); put32(q + 68, addr('main_type4'))
        put32(q + 72, MARKER2)
    else:
        raise ValueError(layout)
    return bytes(image), blobs


def run_case(layout):
    image, blobs = build_image(layout)
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, 'nwm.code')
        out = os.path.join(td, 'wifi')
        with open(src, 'wb') as f:
            f.write(image)
        r = subprocess.run([sys.executable, EXTRACT, src, out],
                           capture_output=True, text=True)
        assert r.returncode == 0, 'extractor failed (%s): %s' % (layout, r.stderr)
        manifest = open(os.path.join(out, 'manifest.txt')).read()
        assert 'pool_layout=%s' % layout in manifest, manifest
        for name, data in blobs.items():
            fname = name + '.bin'
            got = open(os.path.join(out, fname), 'rb').read()
            assert got == data, '%s mismatch for layout %s' % (fname, layout)
            assert ('%s %d ' % (fname, len(data))) in manifest, manifest


def run_invalid():
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, 'bad.code')
        out = os.path.join(td, 'wifi')
        with open(src, 'wb') as f:
            f.write(b'\x00' * 0x20000)
        r = subprocess.run([sys.executable, EXTRACT, src, out],
                           capture_output=True, text=True)
        assert r.returncode != 0 and 'no valid NWM firmware pool' in r.stderr, r.stderr
        assert not os.path.exists(os.path.join(out, 'stubdata.bin'))


def main():
    # In-process parser tests (faster, also verifies candidate detection).
    for layout in ('newer', 'older'):
        image, blobs = build_image(layout)
        found = list(ex.parse_large_pools(image))
        assert len(found) == 1 and found[0][0] == layout, found
        run_case(layout)
    run_invalid()
    print('all NWM extractor tests passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
