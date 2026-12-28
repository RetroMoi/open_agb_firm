#!/usr/bin/env python3
"""End-to-end LinkWireless_demo over the REAL IR transport code.

Both virtual consoles run the real firmware transport (rfu_ir.c: SLIP framing,
TX queue, IRQ-driven SC16IS750 FIFOs, 115200 bps IrDA SIR serialization, LBT +
jitter) against a simulated NXP SC16IS750 and a shared half-duplex infrared
medium (tools/emu/oaf_link_sim.c). The GBA consoles run in 1 ms lockstep chunks
so the simulated ARM11 IR engines see concurrent time.

Usage (WSL): python3 tools/emu/test_ir_wireless.py [-v]
"""

import os
import sys
import time
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import gba
from demo_driver import DemoSession, KEYS
from virtual_link import VirtualIrMedium, VirtualLinkNode

LINKWIRELESS_ROM = '/mnt/c/Users/santa/references/roms/LinkWireless_demo.gba'
CHUNK_CYCLES = 16384  # ~0.98 ms of GBA time


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


class IrWirelessPair:
    def __init__(self):
        self.medium = VirtualIrMedium()
        self.n1 = VirtualLinkNode(1, self.medium, transport='ir')
        self.n2 = VirtualLinkNode(2, self.medium, transport='ir')
        self.host = DemoSession(rom_path=LINKWIRELESS_ROM, link=self.n1)
        self.client = DemoSession(rom_path=LINKWIRELESS_ROM, link=self.n2)

    def run_both(self, frames=1):
        target_c = self.client.g.cycles + frames * gba.FRAME_CYCLES
        target_h = self.host.g.cycles + frames * gba.FRAME_CYCLES
        while self.client.g.cycles < target_c or self.host.g.cycles < target_h:
            if self.client.g.cycles < target_c:
                self.client.g.run_until_cycle(
                    min(target_c, self.client.g.cycles + CHUNK_CYCLES))
            if self.host.g.cycles < target_h:
                self.host.g.run_until_cycle(
                    min(target_h, self.host.g.cycles + CHUNK_CYCLES))

    def tap(self, who, key, hold=2, rel=2):
        who.g.set_keys(KEYS[key] if isinstance(key, str) else key)
        self.run_both(hold)
        who.g.set_keys(0)
        self.run_both(rel)

    def wait(self, pred, max_pairs=120):
        for i in range(max_pairs):
            if pred():
                return i
            self.run_both(1)
        return max_pairs if pred() else None

    def htxt(self):
        return self.host.screen_text()

    def ctxt(self):
        return self.client.screen_text()

    def check_no_errors(self):
        for name, txt in (('host', self.htxt()), ('client', self.ctxt())):
            for bad in ('Error :(', 'failed :(', 'Connect failed',
                        'Accept failed', 'Send failed', 'Search failed'):
                check(bad not in txt, '%s screen has %r:\n%s' % (name, bad, txt))

    def stats_summary(self):
        return 'H %r IR=%r | C %r IR=%r' % (
            self.n1.stats(), self.n1.ir_stats(),
            self.n2.stats(), self.n2.ir_stats())

    def boot_to_menu(self):
        self.tap(self.host, 'A')
        self.tap(self.client, 'A')
        check(self.wait(lambda: 'L = Serve' in self.htxt() and
                                  'L = Serve' in self.ctxt(), 40) is not None,
              'consoles did not reach menu:\nH:\n%s\nC:\n%s' %
              (self.htxt(), self.ctxt()))

    def connect(self):
        self.tap(self.host, 'L')
        check(self.wait(lambda: 'Listening...' in self.htxt(), 30) is not None,
              'host did not enter Listening:\n%s' % self.htxt())
        self.tap(self.client, 'R')
        check(self.wait(lambda: 'Press START to connect' in self.ctxt(), 140) is not None,
              'client search did not finish:\n%s\nH:\n%s\n%s' %
              (self.ctxt(), self.htxt(), self.stats_summary()))
        ctxt = self.ctxt()
        for needle in ('[1 online]', 'gameID: 32767',
                       'game: LinkWireless', 'user: Demo'):
            check(needle in ctxt, 'client server list missing %r:\n%s\n%s' %
                  (needle, ctxt, self.stats_summary()))
        self.tap(self.client, 'START', hold=1, rel=1)
        ok = self.wait(lambda: 'Player #0 (2 total)' in self.htxt() and
                               'Player #1 (2 total)' in self.ctxt(), 60)
        check(ok is not None, 'connection did not complete:\nH:\n%s\nC:\n%s\n%s' %
              (self.htxt(), self.ctxt(), self.stats_summary()))
        self.wait(lambda: 'P1:' in self.htxt(), 30)
        self.check_no_errors()


