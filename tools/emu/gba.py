#!/usr/bin/env python3
"""Minimal-but-faithful GBA (ARM7TDMI) emulator harness for running GBA ROMs
with the open_agb_firm RFU shim, built on Unicorn 2 + Capstone.

What it emulates:
  * ARM7TDMI CPU (Unicorn: ARMv4T-compatible subset; SWI/IRQ exceptions are
    driven by Python hooks so the open_agb_firm vector overlay + SWI/IRQ hooks
    behave exactly like on hardware: hardware vectors live at 0x0..0x1F, SWI
    goes to 0x08 -> LDR PC,[PC,#12] -> slot 0x1C -> shimSwiTrap; IRQ goes to
    0x18 -> LDR PC,[PC,#-4] -> slot 0x1C).
  * BIOS HLE: vectors/IRQ dispatcher (0x128) / SWI dispatcher (0x140) + SWIs
    used by GBA homebrew (CpuSet/CpuFastSet/RegisterRamReset/Div/Sqrt/Halt/
    IntrWait/VBlankIntrWait/LZ77/RL/...).
  * Memory map: BIOS (16 KiB stub), EWRAM 256 KiB, IWRAM 32 KiB (+ 0x03FFFFF8
    alias of the BIOS RAM page: IFBIOS + user IRQ vector), I/O registers,
    palette, VRAM, OAM, 32 MiB ROM window (shim blob + site table in the
    FCRAM cave at 0x09F00000), SRAM 64 KiB.
  * Timing: cycle counter (approximate: 1 cycle per instruction, decoded per
    basic block), 1232 cycles/scanline, 228 lines/frame, VCOUNT/VBlank/
    VCount-match IRQs, HBlank/VBlank flags.
  * Real SIO block (0x04000120..): normal mode master internal-clock transfer
    timer (used by the shim as an IRQ generator: 8-bit 2 MHz ~67 cycles,
    32-bit 256 kHz ~2097 cycles) raising IF7 on completion.
  * Keypad input (KEYINPUT), DMA immediate transfers (basic), timer registers
    stored (basic IRQ-less counting where needed by libs).
"""

import struct
import time

from unicorn import (
    Uc, UcError, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_BLOCK, UC_HOOK_CODE,
    UC_HOOK_INTR, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_HOOK_MEM_READ_UNMAPPED,
    UC_HOOK_MEM_WRITE_UNMAPPED, UC_HOOK_MEM_FETCH_UNMAPPED,
    UC_HOOK_MEM_WRITE_PROT,
    UC_PROT_ALL, UC_PROT_READ, UC_PROT_WRITE, UC_PROT_EXEC,
    UC_MEM_READ, UC_MEM_WRITE,
)
from unicorn.arm_const import *

try:
    from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB
except Exception:  # pragma: no cover
    Cs = None

# ---------------------------------------------------------------------------
# Memory map constants
# ---------------------------------------------------------------------------
BIOS_BASE = 0x00000000
BIOS_SIZE = 0x00004000
EWRAM_BASE = 0x02000000
EWRAM_SIZE = 0x00040000
IWRAM_BASE = 0x03000000
IWRAM_SIZE = 0x00008000
ALIAS_BASE = 0x03FFF000  # 0x03FFFFF8..0x03FFFFFF mirror 0x03007FF8..0x03007FFF
ALIAS_SIZE = 0x00001000
IWRAM_MIRROR_BASE = 0x03008000  # IWRAM mirrors every 32 KiB up to ALIAS_BASE
IWRAM_MIRROR_END = 0x03FFF000
IO_BASE = 0x04000000
IO_SIZE = 0x00001000
PAL_BASE = 0x05000000
PAL_SIZE = 0x00001000
VRAM_BASE = 0x06000000
VRAM_SIZE = 0x00020000
OAM_BASE = 0x07000000
OAM_SIZE = 0x00001000
ROM_BASE = 0x08000000
ROM_SIZE = 0x02000000
SRAM_BASE = 0x0E000000
SRAM_SIZE = 0x00010000

CYCLES_PER_LINE = 1232
LINES_PER_FRAME = 228
VBLANK_LINE = 160
FRAME_CYCLES = CYCLES_PER_LINE * LINES_PER_FRAME  # 280896

# Keypad bits (active-high in our API, active-low in KEYINPUT).
KEY_A = 1 << 0
KEY_B = 1 << 1
KEY_SELECT = 1 << 2
KEY_START = 1 << 3
KEY_RIGHT = 1 << 4
KEY_LEFT = 1 << 5
KEY_UP = 1 << 6
KEY_DOWN = 1 << 7
KEY_R = 1 << 8
KEY_L = 1 << 9

PHI = 0x10

# Real-SIO normal-mode transfer durations (cycles).
SIO_CYC_2MHZ_8BIT = 67
SIO_CYC_2MHZ_32BIT = 268
SIO_CYC_256KHZ_8BIT = 524
SIO_CYC_256KHZ_32BIT = 2097

BIOS_SWI_DISPATCH = 0x140
BIOS_IRQ_DISPATCH = 0x128


def build_bios_image(handler_addr: int, swi_hook: bool = True) -> bytes:
    """16 KiB BIOS stub mimicking open_agb_firm's persistent vector overlay
    after LGY_setGbaSwiHook(handler_addr) (libn3ds source/arm9/lgy7_code.s +
    lgy9.c) plus the GBA BIOS SWI (0x140) / IRQ (0x128) dispatchers.
    With swi_hook=False the original overlay vectors are kept (SWI -> 0x140,
    IRQ -> 0x128, i.e. no shim installed)."""
    img = bytearray(BIOS_SIZE)
    # Default: ARM NOPs so stray jumps don't do damage.
    for off in range(0, BIOS_SIZE, 4):
        struct.pack_into('<I', img, off, 0xE1A00000)
    # Vector overlay (see _gba_vector_overlay + LGY_setGbaSwiHook).
    vec = [
        0xEA000018,  # 0x00 reset -> BIOS reset path (unused)
        0xEA000004,  # 0x04 undefined
        0xE59FF00C if swi_hook else 0xEA00004C,  # 0x08 SWI
        0xE92D1004,  # 0x0C STOP trampoline
        0xEF030000,  # 0x10 SWI 03h
        0xE8BD1004,  # 0x14
        0xE51FF004 if swi_hook else 0xEA000042,  # 0x18 IRQ
    ]
    for i, w in enumerate(vec):
        struct.pack_into('<I', img, i * 4, w)
    struct.pack_into('<I', img, 0x1C, handler_addr)

    # BIOS IRQ dispatcher at 0x128 (real GBA BIOS code):
    irq_code = [
        0xE92D500F,  # stmfd sp!, {r0-r3, r12, lr}
        0xE3A00301,  # mov   r0, #0x04000000
        0xE28FE000,  # add   lr, pc, #0
        0xE510F004,  # ldr   pc, [r0, #-4]   ; user IRQ handler at 0x03FFFFFC
        0xE8BD500F,  # ldmfd sp!, {r0-r3, r12, lr}
        0xE25EF004,  # subs  pc, lr, #4
    ]
    for i, w in enumerate(irq_code):
        struct.pack_into('<I', img, BIOS_IRQ_DISPATCH + i * 4, w)

    # BIOS SWI dispatcher at 0x140: HLE hook at 0x140, then movs pc, lr.
    struct.pack_into('<I', img, BIOS_SWI_DISPATCH, 0xE1B0F00E)
    return bytes(img)


