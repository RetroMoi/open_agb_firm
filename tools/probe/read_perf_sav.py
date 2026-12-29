#!/usr/bin/env python3
"""Le e mostra o resultado do perf_probe salvo em SRAM (.sav do open_agb_firm).

Uso:
    py -3 tools/probe/read_perf_sav.py CAMINHO/perf_probe.sav
"""
import struct
import sys

MAGIC = 0x46524550  # "PERF"
VERSION = 1
FMT = "<20I"
SIZE = struct.calcsize(FMT)
KEYS = (
    "magic", "version", "frames", "vblank_irqs", "timer_irqs", "frame_ticks",
    "cpu_iters", "cpu_ticks", "dma_words", "dma_ticks", "dma_ok",
    "input_polls", "input_changes", "input_last", "sio_reads", "sio_ticks",
    "sio_sum", "sio_ok", "sram_ok", "checksum",
)


def fnv1a_words(data: bytes) -> int:
    h = 2166136261
    for (w,) in struct.iter_unpack("<I", data):
        h ^= w
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def parse(data: bytes) -> dict:
    if len(data) < SIZE:
        raise ValueError("arquivo pequeno demais: %d bytes" % len(data))
    vals = struct.unpack_from(FMT, data, 0)
    r = dict(zip(KEYS, vals))
    if r["magic"] != MAGIC or r["version"] != VERSION:
        raise ValueError("magic/versao invalidos: %08X v%u" % (r["magic"], r["version"]))
    calc = fnv1a_words(data[:SIZE - 4])
    r["checksum_calc"] = calc
    r["checksum_ok"] = (r["checksum"] == calc)
    return r


def format_result(r: dict) -> str:
    lines = []
    lines.append("perf_probe v%u: checksum=%s sram_ok=%u" % (
        r["version"], "OK" if r["checksum_ok"] else
        "BAD (%08X != %08X)" % (r["checksum"], r["checksum_calc"]), r["sram_ok"]))
    lines.append("  frames=%u vblank_irqs=%u timer3_irqs=%u frame_ticks@16.4kHz=%u "
                 "(~%.1f ms)" % (
                     r["frames"], r["vblank_irqs"], r["timer_irqs"], r["frame_ticks"],
                     r["frame_ticks"] * 1000.0 / 16384.0))
    lines.append("  cpu: iters/1frame=%u ticks@262kHz=%u (~%.1f ms)" % (
        r["cpu_iters"], r["cpu_ticks"], r["cpu_ticks"] * 1000.0 / 262144.0))
    lines.append("  dma: words=%u ok=%u ticks@16.78MHz=%u (~%.1f us)" % (
        r["dma_words"], r["dma_ok"], r["dma_ticks"],
        r["dma_ticks"] * 1e6 / 16777216.0))
    lines.append("  input: polls=%u changes=%u last=%03X" % (
        r["input_polls"], r["input_changes"], r["input_last"]))
    lines.append("  sio: reads=%u ticks@262kHz=%u (~%.1f us/read, ~%.0f cycles/read) sum=%08X" % (
        r["sio_reads"], r["sio_ticks"],
        (r["sio_ticks"] * 1e6 / 262144.0) / max(r["sio_reads"], 1),
        (r["sio_ticks"] * 64.0) / max(r["sio_reads"], 1), r["sio_sum"]))
    return "\n".join(lines)


def main() -> int:
    if len(sys.argv) < 2:
        print("uso: read_perf_sav.py arquivo.sav")
        return 2
    data = open(sys.argv[1], "rb").read()
    try:
        r = parse(data)
    except ValueError as e:
        print(e)
        return 1
    print(format_result(r))
    return 0 if r["checksum_ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
