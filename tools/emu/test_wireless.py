#!/usr/bin/env python3
"""Automated two-console wireless scenarios on the virtual GBA harness.

Console 1 (host) and console 2 (client) each run LinkRawWireless_demo.gba
with the RFU shim; their KEYCNT link channels talk to the real ARM11 C state
machines (link_channel.c + link_rfu.c compiled into liboaf_link.so via
ctypes) connected by a virtual RF medium (virtual_link.py).

Covers: broadcast/discovery (0x16/0x19/0x1C/0x1D/0x1E), connect
(0x1F/0x20/0x21 + host 0x1A), data host->client (0x24 + client 0x27 Wait +
0x26 ReceiveData), data client->host (0x24 + host 0x27 Wait + 0x26), async
0x25 with a connected peer, and the link/relay statistics.

Usage (WSL): python3 tools/emu/test_wireless.py [-v]
"""

import os
import sys
import time
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from demo_driver import (
    DemoSession, CMD_BROADCAST, CMD_START_HOST, CMD_POLL_CONNECTIONS,
    CMD_BCRD_START, CMD_BCRD_POLL, CMD_BCRD_END, CMD_CONNECT,
    CMD_IS_CONNECTED, CMD_FINISH_CONNECTION, CMD_SEND_DATA,
    CMD_SEND_DATA_AND_WAIT, CMD_RECEIVE_DATA, CMD_WAIT, CMD_END_HOST,
    CMD_HELLO, CMD_SYSTEM_STATUS,
)
from virtual_link import VirtualMedium, VirtualLinkNode


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


class WirelessPair:
    def __init__(self, host_id=1, client_id=2):
        self.medium = VirtualMedium()
        self.n1 = VirtualLinkNode(host_id, self.medium)
        self.n2 = VirtualLinkNode(client_id, self.medium)
        self.host = DemoSession(link=self.n1)
        self.client = DemoSession(link=self.n2)

    # -------------------------------------------------------------- helpers
    def reset(self):
        self.host.reset_adapter()
        self.client.reset_adapter()
        self.host.toggle_verbose()
        self.client.toggle_verbose()

    def host_configure_broadcast(self, game_id="0x7FFF", game_name=None,
                                 user_name=None):
        """0x16 Broadcast with the default choices (gameId 0x7FFF,
        game 'LinkConnection', user 'Demo')."""
        self.host.run_command(CMD_BROADCAST, settle_frames=2)
        self.host.press('A')  # GameID? -> 0x7FFF
        self.host.g.run_frames(2)
        self.host.press('A')  # Game name? -> LinkConnection
        self.host.g.run_frames(2)
        self.host.press('A')  # User name? -> Demo
        self.host.g.run_frames(4)

    def host_start(self, run_frames=40):
        self.host.run_command(CMD_START_HOST, settle_frames=4)
        self.host.g.run_frames(run_frames)  # let rfu_frame_update broadcast

    def client_scan(self):
        s = self.client
        s.run_command(CMD_BCRD_START, settle_frames=4)
        s.run_command(CMD_BCRD_POLL, settle_frames=6)

    def client_scan_end(self):
        self.client.run_command(CMD_BCRD_END, settle_frames=4)

    def client_connect_first(self):
        s = self.client
        s.run_command(CMD_CONNECT, settle_frames=2)
        s.press('A')  # selectServerId: <first>
        s.g.run_frames(4)

    def host_poll(self):
        self.host.run_command(CMD_POLL_CONNECTIONS, settle_frames=6)

    def client_finish_connection(self):
        s = self.client
        s.run_command(CMD_IS_CONNECTED, settle_frames=4)
        s.run_command(CMD_FINISH_CONNECTION, settle_frames=4)

    def connect(self):
        """Full host+client connect flow (assumes reset() already called)."""
        self.host_configure_broadcast()
        self.host_start()
        self.client_scan()
        self.client_scan_end()
        self.client_connect_first()
        self.host_poll()
        self.client_finish_connection()
        self.host_poll()

    def send_data(self, session, byte_count, include_data=False, words=None,
                  settle=6):
        session.run_command(CMD_SEND_DATA, settle_frames=2)
        session.dialog_select(byte_count, settle_frames=2)
        if include_data:
            session.dialog_select(0, settle_frames=2)  # yes
            nwords = (byte_count + 3) // 4
            for w in (words or [0] * nwords)[:nwords]:
                session.dialog_select_u32(w)
        else:
            session.dialog_select(1, settle_frames=2)  # no
        session.g.run_frames(settle)


# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
def test_broadcast_discovery():
    p = WirelessPair()
    p.reset()
    p.host_configure_broadcast()
    txt = p.host.screen_text()
    check('sending command 0x99660616' in txt, 'host broadcast command missing')
    check('NOW CALL 0x19!' in txt, 'host broadcast did not succeed')
    p.host_start()
    check('state = SERVING' in p.host.screen_text(), 'host not SERVING')
    check(p.medium.tx_broadcast >= 1, 'no broadcast packet sent over medium')
    check(p.n2.stats()['recv'] >= 1, 'client ARM11 did not receive broadcast')

    p.client_scan()
    txt = p.client.screen_text()
    check('state = SEARCHING' in txt, 'client not SEARCHING during scan')
    check('< [room0.gameId] 7FFF' in txt, 'room0 gameId missing/wrong')
    check('< [room0.game] LinkConnection' in txt, 'room0 game name missing')
    check('< [room0.user] Demo' in txt, 'room0 user name missing')
    check('NOW CALL 0x1E!' in txt, 'client did not see any room')
    p.client_scan_end()
    txt = p.client.screen_text()
    check('NOW CALL 0x1F!' in txt, 'BroadcastReadEnd failed')
    return p


def test_connect():
    p = WirelessPair()
    p.reset()
    p.connect()
    htxt = p.host.screen_text()
    ctxt = p.client.screen_text()
    check('state = SERVING           p0/2' in htxt, 'host state not SERVING p0/2')
    check('now: 2 players' in htxt, 'host did not report 2 players')
    check('< [client0] ' in htxt, 'host PollConnections did not list client0')
    check('state = CONNECTED         p1' in ctxt, 'client not CONNECTED p1')
    check('< [slot] 0' in ctxt, 'client slot not 0')
    check('< success :)' in ctxt, 'client connection command failed')
    st1, st2 = p.n1.stats(), p.n2.stats()
    check(st1['send_err'] == 0 and st2['send_err'] == 0,
          'link send errors: %r %r' % (st1, st2))
    check(st1['dropped'] == 0 and st2['dropped'] == 0,
          'link packet drops: %r %r' % (st1, st2))
    return p


def test_data_host_to_client():
    p = WirelessPair()
    p.reset()
    p.connect()
    p.send_data(p.host, 10, include_data=True, words=[1, 2, 3])
    htxt = p.host.screen_text()
    check('sending param1: 0x00000001' in htxt, 'host SendData param1 missing')
    check('sending param3: 0x00000003' in htxt, 'host SendData param3 missing')
    check('< success :)' in htxt, 'host SendData failed')

    # Client: Wait (0x27) -> adapter event 28, then ReceiveData (0x26).
    p.client.run_command(CMD_WAIT, settle_frames=40)
    ctxt = p.client.screen_text()
    check('setting SPI to SLAVE' in ctxt, 'client Wait did not invert clock')
    check('< [notif] 28' in ctxt, 'client Wait did not get DATA event (28)')
    check('< success :)' in ctxt, 'client Wait failed')
    p.client.run_command(CMD_RECEIVE_DATA, settle_frames=6)
    ctxt = p.client.screen_text()
    check('< [bytesH] 10' in ctxt, 'client ReceiveData byte count missing')
    check('< [data0] 00000001' in ctxt, 'client data0 mismatch')
    check('< [data1] 00000002' in ctxt, 'client data1 mismatch')
    check('< [data2] 00000003' in ctxt, 'client data2 mismatch')
    check('< success :)' in ctxt, 'client ReceiveData failed')
    return p


