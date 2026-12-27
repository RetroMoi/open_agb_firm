#!/usr/bin/env python3
"""Scanner estatico de acessos SIO em ROMs do GBA (ARMv4T / Thumb-1).

Objetivo: encontrar instrucoes de load/store que acessam os registradores
SIO usados pelo Wireless Adapter (AGB-015):

    0x04000120..0x0400012F  SIODATA32/SIOMULTI/SIOCNT/SIODATA8/SIOMLT_SEND
    0x04000134..0x0400013F  RCNT/JOYCNT/JOY_RECV/JOY_TRANS/JOYSTAT

(0x04000130/0x04000132 KEYINPUT/KEYCNT ficam de fora de proposito.)

No open_agb_firm essas instrucoes serao substituidas por SWI (trap), entao o
scanner produz uma lista de "sites" com endereco, modo (arm/thumb), instrucao
original, tipo de acesso, tamanho, registrador, endereco efetivo etc.

Uso:
    py -3 tools/sio_trap/scan_sio.py ROM.gba
    py -3 tools/sio_trap/scan_sio.py ROM.gba --format json
    py -3 tools/sio_trap/scan_sio.py blob.bin --base 0x08000000 --arm-only
"""

from __future__ import annotations

import argparse
import json
import sys
from dataclasses import asdict, dataclass, field
from typing import Dict, List, Optional, Sequence, Tuple

GBA_ROM_BASE = 0x08000000
SIO_RANGES: Tuple[Tuple[int, int], ...] = (
    (0x04000120, 0x0400012F),
    (0x04000134, 0x0400013F),
)

COND_AL = 0xE

UNKNOWN = None
Const = Optional[int]


def ror32(value: int, shift: int) -> int:
    value &= 0xFFFFFFFF
    shift &= 31
    if shift == 0:
        return value
    return ((value >> shift) | (value << (32 - shift))) & 0xFFFFFFFF


def rol32(value: int, shift: int) -> int:
    return ror32(value, 32 - (shift & 31))


def in_sio_range(addr: int, size: int) -> bool:
    """True se [addr, addr+size-1] cabe inteiramente em um range SIO."""
    end = addr + size - 1
    return any(lo <= addr and end <= hi for lo, hi in SIO_RANGES)


def encode_arm_imm(value: int) -> Optional[Tuple[int, int]]:
    """Codifica value em imm8/rot (rot 0..15) no formato imediato do ARM.

    Retorna (imm8, rot) ou None se nao for codificavel.
    """
    value &= 0xFFFFFFFF
    for rot in range(16):
        imm8 = rol32(value, 2 * rot)
        if imm8 <= 0xFF:
            return imm8, rot
    return None


def arm_expand_imm(imm12: int) -> int:
    imm8 = imm12 & 0xFF
    rot = ((imm12 >> 8) & 0xF) * 2
    return ror32(imm8, rot)


def shift_value(value: int, shift_type: int, amount: int) -> Optional[int]:
    """Aplica shift de 32 bits. Retorna None quando depende de carry/indefinido."""
    value &= 0xFFFFFFFF
    if shift_type == 0:  # LSL
        return (value << amount) & 0xFFFFFFFF if amount < 32 else 0
    if shift_type == 1:  # LSR
        if amount == 0:
            return 0
        return value >> amount if amount < 32 else 0
    if shift_type == 2:  # ASR
        v = value if value < 0x80000000 else value - 0x100000000
        if amount == 0:
            return 0xFFFFFFFF if v < 0 else 0
        return (v >> min(amount, 31)) & 0xFFFFFFFF
    # ROR: amount == 0 e RRX (depende do carry) -> desconhecido
    if amount == 0:
        return None
    return ror32(value, amount & 31)


