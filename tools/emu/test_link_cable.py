#!/usr/bin/env python3
"""End-to-end virtual link-cable test on two virtual GBA consoles.

Builds tools/emu/link_cable_rom.s (minimal Thumb ROM calling the six hooked
link functions), patches the six stub entries with tools/emu/link_cable.py
exactly as the ARM11 does for Pokémon Gen-3, and runs two consoles in lockstep
with the real ARM7 shim (shim/shim.bin), the real KEYCNT link channel
(liboaf_link.so) and a VirtualMedium. Verifies both receive layouts
(Emerald/FireRed/LeafGreen linear and Ruby/Sapphire transposed), the
GetMultiplayerId RFU tail-call, EnableSerial gLink clearing, and multi-round
command exchange.

Usage (WSL): python3 tools/emu/test_link_cable.py [-v]
"""

import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import gba
import shim_install
import link_cable
from virtual_link import VirtualMedium, VirtualLinkNode

ASM = os.path.join(HERE, 'link_cable_rom.s')
CFG_FLAGS_OFF = link_cable.SHIM_CABLE_CFG_ADDR - shim_install.ROM_BASE + 8

GAME_BASE = 0x03003E00
ADV_ADDR = GAME_BASE + 0x00
SEND_ADDR = GAME_BASE + 0x10
RECV_ADDR = GAME_BASE + 0x40
WCT_ADDR = 0x03003F00
GLINK_ADDR = 0x03004000
LOG_ADDR = 0x03000000


def find_tool(name):
    for p in ('/opt/gbar3-dkp/devkitARM/bin/' + name,
              '/opt/devkitpro/devkitARM/bin/' + name,
              '/opt/devkitARM/bin/' + name, name):
        if shutil.which(p) or os.path.exists(p):
            return p
    return None


def build_rom(td):
    tools = [find_tool('arm-none-eabi-' + t) for t in ('as', 'ld', 'objcopy')]
    if not all(tools):
        raise RuntimeError('devkitARM arm-none-eabi-as/ld/objcopy not found')
    asm, ld, objcopy = tools
    obj = os.path.join(td, 'cable_rom.o')
    elf = os.path.join(td, 'cable_rom.elf')
    rom = os.path.join(td, 'cable_rom.gba')
    subprocess.run([asm, '-march=armv4t', '-mthumb', '-o', obj, ASM], check=True)
    subprocess.run([ld, '-Ttext=0x08000000', '--entry=_start', '-o', elf, obj], check=True)
    subprocess.run([objcopy, '-O', 'binary', elf, rom], check=True)
    return rom


def u32(buf, off):
    return struct.unpack_from('<I', buf, off)[0]


def prepare_image(rom_path, transposed):
    image, meta = shim_install.build_install_image(rom_path)
    image = bytearray(image)
    # The fixed table at 0x08002000 holds GBA addresses of the six stub
    # entries and the IWRAM pointers used by the ROM.
    tbl = [u32(image, 0x2000 + 4 * i) for i in range(13)]
    # Thumb function symbols carry bit 0 in .word tables; patch at the even
    # instruction address (gLink/wct pointers and the RFU Thumb target keep
    # their exact values).
    fn_off = [(a & ~1) - 0x08000000 for a in tbl[:6]]
    cable = {
        'emeraldFrlg': True,
        'transposed': transposed,
        'fn': fn_off,
        'gLink': tbl[6],
        'wirelessCommType': tbl[7],
        'rfuGetMultiplayerId': tbl[12],
        'cableLo': min(fn_off[0:4]),
        'cableHi': max(fn_off[0:4]) + 0x10,
    }
    if not link_cable.patch_cable_image(image, cable):
        raise RuntimeError('patch_cable_image failed')
    # Verify all entry hooks became the expected Thumb SWIs.
    want = [0xDF60, 0xDF61, 0xDF62, 0xDF63]
    for i, w in enumerate(want):
        got = struct.unpack_from('<H', image, fn_off[i])[0]
        assert got == w, 'hook %d: got %04X expected %04X' % (i, got, w)
    # Verify LinkMain2 BL + NOP pair and GetSioMultiSi stub.
    lm2 = fn_off[4] + 0x3C
    assert u32(image, lm2 + 4) == 0x46C046C0
    assert u32(image, fn_off[5]) == 0x47702000
    assert u32(image, link_cable.SHIM_CABLE_CFG_ADDR - shim_install.ROM_BASE) == \
        link_cable.SHIM_CABLE_CFG_MAGIC
    return bytes(image), meta, tbl


def read_state(g):
    mem = bytes(g.read_mem(GAME_BASE, 0x80))
    log = struct.unpack('<5I', bytes(g.read_mem(LOG_ADDR, 20)))
    glink = bytes(g.read_mem(GLINK_ADDR, 0xFC0))
    return log, glink, mem


def extract_slots(recv, transposed, my_slot, peer_slot):
    mine = [0] * 4
    theirs = [0] * 4
    u16 = struct.unpack('<32H', recv)
    for i in range(4):
        if transposed:
            w0, w1 = i * 8, i * 8 + 4
            mine[i] = u16[w0 + my_slot] | (u16[w1 + my_slot] << 16)
            theirs[i] = u16[w0 + peer_slot] | (u16[w1 + peer_slot] << 16)
            assert u16[w0 + 2] == 0 and u16[w0 + 3] == 0
            assert u16[w1 + 2] == 0 and u16[w1 + 3] == 0
        else:
            b = my_slot * 8
            p = peer_slot * 8
            mine[i] = u16[b + i * 2] | (u16[b + i * 2 + 1] << 16)
            theirs[i] = u16[p + i * 2] | (u16[p + i * 2 + 1] << 16)
            assert u16[16 + i * 2] == 0 and u16[16 + i * 2 + 1] == 0
            assert u16[24 + i * 2] == 0 and u16[24 + i * 2 + 1] == 0
    return mine, theirs


