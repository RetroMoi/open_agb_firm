#!/usr/bin/env python3
"""Optional stress test (~90 s): host keeps Serving while the client stays at
the menu so its LinkRfu queue fills up (recv=16, queued=16, dropped>0) — the
state seen in the real 3DS logs before pressing R — then the client presses R
and must still discover the host, connect with START and sync counters with A.

Usage (WSL): python3 tools/emu/stress_qfull_r.py
"""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_linkwireless as T


def main():
    p = T.LinkWirelessPair()
    t0 = time.time()
    p.boot_to_menu()
    p.tap(p.host, 'L')
    assert p.wait(lambda: 'Listening...' in p.htxt(), 20) is not None, p.htxt()
    print('host listening; filling client LinkRfu queue...')
    for k in range(8):
        p.run_both(120)
        st_h, st_c = p.n1.stats(), p.n2.stats()
        print('  +%4d frames: host=%r client=%r' % ((k + 1) * 120, st_h, st_c))
        sys.stdout.flush()
        if st_c['queued'] >= 16 and st_c['dropped'] > 0:
            break
    assert p.n2.stats()['queued'] >= 16, 'client LinkRfu queue did not fill'
    # R on the client drains 16 queued packets inside the RFU command path.
    p.tap(p.client, 'R')
    ok = p.wait(lambda: 'Press START to connect' in p.ctxt(), 150)
    print('after R: search finished=%s (%.1fs)' % (ok is not None, time.time() - t0))
    assert ok is not None, 'client did not finish search after R:\n' + p.ctxt()
    p.check_no_errors()
    p.tap(p.client, 'START', hold=1, rel=1)
    ok2 = p.wait(lambda: 'Player #0 (2 total)' in p.htxt() and
                           'Player #1 (2 total)' in p.ctxt(), 60)
    assert ok2 is not None, 'connection did not complete:\nH:\n%s\nC:\n%s' % (p.htxt(), p.ctxt())
    p.check_no_errors()
    p.tap(p.client, 'A')
    ok3 = p.wait(lambda: 'p1: 12' in p.htxt(), 60)
    assert ok3 is not None, 'counter did not sync:\nH:\n%s\nC:\n%s' % (p.htxt(), p.ctxt())
    print('PASS queue-full R stress test (%.1fs)' % (time.time() - t0))


if __name__ == '__main__':
    main()
