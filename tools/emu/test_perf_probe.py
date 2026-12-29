#!/usr/bin/env python3
"""Test the perf_probe.gba ROM in the virtual GBA harness (no shim).

Verifies that the probe finishes with a valid PerfProbeResult in SRAM and
that the baseline metrics are populated: 60 VBlank frames/IRQs, ~1 kHz Timer3
IRQs, frame timer, CPU loop, DMA copy, KEYINPUT changes (injected keys) and
SIO reads.

Usage (WSL): python3 tools/emu/test_perf_probe.py [-v]
"""

import os
import struct
import subprocess
import sys
import time
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import gba
import shim_install

PROBE_DIR = os.path.normpath(os.path.join(HERE, '..', 'probe', 'perf_probe'))
PROBE_ROM = os.path.join(PROBE_DIR, 'perf_probe.gba')
MAGIC = 0x46524550  # "PERF"
FMT = '<20I'
SIZE = struct.calcsize(FMT)
KEYS = (
    'magic', 'version', 'frames', 'vblank_irqs', 'timer_irqs', 'frame_ticks',
    'cpu_iters', 'cpu_ticks', 'dma_words', 'dma_ticks', 'dma_ok',
    'input_polls', 'input_changes', 'input_last', 'sio_reads', 'sio_ticks',
    'sio_sum', 'sio_ok', 'sram_ok', 'checksum',
)


def fnv1a_words(data: bytes) -> int:
    h = 2166136261
    for (w,) in struct.iter_unpack('<I', data):
        h ^= w
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def raw_window(rom_path: str):
    with open(rom_path, 'rb') as f:
        rom = f.read()
    padded, rsz = shim_install.pad_rom(rom)
    image = bytearray(b'\xFF' * shim_install.ROM_WINDOW_SIZE)
    image[:rsz] = padded
    if rsz == 0x100000:
        for m in range(1, 4):
            image[m * rsz:(m + 1) * rsz] = padded
    return bytes(image)


def read_result(g):
    data = bytes(g.flash_data[:SIZE])
    return dict(zip(KEYS, struct.unpack_from(FMT, data, 0))), data


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def ensure_rom():
    if os.path.exists(PROBE_ROM):
        return
    subprocess.run(['bash', os.path.join(PROBE_DIR, 'build_wsl.sh')],
                   check=True, stdout=subprocess.DEVNULL)


def run_probe(use_shim):
    ensure_rom()
    if use_shim:
        image, meta = shim_install.build_install_image(PROBE_ROM)
        g = gba.Gba(image, meta['handler_addr'])
    else:
        image = raw_window(PROBE_ROM)
        g = gba.Gba(image, 0x09F00020, swi_hook=False)
    # Toggle keys periodically so the input phase sees at least 4 changes.
    key_seq = [1 << 0, 0, 1 << 1, 0, 1 << 4, 0]  # A, none, B, none, Right, none
    res = None
    for frame in range(300):
        if frame % 5 == 0:
            g.set_keys(key_seq[(frame // 5) % len(key_seq)])
        g.run_frames(1)
        r, data = read_result(g)
        if r['magic'] == MAGIC:
            res, raw = r, data
            break
    check(res is not None, 'probe did not finish in 300 frames')
    check(res['version'] == 1, 'bad version %r' % res['version'])
    calc = fnv1a_words(raw[:SIZE - 4])
    check(res['checksum'] == calc,
          'checksum mismatch %08X != %08X' % (res['checksum'], calc))
    check(res['sram_ok'] == 1, 'SRAM save failed')
    check(res['frames'] == 60, 'frames=%r' % res['frames'])
    check(res['vblank_irqs'] == 60, 'vblank_irqs=%r' % res['vblank_irqs'])
    check(300 <= res['timer_irqs'] <= 3000,
          'timer3_irqs out of range: %r' % res['timer_irqs'])
    check(res['frame_ticks'] > 1000, 'frame_ticks=%r' % res['frame_ticks'])
    check(res['cpu_iters'] > 0 and res['cpu_ticks'] > 0,
          'cpu metrics missing: %r' % res)
    check(res['dma_words'] == 4096 and res['dma_ok'] == 1,
          'dma failed: words=%r ok=%r' % (res['dma_words'], res['dma_ok']))
    check(res['input_polls'] >= 4 and res['input_changes'] >= 4,
          'input phase did not detect key changes: polls=%r changes=%r last=%03X' %
          (res['input_polls'], res['input_changes'], res['input_last']))
    check(res['sio_reads'] == 64 and res['sio_ok'] == 1,
          'sio metrics missing: %r' % res)
    if use_shim:
        # SIO state at 0x0203E000: trapCount at offset 20.
        traps = struct.unpack('<I', bytes(g.read_mem(0x0203E000 + 20, 4)))[0]
        check(traps >= 64, 'shim traps not executed: %r' % traps)
        res['traps'] = traps
    return res


def test_perf_probe():
    return run_probe(False)


def test_perf_probe_shim():
    base = run_probe(False)
    shim = run_probe(True)
    check(shim['sio_ticks'] > base['sio_ticks'],
          'shim SIO trap did not cost more ticks: base=%r shim=%r' %
          (base['sio_ticks'], shim['sio_ticks']))
    return shim


TESTS = [
    ('perf_probe', test_perf_probe),
    ('perf_probe_shim', test_perf_probe_shim),
]


def main(argv):
    verbose = '-v' in argv
    failures = 0
    ran = 0
    for name, fn in TESTS:
        ran += 1
        t0 = time.time()
        try:
            r = fn()
            print('PASS %-24s (%.2fs)  vb=%d t3=%d frameTicks=%d cpuIters=%d '
                  'dmaTicks=%d inputChanges=%d sioTicks=%d' %
                  (name, time.time() - t0, r['vblank_irqs'], r['timer_irqs'],
                   r['frame_ticks'], r['cpu_iters'], r['dma_ticks'],
                   r['input_changes'], r['sio_ticks']))
        except Exception as e:
            failures += 1
            print('FAIL %-24s (%.2fs): %s' % (name, time.time() - t0, e))
            if verbose:
                traceback.print_exc()
    print('%d/%d passed' % (ran - failures, ran))
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
