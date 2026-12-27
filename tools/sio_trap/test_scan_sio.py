#!/usr/bin/env python3
"""Testes sinteticos do scanner de acessos SIO (scan_sio.py).

Sem toolchain ARM disponivel, as instrucoes ARMv4T/Thumb-1 usadas nos testes sao
codificadas a mao pelos helpers abaixo.

Executar:
    py -3 tools/sio_trap/test_scan_sio.py
"""

from __future__ import annotations

import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from scan_sio import (  # noqa: E402
    COND_AL, GBA_ROM_BASE, SioScanner, encode_arm_imm, format_sites,
)

BASE = 0  # enderecos sinteticos relativos a base 0 (a matematica PC-relativa e igual)
SIO_128 = 0x04000128
SIO_120 = 0x04000120
SIO_12A = 0x0400012A
SIO_12C = 0x0400012C
SIO_130 = 0x04000130
SIO_134 = 0x04000134


# --------------------------------------------------------------------------
# Encoders ARM (ARMv4T, little-endian)
# --------------------------------------------------------------------------

def arm_ldr_lit(rd: int, offset: int, cond: int = COND_AL) -> int:
    """LDR Rd, [PC, #offset] (offset relativo a PC = addr + 8)."""
    u = 1 if offset >= 0 else 0
    imm = abs(offset) & 0xFFF
    return ((cond << 28) | (1 << 26) | (1 << 24) | (u << 23)
            | (0 << 22) | (0 << 21) | (1 << 20) | (15 << 16) | (rd << 12) | imm)


def arm_dp_imm(opcode: int, rd: int, rn: int, imm12: int,
               cond: int = COND_AL, s: int = 0) -> int:
    return ((cond << 28) | (1 << 25) | (opcode << 21) | (s << 20)
            | (rn << 16) | (rd << 12) | (imm12 & 0xFFF))


def arm_mov_imm(rd: int, value: int, cond: int = COND_AL) -> int:
    enc = encode_arm_imm(value)
    assert enc is not None, f"valor nao codificavel como imediato ARM: {value:#x}"
    imm8, rot = enc
    return arm_dp_imm(13, rd, 0, (rot << 8) | imm8, cond=cond)


def arm_add_imm(rd: int, rn: int, value: int, cond: int = COND_AL) -> int:
    """ADD Rd, Rn, #value (value codificado como imediato ARM rotacionado)."""
    enc = encode_arm_imm(value)
    assert enc is not None, f"valor nao codificavel como imediato ARM: {value:#x}"
    imm8, rot = enc
    return arm_dp_imm(4, rd, rn, (rot << 8) | imm8, cond=cond)


def arm_sub_imm(rd: int, rn: int, value: int, cond: int = COND_AL) -> int:
    enc = encode_arm_imm(value)
    assert enc is not None, f"valor nao codificavel como imediato ARM: {value:#x}"
    imm8, rot = enc
    return arm_dp_imm(2, rd, rn, (rot << 8) | imm8, cond=cond)


def arm_mov_reg(rd: int, rm: int, cond: int = COND_AL) -> int:
    # MOV Rd, Rm (opcode 13, I=0, operando = Rm)
    return ((cond << 28) | (13 << 21) | (rd << 12) | rm)


def arm_single(load: bool, rd: int, rn: int, imm: int = 0, *,
               byte: bool = False, p: int = 1, u: int | None = None,
               w: int = 0, cond: int = COND_AL) -> int:
    """LDR/STR/LDRB/STRB com deslocamento imediato."""
    if u is None:
        u = 1 if imm >= 0 else 0
    off = abs(imm) & 0xFFF
    return ((cond << 28) | (1 << 26) | (p << 24) | (u << 23)
            | ((1 if byte else 0) << 22) | (w << 21)
            | ((1 if load else 0) << 20) | (rn << 16) | (rd << 12) | off)


def arm_half(load: bool, rd: int, rn: int, imm: int = 0, *,
             op: int = 1, p: int = 1, u: int = 1, w: int = 0,
             cond: int = COND_AL) -> int:
    """LDRH/STRH (op=1), LDRSB/STRSB (2), LDRSH/STRSH (3)."""
    off = abs(imm) & 0xFF
    return ((cond << 28) | (p << 24) | (u << 23) | (1 << 22) | (w << 21)
            | ((1 if load else 0) << 20) | (rn << 16) | (rd << 12)
            | (((off >> 4) & 0xF) << 8) | 0x90 | (op << 5) | (off & 0xF))


