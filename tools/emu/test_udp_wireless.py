#!/usr/bin/env python3
"""End-to-end LinkWireless_demo over the portable RFU/UDP transport (rfu_udp.c).

Both virtual consoles run the real firmware transport layer (rfu_udp.c:
datagram envelope, node-id/address peer table, broadcast fallback to unknown
peers, unicast after learning) over an in-process datagram medium that models
a LAN broadcast domain (broadcast reaches every station including the sender,
which discards its own echo).

Usage (WSL): python3 tools/emu/test_udp_wireless.py [-v]
"""

import os
import sys
import time
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from demo_driver import DemoSession, KEYS
from virtual_link import VirtualUdpMedium, VirtualLinkNode

LINKWIRELESS_ROM = '/mnt/c/Users/santa/references/roms/LinkWireless_demo.gba'


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


class UdpWirelessCluster:
    """Host + N clients on the same virtual LAN (UDP transport)."""

    def __init__(self, clients=1):
        self.medium = VirtualUdpMedium()
        self.nodes = []
        self.sessions = []
        for i in range(1 + clients):
            node = VirtualLinkNode(i + 1, self.medium, transport='udp')
            self.nodes.append(node)
            self.sessions.append(DemoSession(rom_path=LINKWIRELESS_ROM, link=node))
        self.host = self.sessions[0]
        self.clients = self.sessions[1:]

    def run_both(self, frames=1):
        for _ in range(frames):
            # Clients first, like two independent GBAs; order does not matter
            # for the in-process datagram queues.
            for s in self.clients:
                s.g.run_frames(1)
            self.host.g.run_frames(1)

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

    def tap_all(self, key, hold=2, rel=2):
        for s in self.sessions:
            s.g.set_keys(KEYS[key] if isinstance(key, str) else key)
        self.run_both(hold)
        for s in self.sessions:
            s.g.set_keys(0)
        self.run_both(rel)

    def check_no_errors(self):
        for i, s in enumerate(self.sessions):
            txt = s.screen_text()
            for bad in ('Error :(', 'failed :(', 'Connect failed',
                        'Accept failed', 'Send failed', 'Search failed'):
                check(bad not in txt, 'session %d screen has %r:\n%s' % (i, bad, txt))

    def stats_summary(self):
        out = []
        for i, n in enumerate(self.nodes):
            out.append('N%d %r udp=%r' % (i + 1, n.stats(), n.udp_stats()))
        return ' | '.join(out)

    def boot_to_menu(self):
        self.tap_all('A')
        check(self.wait(lambda: all('L = Serve' in s.screen_text() for s in self.sessions), 40) is not None,
              'consoles did not reach the menu:\n' + '\n---\n'.join(s.screen_text() for s in self.sessions))

    def connect_client(self, idx):
        """Client idx (0-based) searches and connects to the host."""
        c = self.clients[idx]
        self.tap(c, 'R')
        check(self.wait(lambda: 'Press START to connect' in c.screen_text(), 140) is not None,
              'client %d search did not finish:\n%s\n%s' %
              (idx, c.screen_text(), self.stats_summary()))
        if idx == 0:
            for needle in ('[1 online]', 'gameID: 32767',
                           'game: LinkWireless', 'user: Demo'):
                check(needle in c.screen_text(),
                      'client server list missing %r:\n%s' % (needle, c.screen_text()))
        self.tap(c, 'START', hold=1, rel=1)
        total = idx + 2
        pid = idx + 1
        ok = self.wait(lambda: ('Player #0 (%d total)' % total) in self.host.screen_text() and
                               ('Player #%d (%d total)' % (pid, total)) in c.screen_text(), 80)
        check(ok is not None, 'client %d connection did not complete:\nH:\n%s\nC:\n%s\n%s' %
              (idx, self.host.screen_text(), c.screen_text(), self.stats_summary()))

    def full_connect(self, clients=1):
        self.boot_to_menu()
        self.tap(self.host, 'L')
        check(self.wait(lambda: 'Listening...' in self.host.screen_text(), 30) is not None,
              'host did not enter Listening:\n%s' % self.host.screen_text())
        for idx in range(clients):
            self.connect_client(idx)
        self.wait(lambda: 'P1:' in self.host.screen_text(), 30)
        self.check_no_errors()


def check_udp_healthy(nodes):
    for i, node in enumerate(nodes):
        st = node.stats()
        u = node.udp_stats()
        check(st['send_err'] == 0, 'node %d LinkRfu send errors: %r' % (i, st))
        check(u['tx_packets'] > 0 and u['rx_packets'] > 0,
              'node %d UDP transport inactive: %r' % (i, u))
        check(u['rx_delivered'] > 0, 'node %d delivered nothing: %r' % (i, u))
        check(u['tx_errors'] == 0 and u['rx_errors'] == 0,
              'node %d UDP transport errors: %r' % (i, u))
        check(u['rx_bad_magic'] == 0 and u['rx_bad_version'] == 0 and
              u['rx_bad_length'] == 0,
              'node %d malformed UDP frames: %r' % (i, u))
        check(u['rx_queue_drops'] == 0, 'node %d datagram queue overflow: %r' % (i, u))