class Gba:
    def __init__(self, rom_image: bytes, handler_addr: int = 0x09F00020,
                 trace_swi: bool = False, trace_io: bool = False, link=None,
                 swi_hook: bool = True):
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.trace_swi = trace_swi
        self.trace_io = trace_io
        self.handler_addr = handler_addr
        self.swi_hook = swi_hook
        # Optional virtual ARM11 link channel node (tools/emu/virtual_link.py).
        self.link = link
        self._next_link_tick = 0

        self._map_memory(rom_image)
        self._reset_state()

        if Cs is not None:
            self._cs_arm = Cs(CS_ARCH_ARM, CS_MODE_ARM)
            self._cs_thumb = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
        else:
            self._cs_arm = self._cs_thumb = None
        self._block_cost_cache = {}

        self._install_hooks()

    # ------------------------------------------------------------------
    # Memory setup
    # ------------------------------------------------------------------
    def _map_memory(self, rom_image: bytes):
        uc = self.uc
        uc.mem_map(BIOS_BASE, BIOS_SIZE, UC_PROT_ALL)
        uc.mem_write(BIOS_BASE, build_bios_image(self.handler_addr, self.swi_hook))
        # GBA BIOS is ROM: CPU stores to 0x00000000..0x00003FFF are ignored
        # (some games rely on this, e.g. Digimon writes a null-table entry to
        # 0x18 instead of branching around it). Protect it and swallow writes.
        uc.mem_protect(BIOS_BASE, BIOS_SIZE, UC_PROT_READ | UC_PROT_EXEC)
        uc.mem_map(EWRAM_BASE, EWRAM_SIZE, UC_PROT_ALL)
        uc.mem_map(IWRAM_BASE, IWRAM_SIZE, UC_PROT_ALL)
        # GBA IWRAM (32 KiB) mirrors every 32 KiB across 0x03000000..0x03FFFFFF;
        # some commercial games index past 0x03007FFF relying on the mirror
        # (e.g. FireRed reads 0x030853A8 == 0x030053A8). Map the mirror space
        # and sync 32 KiB chunks on demand (read/write hooks below).
        uc.mem_map(IWRAM_MIRROR_BASE, IWRAM_MIRROR_END - IWRAM_MIRROR_BASE, UC_PROT_ALL)
        uc.mem_map(ALIAS_BASE, ALIAS_SIZE, UC_PROT_ALL)
        uc.mem_map(IO_BASE, IO_SIZE, UC_PROT_ALL)
        uc.mem_map(PAL_BASE, PAL_SIZE, UC_PROT_ALL)
        uc.mem_map(VRAM_BASE, VRAM_SIZE, UC_PROT_ALL)
        uc.mem_map(OAM_BASE, OAM_SIZE, UC_PROT_ALL)
        uc.mem_map(ROM_BASE, ROM_SIZE, UC_PROT_ALL)
        # Game Pak ROM mirrors at 0x0A000000 and 0x0C000000 (waitstate 1/2).
        uc.mem_map(ROM_BASE + ROM_SIZE, ROM_SIZE * 2, UC_PROT_ALL)
        # Save memory (0x0E000000..0x0E00FFFF window): read-only at the CPU
        # level; all stores go through _hook_flash_write (write-prot hook), which
        # implements SRAM semantics and an AMD-style 128K flash command set
        # (ID mode /MX29L010 0xC2,0x09/, byte program, sector/chip erase, bank
        # switch) so commercial games (FireRed/Emerald/...) detect a flash chip.
        uc.mem_map(SRAM_BASE, SRAM_SIZE, UC_PROT_READ)
        if len(rom_image) > ROM_SIZE:
            raise ValueError('ROM image larger than 32 MiB')
        uc.mem_write(ROM_BASE, rom_image)
        uc.mem_write(ROM_BASE + ROM_SIZE, rom_image)
        uc.mem_write(ROM_BASE + ROM_SIZE * 2, rom_image)
        # Game Pak ROM is read-only for the GBA CPU (stores are ignored).
        # Python mem_write above bypasses protection, so images can still be
        # prepared; runtime stores hit _hook_rom_write_prot and are dropped.
        uc.mem_protect(ROM_BASE, ROM_SIZE * 3, UC_PROT_READ | UC_PROT_EXEC)
        self.rom_image = rom_image

    def _reset_state(self):
        # CPU state right after the GBA BIOS hands control to the cartridge.
        uc = self.uc
        uc.reg_write(UC_ARM_REG_CPSR, 0x1F)  # System mode, IRQ/FIQ enabled
        uc.reg_write(UC_ARM_REG_SP, 0x03007F00)
        # Initialise banked stacks (BIOS: sp_irq=0x03007FA0, sp_svc=0x03007FE0).
        uc.reg_write(UC_ARM_REG_CPSR, 0x12)
        uc.reg_write(UC_ARM_REG_SP, 0x03007FA0)
        uc.reg_write(UC_ARM_REG_CPSR, 0x13)
        uc.reg_write(UC_ARM_REG_SP, 0x03007FE0)
        uc.reg_write(UC_ARM_REG_CPSR, 0x1F)
        for r in range(0, 13):
            uc.reg_write(UC_ARM_REG_R0 + r, 0)
        uc.reg_write(UC_ARM_REG_LR, 0)
        uc.reg_write(UC_ARM_REG_PC, ROM_BASE)  # cartridge entry point

        # Timing.
        self.cycles = 0
        self.line = 0
        self._next_line_cycle = CYCLES_PER_LINE
        self._stop_cycle = None
        self._next_timer_sync = 0
        self.frame_count = 0

        # Save memory: 128 KiB flash backing store (two 64 KiB banks), exposed
        # through the 64 KiB window at SRAM_BASE. Initial state is erased (0xFF).
        self.flash_data = bytearray(b'\xFF' * (SRAM_SIZE * 2))
        self.flash_bank = 0
        self.flash_id_mode = False
        self.flash_stage = 0
        self.flash_program_pending = False
        self.flash_bank_pending = False
        uc.mem_write(SRAM_BASE, b'\xFF' * SRAM_SIZE)

        # Interrupt controller.
        self.ie = 0
        self.if_ = 0
        self.ime = 0
        self.dispstat_ctl = 0
        self.vblank_flag = 0
        self.vcount_flag = 0
        self.ifbios = 0
        self.irq_count = 0

        # Keypad.
        self.keys = 0
        self.keycnt = 0

        # I/O register shadow. 4 KiB mapped window, registers 0..0x3FF.
        # Dynamic registers are pushed into mapped memory by _sync_io_mapped()
        # whenever _io_dirty is set (see _hook_block / _hook_io_write).
        self.io = bytearray(0x400)
        self._io_dirty = True

        # Real SIO block (normal mode timer used by the shim as IRQ timer).
        self.sio_data32 = 0
        self.sio_data8 = 0
        self.sio_siocnt = 0
        self.sio_rcnt = 0
        self.sio_deadline = None

        # Timers 0-3 (event-driven model; see _tm_write_ctrl/_timer_value).
        self.tm_reload = [0, 0, 0, 0]
        self.tm_ctrl = [0, 0, 0, 0]
        self.tm_value = [0, 0, 0, 0]
        self.tm_sync_cycle = [0, 0, 0, 0]
        self.tm_next_overflow = [None, None, None, None]

        # DMA regs (basic immediate mode).
        self.dma_sad = [0, 0, 0, 0]
        self.dma_dad = [0, 0, 0, 0]
        self.dma_len = [0, 0, 0, 0]
        self.dma_ctl = [0, 0, 0, 0]

        # HLE blocking states.
        self.sleep = None       # dict(kind, pc, flags) while inside Halt/IntrWait
        self.swi_counts = {}

        # Diagnostics.
        self.block_count = 0
        self.last_error = None
        self._in_hook = False
        self._pending_code_hooks = {}

        # Sync IFBIOS/IRQ-vector alias page with IWRAM.
        self._sync_bios_page()
        self._sync_io_mapped()

    # ------------------------------------------------------------------
    # Hooks
    # ------------------------------------------------------------------
    def _install_hooks(self):
        uc = self.uc
        uc.hook_add(UC_HOOK_BLOCK, self._hook_block)
        uc.hook_add(UC_HOOK_INTR, self._hook_intr)
        uc.hook_add(UC_HOOK_CODE, self._hook_swi140,
                    begin=BIOS_SWI_DISPATCH, end=BIOS_SWI_DISPATCH)
        # I/O: writes go through the hook; reads are served from mapped
        # memory kept in sync by _sync_io_mapped() (called lazily when dirty),
        # so hot polling loops (VCOUNT/KEYINPUT) cost no Python callbacks.
        uc.hook_add(UC_HOOK_MEM_WRITE, self._hook_io_write,
                    begin=IO_BASE, end=IO_BASE + IO_SIZE - 1)
        # Timer counters are kept fresh in the mapped I/O page by
        # _sync_timer_counters() from the block hook (see above).
        uc.hook_add(UC_HOOK_MEM_WRITE, self._hook_alias_write,
                    begin=0x03FFFFF8, end=0x03FFFFFF)
        uc.hook_add(UC_HOOK_MEM_WRITE, self._hook_iwram_biosram_write,
                    begin=0x03007FF8, end=0x03007FFF)
        # IWRAM mirrors: refresh the 32 KiB chunk from canonical IWRAM before a
        # read; forward writes to canonical IWRAM (and BIOS-RAM alias at the end).
        uc.hook_add(UC_HOOK_MEM_READ, self._hook_iwram_mirror_read,
                    begin=IWRAM_MIRROR_BASE, end=IWRAM_MIRROR_END - 1)
        uc.hook_add(UC_HOOK_MEM_WRITE, self._hook_iwram_mirror_write,
                    begin=IWRAM_MIRROR_BASE, end=IWRAM_MIRROR_END - 1)
        uc.hook_add(UC_HOOK_MEM_READ_UNMAPPED | UC_HOOK_MEM_WRITE_UNMAPPED |
                    UC_HOOK_MEM_FETCH_UNMAPPED, self._hook_unmapped)
        # GBA BIOS and Game Pak ROM are read-only: ignore CPU writes like the
        # real hardware instead of letting them modify the ROM image.
        uc.hook_add(UC_HOOK_MEM_WRITE_PROT, self._hook_rom_write_prot,
                    begin=BIOS_BASE, end=BIOS_BASE + BIOS_SIZE - 1)
        uc.hook_add(UC_HOOK_MEM_WRITE_PROT, self._hook_rom_write_prot,
                    begin=ROM_BASE, end=ROM_BASE + ROM_SIZE * 3 - 1)
        uc.hook_add(UC_HOOK_MEM_WRITE_PROT, self._hook_flash_write,
                    begin=SRAM_BASE, end=SRAM_BASE + SRAM_SIZE - 1)

    # ------------------------------------------------------------------
    # Save memory: SRAM + minimal 128K AMD flash command set (MX29L010 ID)
    # ------------------------------------------------------------------
    def _flash_sync_window(self):
        base = self.flash_bank * SRAM_SIZE
        self.uc.mem_write(SRAM_BASE, bytes(self.flash_data[base:base + SRAM_SIZE]))
        if self.flash_id_mode:
            # MX29L010 (Macronix 1M flash): maker 0xC2, device 0x09
            self.uc.mem_write(SRAM_BASE, bytes([0xC2, 0x09]))

    def _hook_flash_write(self, uc, access, addr, size, value, ud):
        off = (addr - SRAM_BASE) & 0xFFFF
        for i in range(size):
            self._flash_write_byte((off + i) & 0xFFFF, (value >> (8 * i)) & 0xFF)
        return True  # handled: swallow the raw CPU store

    def _flash_write_byte(self, off, b):
        f = self
        if f.flash_stage == 0:
            if off == 0x5555 and b == 0xAA:
                f.flash_stage = 1
                return
        elif f.flash_stage == 1:
            if off == 0x2AAA and b == 0x55:
                f.flash_stage = 2
                return
            f.flash_stage = 0
        elif f.flash_stage == 2:
            f.flash_stage = 0
            if off != 0x5555:
                pass  # fall through to plain store below
            elif b == 0x90:
                f.flash_id_mode = True
                f._flash_sync_window()
                return
            elif b == 0xF0:
                f.flash_id_mode = False
                f._flash_sync_window()
                return
            elif b == 0xA0:
                f.flash_program_pending = True
                return
            elif b == 0x80:
                f.flash_stage = 3
                return
            elif b == 0xB0:
                f.flash_bank_pending = True
                return
            else:
                return
        elif f.flash_stage == 3:
            if off == 0x5555 and b == 0xAA:
                f.flash_stage = 4
            else:
                f.flash_stage = 0
            return
        elif f.flash_stage == 4:
            if off == 0x2AAA and b == 0x55:
                f.flash_stage = 5
            else:
                f.flash_stage = 0
            return
        elif f.flash_stage == 5:
            f.flash_stage = 0
            if b == 0x10:
                f.flash_data[:] = b'\xFF' * len(f.flash_data)
                f._flash_sync_window()
            elif b == 0x30:
                base = f.flash_bank * SRAM_SIZE + (off & ~0xFFF)
                f.flash_data[base:base + 0x1000] = b'\xFF' * 0x1000
                f._flash_sync_window()
            return
        if f.flash_program_pending:
            f.flash_program_pending = False
            if not f.flash_id_mode:
                idx = f.flash_bank * SRAM_SIZE + off
                f.flash_data[idx] &= b
                uc = f.uc
                uc.mem_write(SRAM_BASE + off, bytes([f.flash_data[idx]]))
            return
        if f.flash_bank_pending:
            f.flash_bank_pending = False
            if off == 0:
                f.flash_bank = b & 1
                f._flash_sync_window()
            return
        if f.flash_id_mode:
            return
        # Plain SRAM-like store (no flash unlock sequence seen).
        idx = f.flash_bank * SRAM_SIZE + off
        f.flash_data[idx] = b
        f.uc.mem_write(SRAM_BASE + off, bytes([b]))

    def _hook_rom_write_prot(self, uc, access, addr, size, value, ud):
        # Return True: the access is "handled" (silently dropped) and the CPU
        # continues with the next instruction, matching GBA ROM semantics.
        return True

    @staticmethod
    def _write_ignored(addr):
        return addr < BIOS_SIZE or (ROM_BASE <= addr < ROM_BASE + ROM_SIZE * 3)

    def _hook_unmapped(self, uc, access, addr, size, value, ud):
        pc = uc.reg_read(UC_ARM_REG_PC)
        lr = uc.reg_read(UC_ARM_REG_LR)
        cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        raise RuntimeError('unmapped access=%d addr=0x%08X size=%d val=0x%X pc=0x%08X lr=0x%08X cpsr=0x%08X mode=0x%X cycles=%d line=%d'
                           % (access, addr, size, value or 0, pc, lr, cpsr,
                              cpsr & 0x1F, self.cycles, self.line))

    # ------------------------------------------------------------------
    # BIOS RAM page alias (0x03FFFFF8..0x03FFFFFF <-> 0x03007FF8..0x03007FFF)
    # ------------------------------------------------------------------
    def _sync_bios_page(self):
        data = bytes(self.uc.mem_read(0x03007FF8, 8))
        self.uc.mem_write(0x03FFFFF8, data)
        self.ifbios = struct.unpack_from('<H', data, 0)[0]

    def _sync_ifbios(self):
        self.ifbios &= 0xFFFF
        self.uc.mem_write(0x03007FF8, struct.pack('<H', self.ifbios))
        self.uc.mem_write(0x03FFFFF8, struct.pack('<H', self.ifbios))

    def _hook_alias_write(self, uc, access, addr, size, value, ud):
        off = addr - 0x03FFFFF8
        data = struct.pack('<H', value & 0xFFFF) if size == 2 else \
               (struct.pack('<I', value & 0xFFFFFFFF) if size == 4 else
                bytes([value & 0xFF]))
        uc.mem_write(0x03007FF8 + off, data)
        if off < 2 and size >= 2:
            self.ifbios = struct.unpack_from('<H', data, 0)[0]

    def _hook_iwram_biosram_write(self, uc, access, addr, size, value, ud):
        off = addr - 0x03007FF8
        if size == 2:
            data = struct.pack('<H', value & 0xFFFF)
        elif size == 4:
            data = struct.pack('<I', value & 0xFFFFFFFF)
        else:
            data = bytes([value & 0xFF])
        uc.mem_write(0x03FFFFF8 + off, data)
        if off < 2 and size >= 2:
            self.ifbios = struct.unpack_from('<H', data, 0)[0]

    def _hook_iwram_mirror_read(self, uc, access, addr, size, value, ud):
        mirror = addr & ~0x7FFF
        if mirror < IWRAM_MIRROR_BASE:
            mirror = IWRAM_MIRROR_BASE
        n = min(IWRAM_SIZE, IWRAM_MIRROR_END - mirror)
        uc.mem_write(mirror, bytes(uc.mem_read(IWRAM_BASE, n)))

    def _hook_iwram_mirror_write(self, uc, access, addr, size, value, ud):
        off = addr & 0x7FFF
        v = int(value) & ((1 << (8 * size)) - 1)
        data = v.to_bytes(size, 'little')
        uc.mem_write(IWRAM_BASE + off, data)
        if off >= 0x7FF8:
            uc.mem_write(0x03FFFFF8 + (off - 0x7FF8), data)
            if off == 0x7FF8 and size >= 2:
                self.ifbios = v & 0xFFFF

    # ------------------------------------------------------------------
    # Interrupts
    # ------------------------------------------------------------------
    def _raise_if(self, bits):
        self.if_ = (self.if_ | bits) & 0x3FFF
        self._io_dirty = True

    def _can_deliver_irq(self):
        if (self.ie & self.if_ & 0x3FFF) == 0 or not (self.ime & 1):
            return False
        cpsr = self.uc.reg_read(UC_ARM_REG_CPSR)
        return (cpsr & 0x80) == 0

    def _inject_irq(self, return_addr):
        uc = self.uc
        cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        uc.reg_write(UC_ARM_REG_CPSR, (cpsr & ~0x3F) | 0x12 | 0x80)
        uc.reg_write(UC_ARM_REG_LR, (return_addr + 4) & 0xFFFFFFFF)
        uc.reg_write(UC_ARM_REG_SPSR, cpsr)
        uc.reg_write(UC_ARM_REG_PC, 0x18)
        self.irq_count += 1

    # ------------------------------------------------------------------
    # Timing
    # ------------------------------------------------------------------
    def _sio_complete(self):
        self.sio_deadline = None
        self.sio_siocnt &= ~0x0080
        self._io_dirty = True
        if self.sio_siocnt & 0x4000:
            self._raise_if(0x0080)

    def _advance_line(self):
        self._io_dirty = True
        self.line += 1
        if self.line >= LINES_PER_FRAME:
            self.line = 0
            self.frame_count += 1
        if self.line == VBLANK_LINE:
            self.vblank_flag = 1
            if self.dispstat_ctl & 0x0008:
                self._raise_if(0x0001)
        elif self.line == LINES_PER_FRAME - 1:
            self.vblank_flag = 0
        lyc = (self.dispstat_ctl >> 8) & 0xFF
        if self.line == lyc:
            self.vcount_flag = 1
            if self.dispstat_ctl & 0x0020:
                self._raise_if(0x0002)
        else:
            self.vcount_flag = 0

    def _next_event_cycle(self):
        nxt = self._next_line_cycle
        if self.sio_deadline is not None and self.sio_deadline < nxt:
            nxt = self.sio_deadline
        for d in self.tm_next_overflow:
            if d is not None and d < nxt:
                nxt = d
        return nxt

    def _tm_process_overflow(self, ch):
        """Process one overflow event of timer `ch` at self.cycles."""
        ctrl = self.tm_ctrl[ch]
        if not (ctrl & 0x80):
            self.tm_next_overflow[ch] = None
            return
        if ctrl & 0x04:
            # Cascade timer: overflow driven by previous timer.
            self.tm_next_overflow[ch] = None
            return
        self.tm_value[ch] = self.tm_reload[ch]
        self.tm_sync_cycle[ch] = self.cycles
        if ctrl & 0x40:
            self._raise_if(1 << (3 + ch))
        ticks = 0x10000 - self.tm_reload[ch]
        if ticks == 0:
            ticks = 0x10000
        self.tm_next_overflow[ch] = self.cycles + ticks * self._tm_prescaler(ch)
        # Cascade into the next timer if it is enabled in cascade mode.
        if ch < 3 and (self.tm_ctrl[ch + 1] & 0x84) == 0x84:
            self._tm_cascade_inc(ch + 1)

    def _tm_cascade_inc(self, ch):
        v = (self.tm_value[ch] + 1) & 0xFFFF
        if v == 0:
            self.tm_value[ch] = self.tm_reload[ch]
            if self.tm_ctrl[ch] & 0x40:
                self._raise_if(1 << (3 + ch))
            if ch < 3 and (self.tm_ctrl[ch + 1] & 0x84) == 0x84:
                self._tm_cascade_inc(ch + 1)
        else:
            self.tm_value[ch] = v

    def _advance(self, n):
        target = self.cycles + n
        while True:
            nxt = self._next_event_cycle()
            if nxt > target:
                break
            self.cycles = nxt
            while True:
                # Process any timer overflow scheduled at this exact cycle.
                did = False
                for ch in range(4):
                    d = self.tm_next_overflow[ch]
                    if d is not None and d <= self.cycles:
                        self._tm_process_overflow(ch)
                        did = True
                if not did:
                    break
            if self.sio_deadline is not None and self.sio_deadline <= self.cycles:
                self._sio_complete()
            if self._next_line_cycle <= self.cycles:
                self._next_line_cycle += CYCLES_PER_LINE
                self._advance_line()
        self.cycles = target

    def _advance_to(self, target_cycles):
        if target_cycles > self.cycles:
            self._advance(target_cycles - self.cycles)

    def _wait_until(self, pred, max_frames=120):
        """Advance emulated time event-by-event until pred() is true (or the
        frame budget / stop cycle is reached). Used inside Halt/IntrWait and
        for fast idle."""
        limit = self.cycles + max_frames * FRAME_CYCLES
        while not pred():
            if self._stop_cycle is not None and self.cycles >= self._stop_cycle:
                return False
            if self.cycles >= limit:
                return False
            self._advance(max(1, self._next_event_cycle() - self.cycles))
        return True

    # ------------------------------------------------------------------
    # Instruction block hook
    # ------------------------------------------------------------------
    def _sync_timer_counters(self):
        # Timer counter reads go through mapped I/O memory, and a read hook
        # cannot reliably rewrite the value of the access in progress. Push
        # the current counters into the mapped page periodically so games that
        # poll timer counters (boot delay loops, etc.) see them advance.
        uc = self.uc
        now = self.cycles
        dirty = False
        for ch in range(4):
            ctrl = self.tm_ctrl[ch]
            if ctrl & 0x80 and not (ctrl & 0x04):
                v = self._timer_value(ch)
                uc.mem_write(IO_BASE + 0x100 + ch * 4, struct.pack('<H', v & 0xFFFF))
                dirty = True
        self._next_timer_sync = now + 64
        return dirty

    def _hook_block(self, uc, addr, size, ud):
        self.block_count += 1
        if self._io_dirty:
            self._sync_io_mapped()
        if self.cycles >= self._next_timer_sync:
            self._sync_timer_counters()
        if self.link is not None and self.cycles >= self._next_link_tick:
            self._next_link_tick = self.cycles + 2048
            self.link.tick(self.cycles, self.keycnt)
            self._io_dirty = True
        if self.sleep is not None and addr == self.sleep['pc']:
            self._handle_sleep_at_pc(addr)
            return

        cost = self._block_cost_cache.get(addr)
        if cost is None:
            cpsr = uc.reg_read(UC_ARM_REG_CPSR)
            n = max(1, size // (2 if (cpsr & 0x20) else 4))
            if len(self._block_cost_cache) < 300000:
                self._block_cost_cache[addr] = n
            cost = n
        self._advance(cost)

        if self._stop_cycle is not None and self.cycles >= self._stop_cycle:
            uc.emu_stop()
            return

        if self._can_deliver_irq():
            self._inject_irq(addr)

    # ------------------------------------------------------------------
    # Sleep (Halt / IntrWait / VBlankIntrWait)
    # ------------------------------------------------------------------
    def _bios_push(self, sp, words):
        """Write `words` (lowest address first) below sp; returns the new sp."""
        sp2 = sp - 4 * len(words)
        if words:
            self.uc.mem_write(sp2, struct.pack('<%dI' % len(words), *words))
        return sp2

    def _leave_sleep(self):
        """Undo the BIOS SWI/system stack frames pushed by _enter_sleep()."""
        uc = self.uc
        s = self.sleep
        if s is None:
            return
        # SYSTEM stack: swi_vector's {r2, lr} + IntrWait's {r4, lr}.
        uc.reg_write(UC_ARM_REG_SP, s['sp_sys'])
        # SVC stack: BIOS swi_vector's 16-byte frame. It is banked while the
        # CPU runs in SYSTEM mode, so switch to SVC to restore it and back.
        cur_cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        uc.reg_write(UC_ARM_REG_CPSR, (cur_cpsr & ~0x1F) | 0x13)
        uc.reg_write(UC_ARM_REG_SP, s['sp_svc'])
        uc.reg_write(UC_ARM_REG_CPSR, cur_cpsr)
        self.sleep = None

    def _handle_sleep_at_pc(self, addr):
        uc = self.uc
        s = self.sleep
        if s is None:
            return
        if s['kind'] == 'intrwait':
            if (self.ifbios & s['flags']) == s['flags']:
                self.ifbios &= ~s['flags']
                self._sync_ifbios()
                self._leave_sleep()
                return  # let the block after the SWI execute
            # Wait for the next enabled interrupt, deliver it (IME forced 1
            # by IntrWait), and come back here after the IRQ handler returns.
            if self._stop_cycle is not None and self.cycles >= self._stop_cycle:
                uc.emu_stop()
                return
            ok = self._wait_until(lambda: (self.ie & self.if_) != 0)
            if self._stop_cycle is not None and self.cycles >= self._stop_cycle and not ok:
                uc.emu_stop()
                return
            if not ok:
                raise RuntimeError('IntrWait timeout (flags=0x%04X IE=0x%04X IF=0x%04X)'
                                   % (s['flags'], self.ie, self.if_))
            if self._can_deliver_irq():
                self._inject_irq(addr)
                return
            # Should not happen (IntrWait forces IME=1); avoid deadlock.
            raise RuntimeError('IntrWait cannot deliver IRQ (cpsr=0x%08X)'
                               % uc.reg_read(UC_ARM_REG_CPSR))
        elif s['kind'] == 'halt':
            if (self.ie & self.if_) == 0:
                if self._stop_cycle is not None and self.cycles >= self._stop_cycle:
                    uc.emu_stop()
                    return
                ok = self._wait_until(lambda: (self.ie & self.if_) != 0)
                if self._stop_cycle is not None and self.cycles >= self._stop_cycle and not ok:
                    uc.emu_stop()
                    return
                if not ok:
                    raise RuntimeError('Halt timeout (IE=0x%04X IF=0x%04X)'
                                       % (self.ie, self.if_))
            self._leave_sleep()
            if self._can_deliver_irq():
                self._inject_irq(addr)
            return

    # ------------------------------------------------------------------
    # SWI exception entry (UC_HOOK_INTR)
    # ------------------------------------------------------------------
    def _hook_intr(self, uc, intno, ud):
        cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        pc = uc.reg_read(UC_ARM_REG_PC)
        old_cpsr = cpsr
        # ARM7TDMI SWI exception: SVC mode, ARM state, IRQ disabled,
        # LR_svc = address after SWI (even), SPSR_svc = old CPSR, PC = 0x08.
        ret_addr = pc & ~1
        new_cpsr = (old_cpsr & ~0x3F) | 0x13 | 0x80
        uc.reg_write(UC_ARM_REG_CPSR, new_cpsr)
        uc.reg_write(UC_ARM_REG_LR, ret_addr)
        uc.reg_write(UC_ARM_REG_SPSR, old_cpsr)
        uc.reg_write(UC_ARM_REG_PC, 0x08)
        if self.trace_swi:
            print('[swi] intno=%d pc=0x%08X ret=0x%08X cpsr=0x%08X' %
                  (intno, pc, ret_addr, old_cpsr))

    # ------------------------------------------------------------------
    # BIOS SWI dispatcher at 0x140 (HLE)
    # ------------------------------------------------------------------
    def _hook_swi140(self, uc, addr, size, ud):
        lr = uc.reg_read(UC_ARM_REG_LR)
        spsr = uc.reg_read(UC_ARM_REG_SPSR)
        if spsr & 0x20:  # Thumb caller
            swi_addr = (lr & ~1) - 2
            imm = struct.unpack('<H', bytes(uc.mem_read(swi_addr, 2)))[0] & 0xFF
        else:
            swi_addr = lr - 4
            imm = (struct.unpack('<I', bytes(uc.mem_read(swi_addr, 4)))[0] >> 16) & 0xFF
        self.swi_counts[imm] = self.swi_counts.get(imm, 0) + 1
        if self.trace_swi:
            print('[swi-hle] 0x%02X r0=0x%08X r1=0x%08X r2=0x%08X r3=0x%08X lr=0x%08X' %
                  (imm, uc.reg_read(UC_ARM_REG_R0), uc.reg_read(UC_ARM_REG_R1),
                   uc.reg_read(UC_ARM_REG_R2), uc.reg_read(UC_ARM_REG_R3), lr))

        r0 = uc.reg_read(UC_ARM_REG_R0)
        r1 = uc.reg_read(UC_ARM_REG_R1)
        r2 = uc.reg_read(UC_ARM_REG_R2)
        r3 = uc.reg_read(UC_ARM_REG_R3)

        if imm == 0x00:  # SoftReset
            # Not normally used by cartridges; treat as error-stop.
            raise RuntimeError('BIOS SoftReset called at lr=0x%08X' % lr)
        elif imm == 0x01:  # RegisterRamReset
            self._bios_register_ram_reset(r0)
        elif imm == 0x02:  # Halt
            if (self.ie & self.if_) == 0:
                self._enter_sleep('halt', lr, spsr)
        elif imm == 0x03:  # Stop
            self._enter_sleep('halt', lr, spsr)
        elif imm == 0x04 or imm == 0x05:  # IntrWait / VBlankIntrWait
            if imm == 0x05:
                r0, r1 = 1, 1
                uc.reg_write(UC_ARM_REG_R0, 1)
                uc.reg_write(UC_ARM_REG_R1, 1)
            flags = r1 & 0x3FFF
            if r0 & 1:
                self.ifbios &= ~flags
                self._sync_ifbios()
            # IntrWait forcefully sets IME = 1.
            self.ime = 1
            self.io[0x208] = 1
            self.io[0x209] = 0
            if (self.ifbios & flags) == flags:
                self.ifbios &= ~flags
                self._sync_ifbios()
            else:
                self._enter_sleep('intrwait', lr, spsr, flags=flags)
        elif imm == 0x06:  # Div
            self._bios_div(uc, r0, r1)
        elif imm == 0x07:  # DivArm
            self._bios_div(uc, r1, r0)
        elif imm == 0x08:  # Sqrt
            self._bios_sqrt(uc, r0)
        elif imm == 0x09:  # ArcTan
            self._bios_arctan(uc, r0)
        elif imm == 0x0A:  # ArcTan2
            self._bios_arctan2(uc, r0, r1)
        elif imm == 0x0B or imm == 0x0C:  # CpuSet / CpuFastSet
            self._bios_cpuset(uc, r0, r1, r2, fast=(imm == 0x0C))
        elif imm == 0x0D:  # GetBiosChecksum
            uc.reg_write(UC_ARM_REG_R0, 0xBAAE187F)
            uc.reg_write(UC_ARM_REG_R1, 0)
            uc.reg_write(UC_ARM_REG_R3, BIOS_SIZE)
        elif imm == 0x0E:  # BgAffineSet
            self._bios_xaffine(uc, r0, r1, r2, is_obj=False)
        elif imm == 0x0F:  # ObjAffineSet
            self._bios_xaffine(uc, r0, r1, r2, is_obj=True)
        elif imm == 0x10:  # BitUnPack
            self._bios_bitunpack(uc, r0, r1, r2)
        elif imm == 0x11 or imm == 0x12:  # LZ77UnComp (WRAM/VRAM)
            self._bios_lz77(uc, r0, r1)
        elif imm == 0x13:  # HuffUnComp
            self._bios_huffman(uc, r0, r1)
        elif imm == 0x14 or imm == 0x15:  # RLUnComp (WRAM/VRAM)
            self._bios_rl(uc, r0, r1)
        elif imm == 0x16 or imm == 0x17:  # Diff8bitUnFilter (WRAM/VRAM)
            self._bios_diff(uc, r0, r1, width=1)
        elif imm == 0x18:  # Diff16bitUnFilter
            self._bios_diff(uc, r0, r1, width=2)
        elif imm == 0x19:  # SoundBias
            pass
        elif imm == 0x1F:  # MidiKey2Freq
            self._bios_midikey2freq(uc, r0, r1, r2)
        elif imm == 0x25:  # MultiBoot
            raise RuntimeError('BIOS MultiBoot called')
        else:
            raise RuntimeError('unimplemented BIOS SWI 0x%02X at lr=0x%08X' % (imm, lr))

        # Normal return: the instruction at 0x140 (movs pc, lr) executes next.

    def _enter_sleep(self, kind, lr, spsr, flags=0):
        uc = self.uc
        # Manual SWI return: restore caller CPSR/PC and pause before the
        # instruction after the SWI executes (block hook handles the wait).
        # NB: Unicorn ARM takes PC bit0 as the Thumb selector when writing
        # UC_ARM_REG_PC (writing an even PC clears CPSR.T), so pass lr|1 for
        # Thumb callers and write CPSR (mode/T) afterwards.
        thumb = bool(spsr & 0x20)
        target = (lr & ~1) if thumb else lr

        # Model the real GBA BIOS stack frames that stay live while the SWI
        # handler waits (swi_vector at 0x140 runs in SYSTEM mode and keeps
        # 16 bytes on sp_svc: 0x03007FD0..0x03007FDF). IRQ handlers executed
        # during VBlankIntrWait/Halt run with that frame in place, so stack
        # overflows in the IRQ/trap path behave like real hardware.
        sp_svc = uc.reg_read(UC_ARM_REG_SP)          # currently in SVC mode
        r11 = uc.reg_read(UC_ARM_REG_R11)
        r12 = uc.reg_read(UC_ARM_REG_R12)
        lr_svc = uc.reg_read(UC_ARM_REG_LR)
        # push {r11, r12, lr}; stmdb sp!, {spsr}  -> [spsr, r11, r12, lr]
        sp_svc_new = self._bios_push(sp_svc, [spsr, r11, r12, lr_svc])
        uc.reg_write(UC_ARM_REG_SP, sp_svc_new)

        uc.reg_write(UC_ARM_REG_PC, target | (1 if thumb else 0))
        uc.reg_write(UC_ARM_REG_CPSR, spsr)          # caller mode (SYSTEM)

        # swi_vector pushes {r2, lr} on the SYSTEM stack and IntrWait pushes
        # {r4, lr}; Halt only pushes {r2, lr}.
        sp_sys = uc.reg_read(UC_ARM_REG_SP)
        r2 = uc.reg_read(UC_ARM_REG_R2)
        sys_words = [r2, lr_svc]
        if kind == 'intrwait':
            sys_words = [uc.reg_read(UC_ARM_REG_R4), lr_svc] + sys_words
        sp_sys_new = self._bios_push(sp_sys, sys_words)
        uc.reg_write(UC_ARM_REG_SP, sp_sys_new)
        self.sleep = {'kind': kind, 'pc': target, 'flags': flags,
                      'sp_sys': sp_sys, 'sp_svc': sp_svc}
        uc.emu_stop()

    # ------------------------------------------------------------------
    # BIOS HLE helpers
    # ------------------------------------------------------------------
    def _bios_register_ram_reset(self, flags):
        uc = self.uc
        # Real GBA BIOS (SWI 01h at 0x9C2) always sets REG_DISPCNT = 0x0080
        # (forced blank) first, before checking any flag. Games rely on this:
        # FireRed's SetGpuReg() only writes GPU registers immediately while
        # DISPCNT has the forced-blank bit, and buffers them for VBlank
        # otherwise (which deadlocks at the first WaitForVBlank if DISPCNT
        # was left at 0 by the HLE).
        self._set16(0x000, 0x0080)
        if flags & 0x01:
            uc.mem_write(EWRAM_BASE, b'\x00' * EWRAM_SIZE)
        if flags & 0x02:
            uc.mem_write(IWRAM_BASE, b'\x00' * (IWRAM_SIZE - 0x200))
        if flags & 0x04:
            uc.mem_write(PAL_BASE, b'\x00' * 0x400)
        if flags & 0x08:
            uc.mem_write(VRAM_BASE, b'\x00' * 0x18000)
        if flags & 0x10:
            uc.mem_write(OAM_BASE, b'\x00' * 0x400)
        if flags & 0x20:
            # Reset SIO registers.
            self.sio_siocnt = 0
            self.sio_rcnt = 0
            self.sio_data8 = 0
            self.sio_data32 = 0
            self.sio_deadline = None
            self._set16(0x128, 0)
            self._set16(0x12A, 0)
        if flags & 0x80:
            self.dispstat_ctl = 0
            self.line = 0
            for off in range(0x004, 0x060, 2):
                self._set16(off, 0)
        self._io_dirty = True
        # HLE stores to self.io do not go through the CPU store path; push the
        # regular I/O shadow (DISPCNT at 0x000, DISPSTAT..SOUND at 0x004..0x05F)
        # into the mapped I/O page as well, so CPU reads see the reset values.
        for off in range(0x000, 0x060, 2):
            uc.mem_write(IO_BASE + off, struct.pack('<H', self._get16(off)))
        self._sync_io_mapped()

    def _bios_div(self, uc, num, den):
        num &= 0xFFFFFFFF
        den &= 0xFFFFFFFF
        if num & 0x80000000:
            num -= 0x100000000
        if den & 0x80000000:
            den -= 0x100000000
        if den == 0:
            # GBA BIOS: division by zero gives quotient -1 or 1? (rare)
            q, r = (0xFFFFFFFF if num >= 0 else 0xFFFFFFFF), num & 0xFFFFFFFF
        else:
            # truncate toward zero
            q = abs(num) // abs(den)
            if (num < 0) != (den < 0):
                q = -q
            r = num - q * den
        uc.reg_write(UC_ARM_REG_R0, q & 0xFFFFFFFF)
        uc.reg_write(UC_ARM_REG_R1, r & 0xFFFFFFFF)
        uc.reg_write(UC_ARM_REG_R3, abs(q) & 0xFFFFFFFF)

    def _bios_sqrt(self, uc, v):
        v &= 0xFFFFFFFF
        import math
        s = math.isqrt(v)
        uc.reg_write(UC_ARM_REG_R0, s & 0xFFFFFFFF)
        uc.reg_write(UC_ARM_REG_R1, (s * s) & 0xFFFFFFFF)
        uc.reg_write(UC_ARM_REG_R3, 0)

    def _bios_arctan(self, uc, tan):
        import math
        tan &= 0xFFFF
        t = tan / 32768.0 if tan < 0x8000 else (tan - 0x10000) / 32768.0
        a = int(round(math.atan(t) * 32768.0 / (math.pi / 2.0)))
        uc.reg_write(UC_ARM_REG_R0, a & 0xFFFF)
        uc.reg_write(UC_ARM_REG_R1, tan & 0xFFFF)
        uc.reg_write(UC_ARM_REG_R3, 0)

    def _bios_arctan2(self, uc, x, y):
        import math
        def sx(v):
            v &= 0xFFFF
            return v - 0x10000 if v & 0x8000 else v
        fx, fy = sx(x) / 16384.0, sx(y) / 16384.0
        a = math.atan2(fy, fx) * 32768.0 / math.pi
        uc.reg_write(UC_ARM_REG_R0, int(round(a)) & 0xFFFF)
        uc.reg_write(UC_ARM_REG_R1, x & 0xFFFF)
        uc.reg_write(UC_ARM_REG_R3, 0x170)

    def _bios_cpuset(self, uc, src, dst, ctrl, fast=False):
        fixed = bool(ctrl & (1 << 24))
        width = 4 if (fast or (ctrl & (1 << 26))) else 2
        count = ctrl & 0x1FFFFF
        if count == 0:
            count = 0x200000
        if fast:
            count = (count + 7) & ~7
        src &= 0xFFFFFFFF
        dst &= 0xFFFFFFFF
        if fixed:
            unit = bytes(uc.mem_read(src, width))
            # Write in chunks to keep memory usage bounded.
            chunk = unit * 1024
            total = count * width
            pos = 0
            while pos < total:
                n = min(len(chunk), total - pos)
                if not self._write_ignored(dst + pos):
                    uc.mem_write(dst + pos, chunk[:n])
                pos += n
        else:
            # Forward copy in chunks (GBA CpuSet is a forward copy).
            remaining = count * width
            s, d = src, dst
            step = 0x4000
            while remaining > 0:
                n = min(step, remaining)
                data = bytes(uc.mem_read(s, n))
                if not self._write_ignored(d):
                    uc.mem_write(d, data)
                s += n
                d += n
                remaining -= n

    def _bios_bitunpack(self, uc, src, dst, info):
        # UnPack info (GBATEK): u16 srcLenBytes, u8 srcWidth, u8 dstWidth,
        # u32 dataOffset (bit31 = zero data flag).
        hdr = bytes(uc.mem_read(info, 8))
        src_len = hdr[0] | (hdr[1] << 8)
        src_width = hdr[2]
        dst_width = hdr[3]
        bias = struct.unpack_from('<I', hdr, 4)[0]
        if src_width not in (1, 2, 4, 8) or dst_width not in (1, 2, 4, 8, 16, 32):
            return
        data = bytes(uc.mem_read(src, src_len))
        out = bytearray()
        acc = 0
        bits_set = 0
        pos = 0
        detail = 0
        total_bits = src_len * 8
        # Read source units LSB-first from the byte stream.
        while pos + src_width <= total_bits:
            byte_i = pos >> 3
            bit_i = pos & 7
            # extract src_width bits (may span two bytes)
            v = int.from_bytes(data[byte_i:byte_i + 2], 'little') >> bit_i
            unit = v & ((1 << src_width) - 1)
            pos += src_width
            if unit or (bias & 0x80000000):
                unit = (unit + (bias & 0x7FFFFFFF)) & 0xFFFFFFFF
                unit &= (1 << dst_width) - 1
            acc |= unit << bits_set
            bits_set += dst_width
            while bits_set >= 8:
                out.append(acc & 0xFF)
                acc >>= 8
                bits_set -= 8
        if bits_set:
            out.append(acc & 0xFF)
        while len(out) & 3:
            out.append(0)
        uc.mem_write(dst, bytes(out))

    def _bios_lz77(self, uc, src, dst):
        # GBA BIOS LZ77 (SWI 11h/12h): 4-byte header (0x10, size 24-bit LE),
        # then groups of 8 items preceded by a flag byte (MSB first):
        #   flag bit 0 -> literal byte
        #   flag bit 1 -> 2 bytes: len = (b0 >> 4) + 3, disp = ((b0 & 0xF)<<8 | b1) + 1
        header = struct.unpack('<I', bytes(uc.mem_read(src, 4)))[0]
        size = header >> 8
        out = bytearray()
        p = src + 4
        while len(out) < size:
            flags = uc.mem_read(p, 1)[0]
            p += 1
            for _ in range(8):
                if len(out) >= size:
                    break
                if flags & 0x80:
                    b0 = uc.mem_read(p, 1)[0]
                    b1 = uc.mem_read(p + 1, 1)[0]
                    p += 2
                    blen = (b0 >> 4) + 3
                    disp = (((b0 & 0x0F) << 8) | b1) + 1
                    if disp > len(out):
                        # Invalid stream (or reference into pre-existing
                        # destination bytes): keep going with zeros instead of
                        # crashing the emulator.
                        out += b'\x00' * blen
                    else:
                        for _ in range(blen):
                            out.append(out[-disp])
                else:
                    out.append(uc.mem_read(p, 1)[0])
                    p += 1
                flags = (flags << 1) & 0xFF
        uc.mem_write(dst, bytes(out[:size]))

    def _bios_rl(self, uc, src, dst):
        header = struct.unpack('<I', bytes(uc.mem_read(src, 4)))[0]
        size = header >> 8
        out = bytearray()
        p = src + 4
        while len(out) < size:
            b = uc.mem_read(p, 1)[0]
            p += 1
            if b & 0x80:
                blen = (b & 0x7F) + 3
                out += bytes([uc.mem_read(p, 1)[0]]) * blen
                p += 1
            else:
                blen = (b & 0x7F) + 1
                out += bytes(uc.mem_read(p, blen))
                p += blen
        uc.mem_write(dst, bytes(out[:size]))

    def _bios_huffman(self, uc, src, dst):
        raise RuntimeError('BIOS HuffmanUnComp not implemented')

    def _bios_diff(self, uc, src, dst, width):
        header = struct.unpack('<I', bytes(uc.mem_read(src, 4)))[0]
        size = header >> 8
        data = bytearray(uc.mem_read(src + 4, size))
        if width == 1:
            for i in range(1, len(data)):
                data[i] = (data[i] + data[i - 1]) & 0xFF
        else:
            n = len(data) // 2
            prev = 0
            for i in range(n):
                val = (data[2 * i] | (data[2 * i + 1] << 8))
                val = (val + prev) & 0xFFFF
                data[2 * i] = val & 0xFF
                data[2 * i + 1] = val >> 8
                prev = val
        uc.mem_write(dst, bytes(data))

    def _bios_xaffine(self, uc, src, dst, count, is_obj=False):
        # BgAffineSet/ObjAffineSet: implement the common integer forms.
        if is_obj:
            raise RuntimeError('BIOS ObjAffineSet not implemented')
        raise RuntimeError('BIOS BgAffineSet not implemented')

    def _bios_midikey2freq(self, uc, freq, key, fp):
        # freq = (key * 2^fp) / (2^fp? ...) simplified (rarely used)
        raise RuntimeError('BIOS MidiKey2Freq not implemented')

    # ------------------------------------------------------------------
    # I/O emulation
    # ------------------------------------------------------------------
    def _set16(self, off, val):
        self.io[off] = val & 0xFF
        self.io[off + 1] = (val >> 8) & 0xFF

    def _get16(self, off):
        return self.io[off] | (self.io[off + 1] << 8)

    def _dispstat_value(self):
        v = self.dispstat_ctl & 0xFFF8
        if self.vblank_flag:
            v |= 0x0001
        if self.vcount_flag:
            v |= 0x0004
        return v

    def _hook_io_write(self, uc, access, addr, size, value, ud):
        off = (addr - IO_BASE) & 0x3FF
        self._io_write(off, size, value)
        # The CPU's raw store lands in mapped memory after this hook; mark
        # dirty so _sync_io_mapped() restores canonical values next block.
        self._io_dirty = True

    def _sync_io_mapped(self):
        """Push canonical dynamic register values into mapped I/O memory."""
        uc = self.uc
        keys = 0x3FF & ~self.keys
        if self.link is not None and self.link.active:
            keys = self.link.out & 0x3FF
        uc.mem_write(IO_BASE + 0x004, struct.pack('<H', self._dispstat_value()))
        uc.mem_write(IO_BASE + 0x006, struct.pack('<H', self.line))
        uc.mem_write(IO_BASE + 0x120, struct.pack('<I', self.sio_data32 & 0xFFFFFFFF))
        uc.mem_write(IO_BASE + 0x128, struct.pack('<H', self.sio_siocnt & 0xFFFF))
        uc.mem_write(IO_BASE + 0x12A, struct.pack('<H', self.sio_data8 & 0xFFFF))
        uc.mem_write(IO_BASE + 0x130, struct.pack('<H', keys))
        uc.mem_write(IO_BASE + 0x132, struct.pack('<H', self.keycnt & 0xFFFF))
        uc.mem_write(IO_BASE + 0x134, struct.pack('<H', self.sio_rcnt & 0xFFFF))
        uc.mem_write(IO_BASE + 0x200, struct.pack('<H', self.ie & 0xFFFF))
        uc.mem_write(IO_BASE + 0x202, struct.pack('<H', self.if_ & 0xFFFF))
        uc.mem_write(IO_BASE + 0x208, struct.pack('<H', self.ime & 1))
        # DMAxCNT_H: the emulator clears the enable bit on completion, which
        # the raw CPU store would otherwise overwrite in mapped memory.
        for ch in range(4):
            uc.mem_write(IO_BASE + 0x0B0 + ch * 12 + 10,
                         struct.pack('<H', self.dma_ctl[ch] & 0xFFFF))
        self._io_dirty = False

    def _io_write(self, off, size, value):
        off &= 0x3FF
        if size == 4 and off == 0x120:
            self.sio_data32 = value & 0xFFFFFFFF
            self._store_bytes(0x120, 4, value)
            return
        if size == 4:
            self._store_bytes(off, 4, value)
            self._io_write16(off, value & 0xFFFF)
            self._io_write16((off + 2) & 0x3FF, (value >> 16) & 0xFFFF)
            return
        if size == 2:
            self._store_bytes(off, 2, value)
            self._io_write16(off, value & 0xFFFF)
            return
        # size == 1
        self.io[off] = value & 0xFF
        if off == 0x301:
            return  # HALTCNT (ignored)
        # Single-byte writes: merge with sibling byte for known 16-bit regs.
        if off in (0x128, 0x129):
            v = ((value & 0xFF) << (8 if off == 0x129 else 0)) | (self.sio_siocnt & (0xFF00 if off == 0x128 else 0x00FF))
            self._io_write16(0x128, v)

    def _store_bytes(self, off, size, value):
        for i in range(size):
            self.io[off + i] = (value >> (8 * i)) & 0xFF

    def _io_write16(self, off, val):
        val &= 0xFFFF
        if off == 0x004:  # DISPSTAT
            self.dispstat_ctl = val & 0xFFF8
            self._set16(0x004, self.dispstat_ctl)
            if (self.dispstat_ctl & 0x0020) and self.line == ((self.dispstat_ctl >> 8) & 0xFF):
                self.vcount_flag = 1
                self._raise_if(0x0002)
            return
        if off == 0x006:  # VCOUNT read-only
            return
        if off == 0x120:
            self.sio_data32 = (self.sio_data32 & 0xFFFF0000) | val
            return
        if off == 0x122:
            self.sio_data32 = (self.sio_data32 & 0x0000FFFF) | (val << 16)
            return
        if off == 0x128:
            self._sio_write_siocnt(val)
            return
        if off == 0x12A:
            self.sio_data8 = val
            return
        if off == 0x130:  # KEYINPUT read-only
            return
        if off == 0x132:
            self.keycnt = val
            if self.link is not None:
                self.link.on_keycnt(val & 0x3FF, self.cycles)
            return
        if off == 0x134:
            self.sio_rcnt = val
            return
        if off == 0x200:
            self.ie = val & 0x3FFF
            self._set16(0x200, self.ie)
            return
        if off == 0x202:
            self.if_ &= ~(val & 0x3FFF)
            return
        if off == 0x208:
            self.ime = val & 1
            self._set16(0x208, self.ime)
            return
        if 0x100 <= off <= 0x10E and (off & 3) == 0:
            ch = (off - 0x100) // 4
            self._tm_write_reload(ch, val)
            return
        if 0x100 <= off <= 0x10E and (off & 3) == 2:
            ch = (off - 0x100) // 4
            self._tm_write_ctrl(ch, val)
            return
        # DMA registers.
        if 0x0B0 <= off <= 0x0DE:
            self._dma_write16(off, val)
            return
        # Default: raw value already stored in self.io (except canonical ones).
        return

    def _tm_prescaler(self, ch):
        return 1 << (0, 6, 8, 10)[self.tm_ctrl[ch] & 3]

    def _tm_sync(self, ch):
        """Advance the timer's counter value to the current cycle."""
        ctrl = self.tm_ctrl[ch]
        if (ctrl & 0x80) and not (ctrl & 0x04):
            elapsed = self.cycles - self.tm_sync_cycle[ch]
            if elapsed > 0:
                period = self._tm_prescaler(ch)
                ticks = elapsed // period
                if ticks:
                    self.tm_value[ch] = (self.tm_value[ch] + ticks) & 0xFFFF
                    self.tm_sync_cycle[ch] += ticks * period

    def _tm_write_reload(self, ch, val):
        val &= 0xFFFF
        self.tm_reload[ch] = val
        # Writing the reload value also loads the counter when stopped (and
        # when in cascade mode the counter only reloads on overflow; keep the
        # simple documented behaviour: not running -> counter = reload).
        if not (self.tm_ctrl[ch] & 0x80):
            self.tm_value[ch] = val

    def _tm_write_ctrl(self, ch, val):
        val &= 0xFFFF
        old = self.tm_ctrl[ch]
        was_on = bool(old & 0x80)
        now_on = bool(val & 0x80)
        if was_on and not (old & 0x04):
            self._tm_sync(ch)
        self.tm_ctrl[ch] = val
        if now_on:
            if not was_on:
                # Start: counter reloaded, schedule first overflow.
                self.tm_value[ch] = self.tm_reload[ch]
                self.tm_sync_cycle[ch] = self.cycles
                if not (val & 0x04):
                    ticks = 0x10000 - self.tm_reload[ch]
                    if ticks == 0:
                        ticks = 0x10000
                    self.tm_next_overflow[ch] = self.cycles + ticks * self._tm_prescaler(ch)
                else:
                    self.tm_next_overflow[ch] = None
            elif not (val & 0x04):
                # Already running, control bits changed (e.g. prescaler):
                # reschedule the next overflow from the current counter.
                ticks = 0x10000 - self.tm_value[ch]
                if ticks == 0:
                    ticks = 0x10000
                # Remaining cycles of the current prescaler period are small
                # enough to ignore; resync at current cycle.
                self.tm_sync_cycle[ch] = self.cycles
                self.tm_next_overflow[ch] = self.cycles + ticks * self._tm_prescaler(ch)
            else:
                self.tm_next_overflow[ch] = None
        else:
            self.tm_next_overflow[ch] = None

    def _timer_value(self, ch):
        self._tm_sync(ch)
        return self.tm_value[ch]

    # -------------------------- DMA -----------------------------------
    def _dma_write16(self, off, val):
        base = 0x0B0
        if off >= 0x0B0:
            ch = (off - 0x0B0) // 12
            if ch > 3:
                return
            sub = (off - (0x0B0 + ch * 12))
            if sub == 0:
                self.dma_sad[ch] = (self.dma_sad[ch] & 0xFFFF0000) | val
            elif sub == 2:
                self.dma_sad[ch] = (self.dma_sad[ch] & 0x0000FFFF) | (val << 16)
            elif sub == 4:
                self.dma_dad[ch] = (self.dma_dad[ch] & 0xFFFF0000) | val
            elif sub == 6:
                self.dma_dad[ch] = (self.dma_dad[ch] & 0x0000FFFF) | (val << 16)
            elif sub == 8:
                self.dma_len[ch] = val
            elif sub == 10:
                self.dma_ctl[ch] = val
                self._set16(off, val)
                if val & 0x8000:
                    tw = (val >> 12) & 3
                    if tw == 0:
                        self._dma_run(ch)
                    else:
                        # VBlank/HBlank/special timing: this emulator does not
                        # schedule deferred DMAs. Run it now for common copies
                        # (games poll the enable bit waiting for completion),
                        # then clear the enable bit below.
                        self._dma_run(ch)
                return
            self._store_bytes(off, 2, val)

    def _dma_run(self, ch):
        uc = self.uc
        ctl = self.dma_ctl[ch]
        src = self.dma_sad[ch]
        dst = self.dma_dad[ch]
        count = self.dma_len[ch]
        if count == 0:
            count = 0x10000 if ch == 3 else 0x4000
        unit = 4 if (ctl & 0x0400) else 2
        sad_ctl = (ctl >> 7) & 3
        dad_ctl = (ctl >> 5) & 3
        dad_reload = (ctl >> 21) & 3
        try:
            for _ in range(count):
                data = bytes(uc.mem_read(src, unit))
                if not self._write_ignored(dst):
                    uc.mem_write(dst, data)
                if sad_ctl == 0:
                    src += unit
                elif sad_ctl == 1:
                    src -= unit
                if dad_ctl == 0 or dad_ctl == 3:
                    dst += unit
                elif dad_ctl == 1:
                    dst -= unit
        except UcError:
            # Unmapped/invalid DMA endpoints: abort the transfer silently
            # (some games poke unused DMA channels with unusual values).
            pass
        self.dma_sad[ch] = src & 0xFFFFFFFF
        self.dma_dad[ch] = dst & 0xFFFFFFFF
        # Complete immediately: clear the enable bit so games polling it for
        # completion (e.g. 0x040000DE & 0x8000) do not hang, even when the
        # transfer was aborted above or used weird init values.
        self.dma_ctl[ch] = ctl & ~0x8000
        ctl_off = 0x0B0 + ch * 12 + 10
        self._set16(ctl_off, self.dma_ctl[ch])
        uc.mem_write(IO_BASE + ctl_off, struct.pack('<H', self.dma_ctl[ch] & 0xFFFF))

    # -------------------------- SIO -----------------------------------
    def _sio_write_siocnt(self, val):
        old = self.sio_siocnt
        # Bits: 0 clock select (1=internal), 1 speed (1=2MHz), 2 SI (RO),
        # 3 SO, 7 start, 12 length (1=32bit), 14 IRQ enable.
        new = (val & 0x7F8B) | (old & 0x0004)
        normal = True  # multiplayer not used by the shim/game
        if normal:
            if (new & 0x0080) and (new & 0x0001):
                # Start transfer (internal clock): compute duration.
                mult = 4 if (new & 0x1000) else 1
                dur = (SIO_CYC_2MHZ_8BIT if (new & 0x0002) else SIO_CYC_256KHZ_8BIT) * mult
                self.sio_deadline = self.cycles + dur
                new |= 0x0080
            else:
                if not (new & 0x0080):
                    self.sio_deadline = None
            # SI/SO ack logic (same as gpSP serial.c / shim).
            if new & 0x0001:
                if (new & 0x0008) and not (old & 0x0008):
                    new &= ~0x0004
            else:
                if (new & 0x0008) and not (old & 0x0008):
                    new |= 0x0004
                if not (new & 0x0008) and (old & 0x0008):
                    new &= ~0x0004
        self.sio_siocnt = new & 0xFFFF

    # ------------------------------------------------------------------
    # Public helpers
    # ------------------------------------------------------------------
    def get_pc(self):
        return self.uc.reg_read(UC_ARM_REG_PC)

    def set_keys(self, keys_mask):
        self.keys = keys_mask & 0x3FF
        self._io_dirty = True

    def run_cycles(self, cycles):
        """Run the CPU for at least `cycles` emulated cycles (stops at the
        next block boundary at or after the target)."""
        self.run_until_cycle(self.cycles + cycles)

    def run_until_cycle(self, target_cycle):
        self._stop_cycle = target_cycle
        uc = self.uc
        try:
            while self.cycles < target_cycle:
                pc = uc.reg_read(UC_ARM_REG_PC)
                thumb = bool(uc.reg_read(UC_ARM_REG_CPSR) & 0x20)
                # PC bit0 selects ARM/Thumb state on emu_start in Unicorn.
                uc.emu_start(pc | (1 if thumb else 0), 0)
                # emu_start returns on emu_stop (block hook) or error.
                if self._stop_cycle is not None and self.cycles >= target_cycle:
                    break
                if self.sleep is not None:
                    # emu_stop from _enter_sleep: resume at sleep pc; the
                    # block hook handles the wait.
                    continue
                # Otherwise stopped for another reason; avoid tight spin.
                break
        except UcError as e:
            pc = uc.reg_read(UC_ARM_REG_PC)
            lr = uc.reg_read(UC_ARM_REG_LR)
            cpsr = uc.reg_read(UC_ARM_REG_CPSR)
            self.last_error = (str(e), pc, lr, cpsr, self.cycles, self.line)
            raise RuntimeError('UcError %s at pc=0x%08X lr=0x%08X cpsr=0x%08X mode=0x%X cycles=%d line=%d'
                               % (e, pc, lr, cpsr, cpsr & 0x1F, self.cycles, self.line))
        finally:
            self._stop_cycle = None

    def run_frames(self, n_frames):
        target = self.cycles + n_frames * FRAME_CYCLES
        self.run_until_cycle(target)
        return self.frame_count

    def wait_frames(self, n_frames, keys=0, hold_cycles=None):
        """Run frames with keys held; keys are released after n_frames."""
        self.set_keys(keys)
        self.run_frames(n_frames)
        self.set_keys(0)

    def read_mem(self, addr, size):
        return bytes(self.uc.mem_read(addr, size))

    def write_mem(self, addr, data):
        self.uc.mem_write(addr, bytes(data))

    # ------------------------------------------------------------------
    # Screen text extraction (libgba-sprite-engine TextStream uses BG0 with
    # 8x8 font tiles in charblock 0 and a 32x32 screenblock at SBB 31; tile
    # index = ASCII code - 32 (CHAR_OFFSET_INDEX)). We find the active BG0
    # screenblock from BG0CNT and decode the visible 30x20 grid.
    # ------------------------------------------------------------------
    def screen_text(self, rows=20, cols=30):
        bg0cnt = self._get16(0x008)
        sbb = (bg0cnt >> 8) & 0x1F
        base = VRAM_BASE + sbb * 0x800
        lines = []
        for r in range(rows):
            chars = []
            for c in range(cols):
                ent = struct.unpack('<H', bytes(self.uc.mem_read(base + 2 * (r * 32 + c), 2)))[0]
                tile = ent & 0x3FF
                ch = tile + 32 if tile < 96 else 32
                chars.append(chr(ch) if 32 <= ch < 127 else ' ')
            lines.append(''.join(chars).rstrip())
        return '\n'.join(lines)
