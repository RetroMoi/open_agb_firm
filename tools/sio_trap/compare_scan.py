#!/usr/bin/env python3
"""Compara o scanner C (scan_c_host) com o scanner Python (scan_sio.py).

Uso:
    python3 compare_scan.py ROM.gba [--show-extra N]

O scanner C deve ser um superconjunto do Python (estados pendentes de branch
recuperam acessos em cabecalhos de loop). Saida: codigo 0 se todos os sites
do Python aparecem no C com os mesmos campos; 1 caso contrario.
"""
from __future__ import annotations

import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import scan_sio  # noqa: E402

C_HOST = HERE / "scan_c_host"


def py_sites(rom: bytes, base: int = 0x08000000):
    sc = scan_sio.SioScanner(rom, base=base)
    out = []
    for s in sc.scan():
        out.append((
            "arm" if s.mode == "arm" else "thumb",
            s.address,
            s.raw_insn,
            s.effective_addr,
            s.size,
            1 if s.access == "load" else 0,
            1 if s.signed else 0,
            s.cond,
            s.rd,
            s.base_reg,
            {"pre": 1, "post": 2, None: 0}[s.writeback],
            s.offset,
            1 if s.mnemonic == "swp" else 0,
        ))
    return out


def c_sites(path: str):
    res = subprocess.run([str(C_HOST), path], capture_output=True, text=True, check=True)
    out = []
    for line in res.stdout.splitlines():
        p = line.split()
        if len(p) != 13:
            continue
        mode = p[0]
        addr = int(p[1], 16)
        raw = int(p[2], 16)
        eff = int(p[3], 16)
        size, load, signed, cond, rd, base_reg, wb = (int(x) for x in p[4:11])
        off = int(p[11])
        swp = int(p[12])
        out.append((mode, addr, raw, eff, size, load, signed, cond, rd, base_reg, wb, off, swp))
    return out, res.stderr.strip()


def main(argv):
    if len(argv) < 2:
        print(__doc__, file=sys.stderr)
        return 2
    path = argv[1]
    show = 0
    if "--show-extra" in argv:
        show = int(argv[argv.index("--show-extra") + 1])
    rom = open(path, "rb").read()
    ps = py_sites(rom)
    cs, err = c_sites(path)
    pset, cset = set(ps), set(cs)
    missing = [s for s in ps if s not in cset]
    extra = [s for s in cs if s not in pset]
    print(f"{Path(path).name}: python={len(ps)} c={len(cs)} missing={len(missing)} extra={len(extra)} ({err})")
    for s in missing[:10]:
        m = s[0]; a = s[1]
        print(f"  MISSING {m} {a:08X} raw={s[2]:08X} eff={s[3]:08X} size={s[4]} load={s[5]}")
        # nearest C entries at same address
        near = [c for c in cs if c[1] == a]
        for c in near[:2]:
            print(f"    C: {c}")
    for s in extra[:show]:
        print(f"  EXTRA   {s[0]} {s[1]:08X} raw={s[2]:08X} eff={s[3]:08X} size={s[4]} load={s[5]}")
    return 1 if missing else 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
