#!/usr/bin/env python3
"""Le e mostra o resultado do cave_probe salvo em SRAM (.sav do open_agb_firm).

Uso:
    py -3 tools/probe/read_cave_sav.py CAMINHO/cave_probe.sav
"""
import struct
import sys

MAGIC = 0x50564143  # "CAVP"
VERSION = 1
NUM_TESTS = 4
TEST_FMT = "<10I"
TEST_SIZE = struct.calcsize(TEST_FMT)
HEADER_SIZE = 12
TESTS_OFF = HEADER_SIZE
EXTRA_OFF = TESTS_OFF + NUM_TESTS * TEST_SIZE  # sram_ok, any_writable
CHECKSUM_OFF = EXTRA_OFF + 8
TOTAL_SIZE = CHECKSUM_OFF + 4
KEYS = ("addr", "orig", "wr32_1", "rd32_1", "rd32_2", "wr16", "rd16", "wr8", "rd8", "writable")


def fnv1a_words(data: bytes) -> int:
    h = 2166136261
    for (w,) in struct.iter_unpack("<I", data):
        h ^= w
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def main() -> int:
    if len(sys.argv) < 2:
        print("uso: read_cave_sav.py arquivo.sav")
        return 2
    data = open(sys.argv[1], "rb").read()
    if len(data) < TOTAL_SIZE:
        print("arquivo pequeno demais: %d bytes" % len(data))
        return 1
    magic, version, test_count = struct.unpack_from("<3I", data, 0)
    if magic != MAGIC or version != VERSION:
        print("magic/versao invalidos: %08X v%u" % (magic, version))
        return 1
    checksum = struct.unpack_from("<I", data, CHECKSUM_OFF)[0]
    calc = fnv1a_words(data[:CHECKSUM_OFF])
    sram_ok, any_writable = struct.unpack_from("<2I", data, EXTRA_OFF)
    print("cave_probe v%u: checksum=%s sram_ok=%u any_writable=%s" % (
        version, "OK" if checksum == calc else "BAD (%08X != %08X)" % (checksum, calc),
        sram_ok, "YES" if any_writable else "NO"))
    for i in range(min(test_count, NUM_TESTS)):
        vals = struct.unpack_from(TEST_FMT, data, TESTS_OFF + i * TEST_SIZE)
        t = dict(zip(KEYS, vals))
        print("  [%u] addr=%08X %s orig=%08X wr32=%08X rd32=%08X rd32_delay=%08X "
              "wr16=%08X rd16=%08X wr8=%08X rd8=%08X" % (
                  i, t["addr"], "WRITABLE" if t["writable"] else "readonly",
                  t["orig"], t["wr32_1"], t["rd32_1"], t["rd32_2"],
                  t["wr16"], t["rd16"], t["wr8"], t["rd8"]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
