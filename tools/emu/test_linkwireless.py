#!/usr/bin/env python3
"""Automated two-console test of LinkWireless_demo.gba (the high-level library
demo) on the virtual GBA harness.

Both consoles run the real ROM with the RFU shim installed; their KEYCNT link
channels talk to the real ARM11 C state machines (liboaf_link.so) connected by
a virtual RF medium. The test asserts:
  - both consoles boot the demo and activate the adapter;
  - host serves (L) and client searches (R), discovering the host broadcast;
  - START on the client connects both consoles (Player #0 / Player #1, 2 total);
  - messages sent with A update the counters on both consoles (client->host,
    host->client, client->host), with ACKs and no packet loss;
  - no protocol errors/timeouts and no transport drops/send errors.

Usage (WSL): python3 tools/emu/test_linkwireless.py [-v]
"""

import os
import sys
import time
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from demo_driver import DemoSession, KEYS
from virtual_link import VirtualMedium, VirtualLinkNode

LINKWIRELESS_ROM = '/mnt/c/Users/santa/references/roms/LinkWireless_demo.gba'


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


class LinkWirelessPair:
    def __init__(self, medium=None):
        self.medium = medium if medium is not None else VirtualMedium()
        self.n1 = VirtualLinkNode(1, self.medium)
        self.n2 = VirtualLinkNode(2, self.medium)
        self.host = DemoSession(rom_path=LINKWIRELESS_ROM, link=self.n1)
        self.client = DemoSession(rom_path=LINKWIRELESS_ROM, link=self.n2)

    # ------------------------------------------------------------- execution
    def run_both(self, frames=1):
        """Run both consoles in lockstep, one frame each (like two real GBAs
        running concurrently; prevents artificial timeouts/queue buildup)."""
        for _ in range(frames):
            self.client.g.run_frames(1)
            self.host.g.run_frames(1)

    def tap(self, who, key, hold=2, rel=2):
        """Press `key` on one console while both advance in lockstep."""
        who.g.set_keys(KEYS[key] if isinstance(key, str) else key)
        self.run_both(hold)
        who.g.set_keys(0)
        self.run_both(rel)

    def wait(self, pred, max_pairs=120):
        """Advance lockstep until pred() is true. Returns pairs waited, or
        None on timeout."""
        for i in range(max_pairs):
            if pred():
                return i
            self.run_both(1)
        return max_pairs if pred() else None

    # --------------------------------------------------------------- screens
    def htxt(self):
        return self.host.screen_text()

    def ctxt(self):
        return self.client.screen_text()

    def check_no_errors(self):
        for name, txt in (('host', self.htxt()), ('client', self.ctxt())):
            for bad in ('Error :(', 'failed :(', 'Connect failed',
                        'Accept failed', 'Send failed', 'Search failed'):
                check(bad not in txt, '%s screen has %r:\n%s' % (name, bad, txt))

    # ---------------------------------------------------------------- flow
    def boot_to_menu(self):
        self.tap(self.host, 'A')
        self.tap(self.client, 'A')
        check(self.wait(lambda: 'L = Serve' in self.htxt() and
                                  'L = Serve' in self.ctxt(), 40) is not None,
              'consoles did not reach the demo menu:\nH:\n%s\nC:\n%s' %
              (self.htxt(), self.ctxt()))
        check('-> forwarding: ON' in self.htxt(), 'host menu settings missing')

    def serve_and_search(self):
        # Host: L = Serve
        self.tap(self.host, 'L')
        check(self.wait(lambda: 'Listening...' in self.htxt(), 20) is not None,
              'host did not enter Listening:\n%s' % self.htxt())
        # Client: R = Connect (search for ~60 frames)
        self.tap(self.client, 'R')
        check(self.wait(lambda: 'Press START to connect' in self.ctxt(), 120) is not None,
              'client search did not finish:\n%s' % self.ctxt())
        ctxt = self.ctxt()
        for needle in ('[1 online]', 'gameID: 32767',
                       'game: LinkWireless', 'user: Demo'):
            check(needle in ctxt, 'client server list missing %r:\n%s' % (needle, ctxt))
        check('Listening...' in self.htxt(), 'host left Listening during search')

    def connect(self):
        # Client: START = connect to first server
        self.tap(self.client, 'START', hold=1, rel=1)
        ok = self.wait(lambda: 'Player #0 (2 total)' in self.htxt() and
                               'Player #1 (2 total)' in self.ctxt(), 40)
        check(ok is not None, 'connection did not complete:\nH:\n%s\nC:\n%s' %
              (self.htxt(), self.ctxt()))
        # Let the first packet exchange settle and signal level be reported.
        self.wait(lambda: 'P1:' in self.htxt(), 20)
        self.check_no_errors()

    def full_connect(self):
        self.boot_to_menu()
        self.serve_and_search()
        self.connect()

    def check_stats(self):
        st1, st2 = self.n1.stats(), self.n2.stats()
        check(st1['send_err'] == 0 and st2['send_err'] == 0,
              'transport send errors: host=%r client=%r' % (st1, st2))
        check(st1['dropped'] == 0 and st2['dropped'] == 0,
              'transport drops: host=%r client=%r' % (st1, st2))
        check(self.medium.tx_missed == 0,
              'medium missed unicast packets: %d' % self.medium.tx_missed)
        check(self.medium.tx_unicast > 0 and self.medium.tx_broadcast > 0,
              'expected unicast+broadcast traffic, got %d/%d' %
              (self.medium.tx_unicast, self.medium.tx_broadcast))


