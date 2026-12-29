#!/usr/bin/env python3
"""End-to-end test of the shim diagnostic snapshot path (irDebugLog=true):

  ARM11 LINK_CMD_INFO advertises LINK_INFO_FLAG_SHIM_DIAG
    -> ARM7 shim enables periodic LINK_CMD_SHIM_DIAG pushes (trap context)
    -> ARM11 LinkChannel stores the ShimDiag snapshot
    -> OAF_linkGetDiag/writeIrDebugLog can read it.

Asserts that the host (flag enabled) receives valid snapshots with live trap /
RFU / network state, that seq advances as the demo runs, and that the client
without the flag never sends snapshots.

Usage (WSL): python3 tools/emu/test_shim_diag.py [-v]
"""

import os
import sys
import time
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from test_linkwireless import LinkWirelessPair

SHIM_DIAG_MAGIC = 0x47414944  # "DIAG" little endian
SHIM_DIAG_NET_READY = 1 << 0
SHIM_DIAG_NET_DIAG_ENABLED = 1 << 1
LINK_INFO_FLAG_SHIM_DIAG = 1 << 0


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def test_shim_diag():
    p = LinkWirelessPair()
    # Host advertises the diagnostic flag (as the firmware does with
    # irDebugLog=true); the client does not.
    p.n1.set_info_flags(LINK_INFO_FLAG_SHIM_DIAG)
    p.full_connect()

    d1 = p.n1.diag()
    check(d1['valid'] == 1, 'host shim diag never received: %r' % d1)
    check(d1['magic'] == SHIM_DIAG_MAGIC, 'bad diag magic: %08X' % d1['magic'])
    check(d1['seq'] >= 1 and d1['trapCount'] > 0,
          'diag counters not live: %r' % d1)
    check(d1['lastTrapLr'] != 0, 'last trap LR missing: %r' % d1)
    check((d1['netFlags'] & SHIM_DIAG_NET_READY) != 0 and
          (d1['netFlags'] & SHIM_DIAG_NET_DIAG_ENABLED) != 0,
          'shim did not see ready+diag flag: %r' % d1)
    check(d1['netLinkSeq'] > 0 and d1['netSent'] > 0,
          'network counters missing: %r' % d1)
    check(d1['siocnt'] != 0 or d1['siodata32'] != 0,
          'SIO state missing: %r' % d1)

    # The client never got the flag, so it must not send snapshots.
    d2 = p.n2.diag()
    check(d2['valid'] == 0, 'client sent diag without flag: %r' % d2)

    seq_before = d1['seq']
    p.run_both(60)
    d1b = p.n1.diag()
    check(d1b['valid'] == 1 and d1b['seq'] > seq_before,
          'diag seq did not advance (%d -> %d)' % (seq_before, d1b['seq']))
    check(d1b['diagSent'] == d1b['seq'],
          'diagSent mismatch: %r' % d1b)

    # Handshake diagnostics on the host: request received, ACK sent, signal
    # level reporting the client slot, host transfers and client heartbeats.
    def ev_types(d):
        out = []
        for w in d['rfuEvPack']:
            out.append((w & 0xffff) >> 12)
            out.append(((w >> 16) & 0xffff) >> 12)
        return out

    check((d1b['rfuHostClient0NetDevid'] & 0xffff) != 0,
          'host client slot devid missing: %08X' % d1b['rfuHostClient0NetDevid'])
    check((d1b['rfuCntA'] & 0xffff) >= 1, 'connectReqRx missing: %08X' % d1b['rfuCntA'])
    check((d1b['rfuCntB'] >> 16) >= 1, 'connectAckTx missing: %08X' % d1b['rfuCntB'])
    check(d1b['rfuLinkPwrLast'] != 0,
          'host LINKPWR never reported the client: %08X' % d1b['rfuLinkPwrLast'])
    check((d1b['rfuCntD'] >> 16) >= 1, 'hostSendTx missing: %08X' % d1b['rfuCntD'])
    check((d1b['rfuCntE'] & 0xffff) >= 1, 'clientSendRx missing: %08X' % d1b['rfuCntE'])
    ev = ev_types(d1b)
    for want in (2, 3, 10, 12, 14):  # REQ_RX, ACK_TX, LINKPWR, CLIENT_SEND_RX, HOST_SEND_TX
        check(want in ev, 'host event type %d missing from ring %r' % (want, ev))

    # Keep the connection healthy while snapshots flow.
    p.check_no_errors()
    p.check_stats()
    return p


TESTS = [
    ('shim_diag', test_shim_diag),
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
            d = p.n1.diag()
            print('PASS %-24s (%.2fs)  seq=%d traps=%d lr=%08X spsr=%08X imm=%02X '
                  'rfu.com=%d net.sent=%d recv=%d' %
                  (name, time.time() - t0, d['seq'], d['trapCount'],
                   d['lastTrapLr'], d['lastTrapSpsr'], d['lastTrapImm'],
                   d['rfuComstate'], d['netSent'], d['netReceived']))
        except Exception as e:
            failures += 1
            print('FAIL %-24s (%.2fs): %s' % (name, time.time() - t0, e))
            if verbose:
                traceback.print_exc()
    print('%d/%d passed' % (ran - failures, ran))
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
