#!/usr/bin/env python3
"""Reject ARM7TDMI-unpredictable LDM/STM sequences in the shim blob.

ARM7TDMI (ARMv4T, DDI 0029E section 4.11.4 "Use of the S bit") documents two
restrictions for user-bank transfers (LDM/STM with S=1, PC not in the list):

  1. "Base write-back should not be used when this mechanism is employed."
     (Unicorn/QEMU accept `stmdb sp!, {lr}^` and do the writeback, so emulator
     tests cannot catch it.)
  2. "When the instruction is LDM, care must be taken not to read from a
     banked register during the following cycle (inserting a dummy
     instruction such as MOV R0, R0 after the LDM will ensure safety)."
     (In SVC mode SP and LR are banked; `ldmia sp, {r0-r12, lr}^` followed by
     `add sp, sp, #56` would operate on sp_usr on real silicon.)

This script reads `objdump -d` output on stdin and fails the build if any
LDM/STM with writeback (`!`) and `^` exists, or if an S-bit LDM/STM is not
immediately followed by a NOP (mov r0, r0; touches only the non-banked r0).
"""
import re
import sys

INSN = re.compile(r'^\s*[0-9a-f]+:\s+[0-9a-f ]+\s+([a-z][a-z0-9.]*)\s*(.*)$')
LDM_STM = re.compile(r'^(ldm|stm)')

bad = 0
pending = None  # (addr, line) of an S-bit LDM/STM awaiting its next insn
for raw in sys.stdin:
    line = raw.rstrip('\n')
    m = INSN.match(line)
    if not m:
        continue
    mnem, ops = m.group(1), m.group(2)
    addr = line.split(':')[0].strip()

    if pending is not None:
        # The next executed instruction after an S-bit LDM/STM must be a NOP
        # (mov r0, r0) so no banked register is read/written in that cycle.
        is_nop = mnem == 'nop' or (mnem == 'mov' and ops.split('@')[0].strip() in ('r0, r0',))
        if not is_nop:
            bad += 1
            sys.stderr.write('ERROR: instruction after S-bit LDM/STM at 0x%s '
                             'must be a NOP (ARM7TDMI banked-register hazard):\n  %s\n'
                             % (pending[0], line.strip()))
        pending = None

    if not LDM_STM.match(mnem) or '^' not in line:
        continue
    ops_clean = ops.split('@')[0]
    if '!' in ops_clean.split(',')[0]:
        bad += 1
        sys.stderr.write('ERROR: LDM/STM with writeback (W=1) and user-bank '
                         'S bit (^) is UNPREDICTABLE on ARM7TDMI:\n  %s\n' % line.strip())
    pending = (addr, line)

if bad:
    raise SystemExit(1)
