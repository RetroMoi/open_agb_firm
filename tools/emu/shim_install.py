#!/usr/bin/env python3
"""Prepare a GBA ROM image with the RFU shim installed, mirroring what
open_agb_firm does in source/arm11/open_agb_firm.c (fixRomPadding +
setupRfuShimScanned) when `wirelessShim=true`.

Output: a 32 MiB ROM window image (0x08000000..0x0A000000) with:
  - the padded ROM (0xFF fill, 1 MiB mirrored 4x like open_agb_firm),
  - all SIO trap sites patched to SWI 0x80 (Thumb 0xDF80 / ARM cond|0x0F800000),
  - the shim blob copied to SHIM_CAVE_BASE (0x09F00000),
  - the v2 site table at SHIM_SITE_TABLE_BASE (0x09F08000).

The exception-vector overlay / SWI+IRQ hooks (LGY_setGbaSwiHook) live in the
emulated BIOS image (see gba.py), not in the ROM.
"""

import os
import struct
import subprocess
import tempfile

ROM_BASE = 0x08000000
ROM_WINDOW_SIZE = 0x02000000  # 32 MiB GBA ROM window (FCRAM cave lives here)
SHIM_CAVE_BASE = 0x09F00000
SHIM_BLOB_MAX = 0x00008000
SHIM_TABLE_BASE = 0x09F08000
SHIM_SITE_TABLE_MAGIC = 0x45544953  # 'SITE'
SHIM_SITE_TABLE_VERSION2 = 2
SHIM_SWIT_BASE = 0x80

DEFAULT_SHIM_BIN = os.path.join(os.path.dirname(__file__), '..', '..', 'shim', 'shim.bin')
DEFAULT_SCAN_HOST = os.path.join(os.path.dirname(__file__), '..', 'sio_trap', 'scan_c_host')


def next_pow2(n: int) -> int:
    p = 1
    while p < n:
        p <<= 1
    return p


def pad_rom(rom: bytes) -> tuple[bytes, int]:
    """Same padding as open_agb_firm fixRomPadding: 0xFF up to next power of
    two (minimum 1 MiB). Returns (padded_rom, rom_size)."""
    rom_size = max(next_pow2(len(rom)), 0x100000)
    padded = bytearray(b'\xFF' * rom_size)
    padded[:len(rom)] = rom
    return bytes(padded), rom_size


def scan_sites(padded_rom: bytes, scan_host: str = DEFAULT_SCAN_HOST):
    """Run the C SIO scanner (same code as ARM11) over the padded ROM."""
    with tempfile.NamedTemporaryFile(suffix='.gba', delete=False) as tf:
        tf.write(padded_rom)
        tmp_path = tf.name
    try:
        out = subprocess.run([scan_host, tmp_path], check=True,
                             capture_output=True, text=True).stdout
    finally:
        try:
            os.unlink(tmp_path)
        except OSError:
            pass
    sites = []
    for line in out.splitlines():
        p = line.split()
        if len(p) < 4:
            continue
        mode = p[0]
        addr = int(p[1], 16)
        raw = int(p[2], 16)
        if mode in ('thumb', 'arm'):
            sites.append((mode, addr, raw))
    return sites


def build_install_image(rom_path: str, shim_bin_path: str = DEFAULT_SHIM_BIN,
                        scan_host: str = DEFAULT_SCAN_HOST, verbose: bool = False):
    """Build the 32 MiB ROM image with shim + v2 table + patched sites.

    Returns (image_bytes, meta_dict)."""
    with open(rom_path, 'rb') as f:
        rom = f.read()
    padded, rom_size = pad_rom(rom)
    if rom_size > SHIM_CAVE_BASE - ROM_BASE:
        raise ValueError('ROM too big for the cave at 0x09F00000')

    with open(shim_bin_path, 'rb') as f:
        blob = f.read()
    if len(blob) > SHIM_BLOB_MAX:
        raise ValueError('shim blob too big')
    magic, version, handler_addr = struct.unpack_from('<3I', blob, 0)
    if magic != 0x5346414F or version != 1:
        raise ValueError('bad shim header')

    # ROM window: open-bus-ish fill, padded ROM, 1 MiB mirrors like open_agb_firm.
    image = bytearray(b'\xFF' * ROM_WINDOW_SIZE)
    image[0:rom_size] = padded
    if rom_size == 0x100000:
        for m in range(1, 4):
            image[m * rom_size:(m + 1) * rom_size] = padded

    sites = scan_sites(padded, scan_host)
    thumb_sites = sorted([(a, raw & 0xFFFF) for (m, a, raw) in sites if m == 'thumb'],
                         key=lambda t: t[0])
    arm_sites = sorted([(a, raw & 0xFFFFFFFF) for (m, a, raw) in sites if m == 'arm'],
                       key=lambda t: t[0])

    for addr, raw in thumb_sites:
        off = addr - ROM_BASE
        if off + 2 > rom_size:
            continue
        image[off:off + 2] = struct.pack('<H', 0xDF80)
    for addr, raw in arm_sites:
        off = addr - ROM_BASE
        if off + 4 > rom_size:
            continue
        patched = (raw & 0xF0000000) | 0x0F800000
        image[off:off + 4] = struct.pack('<I', patched)

    # Shim blob + v2 site table in the cave.
    cave_off = SHIM_CAVE_BASE - ROM_BASE
    image[cave_off:cave_off + len(blob)] = blob
    tbl_off = SHIM_TABLE_BASE - ROM_BASE
    hdr = struct.pack('<4I', SHIM_SITE_TABLE_MAGIC, SHIM_SITE_TABLE_VERSION2,
                      len(thumb_sites), len(arm_sites))
    table = bytearray(hdr)
    for addr, raw in thumb_sites:
        table += struct.pack('<2I', addr, raw)
    for addr, raw in arm_sites:
        table += struct.pack('<2I', addr, raw)
    if tbl_off + len(table) > ROM_WINDOW_SIZE:
        raise ValueError('site table does not fit in ROM window')
    image[tbl_off:tbl_off + len(table)] = table

    meta = {
        'rom_size': rom_size,
        'handler_addr': handler_addr,
        'count_thumb': len(thumb_sites),
        'count_arm': len(arm_sites),
        'blob_size': len(blob),
        'table_size': len(table),
    }
    if verbose:
        print('installed shim: %d thumb + %d arm sites, blob %d B, table %d B, handler 0x%08X' %
              (meta['count_thumb'], meta['count_arm'], meta['blob_size'],
               meta['table_size'], meta['handler_addr']))
    return bytes(image), meta


if __name__ == '__main__':
    import sys
    rom = sys.argv[1] if len(sys.argv) > 1 else '/mnt/c/Users/santa/references/roms/LinkRawWireless_demo.gba'
    out = sys.argv[2] if len(sys.argv) > 2 else None
    img, meta = build_install_image(rom, verbose=True)
    if out:
        with open(out, 'wb') as f:
            f.write(img)
        print('wrote', out, len(img))