def test_linkwireless_ir():
    p = IrWirelessPair()
    p.boot_to_menu()
    p.connect()

    check('p0: 1' in p.htxt() and 'p1: 11' in p.htxt(),
          'host initial counters wrong:\n%s' % p.htxt())
    check('p0: 1' in p.ctxt() and 'p1: 11' in p.ctxt(),
          'client initial counters wrong:\n%s' % p.ctxt())

    # Client -> host
    p.tap(p.client, 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p1: 12' in p.htxt(), 60) is not None,
          'host did not receive client 12:\n%s\n%s' % (p.htxt(), p.stats_summary()))
    # Host -> client
    p.tap(p.host, 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p0: 2' in p.ctxt(), 60) is not None,
          'client did not receive host 2:\n%s\n%s' % (p.ctxt(), p.stats_summary()))
    # Client -> host again
    p.tap(p.client, 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p1: 13' in p.htxt(), 60) is not None,
          'host did not receive client 13:\n%s\n%s' % (p.htxt(), p.stats_summary()))
    for name, txt in (('host', p.htxt()), ('client', p.ctxt())):
        check('p0: 2' in txt and 'p1: 13' in txt,
              '%s counters not synchronized:\n%s' % (name, txt))

    ok = p.wait(lambda: '_buffer: 0 (0i, 0f)' in p.htxt() and
                         '_buffer: 0 (0i, 0f)' in p.ctxt() and
                         '_lastAckFromC1: 1' in p.htxt() and
                         '_lastPkgIdFromC1: 2' in p.htxt() and
                         '_lastAckFromSrv: 2' in p.ctxt() and
                         '_lastPkgIdFromSrv: 1' in p.ctxt(), 60)
    check(ok is not None, 'ACK/bookkeeping did not settle:\nH:\n%s\nC:\n%s\n%s' %
          (p.htxt(), p.ctxt(), p.stats_summary()))

    p.run_both(20)
    p.check_no_errors()
    for name, node in (('host', p.n1), ('client', p.n2)):
        st = node.stats()
        ir = node.ir_stats()
        check(st['dropped'] == 0, '%s LinkRfu dropped packets: %r' % (name, st))
        check(st['send_err'] == 0, '%s LinkRfu send errors: %r' % (name, st))
        check(ir['tx_frames'] > 0 and ir['rx_delivered'] > 0,
              '%s IR transport inactive: %r' % (name, ir))
        check(ir['i2c_errors'] == 0 and ir['tx_dropped'] == 0,
              '%s IR transport errors: %r' % (name, ir))
    return p


TESTS = [('linkwireless_ir', test_linkwireless_ir)]


def main(argv):
    verbose = '-v' in argv
    failures = 0
    ran = 0
    for name, fn in TESTS:
        ran += 1
        t0 = time.time()
        try:
            p = fn()
            print('PASS %-24s (%.2fs)\n  %s' %
                  (name, time.time() - t0, p.stats_summary()))
        except Exception as e:
            failures += 1
            print('FAIL %-24s (%.2fs): %s' % (name, time.time() - t0, e))
            if verbose:
                traceback.print_exc()
    print('%d/%d passed' % (ran - failures, ran))
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