def test_data_client_to_host():
    p = WirelessPair()
    p.reset()
    p.connect()
    p.send_data(p.client, 4, include_data=True, words=[0xA1])
    ctxt = p.client.screen_text()
    check('using header 00000400' in ctxt, 'client SendData header missing')
    check('sending param1: 0x000000A1' in ctxt, 'client SendData param missing')
    check('< success :)' in ctxt, 'client SendData failed')

    # Host Wait (0x27) sees queued client data, then ReceiveData (0x26).
    p.host.run_command(CMD_WAIT, settle_frames=40)
    htxt = p.host.screen_text()
    check('< [notif] 28' in htxt, 'host Wait did not get DATA event (28)')
    check('< success :)' in htxt, 'host Wait failed')
    p.host.run_command(CMD_RECEIVE_DATA, settle_frames=6)
    htxt = p.host.screen_text()
    check('< [bytesH] 0' in htxt, 'host ReceiveData broadcast bytes not 0')
    check('< [bytesC0] 4' in htxt, 'host ReceiveData client0 bytes not 4')
    check('< [data0] 000000A1' in htxt, 'host ReceiveData data0 mismatch')
    check('< success :)' in htxt, 'host ReceiveData failed')
    return p


def test_async_025_with_peer():
    p = WirelessPair()
    p.reset()
    p.connect()
    # Host async SendDataAndWait while a client is connected: adapter sends
    # the data to the client and completes with the DATA event/notification.
    p.host.send_data_and_wait_async(byte_count=10, include_data=True,
                                    words=[0x11, 0x22, 0x33], settle_frames=30)
    htxt = p.host.screen_text()
    check('setting SPI to SLAVE' in htxt, 'async 0x25 did not switch to SLAVE')
    check('< [notif] 28' in htxt, 'async 0x25 [notif] 28 missing')
    check('< success :)' in htxt, 'async 0x25 failed')
    # Client receives the 10 bytes sent by the async command.
    p.client.run_command(CMD_RECEIVE_DATA, settle_frames=6)
    ctxt = p.client.screen_text()
    check('< [bytesH] 10' in ctxt, 'client did not receive async data count')
    check('< [data0] 00000011' in ctxt, 'client async data0 mismatch')
    check('< [data1] 00000022' in ctxt, 'client async data1 mismatch')
    check('< [data2] 00000033' in ctxt, 'client async data2 mismatch')
    # Both consoles still work with sync commands.
    p.host.run_command(CMD_SYSTEM_STATUS, settle_frames=4)
    check('< success :)' in p.host.screen_text(), 'host sync after wireless failed')
    p.client.run_command(CMD_HELLO, settle_frames=4)
    check('< success :)' in p.client.screen_text(), 'client sync after wireless failed')
    return p


TESTS = [
    ('broadcast_discovery', test_broadcast_discovery),
    ('connect', test_connect),
    ('data_host_to_client', test_data_host_to_client),
    ('data_client_to_host', test_data_client_to_host),
    ('async_025_with_peer', test_async_025_with_peer),
]


def main(argv):
    verbose = '-v' in argv
    failures = 0
    ran = 0
    for name, fn in TESTS:
        t0 = time.time()
        ran += 1
        try:
            fn()
            print('PASS %-24s (%.2fs)' % (name, time.time() - t0))
        except Exception as e:
            failures += 1
            print('FAIL %-24s (%.2fs): %s' % (name, time.time() - t0, e))
            if verbose:
                traceback.print_exc()
    print('%d/%d passed' % (ran - failures, ran))
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