def arm_single_reg(load: bool, rd: int, rn: int, rm: int, *,
                   shift_type: int = 0, shift_imm: int = 0,
                   byte: bool = False, cond: int = COND_AL) -> int:
    """LDR/STR com registrador de offset (I=1)."""
    return ((cond << 28) | (1 << 26) | (1 << 25) | (1 << 24) | (1 << 23)
            | ((1 if byte else 0) << 22) | ((1 if load else 0) << 20)
            | (rn << 16) | (rd << 12) | (shift_imm << 7)
            | (shift_type << 5) | rm)


def arm_branch(offset_words: int, cond: int = COND_AL) -> int:
    return ((cond << 28) | (0xA << 24) | (offset_words & 0xFFFFFF))


def arm_bx(rm: int = 14, cond: int = COND_AL) -> int:
    return (cond << 28) | 0x012FFF10 | rm


def arm_nop(cond: int = COND_AL) -> int:
    return 0xE1A00000 | (cond << 28)


# --------------------------------------------------------------------------
# Encoders Thumb-1
# --------------------------------------------------------------------------

def th_ldr_lit(rd: int, imm_words: int) -> int:
    return 0x4800 | (rd << 8) | (imm_words & 0xFF)


def th_ldr_imm(rd: int, rb: int, imm_bytes: int) -> int:
    return 0x6800 | (((imm_bytes >> 2) & 0x1F) << 6) | (rb << 3) | rd


def th_str_imm(rd: int, rb: int, imm_bytes: int) -> int:
    return 0x6000 | (((imm_bytes >> 2) & 0x1F) << 6) | (rb << 3) | rd


def th_ldrh_imm(rd: int, rb: int, imm_bytes: int) -> int:
    return 0x8800 | (((imm_bytes >> 1) & 0x1F) << 6) | (rb << 3) | rd


def th_strh_imm(rd: int, rb: int, imm_bytes: int) -> int:
    return 0x8000 | (((imm_bytes >> 1) & 0x1F) << 6) | (rb << 3) | rd


def th_ldr_reg(rd: int, rb: int, ro: int) -> int:
    return 0x5800 | (ro << 6) | (rb << 3) | rd


def th_str_reg(rd: int, rb: int, ro: int) -> int:
    return 0x5000 | (ro << 6) | (rb << 3) | rd


def th_ldrh_reg(rd: int, rb: int, ro: int) -> int:
    return 0x5A00 | (ro << 6) | (rb << 3) | rd


def th_strh_reg(rd: int, rb: int, ro: int) -> int:
    return 0x5200 | (ro << 6) | (rb << 3) | rd


def th_mov_imm(rd: int, imm8: int) -> int:
    return 0x2000 | (rd << 8) | (imm8 & 0xFF)


def th_add_imm(rd: int, imm8: int) -> int:
    return 0x3000 | (rd << 8) | (imm8 & 0xFF)


def th_add_reg3(rd: int, rs: int, rn: int) -> int:
    # ADDS Rd, Rs, Rn (format 2, I=0, op=0)
    return 0x1800 | (rn << 6) | (rs << 3) | rd


def th_bx(rm: int = 14) -> int:
    return 0x4700 | (rm << 3)


def th_b_uncond(offset_halfwords: int) -> int:
    return 0xE000 | (offset_halfwords & 0x7FF)


def th_bcond(cond: int, offset_halfwords: int) -> int:
    return 0xD000 | ((cond & 0xF) << 8) | (offset_halfwords & 0xFF)


def th_pop(mask: int) -> int:
    return 0xBC00 | (mask & 0xFF)


def th_swi(imm8: int) -> int:
    return 0xDF00 | (imm8 & 0xFF)


def th_nop() -> int:
    return 0x46C0  # mov r8, r8


# --------------------------------------------------------------------------
# Blob helpers
# --------------------------------------------------------------------------

