#!/usr/bin/env python3
"""Anexa a tabela de sites + descritor OAFLRFU1 a uma ROM do rfu_probe.

Uso:
    py -3 append_sites.py ROM_CLEAN.gba SITES.json ROM_FINAL.gba

Formato da tabela (ShimSiteTable, little-endian):
    u32 magic = 'SITE' (0x45544953), u32 version = 1,
    u32 countThumb, u32 countArm,
    ShimSite thumb[128], ShimSite arm[128]   (cada ShimSite: origInstr, addr)

Descritor procurado pelo firmware:
    u32 0x4C46414F "OAFL", u32 0x31554652 "RFU1",
    u32 tableAddr (GBA), u32 countThumb, u32 countArm
"""
from __future__ import annotations

import json
import struct
import sys

ROM_BASE = 0x08000000
MAX_SITES = 128
TABLE_MAGIC = 0x45544953


def main(argv: list[str]) -> int:
    if len(argv) != 4:
        print(__doc__, file=sys.stderr)
        return 2
    clean_path, json_path, out_path = argv[1:]
    rom = bytearray(open(clean_path, "rb").read())
    sites = json.load(open(json_path, "r", encoding="utf-8"))
    if isinstance(sites, dict):
        sites = sites.get("sites", [])

    thumb = sorted((s for s in sites if s["mode"] == "thumb"), key=lambda s: s["address"])
    arm = sorted((s for s in sites if s["mode"] == "arm"), key=lambda s: s["address"])
    if len(thumb) > MAX_SITES:
        print(f"ERRO: {len(thumb)} sites Thumb > {MAX_SITES}", file=sys.stderr)
        return 1
    if len(arm) > MAX_SITES:
        print(f"ERRO: {len(arm)} sites ARM > {MAX_SITES}", file=sys.stderr)
        return 1

    def raw_insn(site: dict) -> int:
        v = site["raw_insn"]
        if isinstance(v, str):
            return int(v, 0)
        return int(v)

    table = bytearray()
    table += struct.pack("<IIII", TABLE_MAGIC, 1, len(thumb), len(arm))
    for mode_sites in (thumb, arm):
        entries = [(raw_insn(s) & 0xFFFFFFFF, s["address"] & 0xFFFFFFFF) for s in mode_sites]
        entries += [(0, 0)] * (MAX_SITES - len(entries))
        for orig, addr in entries:
            table += struct.pack("<II", orig, addr)
    assert len(table) == 16 + 2 * MAX_SITES * 8

    while len(rom) & 3:
        rom.append(0)
    table_addr = ROM_BASE + len(rom)
    rom += table
    rom += struct.pack("<IIIII", 0x4C46414F, 0x31554652, table_addr, len(thumb), len(arm))
    open(out_path, "wb").write(rom)
    print(f"rfu_probe: thumb sites {len(thumb)}, arm sites {len(arm)}, "
          f"table @ 0x{table_addr:08X}, final size {len(rom)}")
    for s in thumb[:6]:
        print(f"  T {s['address']:08X} {s['raw_insn']:#06x} {s['mnemonic']}")
    for s in arm[:6]:
        print(f"  A {s['address']:08X} {s['raw_insn']:#010x} {s['mnemonic']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
