#!/usr/bin/env python3
"""Le e mostra o resultado do sio_probe salvo em SRAM (.sav do open_agb_firm).

Uso:
    py -3 tools/probe/read_sav.py CAMINHO/sio_probe.sav

O arquivo .sav gerado pelo open_agb_firm tem o tamanho do save (256 KiB para
SRAM 256k); o ProbeResult fica nos primeiros bytes (offset 0 da SRAM).
"""

from __future__ import annotations

import struct
import sys

PROBE_MAGIC = 0x504F4953  # "SIOP"
PROBE_VERSION = 1
MAX_TESTS = 10
MAX_GPIO = 12

# Layout C (little-endian):
#   u32 magic, version, test_count;
#   ProbeTest tests[10];   // 12 x u32 cada = 48 bytes
#   u32 gpio_count;
#   ProbeGpio gpio[12];    // 4 x u16 cada = 8 bytes
#   u32 irq_count, irq_if_seen, irq_rx, irq_cycles;
#   u32 multi_siocnt, multi_rcnt;
#   u32 checksum;
TEST_FMT = "<12I"
TEST_SIZE = struct.calcsize(TEST_FMT)
GPIO_FMT = "<4H"
GPIO_SIZE = struct.calcsize(GPIO_FMT)

HEADER_SIZE = 12
TESTS_OFF = HEADER_SIZE
GPIO_COUNT_OFF = TESTS_OFF + MAX_TESTS * TEST_SIZE
GPIO_OFF = GPIO_COUNT_OFF + 4
IRQ_OFF = GPIO_OFF + MAX_GPIO * GPIO_SIZE
MULTI_OFF = IRQ_OFF + 16
CHECKSUM_OFF = MULTI_OFF + 8
TOTAL_SIZE = CHECKSUM_OFF + 4


def fnv1a_words(data: bytes) -> int:
    h = 2166136261
    for (w,) in struct.iter_unpack("<I", data):
        h ^= w
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def parse_sav(data: bytes) -> dict:
    if len(data) < TOTAL_SIZE:
        raise ValueError(f"arquivo pequeno demais: {len(data)} bytes")

    magic, version, test_count = struct.unpack_from("<3I", data, 0)
    if magic != PROBE_MAGIC:
        raise ValueError(f"magic invalido: 0x{magic:08X} (esperado 0x{PROBE_MAGIC:08X})")
    if version != PROBE_VERSION:
        raise ValueError(f"versao nao suportada: {version}")

    checksum = struct.unpack_from("<I", data, CHECKSUM_OFF)[0]
    calc = fnv1a_words(data[:CHECKSUM_OFF])
    checksum_ok = checksum == calc

    tests = []
    for i in range(min(test_count, MAX_TESTS)):
        vals = struct.unpack_from(TEST_FMT, data, TESTS_OFF + i * TEST_SIZE)
        keys = (
            "id", "cfg", "tx", "siocnt_after_start", "polls", "cycles",
            "siocnt_final", "iflags", "rx32", "rx8", "extra", "timeout",
        )
        tests.append(dict(zip(keys, vals)))

    gpio_count = struct.unpack_from("<I", data, GPIO_COUNT_OFF)[0]
    gpio = []
    for i in range(min(gpio_count, MAX_GPIO)):
        wr, rd, siocnt_rd, _ = struct.unpack_from(GPIO_FMT, data, GPIO_OFF + i * GPIO_SIZE)
        gpio.append({"wr": wr, "rd": rd, "siocnt_rd": siocnt_rd})

    irq_count, irq_if_seen, irq_rx, irq_cycles = struct.unpack_from("<4I", data, IRQ_OFF)
    multi_siocnt, multi_rcnt = struct.unpack_from("<2I", data, MULTI_OFF)

    return {
        "version": version,
        "checksum_ok": checksum_ok,
        "checksum": checksum,
        "checksum_calc": calc,
        "tests": tests,
        "gpio": gpio,
        "irq": {
            "count": irq_count,
            "if_seen": irq_if_seen,
            "rx": irq_rx,
            "cycles": irq_cycles,
        },
        "multi": {"siocnt": multi_siocnt, "rcnt": multi_rcnt},
    }


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print("Uso: py -3 read_sav.py CAMINHO\\sio_probe.sav", file=sys.stderr)
        return 2
    with open(argv[1], "rb") as f:
        data = f.read()

    try:
        r = parse_sav(data)
    except ValueError as e:
        print(f"ERRO: {e}", file=sys.stderr)
        return 1

    print(f"sio_probe v{r['version']} - checksum: "
          f"{'OK' if r['checksum_ok'] else 'FALHOU'} "
          f"(0x{r['checksum']:08X} vs 0x{r['checksum_calc']:08X})")
    print()
    print("== Testes de transferencia ==")
    print("id  cfg   timeout polls  ciclos  s_after s_final IF     rx32       rx8   extra")
    for t in r["tests"]:
        print(f"{t['id']:<3} {t['cfg']:04X}  {t['timeout']:<7} "
              f"{t['polls']:<6} {t['cycles']:<7} "
              f"{t['siocnt_after_start']:04X}    {t['siocnt_final']:04X}    "
              f"{t['iflags']:04X}   {t['rx32']:08X} {t['rx8']:04X}  {t['extra']:08X}")
    print()
    print("== GPIO / RCNT ==")
    print(" #  wr    rd    siocnt_rd")
    for i, g in enumerate(r["gpio"]):
        print(f"{i:<2}  {g['wr']:04X}  {g['rd']:04X}  {g['siocnt_rd']:04X}")
    print()
    irq = r["irq"]
    print(f"== IRQ serial == count={irq['count']} if_seen=0x{irq['if_seen']:04X} "
          f"rx=0x{irq['rx']:08X} cycles={irq['cycles']}")
    print(f"== Multi snapshot == SIOCNT=0x{r['multi']['siocnt']:04X} "
          f"RCNT=0x{r['multi']['rcnt']:04X}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