@dataclass
class SioSite:
    address: int          # endereco GBA da instrucao de acesso
    mode: str             # "arm" ou "thumb"
    mnemonic: str         # ldr/str/ldrh/strh/...
    access: str           # "load" ou "store"
    size: int             # 1, 2 ou 4
    signed: bool
    cond: int             # condicao ARM (0..14); 0xE para incondicional/Thumb
    rd: int               # registrador de dado (destino no load, fonte no store)
    base_reg: int
    effective_addr: int
    offset: int           # deslocamento aplicado sobre a base
    writeback: Optional[str]  # None, "pre" ou "post"
    raw_insn: int         # instrucao original (16 ou 32 bits)
    conditional: bool = field(init=False)

    def __post_init__(self) -> None:
        self.conditional = self.mode == "arm" and self.cond != COND_AL

    def to_dict(self) -> Dict[str, object]:
        d = asdict(self)
        d["address_hex"] = f"0x{self.address:08X}"
        d["effective_addr_hex"] = f"0x{self.effective_addr:08X}"
        d["raw_insn_hex"] = f"0x{self.raw_insn:X}"
        return d


class RomeImage:
    """Acesso à imagem do ROM por endereco GBA."""

    def __init__(self, data: bytes, base: int = GBA_ROM_BASE) -> None:
        self.data = data
        self.base = base

    def __len__(self) -> int:
        return len(self.data)

    def _read(self, addr: int, size: int) -> Optional[int]:
        off = addr - self.base
        if off < 0 or off + size > len(self.data):
            return None
        return int.from_bytes(self.data[off:off + size], "little")

    def u8(self, addr: int) -> Optional[int]:
        return self._read(addr, 1)

    def u16(self, addr: int) -> Optional[int]:
        return self._read(addr, 2)

    def u32(self, addr: int) -> Optional[int]:
        return self._read(addr, 4)


