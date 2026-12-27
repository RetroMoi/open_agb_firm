#!/usr/bin/env python3
"""Le e mostra o resultado do rfu_probe v1 (shim RFU no ARM7).

Uso:
    py -3 tools/probe/read_rfu_sav.py CAMINHO/rfu_probe.sav
"""
from __future__ import annotations

import struct
import sys

MAGIC = 0x50554652  # "RFUP"
VERSION = 2
FIELDS = [
    "magic", "version", "flags", "sysver_val", "hoststat_val",
    "wait0", "wait1", "wait2", "err_header", "err_code",
    "disc0", "disc1", "disc2", "arm_val", "trap_count",
    "state_magic", "sio_siocnt", "sio_siodata32", "sio_rcnt",
    "tbl_magic", "tbl_thumb", "tbl_arm", "test_rd", "test_traps",
    "checksum",
]
TOTAL_SIZE = 4 * len(FIELDS)


def fnv1a_words(data: bytes) -> int:
    h = 2166136261
    for (w,) in struct.iter_unpack("<I", data):
        h ^= w
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def parse_sav(data: bytes) -> dict:
    if len(data) < TOTAL_SIZE:
        raise ValueError(f"arquivo pequeno demais: {len(data)} bytes")
    r = dict(zip(FIELDS, struct.unpack_from(f"<{len(FIELDS)}I", data, 0)))
    if r["magic"] != MAGIC:
        raise ValueError(f"magic invalido: 0x{r['magic']:08X} (esperado 0x{MAGIC:08X})")
    if r["version"] != VERSION:
        raise ValueError(f"versao nao suportada: {r['version']}")
    r["checksum_ok"] = (r["checksum"] == fnv1a_words(data[:TOTAL_SIZE - 4]))
    return r


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print("Uso: py -3 read_rfu_sav.py CAMINHO/rfu_probe.sav", file=sys.stderr)
        return 2
    data = open(argv[1], "rb").read()
    try:
        r = parse_sav(data)
    except ValueError as e:
        print(f"ERRO: {e}", file=sys.stderr)
        return 1

    f = r["flags"]
    checks = [
        ("checksum", r["checksum_ok"]),
        ("GPIO reset + login (10 passos) + HELLO", bool(f & (1 << 0))),
        ("SYSVER (0x12) = 0x00830117", bool(f & (1 << 1)) and r["sysver_val"] == 0x00830117),
        ("SYSSTAT (0x13) idle = 0", bool(f & (1 << 2))),
        ("SYSCFG (0x17)", bool(f & (1 << 3))),
        ("HOST_START (0x19) + SYSSTAT host", bool(f & (1 << 4))),
        ("HOST_ACCEPT (0x1a) = 0 clientes", bool(f & (1 << 5))),
        ("Wait no host (0x27) -> evento 0x99660128/0F0F/80000000",
         bool(f & (1 << 6)) and r["wait0"] == 0x99660128 and r["wait1"] == 0x00000F0F
         and r["wait2"] == 0x80000000),
        ("HOST_STOP + HOST_ACCEPT -> erro 0x996601EE/codigo 1",
         bool(f & (1 << 7)) and r["err_header"] == 0x996601EE and r["err_code"] == 1),
        ("Reset + Wait em IDLE -> evento 0x99660129/0F/80000000",
         bool(f & (1 << 8)) and r["disc0"] == 0x99660129 and r["disc1"] == 0x0000000F
         and r["disc2"] == 0x80000000),
        ("Acessos ARM ao SIODATA32 (arm_helpers.s)", bool(f & (1 << 9))
         and r["arm_val"] == 0x87654321),
        ("SRAM gravada/lida", bool(f & (1 << 10))),
    ]
    print(f"rfu_probe v{r['version']} - flags=0x{f & 0x7FF:04X}/0x07FF - "
          f"checksum: {'OK' if r['checksum_ok'] else 'FALHOU'}")
    for name, ok in checks:
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}")
    print()
    print(f"  sysver=0x{r['sysver_val']:08X} hoststat=0x{r['hoststat_val']:08X}")
    print(f"  wait(host)=0x{r['wait0']:08X} 0x{r['wait1']:08X} 0x{r['wait2']:08X}")
    print(f"  disc=0x{r['disc0']:08X} 0x{r['disc1']:08X} 0x{r['disc2']:08X}")
    print(f"  err=0x{r['err_header']:08X}/0x{r['err_code']:X} arm=0x{r['arm_val']:08X}")
    print(f"  trap_count={r['trap_count']}")
    print(f"  diag: state_magic=0x{r['state_magic']:08X} "
          f"tbl_magic=0x{r['tbl_magic']:08X} counts={r['tbl_thumb']}/{r['tbl_arm']}")
    print(f"        test_rd=0x{r['test_rd']:08X} test_traps={r['test_traps']} "
          f"siocnt=0x{r['sio_siocnt']:04X} rcnt=0x{r['sio_rcnt']:04X} "
          f"siodata32=0x{r['sio_siodata32']:08X}")
    if r["state_magic"] != 0x4D494853:
        print("  ATENCAO: state_magic != 'SHIM' -> o handler SWI nunca inicializou o shim")
    elif r["tbl_magic"] != 0x45544953:
        print("  ATENCAO: tbl_magic != 'SITE' -> tabela de sites nao visivel no GBA")
    elif r["test_rd"] != 0x11223344:
        print("  ATENCAO: trap basico falhou (test_rd != 0x11223344)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
