#!/usr/bin/env python3
"""End-to-end LinkWireless_demo over the W4 Wi-Fi transport stack.

Each virtual console runs the real portable Wi-Fi glue compiled for ARM11:
LinkRfu -> RfuTransport -> wifi_rfu.c (RX queue + station pump) -> rfu_udp.c
(envelope + peer map + broadcast fallback) -> stub WifiStation routed by a
virtual LAN broadcast domain (broadcast reaches all including the sender,
unicast by IP). The AR6014/station hardware layer is covered by the host
tests in tools/wifi (test_station.c, test_ar6014_boot.c, ...).

Usage (WSL): python3 tools/emu/test_wifi_wireless.py [-v]
"""

import os
import sys
import time
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from demo_driver import DemoSession
from virtual_link import VirtualWifiMedium, VirtualLinkNode
from test_udp_wireless import UdpWirelessCluster, check, LINKWIRELESS_ROM


class WifiWirelessCluster(UdpWirelessCluster):
    """Host + N clients on the same virtual LAN (W4 Wi-Fi transport mode)."""

    def __init__(self, clients=1):
        self.medium = VirtualWifiMedium()
        self.nodes = []
        self.sessions = []
        for i in range(1 + clients):
            node = VirtualLinkNode(i + 1, self.medium, transport='wifi')
            self.nodes.append(node)
            self.sessions.append(DemoSession(rom_path=LINKWIRELESS_ROM, link=node))
        self.host = self.sessions[0]
        self.clients = self.sessions[1:]

    def stats_summary(self):
        out = []
        for i, n in enumerate(self.nodes):
            out.append('N%d %r wifi=%r' % (i + 1, n.stats(), n.wifi_stats()))
        return ' | '.join(out)


def check_wifi_healthy(nodes):
    for i, node in enumerate(nodes):
        st = node.stats()
        w = node.wifi_stats()
        check(st['send_err'] == 0, 'node %d LinkRfu send errors: %r' % (i, st))
        check(w['tx_packets'] > 0 and w['rx_packets'] > 0,
              'node %d Wi-Fi transport inactive: %r' % (i, w))
        check(w['rx_delivered'] > 0, 'node %d delivered nothing: %r' % (i, w))
        check(w['tx_errors'] == 0 and w['rx_errors'] == 0,
              'node %d Wi-Fi transport errors: %r' % (i, w))
        check(w['rx_bad'] == 0, 'node %d malformed envelopes: %r' % (i, w))
        check(w['queue_drops'] == 0, 'node %d Wi-Fi RX queue overflow: %r' % (i, w))
        check(w['polls'] > 0 and w['sta_tx'] > 0, 'node %d station not pumped: %r' % (i, w))


def test_wifi_wireless_pair():
    p = WifiWirelessCluster(clients=1)
    p.full_connect(1)
    check('Player #0 (2 total)' in p.host.screen_text() and
          'Player #1 (2 total)' in p.clients[0].screen_text(),
          'not connected:\nH:\n%s\nC:\n%s' %
          (p.host.screen_text(), p.clients[0].screen_text()))

    p.tap(p.clients[0], 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p1: 12' in p.host.screen_text(), 60) is not None,
          'host did not receive client 12:\n%s\n%s' %
          (p.host.screen_text(), p.stats_summary()))
    p.tap(p.host, 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p0: 2' in p.clients[0].screen_text(), 60) is not None,
          'client did not receive host 2:\n%s\n%s' %
          (p.clients[0].screen_text(), p.stats_summary()))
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
    check_wifi_healthy(p.nodes)
    hw, cw = p.nodes[0].wifi_stats(), p.nodes[1].wifi_stats()
    check(hw['tx_broadcast'] > 0 and hw['tx_unicast'] > 0,
          'host did not use broadcast+unicast: %r' % hw)
    check(cw['tx_unicast'] > 0, 'client never used unicast: %r' % cw)
    check(hw['rx_own'] > 0, 'host did not discard own broadcast echo: %r' % hw)
    return p


def test_wifi_wireless_three_nodes():
    p = WifiWirelessCluster(clients=2)
    p.full_connect(2)
    check('Player #0 (3 total)' in p.host.screen_text(),
          'host not at 3 players:\n%s' % p.host.screen_text())
    for i, c in enumerate(p.clients):
        check('Player #%d (3 total)' % (i + 1) in c.screen_text(),
              'client %d not at 3 players:\n%s' % (i, c.screen_text()))

    p.tap(p.clients[1], 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p2: 22' in p.host.screen_text(), 80) is not None,
          'host did not receive client2 22:\n%s\n%s' %
          (p.host.screen_text(), p.stats_summary()))
    p.tap(p.clients[0], 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p1: 12' in p.host.screen_text(), 80) is not None,
          'host did not receive client1 12:\n%s\n%s' %
          (p.host.screen_text(), p.stats_summary()))
    p.tap(p.host, 'A', hold=1, rel=2)
    check(p.wait(lambda: 'p0: 2' in p.clients[0].screen_text() and
                          'p0: 2' in p.clients[1].screen_text(), 80) is not None,
          'clients did not receive host 2:\nH:\n%s\nC1:\n%s\nC2:\n%s\n%s' %
          (p.host.screen_text(), p.clients[0].screen_text(),
           p.clients[1].screen_text(), p.stats_summary()))
    p.run_both(30)
    p.check_no_errors()
    check_wifi_healthy(p.nodes)
    return p


TESTS = [
    ('wifi_wireless_pair', test_wifi_wireless_pair),
    ('wifi_wireless_three_nodes', test_wifi_wireless_three_nodes),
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