class SioScanner:
    def __init__(self, rom: bytes, base: int = GBA_ROM_BASE,
                 scan_arm: bool = True, scan_thumb: bool = True) -> None:
        self.img = RomeImage(rom, base)
        self.scan_arm = scan_arm
        self.scan_thumb = scan_thumb
        self.sites: List[SioSite] = []
        self._seen: set[Tuple[int, str, int]] = set()

    # ------------------------------------------------------------------ API
    def scan(self) -> List[SioSite]:
        self.sites.clear()
        self._seen.clear()
        if self.scan_arm:
            self._scan_arm()
        if self.scan_thumb:
            self._scan_thumb()
        self.sites.sort(key=lambda s: (s.address, s.mode))
        return self.sites

    # ------------------------------------------------------------- helpers
    def _add_site(self, site: SioSite) -> None:
        key = (site.address, site.mode, site.raw_insn)
        if key in self._seen:
            return
        self._seen.add(key)
        self.sites.append(site)

    @staticmethod
    def _reset(regs: List[Const]) -> None:
        for i in range(len(regs)):
            regs[i] = UNKNOWN

    @staticmethod
    def _write_reg(regs: List[Const], rd: int, value: Const,
                   unconditional: bool) -> None:
        if rd >= 13:  # SP/LR/PC nao sao rastreados como constantes
            return
        regs[rd] = value if unconditional else UNKNOWN

    @staticmethod
    def _read_reg(regs: Sequence[Const], r: int, pc_value: int) -> Const:
        if r == 15:
            return pc_value & 0xFFFFFFFF
        if r >= 13:
            return UNKNOWN
        return regs[r]

    # ------------------------------------------------------------ ARM scan
    def _scan_arm(self) -> None:
        regs: List[Const] = [UNKNOWN] * 16
        addr = self.img.base
        end = self.img.base + len(self.img) - 3
        while addr <= end:
            insn = self.img.u32(addr)
            if insn is None:
                break
            self._arm_step(addr, insn, regs)
            addr += 4

    def _arm_step(self, addr: int, insn: int, regs: List[Const]) -> None:
        cond = (insn >> 28) & 0xF
        if cond == 0xF:  # NV / espaco nao usado no ARM7TDMI
            return
        uncond = cond == COND_AL

        # --- Branch / Branch with link (bits 27-25 = 101) -----------------
        if (insn & 0x0E000000) == 0x0A000000:
            if uncond:
                self._reset(regs)
            return

        # --- BX / BLX register (bits 27-4) --------------------------------
        if (insn & 0x0FFFFFF0) in (0x012FFF10, 0x012FFF30):
            if uncond:
                self._reset(regs)
            return

        # --- Halfword / signed byte transfer (bits 27-25 = 000) -----------
        if ((insn & 0x0E000000) == 0x00000000
                and (insn & 0x00000090) == 0x00000090
                and ((insn >> 5) & 0x3) != 0):
            self._arm_halfword(addr, insn, regs, cond, uncond)
            return

        # --- Multiply / Multiply long -------------------------------------
        if (insn & 0x0FC000F0) == 0x00000090:  # MUL/MLA
            rd = (insn >> 16) & 0xF
            self._write_reg(regs, rd, UNKNOWN, False)
            return
        if (insn & 0x0F8000F0) == 0x00800090:  # UMULL/UMLAL/SMULL/SMLAL
            self._write_reg(regs, (insn >> 16) & 0xF, UNKNOWN, False)
            self._write_reg(regs, (insn >> 12) & 0xF, UNKNOWN, False)
            return

        # --- SWP / SWPB ----------------------------------------------------
        if (insn & 0x0FB00FF0) == 0x01000090:
            rn = (insn >> 16) & 0xF
            rd = (insn >> 12) & 0xF
            self._arm_memory_access(addr, insn, regs, cond, uncond,
                                    rn=rn, rd=rd, offset=0,
                                    size=4, access="load" if (insn >> 20) & 1 else "store",
                                    mnemonic="swp", signed=False,
                                    p=1, w=0)
            self._write_reg(regs, rd, UNKNOWN, False)
            return

        # --- Single data transfer (bits 27-26 = 01) ------------------------
        if (insn & 0x0C000000) == 0x04000000:
            self._arm_single_transfer(addr, insn, regs, cond, uncond)
            return

        # --- Block data transfer (bits 27-25 = 100) ------------------------
        if (insn & 0x0E000000) == 0x08000000:
            self._arm_block_transfer(addr, insn, regs, cond, uncond)
            return

        # --- Data processing (bits 27-26 = 00) -----------------------------
        if (insn & 0x0C000000) == 0x00000000:
            self._arm_data_processing(addr, insn, regs, cond, uncond)
            return

        # Coprocessador / resto: ignora.

    def _arm_memory_access(self, insn_addr: int, insn: int, regs: List[Const],
                           cond: int, uncond: bool, *, rn: int, rd: int,
                           offset: Optional[int], mnemonic: str, access: str,
                           size: int, signed: bool, p: int, w: int,
                           literal_load: bool = False,
                           literal_value: Optional[int] = None) -> None:
        """Resolve endereco efetivo, reporta site SIO e aplica efeitos."""
        base = self._read_reg(regs, rn, insn_addr + 8)
        U = (insn >> 23) & 1
        if offset is None or (base is None and not (rn == 15)):
            # Sem base/offset conhecidos: ainda invalida registradores escritos.
            if access == "load":
                if rd == 15:
                    if uncond:
                        self._reset(regs)
                else:
                    self._write_reg(regs, rd, UNKNOWN, False)
            if rn != 15 and (w or not p):
                self._write_reg(regs, rn, UNKNOWN, False)
            return

        signed_off = offset if U else -offset
        if p:
            eff = (base + signed_off) & 0xFFFFFFFF
            new_base = eff if w else base
        else:
            eff = base
            new_base = (base + signed_off) & 0xFFFFFFFF

        if rn == 15 and literal_load:
            # LDR literal (PC-relative): le da imagem do ROM e vira constante.
            val = literal_value
            if val is not None:
                self._write_reg(regs, rd, val, uncond)
            else:
                self._write_reg(regs, rd, UNKNOWN, False)
            return

        if in_sio_range(eff, size):
            self._add_site(SioSite(
                address=insn_addr, mode="arm", mnemonic=mnemonic,
                access=access, size=size, signed=signed, cond=cond, rd=rd,
                base_reg=rn, effective_addr=eff, offset=signed_off,
                writeback=("pre" if (p and w) else ("post" if not p else None)),
                raw_insn=insn,
            ))

        if access == "load":
            if rd == 15:
                if uncond:
                    self._reset(regs)
            else:
                self._write_reg(regs, rd, UNKNOWN, False)
        if rn != 15 and (w or not p):
            if access == "load" and rd == rn:
                self._write_reg(regs, rn, UNKNOWN, False)
            else:
                self._write_reg(regs, rn, new_base, uncond)

    def _arm_single_transfer(self, addr: int, insn: int, regs: List[Const],
                             cond: int, uncond: bool) -> None:
        I = (insn >> 25) & 1
        P = (insn >> 24) & 1
        U = (insn >> 23) & 1
        B = (insn >> 22) & 1
        W = (insn >> 21) & 1
        L = (insn >> 20) & 1
        rn = (insn >> 16) & 0xF
        rd = (insn >> 12) & 0xF

        offset: Optional[int]
        if I:
            rm = insn & 0xF
            shift_imm = (insn >> 7) & 0x1F
            shift_type = (insn >> 5) & 0x3
            rm_val = self._read_reg(regs, rm, addr + 8)
            if rm_val is None:
                offset = None
            elif shift_imm == 0 and shift_type == 0:
                offset = rm_val
            else:
                offset = shift_value(rm_val, shift_type, shift_imm)
        else:
            offset = insn & 0xFFF

        size = 1 if B else 4
        access = "load" if L else "store"
        mnemonic = ("ldr" if L else "str") + ("b" if B else "")

        literal_load = bool(L and rn == 15 and P and not W and offset is not None)
        literal_value: Optional[int] = None
        if literal_load:
            base = (addr + 8) & 0xFFFFFFFF
            eff = (base + (offset if U else -offset)) & 0xFFFFFFFF
            if B:
                literal_value = self.img.u8(eff)
            else:
                literal_value = self.img.u32(eff & ~3)

        self._arm_memory_access(addr, insn, regs, cond, uncond,
                                rn=rn, rd=rd, offset=offset, mnemonic=mnemonic,
                                access=access, size=size, signed=False,
                                p=P, w=W, literal_load=literal_load,
                                literal_value=literal_value)

    def _arm_halfword(self, addr: int, insn: int, regs: List[Const],
                      cond: int, uncond: bool) -> None:
        P = (insn >> 24) & 1
        U = (insn >> 23) & 1
        I = (insn >> 22) & 1
        W = (insn >> 21) & 1
        L = (insn >> 20) & 1
        rn = (insn >> 16) & 0xF
        rd = (insn >> 12) & 0xF
        op = (insn >> 5) & 0x3

        # Bit 22 = 1: deslocamento imediato; bit 22 = 0: registrador.
        if I:
            offset: Optional[int] = ((insn >> 4) & 0xF0) | (insn & 0xF)
        else:
            rm = insn & 0xF
            offset = self._read_reg(regs, rm, addr + 8)

        if op == 1:
            size, signed, suffix = 2, False, "h"
        elif op == 2:
            size, signed, suffix = 1, True, "sb"
        else:
            size, signed, suffix = 2, True, "sh"

        access = "load" if L else "store"
        mnemonic = ("ldr" if L else "str") + suffix
        self._arm_memory_access(addr, insn, regs, cond, uncond,
                                rn=rn, rd=rd, offset=offset, mnemonic=mnemonic,
                                access=access, size=size, signed=signed,
                                p=P, w=W)

    def _arm_block_transfer(self, addr: int, insn: int, regs: List[Const],
                            cond: int, uncond: bool) -> None:
        P = (insn >> 24) & 1
        U = (insn >> 23) & 1
        W = (insn >> 21) & 1
        L = (insn >> 20) & 1
        rn = (insn >> 16) & 0xF
        rlist = insn & 0xFFFF
        count = bin(rlist).count("1")

        if L and (rlist & 0x8000):  # POP/LDM com PC = retorno/branch
            if uncond:
                self._reset(regs)
            return

        # Em Thumb LDM/STM sempre ha writeback; em ARM so quando W=1.
        if W:
            base = self._read_reg(regs, rn, addr + 8)
            if base is None:
                self._write_reg(regs, rn, UNKNOWN, False)
            else:
                delta = 4 * count
                if not U:
                    delta = -delta
                new_base = (base + delta) & 0xFFFFFFFF
                # LDM com Rn na lista carrega valor novo; fica desconhecido.
                if L and (rlist & (1 << rn)):
                    self._write_reg(regs, rn, UNKNOWN, False)
                elif rn != 15:
                    self._write_reg(regs, rn, new_base, uncond)
        if L:
            for r in range(16):
                if rlist & (1 << r):
                    self._write_reg(regs, r, UNKNOWN, False)

    def _arm_data_processing(self, addr: int, insn: int, regs: List[Const],
                             cond: int, uncond: bool) -> None:
        I = (insn >> 25) & 1
        opcode = (insn >> 21) & 0xF
        S = (insn >> 20) & 1
        rn = (insn >> 16) & 0xF
        rd = (insn >> 12) & 0xF

        # Operacao de teste (TST/TEQ/CMP/CMN): nao escreve Rd.
        if opcode in (8, 9, 10, 11):
            return

        operand2: Const
        if I:
            operand2 = arm_expand_imm(insn & 0xFFF)
        else:
            rm = insn & 0xF
            shift_imm = (insn >> 7) & 0x1F
            shift_type = (insn >> 5) & 0x3
            rm_val = self._read_reg(regs, rm, addr + 8)
            if rm_val is None:
                operand2 = None
            elif shift_imm == 0 and shift_type == 0:
                operand2 = rm_val
            else:
                operand2 = shift_value(rm_val, shift_type, shift_imm)

        result: Const = None
        if operand2 is not None:
            if opcode in (13, 15):  # MOV / MVN
                result = operand2 if opcode == 13 else (~operand2) & 0xFFFFFFFF
            else:
                a = self._read_reg(regs, rn, addr + 8)
                if a is not None:
                    if opcode == 0:
                        result = a & operand2
                    elif opcode == 1:
                        result = a ^ operand2
                    elif opcode == 2:
                        result = (a - operand2) & 0xFFFFFFFF
                    elif opcode == 3:
                        result = (operand2 - a) & 0xFFFFFFFF
                    elif opcode == 4:
                        result = (a + operand2) & 0xFFFFFFFF
                    elif opcode == 12:
                        result = a | operand2
                    elif opcode == 14:
                        result = a & ~operand2 & 0xFFFFFFFF

        if rd == 15:
            if uncond and S and result is None and opcode not in (8, 9, 10, 11):
                # Escrita no PC com S = retorno de excecao / branch.
                self._reset(regs)
            elif uncond and opcode in (13,):  # MOV pc, ...
                self._reset(regs)
            return
        self._write_reg(regs, rd, result, uncond)

    # ---------------------------------------------------------- Thumb scan
    def _scan_thumb(self) -> None:
        regs: List[Const] = [UNKNOWN] * 16
        addr = self.img.base & ~1
        end = self.img.base + len(self.img) - 1
        while addr <= end:
            hw = self.img.u16(addr)
            if hw is None:
                break
            self._thumb_step(addr, hw, regs)
            addr += 2

    @staticmethod
    def _t_write(regs: List[Const], rd: int, value: Const) -> None:
        if rd >= 13:
            return
        regs[rd] = value

    @staticmethod
    def _t_read(regs: Sequence[Const], r: int) -> Const:
        if r >= 13:
            return UNKNOWN
        return regs[r]

    def _thumb_step(self, addr: int, hw: int, regs: List[Const]) -> None:
        # Format 1/2: move shifted register / add-subtract (bits 15-13 = 000)
        if (hw & 0xE000) == 0x0000:
            if (hw & 0xF800) == 0x1800:  # format 2: add/sub
                I = (hw >> 10) & 1
                sub = (hw >> 9) & 1
                rn_imm = (hw >> 6) & 0x7
                rs = (hw >> 3) & 0x7
                rd = hw & 0x7
                rs_val = self._t_read(regs, rs)
                op2 = self._t_read(regs, rn_imm) if I == 0 else rn_imm
                if op2 is not None:
                    op2 &= 0xFFFFFFFF
                res: Const = None
                if rs_val is not None and op2 is not None:
                    res = (rs_val - op2) & 0xFFFFFFFF if sub else (rs_val + op2) & 0xFFFFFFFF
                self._t_write(regs, rd, res)
                return
            # format 1: move shifted register
            op = (hw >> 11) & 0x3
            amount = (hw >> 6) & 0x1F
            rs = (hw >> 3) & 0x7
            rd = hw & 0x7
            rs_val = self._t_read(regs, rs)
            res = None if rs_val is None else shift_value(rs_val, op, amount)
            self._t_write(regs, rd, res)
            return

        # Format 3: mov/cmp/add/sub immediate (001)
        if (hw & 0xE000) == 0x2000:
            op = (hw >> 11) & 0x3
            rd = (hw >> 8) & 0x7
            imm = hw & 0xFF
            if op == 0:
                self._t_write(regs, rd, imm)
            elif op == 2:
                old = self._t_read(regs, rd)
                self._t_write(regs, rd, None if old is None else (old + imm) & 0xFFFFFFFF)
            elif op == 3:
                old = self._t_read(regs, rd)
                self._t_write(regs, rd, None if old is None else (old - imm) & 0xFFFFFFFF)
            # op == 1: CMP, nao escreve
            return

        # Format 4: ALU operations (010000)
        if (hw & 0xFC00) == 0x4000:
            op = (hw >> 6) & 0xF
            rs = (hw >> 3) & 0x7
            rd = hw & 0x7
            a = self._t_read(regs, rd)
            b = self._t_read(regs, rs)
            res: Const = None
            if op == 0 and a is not None and b is not None:
                res = a & b
            elif op == 1 and a is not None and b is not None:
                res = a ^ b
            elif op in (2, 3, 4, 7) and a is not None and b is not None:
                res = shift_value(a, {2: 0, 3: 1, 4: 2, 7: 3}[op], b & 0xFF)
            elif op == 9 and a is not None:  # NEG
                res = (-a) & 0xFFFFFFFF
            elif op == 12 and a is not None and b is not None:  # ORR
                res = a | b
            elif op == 13 and a is not None and b is not None:  # MUL
                res = (a * b) & 0xFFFFFFFF
            elif op == 14 and a is not None and b is not None:  # BIC
                res = a & ~b & 0xFFFFFFFF
            elif op == 15 and b is not None:  # MVN
                res = (~b) & 0xFFFFFFFF
            if op in (8, 10, 11):  # TST/CMP/CMN: nao escreve
                return
            self._t_write(regs, rd, res)
            return

        # Format 5: hi register ops / BX (010001)
        if (hw & 0xFC00) == 0x4400:
            op = (hw >> 8) & 0x3
            h1 = (hw >> 7) & 1
            h2 = (hw >> 6) & 1
            rs = (h2 << 3) | ((hw >> 3) & 0x7)
            rd = (h1 << 3) | (hw & 0x7)
            if op == 3:  # BX / BLX
                self._reset(regs)
                return
            if op == 0:  # ADD
                a, b = self._t_read(regs, rd), self._t_read(regs, rs)
                if rd == 15:
                    self._reset(regs)
                    return
                self._t_write(regs, rd, None if (a is None or b is None) else (a + b) & 0xFFFFFFFF)
            elif op == 2:  # MOV
                b = self._t_read(regs, rs)
                if rd == 15:
                    self._reset(regs)
                    return
                self._t_write(regs, rd, b)
            # op == 1: CMP
            return

        # Format 6: PC-relative load (01001)
        if (hw & 0xF800) == 0x4800:
            rd = (hw >> 8) & 0x7
            imm = hw & 0xFF
            # PC da instrucao Thumb = (addr + 4) com bit 1 forcado a 0
            # (addr e' par, entao equivale a alinhar para baixo em 4 bytes).
            lit_addr = ((addr + 4) & ~3) + (imm << 2)
            val = self.img.u32(lit_addr)
            self._t_write(regs, rd, val)
            return

        # Format 7/8: load/store with register offset (0101)
        if (hw & 0xF000) == 0x5000:
            op = (hw >> 9) & 0x7
            ro = (hw >> 6) & 0x7
            rb = (hw >> 3) & 0x7
            rd = hw & 0x7
            base = self._t_read(regs, rb)
            off = self._t_read(regs, ro)
            spec = {
                0: ("store", 4, False, "str"),
                1: ("store", 2, False, "strh"),
                2: ("store", 1, False, "strb"),
                3: ("load", 1, True, "ldsb"),
                4: ("load", 4, False, "ldr"),
                5: ("load", 2, False, "ldrh"),
                6: ("load", 1, False, "ldrb"),
                7: ("load", 2, True, "ldsh"),
            }[op]
            access, size, signed, mnemonic = spec
            if base is not None and off is not None:
                eff = (base + off) & 0xFFFFFFFF
                if in_sio_range(eff, size):
                    self._add_site(SioSite(
                        address=addr, mode="thumb", mnemonic=mnemonic,
                        access=access, size=size, signed=signed, cond=COND_AL,
                        rd=rd, base_reg=rb, effective_addr=eff, offset=off,
                        writeback=None, raw_insn=hw,
                    ))
            if access == "load":
                self._t_write(regs, rd, None)
            return

        # Format 9: load/store with immediate offset (011)
        if (hw & 0xE000) == 0x6000:
            B = (hw >> 12) & 1
            L = (hw >> 11) & 1
            imm5 = (hw >> 6) & 0x1F
            rb = (hw >> 3) & 0x7
            rd = hw & 0x7
            size = 1 if B else 4
            off = imm5 if B else imm5 << 2
            base = self._t_read(regs, rb)
            mnemonic = ("ldr" if L else "str") + ("b" if B else "")
            if base is not None:
                eff = (base + off) & 0xFFFFFFFF
                if in_sio_range(eff, size):
                    self._add_site(SioSite(
                        address=addr, mode="thumb", mnemonic=mnemonic,
                        access=("load" if L else "store"), size=size,
                        signed=False, cond=COND_AL, rd=rd, base_reg=rb,
                        effective_addr=eff, offset=off, writeback=None,
                        raw_insn=hw,
                    ))
            if L:
                self._t_write(regs, rd, None)
            return

        # Format 10: halfword load/store immediate (1000)
        if (hw & 0xF000) == 0x8000:
            L = (hw >> 11) & 1
            imm5 = (hw >> 6) & 0x1F
            rb = (hw >> 3) & 0x7
            rd = hw & 0x7
            off = imm5 << 1
            base = self._t_read(regs, rb)
            mnemonic = "ldrh" if L else "strh"
            if base is not None:
                eff = (base + off) & 0xFFFFFFFF
                if in_sio_range(eff, 2):
                    self._add_site(SioSite(
                        address=addr, mode="thumb", mnemonic=mnemonic,
                        access=("load" if L else "store"), size=2,
                        signed=False, cond=COND_AL, rd=rd, base_reg=rb,
                        effective_addr=eff, offset=off, writeback=None,
                        raw_insn=hw,
                    ))
            if L:
                self._t_write(regs, rd, None)
            return

        # Format 11: SP-relative load/store (1001)
        if (hw & 0xF000) == 0x9000:
            L = (hw >> 11) & 1
            rd = (hw >> 8) & 0x7
            if L:
                self._t_write(regs, rd, None)
            return

        # Format 12: load address (1010)
        if (hw & 0xF000) == 0xA000:
            sp = (hw >> 11) & 1
            rd = (hw >> 8) & 0x7
            imm = (hw & 0xFF) << 2
            if sp:
                self._t_write(regs, rd, None)
            else:
                base = ((addr + 4) & ~3)
                self._t_write(regs, rd, (base + imm) & 0xFFFFFFFF)
            return

        # Format 13: add offset to SP (10110000)
        if (hw & 0xFF00) == 0xB000:
            return

        # Format 14: push/pop (1011 x10x)
        if (hw & 0xF600) == 0xB400:
            L = (hw >> 11) & 1
            rlist = hw & 0xFF
            if L:
                if rlist & 0x80:  # POP {pc}
                    self._reset(regs)
                    return
                for r in range(8):
                    if rlist & (1 << r):
                        self._t_write(regs, r, None)
            return

        # Format 15: multiple load/store (1100)
        if (hw & 0xF000) == 0xC000:
            L = (hw >> 11) & 1
            rb = (hw >> 8) & 0x7
            rlist = hw & 0xFF
            if L:
                if rlist & (1 << rb):
                    # base carregado da memoria; writeback nao acontece
                    pass
                if rlist != 0:
                    # writeback (se rb nao estiver na lista, base e atualizada)
                    pass
                for r in range(8):
                    if rlist & (1 << r):
                        self._t_write(regs, r, None)
                self._t_write(regs, rb, None)
            else:
                self._t_write(regs, rb, None)  # STM sempre atualiza a base
            return

        # Format 16/17: branches e SWI (1101)
        if (hw & 0xF000) == 0xD000:
            cond = (hw >> 8) & 0xF
            if cond == 0xF:  # SWI
                return
            if cond == 0xE:  # branch incondicional
                self._reset(regs)
            # branch condicional: mantem estado (fall-through)
            return

        # Format 18: branch incondicional (11100)
        if (hw & 0xF800) == 0xE000:
            self._reset(regs)
            return

        # BL/BLX (prefixo 11110/11111): nao altera estado aqui; o sufixo
        # (11101/11111) cai nos cases acima/ignorado. Reseta para seguranca.
        if (hw & 0xF800) == 0xF000:
            self._reset(regs)
            return


