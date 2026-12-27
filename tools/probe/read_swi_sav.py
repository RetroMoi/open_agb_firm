#!/usr/bin/env python3
"""Le e mostra o resultado do swi_probe v3 (overlay persistente + vetor SWI via PXI).

Uso:
    py -3 tools/probe/read_swi_sav.py CAMINHO/swi_probe.sav
"""

from __future__ import annotations

import struct
import sys

SWI_PROBE_MAGIC = 0x50495753  # "SWIP"
SWI_PROBE_VERSION = 3

FIELDS = [
    "magic", "version",
    "bios_vblank_ticks", "bios_vblank_ok", "bios_cpuset_ok",
    "bios_cpufast_ok", "bios_armcpuset_ok",
    "t80_in", "t80_out", "t81_in", "t81_out",
    "a80_in", "a80_out", "a81_in", "a81_out",
    "checksum",
]
TOTAL_SIZE = 4 * len(FIELDS)  # 64 bytes


def fnv1a_words(data: bytes) -> int:
    h = 2166136261
    for (w,) in struct.iter_unpack("<I", data):
        h ^= w
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def parse_sav(data: bytes) -> dict:
    if len(data) < TOTAL_SIZE:
        raise ValueError(f"arquivo pequeno demais: {len(data)} bytes")
    vals = struct.unpack_from(f"<{len(FIELDS)}I", data, 0)
    r = dict(zip(FIELDS, vals))
    if r["magic"] != SWI_PROBE_MAGIC:
        raise ValueError(f"magic invalido: 0x{r['magic']:08X} (esperado 0x{SWI_PROBE_MAGIC:08X})")
    if r["version"] != SWI_PROBE_VERSION:
        raise ValueError(f"versao nao suportada: {r['version']} (esperado {SWI_PROBE_VERSION})")
    r["checksum_ok"] = (r["checksum"] == fnv1a_words(data[:TOTAL_SIZE - 4]))
    return r


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print("Uso: py -3 read_swi_sav.py CAMINHO/swi_probe.sav", file=sys.stderr)
        return 2
    with open(argv[1], "rb") as f:
        data = f.read()
    try:
        r = parse_sav(data)
    except ValueError as e:
        print(f"ERRO: {e}", file=sys.stderr)
        return 1

    checks = [
        ("checksum", r["checksum_ok"]),
        ("BIOS VBlankIntrWait (Thumb, via hook)", r["bios_vblank_ok"] == 1),
        ("BIOS CpuSet (Thumb, via hook)", r["bios_cpuset_ok"] == 1),
        ("BIOS CpuFastSet (Thumb, via hook)", r["bios_cpufast_ok"] == 1),
        ("BIOS CpuSet (ARM, via hook)", r["bios_armcpuset_ok"] == 1),
        ("Thumb SWI 0x80 (r0 += 0x100)", r["t80_out"] == (r["t80_in"] + 0x100) & 0xFFFFFFFF),
        ("Thumb SWI 0x81 (r0 += 0x200)", r["t81_out"] == (r["t81_in"] + 0x200) & 0xFFFFFFFF),
        ("ARM SWI 0x80 (r0 += 0x100)", r["a80_out"] == (r["a80_in"] + 0x100) & 0xFFFFFFFF),
        ("ARM SWI 0x81 (r0 += 0x200)", r["a81_out"] == (r["a81_in"] + 0x200) & 0xFFFFFFFF),
    ]

    print(f"swi_probe v{r['version']} - checksum: {'OK' if r['checksum_ok'] else 'FALHOU'}")
    for name, ok in checks:
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}")
    print()
    print(f"  VBlankIntrWait: {r['bios_vblank_ticks']} ticks (3 frames ~ 842688)")
    print(f"  Thumb: 80 {r['t80_in']:04X}->{r['t80_out']:04X}  "
          f"81 {r['t81_in']:04X}->{r['t81_out']:04X}")
    print(f"  ARM:   80 {r['a80_in']:04X}->{r['a80_out']:04X}  "
          f"81 {r['a81_in']:04X}->{r['a81_out']:04X}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
