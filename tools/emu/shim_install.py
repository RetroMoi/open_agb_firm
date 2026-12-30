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

try:
    from link_cable import locate_cable, patch_cable_image
except ImportError:  # imported as tools.emu.shim_install
    from .link_cable import locate_cable, patch_cable_image

ROM_BASE = 0x08000000
ROM_WINDOW_SIZE = 0x02000000  # 32 MiB GBA ROM window (FCRAM cave lives here)
SHIM_CAVE_BASE = 0x09F00000
SHIM_BLOB_MAX = 0x00008000
SHIM_TABLE_BASE = 0x09F08000
SHIM_SITE_TABLE_MAGIC = 0x45544953  # 'SITE'
SHIM_SITE_TABLE_VERSION2 = 2
SHIM_SITE_TABLE_VERSION3 = 3
SHIM_SWIT_BASE = 0x80
SHIM_V3_MAX_THUMB = 128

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
    # Locate the virtual link-cable hooks on the pristine padded ROM, before
    # the SIO scanner patches instructions inside the same link functions.
    cable = locate_cable(padded)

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

    # Preferred v3 table: class-indexed traps (unique original instruction
    # per class). Thumb classes are limited to 128 (SWI imm 0x80..0xFF);
    # fall back to the address-keyed v2 table if a ROM exceeds that.
    thumb_orig = []
    thumb_cls = {}
    arm_orig = []
    arm_cls = {}
    v3ok = True
    for _addr, raw in thumb_sites:
        if raw not in thumb_cls:
            if len(thumb_orig) >= SHIM_V3_MAX_THUMB:
                v3ok = False
                break
            thumb_cls[raw] = len(thumb_orig)
            thumb_orig.append(raw)
    if v3ok:
        for _addr, raw in arm_sites:
            if raw not in arm_cls:
                if len(arm_orig) >= 0x10000:
                    v3ok = False
                    break
                arm_cls[raw] = len(arm_orig)
                arm_orig.append(raw)

    for addr, raw in thumb_sites:
        off = addr - ROM_BASE
        if off + 2 > rom_size:
            continue
        if v3ok:
            patched = 0xDF00 | (SHIM_SWIT_BASE + thumb_cls[raw])
        else:
            patched = 0xDF80
        image[off:off + 2] = struct.pack('<H', patched)
    for addr, raw in arm_sites:
        off = addr - ROM_BASE
        if off + 4 > rom_size:
            continue
        if v3ok:
            patched = (raw & 0xF0000000) | 0x0F000000 | 0x00800000 | arm_cls[raw]
        else:
            patched = (raw & 0xF0000000) | 0x0F800000
        image[off:off + 4] = struct.pack('<I', patched)

    # Shim blob + site table in the cave.
    cave_off = SHIM_CAVE_BASE - ROM_BASE
    image[cave_off:cave_off + len(blob)] = blob
    tbl_off = SHIM_TABLE_BASE - ROM_BASE
    if v3ok:
        table = bytearray(0x110)
        struct.pack_into('<4I', table, 0, SHIM_SITE_TABLE_MAGIC, 3,
                         len(thumb_orig), len(arm_orig))
        for i, raw in enumerate(thumb_orig):
            struct.pack_into('<H', table, 0x10 + 2 * i, raw)
        for raw in arm_orig:
            table += struct.pack('<I', raw)
        table_version = 3
    else:
        table = bytearray(struct.pack('<4I', SHIM_SITE_TABLE_MAGIC,
                                      SHIM_SITE_TABLE_VERSION2,
                                      len(thumb_sites), len(arm_sites)))
        for addr, raw in thumb_sites:
            table += struct.pack('<2I', addr, raw)
        for addr, raw in arm_sites:
            table += struct.pack('<2I', addr, raw)
        table_version = 2
    if tbl_off + len(table) > ROM_WINDOW_SIZE:
        raise ValueError('site table does not fit in ROM window')
    image[tbl_off:tbl_off + len(table)] = table

    # Virtual link cable hooks: applied after the SIO site patches so the SWI
    # entries and LinkMain2 BL/GetSioMultiSi stubs win where they overlap.
    cable_ok = False
    if cable is not None:
        cable_ok = patch_cable_image(image, cable)
    meta = {
        'rom_size': rom_size,
        'handler_addr': handler_addr,
        'count_thumb': len(thumb_sites),
        'count_arm': len(arm_sites),
        'table_version': table_version,
        'thumb_classes': len(thumb_orig),
        'arm_classes': len(arm_orig),
        'blob_size': len(blob),
        'table_size': len(table),
        'cable': cable_ok,
        'cable_fp': ('EF' if cable['emeraldFrlg'] else 'RS') if cable_ok else None,
        'cable_lo': cable['cableLo'] if cable_ok else 0,
        'cable_hi': cable['cableHi'] if cable_ok else 0,
    }
    if verbose:
        print('installed shim: %d thumb + %d arm sites, blob %d B, table %d B, handler 0x%08X%s' %
              (meta['count_thumb'], meta['count_arm'], meta['blob_size'],
               meta['table_size'], meta['handler_addr'],
               (', cable %s %06X..%06X' % (meta['cable_fp'], meta['cable_lo'], meta['cable_hi']))
               if cable_ok else ''))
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
