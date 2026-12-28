#!/usr/bin/env python3
"""Teste sintetico do scanner C: propagacao de estado por branch (loop header).

Monta um blob Thumb onde r1 = 0x04000128 e carregado antes de um branch
incondicional que pula codigo morto ate o ldrh; o scanner linear antigo
(Python) perde o acesso, o scanner C com estados pendentes encontra.
"""
from __future__ import annotations

import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def main() -> int:
    # 0x00: ldr r1,[pc,#0] -> literal em 0x04
    # 0x02: b 0x08 (imm11=1 -> 2+4+2)
    # 0x04: .word 0x04000128
    # 0x08: ldrh r2,[r1,#0]  (site esperado)
    # 0x0A: bx lr
    blob = struct.pack("<HHIHH", 0x4900, 0xE001, 0x04000128, 0x880A, 0x4770)
    path = HERE / "test_pending_blob.bin"
    path.write_bytes(blob)
    res = subprocess.run([str(HERE / "scan_c_host"), str(path)], capture_output=True, text=True, check=True)
    lines = res.stdout.splitlines()
    found = any(line.startswith("thumb 08000008 0000880A 04000128") for line in lines)
    # Python deve perder (reset no branch)
    sys.path.insert(0, str(HERE))
    import scan_sio
    py = scan_sio.SioScanner(blob, base=0x08000000).scan()
    print(f"C found={found} ({len(lines)} sites)  python={len(py)} sites")
    if not found:
        print(res.stdout)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
