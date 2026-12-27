#!/usr/bin/env python3
"""Le e mostra o resultado do swi_probe (oaf_overlay + mailbox ARM9).

Uso:
    py -3 tools/probe/read_swi_sav.py CAMINHO/swi_probe.sav
"""

from __future__ import annotations

import struct
import sys

SWI_PROBE_MAGIC = 0x50495753  # "SWIP"
SWI_PROBE_VERSION = 2

FIELDS = [
    "magic", "version", "mb_ready", "ping_count", "ping_ok", "ping_bad",
    "ping_cycles_avg", "ping_cycles_max",
    "vblank_before_ticks", "vblank_before_ok", "cpuset_before_ok", "cpufast_before_ok",
    "set_status", "vect_set_0", "vect_set_1",
    "t80_in", "t80_out", "t81_in", "t81_out",
    "a80_in", "a80_out", "a81_in", "a81_out",
    "vblank_after_ticks", "vblank_after_ok", "cpuset_after_ok", "cpufast_after_ok",
    "clr_status", "vect_clr_0", "vect_clr_1",
    "hb_first", "hb_last",
    "checksum",
]
TOTAL_SIZE = 4 * len(FIELDS)  # 132 bytes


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
        raise ValueError(f"versao nao suportada: {r['version']}")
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
        ("heartbeat ARM9 ativo (hb mudou)", r["hb_last"] != r["hb_first"]),
        ("mailbox respondeu (mb_ready)", r["mb_ready"] == 1),
        ("pings 32/32", r["ping_ok"] == r["ping_count"] and r["ping_bad"] == 0),
        ("BIOS antes: VBlankIntrWait", r["vblank_before_ok"] == 1),
        ("BIOS antes: CpuSet", r["cpuset_before_ok"] == 1),
        ("BIOS antes: CpuFastSet", r["cpufast_before_ok"] == 1),
        ("SET_SWI status OK", r["set_status"] == 0),
        ("vetor SWI = E59FF00C", r["vect_set_0"] == 0xE59FF00C),
        ("Thumb SWI 0x80", r["t80_out"] == (r["t80_in"] + 0x100) & 0xFFFFFFFF),
        ("Thumb SWI 0x81", r["t81_out"] == (r["t81_in"] + 0x200) & 0xFFFFFFFF),
        ("ARM SWI 0x80", r["a80_out"] == (r["a80_in"] + 0x100) & 0xFFFFFFFF),
        ("ARM SWI 0x81", r["a81_out"] == (r["a81_in"] + 0x200) & 0xFFFFFFFF),
        ("BIOS depois: VBlankIntrWait", r["vblank_after_ok"] == 1),
        ("BIOS depois: CpuSet", r["cpuset_after_ok"] == 1),
        ("BIOS depois: CpuFastSet", r["cpufast_after_ok"] == 1),
        ("CLR_SWI status OK", r["clr_status"] == 0),
        ("vetor SWI restaurado (EA00004C)", r["vect_clr_0"] == 0xEA00004C),
    ]

    print(f"swi_probe v{r['version']} - checksum: {'OK' if r['checksum_ok'] else 'FALHOU'}")
    for name, ok in checks:
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}")
    print()
    print("Detalhes:")
    print(f"  mailbox: ping ok={r['ping_ok']} bad={r['ping_bad']} "
          f"avg={r['ping_cycles_avg']} ciclos max={r['ping_cycles_max']} ciclos")
    print(f"  vect_set: [{r['vect_set_0']:08X}, {r['vect_set_1']:08X}] "
          f"vect_clr: [{r['vect_clr_0']:08X}, {r['vect_clr_1']:08X}]")
    print(f"  Thumb: 80 {r['t80_in']:04X}->{r['t80_out']:04X}  "
          f"81 {r['t81_in']:04X}->{r['t81_out']:04X}")
    print(f"  ARM:   80 {r['a80_in']:04X}->{r['a80_out']:04X}  "
          f"81 {r['a81_in']:04X}->{r['a81_out']:04X}")
    print(f"  VBlankIntrWait: antes={r['vblank_before_ticks']} ticks, "
          f"depois={r['vblank_after_ticks']} ticks (3 frames ~ 842688 ciclos)")
    print(f"  heartbeat ARM9: antes={r['hb_first']} depois={r['hb_last']}")
    print(f"  set_status={r['set_status']} clr_status={r['clr_status']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