def test_udp_wireless_pair():
    p = UdpWirelessCluster(clients=1)
    p.full_connect(1)
    check('Player #0 (2 total)' in p.host.screen_text() and
          'Player #1 (2 total)' in p.clients[0].screen_text(),
          'not connected:\nH:\n%s\nC:\n%s' %
          (p.host.screen_text(), p.clients[0].screen_text()))

    # Client -> host
    p.tap(p.clients[0], 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p1: 12' in p.host.screen_text(), 60) is not None,
          'host did not receive client 12:\n%s\n%s' %
          (p.host.screen_text(), p.stats_summary()))
    # Host -> client
    p.tap(p.host, 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p0: 2' in p.clients[0].screen_text(), 60) is not None,
          'client did not receive host 2:\n%s\n%s' %
          (p.clients[0].screen_text(), p.stats_summary()))
    # Client -> host again
    p.tap(p.clients[0], 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p1: 13' in p.host.screen_text(), 60) is not None,
          'host did not receive client 13:\n%s\n%s' %
          (p.host.screen_text(), p.stats_summary()))
    for name, sess in (('host', p.host), ('client', p.clients[0])):
        txt = sess.screen_text()
        check('p0: 2' in txt and 'p1: 13' in txt,
              '%s counters not synchronized:\n%s' % (name, txt))

    ok = p.wait(lambda: '_buffer: 0 (0i, 0f)' in p.host.screen_text() and
                         '_buffer: 0 (0i, 0f)' in p.clients[0].screen_text() and
                         '_lastAckFromC1: 1' in p.host.screen_text() and
                         '_lastPkgIdFromC1: 2' in p.host.screen_text() and
                         '_lastAckFromSrv: 2' in p.clients[0].screen_text() and
                         '_lastPkgIdFromSrv: 1' in p.clients[0].screen_text(), 60)
    check(ok is not None, 'ACK/bookkeeping did not settle:\nH:\n%s\nC:\n%s\n%s' %
          (p.host.screen_text(), p.clients[0].screen_text(), p.stats_summary()))

    p.run_both(30)
    p.check_no_errors()
    check_udp_healthy(p.nodes)
    hu, cu = p.nodes[0].udp_stats(), p.nodes[1].udp_stats()
    check(hu['tx_broadcast'] > 0, 'host never broadcast: %r' % hu)
    check(hu['tx_unicast'] > 0, 'host never used unicast: %r' % hu)
    check(cu['tx_unicast'] > 0, 'client never used unicast: %r' % cu)
    check(hu['rx_own'] > 0, 'host did not observe/discard own broadcast echo: %r' % hu)
    return p


def test_udp_wireless_three_nodes():
    # Host + two clients on the same LAN: exercises multi-peer address learning
    # and broadcast/unicast routing with more than two nodes.
    p = UdpWirelessCluster(clients=2)
    p.full_connect(2)
    check('Player #0 (3 total)' in p.host.screen_text(),
          'host not at 3 players:\n%s' % p.host.screen_text())
    for i, c in enumerate(p.clients):
        check('Player #%d (3 total)' % (i + 1) in c.screen_text(),
              'client %d not at 3 players:\n%s' % (i, c.screen_text()))

    # Client 2 sends: host receives p2: 22.
    p.tap(p.clients[1], 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p2: 22' in p.host.screen_text(), 80) is not None,
          'host did not receive client2 22:\n%s\n%s' %
          (p.host.screen_text(), p.stats_summary()))
    # Client 1 sends: host receives p1: 12.
    p.tap(p.clients[0], 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p1: 12' in p.host.screen_text(), 80) is not None,
          'host did not receive client1 12:\n%s\n%s' %
          (p.host.screen_text(), p.stats_summary()))
    # Host sends: both clients should receive p0: 2 (forwarding/broadcast).
    p.tap(p.host, 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p0: 2' in p.clients[0].screen_text() and
                          'p0: 2' in p.clients[1].screen_text(), 80) is not None,
          'clients did not receive host 2:\nH:\n%s\nC1:\n%s\nC2:\n%s\n%s' %
          (p.host.screen_text(), p.clients[0].screen_text(),
           p.clients[1].screen_text(), p.stats_summary()))
    p.run_both(30)
    p.check_no_errors()
    check_udp_healthy(p.nodes)
    return p


TESTS = [
    ('udp_wireless_pair', test_udp_wireless_pair),
    ('udp_wireless_three_nodes', test_udp_wireless_three_nodes),
]


def main(argv):
    verbose = '-v' in argv
    failures = 0
    ran = 0
    for name, fn in TESTS:
        ran += 1
        t0 = time.time()
        try:
            p = fn()
            print('PASS %-26s (%.2fs)\n  %s' % (name, time.time() - t0, p.stats_summary()))
        except Exception as e:
            failures += 1
            print('FAIL %-26s (%.2fs): %s' % (name, time.time() - t0, e))
            if verbose:
                traceback.print_exc()
    print('%d/%d passed' % (ran - failures, ran))
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