def format_sites(sites: Sequence[SioSite]) -> str:
    if not sites:
        return "Nenhum acesso SIO encontrado.\n"
    lines = []
    lines.append(f"{'Endereco':<10} {'Modo':<5} {'Instr':<5} {'Acesso':<5} "
                 f"{'Tam':<3} {'Cond':<4} {'Rd':<2} {'Base':<4} {'Efetivo':<10} "
                 f"{'WB':<4} {'Codigo'}")
    lines.append("-" * 88)
    for s in sites:
        cod = f"{s.raw_insn:04X}" if s.mode == "thumb" else f"{s.raw_insn:08X}"
        cond = "AL" if s.mode == "arm" and s.cond == COND_AL else (
            f"{s.cond:X}" if s.mode == "arm" else "-")
        wb = s.writeback or "-"
        lines.append(f"0x{s.address:08X} {s.mode:<5} {s.mnemonic:<5} {s.access:<5} "
                     f"{s.size:<3} {cond:<4} r{s.rd:<2} r{s.base_reg:<3} "
                     f"0x{s.effective_addr:08X} {wb:<4} {cod}")
    lines.append("")
    lines.append(f"Total: {len(sites)} sites")
    return "\n".join(lines) + "\n"


def scan_file(path: str, base: int = GBA_ROM_BASE,
              scan_arm: bool = True, scan_thumb: bool = True) -> List[SioSite]:
    with open(path, "rb") as f:
        data = f.read()
    return SioScanner(data, base=base, scan_arm=scan_arm, scan_thumb=scan_thumb).scan()


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Scanner de acessos SIO (GBA ARM/Thumb)")
    ap.add_argument("rom", help="arquivo .gba / blob binario")
    ap.add_argument("--base", type=lambda x: int(x, 0), default=GBA_ROM_BASE,
                    help="endereco GBA base da imagem (default 0x08000000)")
    ap.add_argument("--arm-only", action="store_true")
    ap.add_argument("--thumb-only", action="store_true")
    ap.add_argument("--format", choices=("text", "json"), default="text")
    args = ap.parse_args(argv)

    sites = scan_file(args.rom, base=args.base,
                      scan_arm=not args.thumb_only,
                      scan_thumb=not args.arm_only)
    if args.format == "json":
        print(json.dumps([s.to_dict() for s in sites], indent=2))
    else:
        sys.stdout.write(format_sites(sites))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
