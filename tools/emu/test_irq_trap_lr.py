#!/usr/bin/env python3
"""Regression test: trapped SIO instructions in an IRQ-mode ISR that use r14
(LR) as a data operand must access LR_irq, not LR_usr/LR_svc.

Before the shim_entry.s fix, the SWI trap entry saved/restored the user-bank
LR via STM^/LDM^ even when the SWI came from an IRQ handler (SPSR_svc mode =
IRQ). A trapped `ldr lr, [SIO]` then wrote the loaded value into LR_usr
(corrupting the interrupted main program's LR) while LR_irq stayed unchanged,
and a trapped `str lr, [SIO]` stored LR_usr instead of LR_irq.

The test builds a tiny ARM ROM (irq_trap_lr_rom.s) with devkitARM, installs the
current shim via the same scanner/patcher as the firmware, runs VBlank IRQs
whose ISR performs trapped SIO accesses with r14 operands, and checks:
  - SIODATA32 in the shim state (EWRAM) receives the value stored from LR_irq;
  - the trapped loads into r14 read the SIO value back through LR_irq;
  - LR_usr (CPU LR in SYSTEM mode) keeps the main program's sentinel;
  - the ISR returns cleanly through the BIOS IRQ dispatcher.

Usage (WSL): python3 tools/emu/test_irq_trap_lr.py
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import gba
import shim_install
from unicorn.arm_const import UC_ARM_REG_LR

ASM = os.path.join(HERE, 'irq_trap_lr_rom.s')
SHIM_STATE_BASE = 0x0203E000
SIO_DATA32_OFF = 8  # SioState.siodata32

DEVKIT_BIN = '/opt/devkitpro/devkitARM/bin'


def find_tool(name):
    for p in (os.path.join(DEVKIT_BIN, name), name):
        if shutil.which(p) or os.path.exists(p):
            return p
    return None


def build_rom(tmpdir):
    asm, ld, objcopy = (find_tool('arm-none-eabi-' + t)
                        for t in ('as', 'ld', 'objcopy'))
    if not (asm and ld and objcopy):
        return None
    obj = os.path.join(tmpdir, 'rom.o')
    elf = os.path.join(tmpdir, 'rom.elf')
    rom = os.path.join(tmpdir, 'rom.gba')
    subprocess.run([asm, '-march=armv4t', '-o', obj, ASM], check=True)
    subprocess.run([ld, '-Ttext=0x08000000', '--entry=_start', '-o', elf, obj],
                   check=True)
    subprocess.run([objcopy, '-O', 'binary', elf, rom], check=True)
    return rom


def u32(data, off):
    return int.from_bytes(data[off:off + 4], 'little')


def main():
    if not os.path.exists(shim_install.DEFAULT_SHIM_BIN):
        print('SKIP test_irq_trap_lr (shim.bin missing)')
        return
    with tempfile.TemporaryDirectory() as td:
        rom = build_rom(td)
        if rom is None:
            print('SKIP test_irq_trap_lr (devkitARM arm-none-eabi-as/ld/objcopy missing)')
            return
        image, meta = shim_install.build_install_image(rom)
        if meta['table_version'] != 3 or meta['count_arm'] < 4:
            raise AssertionError('expected >=4 ARM sites in v3 table, got %r' % meta)
        g = gba.Gba(image, meta['handler_addr'])
        g.run_frames(3)

        iw = bytes(g.read_mem(0x03000000, 16))
        entry_lr, first_read, lr_before_store, second_read = (
            u32(iw, 0), u32(iw, 4), u32(iw, 8), u32(iw, 12))
        sio = bytes(g.read_mem(SHIM_STATE_BASE, 32))
        sio32 = u32(sio, SIO_DATA32_OFF)
        trap_count = u32(sio, 20)
        cpu_lr = g.uc.reg_read(UC_ARM_REG_LR) & 0xFFFFFFFF

        assert g.irq_count > 0, 'no IRQ delivered'
        assert 0 < entry_lr <= 0x3FFF, \
            'ISR entry LR_irq 0x%08X is not a BIOS return address' % entry_lr
        assert first_read == 0x12345678, \
            'trapped ldr lr read 0x%08X (expected 0x12345678; LR_irq not updated)' % first_read
        assert lr_before_store == 0xA1B2C3D4, \
            'LR before trapped store is 0x%08X (expected 0xA1B2C3D4)' % lr_before_store
        assert sio32 == 0xA1B2C3D4, \
            'trapped str lr wrote 0x%08X to SIODATA32 (expected 0xA1B2C3D4; stored LR_usr?)' % sio32
        assert second_read == 0xA1B2C3D4, \
            'trapped ldr lr read back 0x%08X (expected 0xA1B2C3D4)' % second_read
        assert cpu_lr == 0xCAFEBABE, \
            'LR_usr corrupted by IRQ-mode trap: 0x%08X (expected 0xCAFEBABE)' % cpu_lr
        assert trap_count >= 4, 'shim trap count too low: %d' % trap_count
        print('PASS irq_trap_lr (entry_lr=0x%08X traps=%d irqs=%d)' %
              (entry_lr, trap_count, g.irq_count))


if __name__ == '__main__':
    main()
