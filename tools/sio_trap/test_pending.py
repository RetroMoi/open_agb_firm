#!/usr/bin/env python3
"""Testes sinteticos do scanner C (propagacao de estado por branch e setas de
valores condicionais).

1. Loop header Thumb: r1 = 0x04000128 carregado antes de um branch
   incondicional que pula codigo morto ate o ldrh; o scanner linear antigo
   (Python) perde o acesso, o scanner C com estados pendentes encontra.
2. Idiomas condicionais ARM (moveq/ldrne/ldreq/streq/strhne) escolhendo entre
   duas bases SIO: o scanner precisa expor os dois acessos.
"""
from __future__ import annotations

import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def run_scan(blob: bytes, name: str) -> list[str]:
    path = HERE / name
    path.write_bytes(blob)
    res = subprocess.run([str(HERE / "scan_c_host"), str(path)],
                         capture_output=True, text=True, check=True)
    return res.stdout.splitlines()


def main() -> int:
    failed = 0

    # 1. Loop header Thumb.
    # 0x00: ldr r1,[pc,#0] -> literal em 0x04
    # 0x02: b 0x08 (imm11=1 -> 2+4+2)
    # 0x04: .word 0x04000128
    # 0x08: ldrh r2,[r1,#0]  (site esperado)
    # 0x0A: bx lr
    blob = struct.pack("<HHIHH", 0x4900, 0xE001, 0x04000128, 0x880A, 0x4770)
    lines = run_scan(blob, "test_pending_blob.bin")
    found = any(line.startswith("thumb 08000008 0000880A 04000128") for line in lines)
    sys.path.insert(0, str(HERE))
    import scan_sio
    py = scan_sio.SioScanner(blob, base=0x08000000).scan()
    print(f"C found={found} ({len(lines)} sites)  python={len(py)} sites")
    if not found:
        print("\n".join(lines))
        failed += 1

    # 2. ARM conditional values: base register holds two possible constants.
    #    moveq r2,#0x04000000 ; ldrne r2,=0x04000100 ; streq [r2,#0x120] ; strhne [r2,#0x2a]
    arm_cond_base = struct.pack("<6II",
        0x03A02404,  # moveq r2, #0x04000000
        0x159F200C,  # ldrne r2, [pc, #0x0c] -> literal em 0x18
        0x05823120,  # streq r3, [r2, #0x120]
        0x11C232BA,  # strhne r3, [r2, #0x2a]
        0xE12FFF1E,  # bx lr
        0xE1A00000,  # nop
        0x04000100,  # literal
    )
    lines = run_scan(arm_cond_base, "test_cond_blob.bin")
    want_word = any(l.startswith("arm 08000008 05823120 04000120 4 0 0 0 3 2 0 288")
                    for l in lines)
    want_half = any(l.startswith("arm 0800000C 11C232BA 0400012A 2 0 0 1 3 2 0 42")
                    for l in lines)
    print(f"ARM conditional base: word={want_word} half={want_half}")
    if not (want_word and want_half):
        print("\n".join(lines))
        failed += 1

    # 3. ARM opposite-condition load must not erase the other branch's base:
    #    moveq r3,#0x04000000 ; ldrhne r3,[r2,#0x28] ; ldreq r3,[r3,#0x120]
    arm_cond_load = struct.pack("<5I",
        0x03A03404,  # moveq r3, #0x04000000
        0x11D232B8,  # ldrhne r3, [r2, #0x28]
        0x05933120,  # ldreq r3, [r3, #0x120]
        0xE12FFF1E,  # bx lr
        0xE1A00000,  # nop
    )
    lines = run_scan(arm_cond_load, "test_cond_load_blob.bin")
    want = any(l.startswith("arm 08000008 05933120 04000120 4 1 0 0 3 3 0 288")
               for l in lines)
    print(f"ARM conditional load: found={want}")
    if not want:
        print("\n".join(lines))
        failed += 1

    if failed:
        print(f"{failed} FAILURE(S)")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