class Blob:
    def __init__(self, size: int = 0x8000, base: int = BASE) -> None:
        self.base = base
        self.mem = bytearray(size)

    def _put(self, gba_addr: int, value: int, size: int) -> None:
        off = gba_addr - self.base
        assert 0 <= off and off + size <= len(self.mem), f"fora do blob: {gba_addr:#x}"
        self.mem[off:off + size] = value.to_bytes(size, "little")

    def w32(self, gba_addr: int, value: int) -> None:
        self._put(gba_addr, value & 0xFFFFFFFF, 4)

    def w16(self, gba_addr: int, value: int) -> None:
        self._put(gba_addr, value & 0xFFFF, 2)

    def w8(self, gba_addr: int, value: int) -> None:
        self._put(gba_addr, value & 0xFF, 1)

    def code_arm(self, gba_addr: int, words: list[int]) -> None:
        for i, w in enumerate(words):
            self.w32(gba_addr + 4 * i, w)

    def code_thumb(self, gba_addr: int, halfwords: list[int]) -> None:
        assert gba_addr % 2 == 0
        for i, h in enumerate(halfwords):
            self.w16(gba_addr + 2 * i, h)

    def scan(self, *, arm: bool = True, thumb: bool = True,
             base: int | None = None):
        return SioScanner(bytes(self.mem), base=base or self.base,
                          scan_arm=arm, scan_thumb=thumb).scan()


def only(sites, mode: str):
    return [s for s in sites if s.mode == mode]