def cmd_set(k):
    base = 0x40000000 | (k << 8)
    return [base, base + 1, base + 2, base + 3]


def run_pair(image, transposed, frames=90):
    med = VirtualMedium()
    n1 = VirtualLinkNode(1, med)
    n2 = VirtualLinkNode(2, med)
    g1 = gba.Gba(image, 0x09F00020, link=n1)
    g2 = gba.Gba(image, 0x09F00020, link=n2)
    # Consoles drive KEYCNT as masters; keep the virtual medium stepping.
    both = (g1, g2)
    rounds = [{}, {}]
    for frame in range(frames):
        for idx, g in enumerate(both):
            g.run_frames(1)
        # After each frame inspect completed rounds. Slot sides: node ids are
            # assigned by VirtualLinkNode; cable's lower endpoint id is child.
            # Determine parent from gLink[2] (status localId): 0 parent, 1 child.
        for idx, g in enumerate(both):
            log, glink, mem = read_state(g)
            if glink[1] != 4:
                continue
            local = glink[2]
            my_slot = 0 if local == 0 else 1
            peer_slot = 1 - my_slot
            mine, theirs = extract_slots(mem[0x40:0x40 + 64], transposed, my_slot, peer_slot)
            if not any(mine) and not any(theirs):
                continue
            r = rounds[idx]
            key = len(r['list']) if 'list' in r else 0
            # Validate both present slots are sequences of cmd_set(k).
            for label, words in (('own', mine), ('peer', theirs)):
                if not any(words):
                    continue
                assert (words[0] & 0xFF000000) == 0x40000000, (label, words)
                kk = (words[0] >> 8) & 0xFF
                assert words == cmd_set(kk), (label, words, kk)
                seq = r.setdefault(label, [])
                if not seq:
                    assert kk <= 1, 'first %s command index %d' % (label, kk)
                else:
                    assert kk == seq[-1] + 1, '%s sequence jump %d -> %d' % (label, seq[-1], kk)
                if not seq or seq[-1] != kk:
                    seq.append(kk)
            r['frames'] = frame
    results = []
    for idx, g in enumerate(both):
        log, glink, mem = read_state(g)
        results.append((log, glink, mem))
    l0, g0, _ = results[0]
    l1, g1s, _ = results[1]
    assert l0[1] == 0x77 and l1[1] == 0x77, 'GetMultiplayerId RFU tail-call failed: %r %r' % (l0[1], l1[1])
    assert l0[2] == 0 and l1[2] == 0, 'normal GetMultiplayerId without peer not 0'
    for idx, (log, glink, _) in enumerate(results):
        assert log[0] == 0 and glink[0xFBF] == 0, 'EnableSerial did not clear gLink'
        assert glink[1] == 4 and glink[3] == 2, 'console %d not established: glink %r' % (idx, glink[:4])
        status = log[3]
        assert (status & 0x40) and ((status >> 2) & 3) == 2, 'status %08X' % status
        assert log[4] >= 20, 'too few submitted commands: %d' % log[4]
        r = rounds[idx]
        own = r.get('own', [])
        peer = r.get('peer', [])
        assert len(own) >= 15, 'too few own rounds: %r' % own
        assert len(peer) >= 14, 'too few peer rounds: %r' % peer
        assert own[0] == 0 and peer[0] <= 1, 'first own/peer %r %r' % (own[:3], peer[:3])
        assert own[-1] >= log[4] - 8, 'own[-1]=%d submit=%d' % (own[-1], log[4])
        # Own and peer slots must both advance monotonically.
        assert all(own[i + 1] == own[i] + 1 for i in range(len(own) - 1))
        assert all(peer[i + 1] == peer[i] + 1 for i in range(len(peer) - 1))
        results[idx] = (log, glink, own, peer)
    # Parent (localId 0) should have localId byte 0; child byte 1.
    assert results[0][1][2] != results[1][1][2] and {results[0][1][2], results[1][1][2]} == {0, 1}
    return results, rounds


def main():
    verbose = '-v' in sys.argv
    with tempfile.TemporaryDirectory() as td:
        rom = build_rom(td)
        for transposed in (True, False):
            image, meta, tbl = prepare_image(rom, transposed)
            t0 = time.time()
            results, rounds = run_pair(image, transposed)
            for idx, r in enumerate(results):
                log, glink, own, peer = r
                if verbose:
                    print('  console %d: glink=%r own=%d..%d peer=%d..%d submit=%d frames=%.1fs' % (
                        idx, glink[:4], own[0], own[-1], peer[0], peer[-1], log[4], time.time() - t0))
            print('PASS link_cable transposed=%d rounds=%d/%d' % (
                int(transposed), len(results[0][2]), len(results[1][2])))
    print('all virtual link cable emulator tests passed')
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except AssertionError as e:
        print('FAIL: %s' % e)
        sys.exit(1)
