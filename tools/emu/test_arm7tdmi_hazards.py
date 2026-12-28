#!/usr/bin/env python3
"""Regression checks for ARM7TDMI S-bit LDM/STM restrictions (DDI 0029E
section 4.11.4 "Use of the S bit").

Unicorn/QEMU accept the two sequences below, but real ARM7TDMI silicon does
not (or is documented as unpredictable), which caused hardware-only crashes
in the RFU shim while every emulator test passed:

  1. `stmdb sp!, {lr}^` / any LDM/STM with base writeback (W=1) and S=1.
  2. An instruction reading/writing a banked register (SP/LR in SVC/IRQ mode)
     immediately after an S-bit LDM/STM (e.g. `ldmia sp, {r0-r12, lr}^` then
     `add sp, sp, #56`).

Checks:
  - static: runs shim/tools/check_blob.py over `objdump -d shim/shim.elf`
    (the same check wired into shim/Makefile);
  - dynamic: runs LinkWireless_demo through its first SIO traps (activate)
    with a code hook over the shim cave that fails if an S-bit LDM/STM is not
    followed by a NOP.
"""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import gba
import shim_install
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_CPSR, UC_ARM_REG_PC

ROM = '/mnt/c/Users/santa/references/roms/LinkWireless_demo.gba'
SHIM_ELF = os.path.join(REPO, 'shim', 'shim.elf')
CHECK = os.path.join(REPO, 'shim', 'tools', 'check_blob.py')


def find_objdump():
    for p in ('/opt/devkitpro/devkitARM/bin/arm-none-eabi-objdump',
              'arm-none-eabi-objdump'):
        try:
            subprocess.run([p, '--version'], stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, check=True)
            return p
        except Exception:
            pass
    return None


def static_check():
    od = find_objdump()
    if od is None or not os.path.exists(SHIM_ELF):
        print('SKIP static ARM7TDMI S-bit check (objdump/shim.elf not available)')
        return
    dis = subprocess.run([od, '-d', SHIM_ELF], capture_output=True, text=True,
                         check=True).stdout
    r = subprocess.run([sys.executable, CHECK], input=dis, text=True,
                       capture_output=True)
    if r.returncode != 0:
        raise AssertionError('check_blob.py rejected shim.elf:\n' + r.stderr)
    print('PASS static_arm7tdmi_sbit_check')


def dynamic_check():
    if not (os.path.exists(ROM) and os.path.exists(shim_install.DEFAULT_SHIM_BIN)):
        print('SKIP dynamic ARM7TDMI hazard monitor (ROM/shim.blob missing)')
        return
    image, meta = shim_install.build_install_image(ROM)
    g = gba.Gba(image, meta['handler_addr'])
    uc = g.uc
    stats = {'sbit': 0, 'stm': 0, 'ldm': 0, 'violations': [], 'traps': 0}
    prev_sbit = [None]

    def hook(uc, addr, size, ud):
        # Only the shim cave; all code there is ARM state.
        w = int.from_bytes(uc.mem_read(addr, 4), 'little')
        is_ldm_stm = (w & 0x0E000000) == 0x08000000
        is_sbit = is_ldm_stm and bool(w & 0x00400000)  # S=1
        if prev_sbit[0] is not None:
            # The instruction executed in the cycle after an S-bit LDM/STM
            # must be a NOP (mov r0, r0); anything else may touch SP/LR.
            if w != 0xE1A00000:
                stats['violations'].append((prev_sbit[0], addr, w))
            prev_sbit[0] = None
        if is_sbit:
            stats['sbit'] += 1
            if w & 0x00100000:  # L bit
                stats['ldm'] += 1
            else:
                stats['stm'] += 1
            # LDM with PC in list (exception return) is a different, legal form.
            if not ((w & 0x00100000) and (w & 0x8000)):
                prev_sbit[0] = w

    uc.hook_add(UC_HOOK_CODE, hook, begin=0x09F00000, end=0x09F07FFF)
    g.run_frames(20)
    g.set_keys(gba.KEY_A)
    g.run_frames(2)
    g.set_keys(0)
    g.run_frames(50)
    txt = g.screen_text(rows=20, cols=30)
    assert 'L = Serve' in txt, 'demo did not reach menu (trap path broken?):\n' + txt
    assert stats['stm'] >= 100 and stats['ldm'] >= 100, \
        'expected the trap path to execute S-bit STM/LDM (activate): %r' % stats
    assert not stats['violations'], \
        'ARM7TDMI LDM^/STM^ hazard: non-NOP instruction right after S-bit ' \
        'LDM/STM: %r' % (stats['violations'][:4],)
    print('PASS dynamic_arm7tdmi_hazard (sbit=%d stm=%d ldm=%d)' % (
        stats['sbit'], stats['stm'], stats['ldm']))


if __name__ == '__main__':
    static_check()
    dynamic_check()
    print('all ARM7TDMI hazard tests passed')