class ScannerTests(unittest.TestCase):
    # -------------------------------------------------------------- ARM
    def test_arm_literal_load_then_all_widths(self) -> None:
        b = Blob()
        a = 0x1000
        b.code_arm(a, [
            arm_ldr_lit(3, 0x10),               # 0x1000 -> literal @0x1018
            arm_half(True, 0, 3, 0),            # 0x1004 LDRH r0,[r3]
            arm_half(False, 0, 3, 0),           # 0x1008 STRH r0,[r3]
            arm_single(True, 1, 3, 0),          # 0x100C LDR  r1,[r3]
            arm_single(False, 1, 3, 0),         # 0x1010 STR  r1,[r3]
            arm_single(False, 1, 3, 0, byte=True),  # 0x1014 STRB r1,[r3]
            arm_nop(),                          # 0x1018? nao: literal fica em 0x1018
        ])
        b.w32(0x1018, SIO_128)

        sites = only(b.scan(arm=True, thumb=False), "arm")
        self.assertEqual([s.address for s in sites],
                         [0x1004, 0x1008, 0x100C, 0x1010, 0x1014])
        self.assertEqual([(s.access, s.size) for s in sites], [
            ("load", 2), ("store", 2), ("load", 4), ("store", 4), ("store", 1),
        ])
        self.assertTrue(all(s.effective_addr == SIO_128 for s in sites))
        self.assertTrue(all(s.base_reg == 3 for s in sites))
        self.assertEqual([s.rd for s in sites], [0, 0, 1, 1, 1])
        self.assertEqual([s.mnemonic for s in sites],
                         ["ldrh", "strh", "ldr", "str", "strb"])

    def test_arm_base_add_offsets_keyinput_excluded(self) -> None:
        b = Blob()
        a = 0x1100
        b.code_arm(a, [
            arm_mov_imm(3, 0x04000000),         # 0x1100
            arm_add_imm(3, 3, 0x100),           # 0x1104 r3 = 0x04000100
            arm_half(True, 0, 3, 0x28),         # 0x1108 -> site 0x128
            arm_half(True, 0, 3, 0x30),         # 0x110C KEYINPUT (ignora)
            arm_half(True, 0, 3, 0x32),         # 0x1110 KEYCNT  (ignora)
            arm_half(False, 2, 3, 0x34),        # 0x1114 -> site 0x134
            arm_single(True, 0, 3, 0x20),       # 0x1118 -> site word 0x120
            arm_half(True, 0, 3, 0x40),         # 0x111C JOYCNT (fora)
        ])
        sites = only(b.scan(arm=True, thumb=False), "arm")
        self.assertEqual([(s.address, s.effective_addr, s.size) for s in sites], [
            (0x1108, SIO_128, 2),
            (0x1114, SIO_134, 2),
            (0x1118, SIO_120, 4),
        ])

    def test_arm_add_propagation_and_writeback(self) -> None:
        b = Blob()
        a = 0x1200
        b.code_arm(a, [
            arm_mov_imm(3, 0x04000000),         # 0x1200
            arm_add_imm(3, 3, 0x100),           # 0x1204 r3 = 0x04000100
            arm_add_imm(3, 3, 0x28),            # 0x1208 r3 = 0x04000128
            arm_half(True, 0, 3, 0),            # 0x120C site 0x128
            arm_half(True, 1, 3, 2, p=1, u=1, w=1),  # 0x1210 pre-wb: site 0x12A, r3=0x12A
            arm_half(False, 0, 3, 0),           # 0x1214 site 0x12A
            arm_half(True, 0, 3, 2, p=0, u=1, w=0),  # 0x1218 post-wb: site 0x12A, r3=0x12C
            arm_half(True, 0, 3, 0),            # 0x121C site 0x12C
        ])
        sites = only(b.scan(arm=True, thumb=False), "arm")
        self.assertEqual([(s.address, s.effective_addr) for s in sites], [
            (0x120C, SIO_128),
            (0x1210, SIO_12A),
            (0x1214, SIO_12A),
            (0x1218, SIO_12A),
            (0x121C, SIO_12C),
        ])
        self.assertEqual(sites[1].writeback, "pre")
        self.assertIsNone(sites[2].writeback)
        self.assertEqual(sites[3].writeback, "post")

    def test_arm_conditional_site_and_branch_reset(self) -> None:
        b = Blob()
        a = 0x1300
        b.code_arm(a, [
            arm_ldr_lit(3, 0x10),               # 0x1300 literal @0x1318
            arm_half(True, 0, 3, 0, cond=0x0),  # 0x1304 LDREQH (site condicional)
            arm_half(True, 0, 3, 0),            # 0x1308 site normal
            arm_branch(1),                      # 0x130C branch -> reset
            arm_half(True, 0, 3, 0),            # 0x1310 nao deve ser site
            arm_nop(),                          # 0x1314
            arm_nop(),                          # 0x1318 -> sobrescrito pelo literal abaixo
        ])
        b.w32(0x1318, SIO_128)
        sites = only(b.scan(arm=True, thumb=False), "arm")
        self.assertEqual([s.address for s in sites], [0x1304, 0x1308])
        self.assertTrue(sites[0].conditional)
        self.assertEqual(sites[0].cond, 0x0)
        self.assertFalse(sites[1].conditional)

    def test_arm_register_offset_with_shifted_index(self) -> None:
        b = Blob()
        a = 0x1400
        b.code_arm(a, [
            arm_mov_imm(3, 0x04000000),         # 0x1400
            arm_add_imm(3, 3, 0x100),           # 0x1404 r3 = 0x04000100
            arm_mov_imm(2, 0x28),               # 0x1408
            arm_single_reg(True, 0, 3, 2),      # 0x140C LDR r0,[r3,r2] -> 0x128
            arm_mov_imm(2, 0x30),               # 0x1410
            arm_half(True, 0, 3, 0),            # 0x1414 eff 0x100 (fora)
            arm_mov_reg(4, 2),                  # 0x1418 r4 = 0x30
            arm_single_reg(True, 1, 3, 4),      # 0x141C LDR r1,[r3,r4] -> 0x130 (ignora)
            arm_mov_imm(4, 0x1C),               # 0x1420
            arm_single_reg(False, 1, 3, 4, shift_type=0, shift_imm=1),  # 0x1424: r4<<1 = 0x38 -> 0x138 site
        ])
        sites = only(b.scan(arm=True, thumb=False), "arm")
        self.assertEqual([(s.address, s.effective_addr, s.size) for s in sites], [
            (0x140C, SIO_128, 4),
            (0x1424, 0x04000138, 4),
        ])

    def test_arm_bx_and_bl_reset(self) -> None:
        b = Blob()
        b.code_arm(0x1500, [arm_ldr_lit(3, 0x20), arm_bx(14)])
        b.w32(0x1500 + 8 + 0x20, SIO_128)
        b.code_arm(0x1508, [arm_half(True, 0, 3, 0)])
        b.code_arm(0x1600, [arm_ldr_lit(3, 0x20), arm_branch(1, cond=COND_AL)])
        # branch com bit L=0? arm_branch e B simples; usa BL (bit24=1)
        b.w32(0x1604, 0xEB000000 | 0x000001)
        b.w32(0x1600 + 8 + 0x20, SIO_128)
        b.code_arm(0x1608, [arm_half(True, 0, 3, 0)])
        sites = only(b.scan(arm=True, thumb=False), "arm")
        self.assertEqual(sites, [])

    # ------------------------------------------------------------ Thumb
    def test_thumb_literal_load_at_addr_mod4_eq_2(self) -> None:
        # LDR literal em instrucao com endereco % 4 == 2 (ex.: 0x2012):
        # base = (addr + 4) & ~3 = 0x2014; literal em 0x2014 + imm*4.
        b = Blob()
        b.code_thumb(0x2010, [
            th_nop(),                           # 0x2010
            th_ldr_lit(3, 1),                   # 0x2012 -> lit @0x2018
            th_ldrh_imm(0, 3, 0),               # 0x2014 -> site 0x128
        ])
        b.w32(0x2018, SIO_128)
        sites = only(b.scan(arm=False, thumb=True), "thumb")
        self.assertEqual([(s.address, s.effective_addr) for s in sites], [
            (0x2014, SIO_128),
        ])

    def test_thumb_literal_and_all_widths(self) -> None:
        b = Blob()
        a = 0x2000
        b.code_thumb(a, [
            th_ldr_lit(3, 2),                   # 0x2000 -> literal @0x200C
            th_ldrh_imm(0, 3, 0),               # 0x2002 load 2
            th_strh_imm(0, 3, 0),               # 0x2004 store 2
            th_ldr_imm(1, 3, 0),                # 0x2006 load 4
            th_str_imm(1, 3, 0),                # 0x2008 store 4
            th_nop(),                           # 0x200A
        ])
        b.w32(0x200C, SIO_128)
        sites = only(b.scan(arm=False, thumb=True), "thumb")
        self.assertEqual([s.address for s in sites],
                         [0x2002, 0x2004, 0x2006, 0x2008])
        self.assertEqual([(s.access, s.size) for s in sites], [
            ("load", 2), ("store", 2), ("load", 4), ("store", 4),
        ])
        self.assertTrue(all(s.effective_addr == SIO_128 for s in sites))
        self.assertTrue(all(s.base_reg == 3 for s in sites))
        self.assertEqual([s.rd for s in sites], [0, 0, 1, 1])

    def test_thumb_register_offset_base_math(self) -> None:
        b = Blob()
        b.code_thumb(0x2100, [
            th_ldr_lit(3, 1),                   # 0x2100 -> literal @0x2108
            th_mov_imm(1, 0x28),                # 0x2102
            th_ldrh_reg(0, 3, 1),               # 0x2104 -> 0x04000100+0x28 = 0x128
            th_strh_reg(0, 3, 1),               # 0x2106 -> 0x128
        ])
        b.w32(0x2108, 0x04000100)
        # segundo caso: base 0x04000100 + 0x30 = KEYINPUT 0x130 (ignorado)
        b.code_thumb(0x2200, [
            th_ldr_lit(3, 3),                   # 0x2200 -> literal @0x2210
            th_mov_imm(1, 0x30),                # 0x2202
            th_ldrh_reg(0, 3, 1),               # 0x2204 -> 0x130 (ignora)
            th_nop(),                           # 0x2206
            th_nop(),                           # 0x2208
            th_nop(),                           # 0x220A
            th_nop(),                           # 0x220C
            th_nop(),                           # 0x220E
        ])
        b.w32(0x2210, 0x04000100)
        sites = only(b.scan(arm=False, thumb=True), "thumb")
        self.assertEqual([(s.address, s.effective_addr, s.size, s.access) for s in sites], [
            (0x2104, SIO_128, 2, "load"),
            (0x2106, SIO_128, 2, "store"),
        ])

    def test_thumb_add_register_math_and_mov_add(self) -> None:
        b = Blob()
        b.code_thumb(0x2300, [
            th_ldr_lit(3, 3),                   # 0x2300 -> literal @0x2310
            th_mov_imm(2, 0x28),                # 0x2302 r2=0x28
            th_add_reg3(3, 3, 2),               # 0x2304 r3 = r3 + r2 = 0x128
            th_ldrh_imm(0, 3, 0),               # 0x2306 site 0x128
            th_add_imm(3, 2),                   # 0x2308 r3 = 0x12A
            th_strh_imm(0, 3, 0),               # 0x230A site 0x12A
            th_nop(),                           # 0x230C
            th_nop(),                           # 0x230E
        ])
        b.w32(0x2310, 0x04000100)
        sites = only(b.scan(arm=False, thumb=True), "thumb")
        self.assertEqual([(s.address, s.effective_addr) for s in sites], [
            (0x2306, SIO_128),
            (0x230A, SIO_12A),
        ])

    def test_thumb_bx_bl_and_branch_reset(self) -> None:
        b = Blob()
        # BX LR antes do acesso: nao deve reportar
        b.code_thumb(0x2400, [
            th_ldr_lit(3, 2),                   # 0x2400 -> literal @0x240C
            th_bx(14),                          # 0x2402
            th_ldrh_imm(0, 3, 0),               # 0x2404
            th_nop(),                           # 0x2406
            th_nop(),                           # 0x2408
            th_nop(),                           # 0x240A
        ])
        b.w32(0x240C, SIO_128)
        # BL (par F7FF/F800) antes do acesso
        b.code_thumb(0x2500, [
            th_ldr_lit(3, 2),                   # 0x2500 -> literal @0x250C
            0xF7FF,                             # 0x2502 BL prefixo
            0xF800,                             # 0x2504 BL sufixo
            th_ldrh_imm(0, 3, 0),               # 0x2506
            th_nop(),                           # 0x2508
            th_nop(),                           # 0x250A
        ])
        b.w32(0x250C, SIO_128)
        # branch incondicional
        b.code_thumb(0x2600, [
            th_ldr_lit(3, 2),                   # 0x2600 -> literal @0x260C
            th_b_uncond(2),                     # 0x2602
            th_ldrh_imm(0, 3, 0),               # 0x2604
            th_nop(),
            th_nop(),
            th_nop(),
        ])
        b.w32(0x260C, SIO_128)
        sites = only(b.scan(arm=False, thumb=True), "thumb")
        self.assertEqual(sites, [])

    def test_thumb_literal_keyinput_excluded(self) -> None:
        b = Blob()
        b.code_thumb(0x2700, [
            th_ldr_lit(3, 1),                   # 0x2700 -> literal @0x2708
            th_ldrh_imm(0, 3, 0),               # 0x2702 -> 0x130 (ignora)
            th_nop(),                           # 0x2704
            th_nop(),                           # 0x2706
        ])
        b.w32(0x2708, SIO_130)
        sites = only(b.scan(arm=False, thumb=True), "thumb")
        self.assertEqual(sites, [])

    def test_thumb_base_0x04000000_word_offsets(self) -> None:
        # ldr r3, =0x04000000 ; ldr r0,[r3,#0x120] (off max 124: 0x120=288 nao cabe
        # em imm5<<2; usa base 0x04000100 carregada por literal e offset imediato)
        b = Blob()
        b.code_thumb(0x2800, [
            th_ldr_lit(3, 2),                   # 0x2800 -> literal @0x280C
            th_ldr_imm(0, 3, 0x20),             # 0x2802 -> 0x04000100+0x20 = 0x120
            th_strh_imm(1, 3, 0x28),            # 0x2804 -> 0x128
            th_ldrh_imm(2, 3, 0x34),            # 0x2806 -> 0x134
            th_nop(),                           # 0x2808
            th_nop(),                           # 0x280A
        ])
        b.w32(0x280C, 0x04000100)
        sites = only(b.scan(arm=False, thumb=True), "thumb")
        self.assertEqual([(s.address, s.effective_addr, s.size) for s in sites], [
            (0x2802, SIO_120, 4),
            (0x2804, SIO_128, 2),
            (0x2806, SIO_134, 2),
        ])

    # ------------------------------------------------------------ geral
    def test_both_modes_and_json_fields(self) -> None:
        b = Blob()
        b.code_arm(0x3000, [arm_ldr_lit(3, 0x18), arm_half(True, 0, 3, 0)])
        b.w32(0x3000 + 8 + 0x18, SIO_128)
        b.code_thumb(0x3100, [th_ldr_lit(3, 2), th_strh_imm(0, 3, 0), th_nop()])
        b.w32(0x310C, SIO_134)
        sites = b.scan()
        self.assertEqual([(s.mode, s.address) for s in sites],
                         [("arm", 0x3004), ("thumb", 0x3102)])
        d = sites[0].to_dict()
        for key in ("address_hex", "effective_addr_hex", "raw_insn_hex",
                    "mnemonic", "access", "size", "conditional"):
            self.assertIn(key, d)
        self.assertIn("Total: 2 sites", format_sites(sites))

    def test_ranges_inclusive(self) -> None:
        # 0x12F e' o ultimo byte do primeiro range; 0x134 inicia o segundo.
        b = Blob()
        b.code_arm(0x3200, [
            arm_mov_imm(3, 0x04000000),         # 0x3200
            arm_single(False, 0, 3, 0x12F, byte=True),  # 0x3204 -> 0x0400012F (site)
            arm_single(False, 0, 3, 0x140, byte=True),  # 0x3208 -> 0x04000140 (fora)
            arm_add_imm(3, 3, 0x134),           # 0x320C r3 = 0x04000134
            arm_single(False, 0, 3, 0xB, byte=True),  # 0x3210 -> 0x0400013F (site)
        ])
        sites = only(b.scan(arm=True, thumb=False), "arm")
        self.assertEqual([(s.address, s.effective_addr, s.size) for s in sites], [
            (0x3204, 0x0400012F, 1),
            (0x3210, 0x0400013F, 1),
        ])


if __name__ == "__main__":
    unittest.main(verbosity=2)