# ---------------------------------------------------------------------------
# Test
# ---------------------------------------------------------------------------
def test_linkwireless_demo():
    p = LinkWirelessPair()
    p.full_connect()

    htxt, ctxt = p.htxt(), p.ctxt()
    for needle in ('Player #0 (2 total)', 'p0: 1', 'p1: 11', 'P1:'):
        check(needle in htxt, 'host initial screen missing %r:\n%s' % (needle, htxt))
    for needle in ('Player #1 (2 total)', 'p0: 1', 'p1: 11'):
        check(needle in ctxt, 'client initial screen missing %r:\n%s' % (needle, ctxt))
    p.check_stats()

    # Client sends: p1 11 -> 12, host receives it.
    p.tap(p.client, 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p1: 12' in p.htxt(), 40) is not None,
          'host did not receive client counter 12:\nH:\n%s\nC:\n%s' %
          (p.htxt(), p.ctxt()))
    check('p1: 12' in p.ctxt() and 'p0: 1' in p.htxt() and 'p0: 1' in p.ctxt(),
          'unexpected counters after client send:\nH:\n%s\nC:\n%s' %
          (p.htxt(), p.ctxt()))

    # Host sends: p0 1 -> 2, client receives it.
    p.tap(p.host, 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p0: 2' in p.ctxt(), 40) is not None,
          'client did not receive host counter 2:\nH:\n%s\nC:\n%s' %
          (p.htxt(), p.ctxt()))
    check('p0: 2' in p.htxt() and 'p1: 12' in p.htxt() and 'p1: 12' in p.ctxt(),
          'unexpected counters after host send:\nH:\n%s\nC:\n%s' %
          (p.htxt(), p.ctxt()))

    # Client sends again: p1 12 -> 13, host receives it.
    p.tap(p.client, 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p1: 13' in p.htxt(), 40) is not None,
          'host did not receive client counter 13:\nH:\n%s\nC:\n%s' %
          (p.htxt(), p.ctxt()))
    for name, txt in (('host', p.htxt()), ('client', p.ctxt())):
        check('p0: 2' in txt and 'p1: 13' in txt,
              '%s counters not synchronized (p0=2, p1=13):\n%s' % (name, txt))

    # Wait until queued/retransmitted messages are acknowledged and displayed.
    ok = p.wait(lambda: '_buffer: 0 (0i, 0f)' in p.htxt() and
                         '_buffer: 0 (0i, 0f)' in p.ctxt() and
                         '_lastAckFromC1: 1' in p.htxt() and
                         '_lastPkgIdFromC1: 2' in p.htxt() and
                         '_lastAckFromSrv: 2' in p.ctxt() and
                         '_lastPkgIdFromSrv: 1' in p.ctxt(), 40)
    check(ok is not None, 'ACK/bookkeeping did not settle:\nH:\n%s\nC:\n%s' %
          (p.htxt(), p.ctxt()))

    # Stay connected a while longer: no timeouts or transport faults.
    p.run_both(30)
    p.check_no_errors()
    for name, txt in (('host', p.htxt()), ('client', p.ctxt())):
        check('Player #' in txt and 'p0: 2' in txt and 'p1: 13' in txt,
              '%s screen changed unexpectedly:\n%s' % (name, txt))
    p.check_stats()
    return p


class DropScriptMedium(VirtualMedium):
    """Direct medium that drops selected (sender node id, RFU1 packet type)
    frames once, simulating IR packet loss during the handshake."""

    def __init__(self, drops):
        super().__init__()
        self.drops = set(drops)

    def transmit(self, frm, to, data):
        if len(data) >= 8:
            ptype = int.from_bytes(data[4:8], 'big')
            key = (frm, ptype)
            if key in self.drops:
                self.drops.remove(key)
                return True  # lost on the air
        return super().transmit(frm, to, data)


def test_linkwireless_handshake_loss():
    # Drop the client's first CONNECT_REQ (ptype 1) and the host's first
    # CONNECT_ACK (ptype 2). The client must retransmit CONNECT_REQ and the
    # host must resend the same ACK for the duplicate request.
    medium = DropScriptMedium({(2, 1), (1, 2)})
    p = LinkWirelessPair(medium=medium)
    p.full_connect()
    check(not medium.drops, 'scripted drops not consumed: %r' % medium.drops)
    p.check_no_errors()
    for name, txt in (('host', p.htxt()), ('client', p.ctxt())):
        check('(2 total)' in txt, '%s not connected after loss:\n%s' % (name, txt))
    # Message exchange works after the recovered handshake.
    p.tap(p.client, 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p1: 12' in p.htxt(), 40) is not None,
          'client message lost after recovered handshake:\nH:\n%s\nC:\n%s' %
          (p.htxt(), p.ctxt()))
    p.run_both(30)
    p.check_no_errors()
    return p


TESTS = [
    ('linkwireless_demo', test_linkwireless_demo),
    ('linkwireless_handshake_loss', test_linkwireless_handshake_loss),
]


def main(argv):
    verbose = '-v' in argv
    flt = None
    if '-k' in argv:
        idx = argv.index('-k')
        if idx + 1 < len(argv):
            flt = argv[idx + 1]
    failures = 0
    ran = 0
    for name, fn in TESTS:
        if flt and flt not in name:
            continue
        ran += 1
        t0 = time.time()
        try:
            p = fn()
            print('PASS %-24s (%.2fs)  transport: host %r client %r' %
                  (name, time.time() - t0, p.n1.stats(), p.n2.stats()))
        except Exception as e:
            failures += 1
            print('FAIL %-24s (%.2fs): %s' % (name, time.time() - t0, e))
            if verbose:
                traceback.print_exc()
    print('%d/%d passed' % (ran - failures, ran))
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
