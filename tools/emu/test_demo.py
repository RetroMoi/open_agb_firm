#!/usr/bin/env python3
"""Automated scenario tests for LinkRawWireless_demo.gba running on the
virtual GBA harness with the RFU shim installed (current shim/shim.bin).

Usage (WSL):
    python3 tools/emu/test_demo.py            # run all tests
    python3 tools/emu/test_demo.py -k async   # filter by substring
    python3 tools/emu/test_demo.py -v         # dump screen on failure
"""

import os
import sys
import time
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from demo_driver import (
    DemoSession, DEFAULT_DEMO_ROM,
    CMD_HELLO, CMD_SIGNAL_LEVEL, CMD_VERSION_STATUS, CMD_SYSTEM_STATUS,
    CMD_SLOT_STATUS, CMD_CONFIG_STATUS, CMD_START_HOST, CMD_POLL_CONNECTIONS,
    CMD_END_HOST, CMD_SEND_DATA, CMD_SEND_DATA_AND_WAIT, CMD_RECEIVE_DATA,
    CMD_WAIT, CMD_BYE,
)

def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
def test_boot():
    s = DemoSession()
    txt = s.screen_text()
    check('LinkRawWireless_demo' in txt, 'title not visible')
    check('state = NEEDS_RESET' in txt, 'state not NEEDS_RESET')
    check('(v8.0.5)' in txt, 'version string missing')
    st = s.shim_state()
    check(st['magic'] == b'SHIM', 'shim state magic missing: %r' % (st,))
    return s


def test_reset_adapter():
    s = DemoSession()
    s.reset_adapter()
    txt = s.screen_text()
    check('state = AUTHENTICATED' in txt, 'state not AUTHENTICATED after START')
    check('> resetting adapter...' in txt, 'reset log line missing')
    check('< success :)' in txt, 'reset did not succeed')
    st = s.shim_state()
    check(st['trap_count'] > 0, 'no traps executed')
    return s


def _prepare_host(s):
    s.reset_adapter()
    s.toggle_verbose()
    s.run_command(CMD_START_HOST, settle_frames=4)
    txt = s.screen_text()
    check('state = SERVING' in txt, 'state not SERVING after StartHost')
    check('server OPEN' in txt, 'server OPEN log missing')


def test_sync_commands():
    s = DemoSession()
    s.reset_adapter()
    s.toggle_verbose()

    s.run_command(CMD_HELLO, settle_frames=4)
    txt = s.screen_text()
    check('sending command 0x99660010' in txt, 'HELLO command word not sent')
    check('< success :)' in txt, 'HELLO failed')

    s.run_command(CMD_VERSION_STATUS, settle_frames=4)
    txt = s.screen_text()
    check('< [response0]' in txt, 'VersionStatus response log missing')
    check('< success :)' in txt, 'VersionStatus failed')

    s.run_command(CMD_SYSTEM_STATUS, settle_frames=4)
    txt = s.screen_text()
    check('< [device id]' in txt, 'SystemStatus device id missing')
    check('state = AUTHENTICATED' in txt, 'SystemStatus changed state unexpectedly')

    s.run_command(CMD_CONFIG_STATUS, settle_frames=4)
    check('< success :)' in s.screen_text(), 'ConfigStatus failed')

    s.run_command(CMD_START_HOST, settle_frames=4)
    txt = s.screen_text()
    check('state = SERVING' in txt, 'state not SERVING after StartHost')
    check('server OPEN' in txt, 'server OPEN log missing')

    s.run_command(CMD_SLOT_STATUS, settle_frames=4)
    txt = s.screen_text()
    check('< [next slot] 00' in txt, 'SlotStatus next slot response missing')
    check('< success :)' in txt, 'SlotStatus failed')

    s.run_command(CMD_POLL_CONNECTIONS, settle_frames=4)
    check('< success :)' in s.screen_text(), 'PollConnections failed')
    return s


def test_wait_and_sync_data():
    s = DemoSession()
    _prepare_host(s)

    # 0x27 Wait (sync, clock inversion, host with no clients -> timeout event).
    s.run_command(CMD_WAIT, settle_frames=40)
    txt = s.screen_text()
    check('< [notif] 28' in txt, 'Wait: [notif] 28 missing')
    check('< [param0] 00000F0F' in txt, 'Wait: param0 00000F0F missing')
    check('< success :)' in txt, 'Wait failed')

    # 0x24 SendData (sync, no data payload)
    s.run_command(CMD_SEND_DATA, settle_frames=2)  # opens "How many BYTES?"
    s.dialog_select(10, settle_frames=2)   # How many BYTES? = 10
    s.dialog_select(1, settle_frames=2)    # Include data? no
    s.g.run_frames(4)
    txt = s.screen_text()
    check('sending command 0x99660124' in txt, 'SendData command word missing')
    check('sending param0: 0x0000000A' in txt, 'SendData header param missing')
    check('< success :)' in txt, 'SendData failed')

    # 0x26 ReceiveData (host, no clients -> zeros)
    s.run_command(CMD_RECEIVE_DATA, settle_frames=4)
    txt = s.screen_text()
    check('< [bytesH] 0' in txt, 'ReceiveData bytesH missing')
    check('< success :)' in txt, 'ReceiveData failed')
    return s


def _run_async_case(include_data, words=None):
    s = DemoSession()
    _prepare_host(s)
    s.send_data_and_wait_async(byte_count=10, include_data=include_data,
                               words=words, settle_frames=30)
    return s


def test_async_025_no_data():
    s = _run_async_case(False)
    txt = s.screen_text()
    check('sending command 0x99660125' in txt, 'async 0x25 header not sent')
    check('sending param0: 0x0000000A' in txt, 'async param0 header missing')
    check('setting SPI to SLAVE' in txt, 'did not switch to slave')
    check('received cmd: 28' in txt, 'adapter response cmd 28 missing')
    check('<< 00000F0F' in txt, 'response param 00000F0F missing')
    check('< [notif] 28' in txt, '[notif] 28 missing')
    check('< [param0] 00000F0F' in txt, '[param0] 00000F0F missing')
    check('< success :)' in txt, 'async 0x25 failed')
    # Still navigable and state intact: run a sync command afterwards.
    s.run_command(CMD_HELLO, settle_frames=4)
    txt = s.screen_text()
    check('state = SERVING' in txt, 'state changed after async 0x25')
    check('< success :)' in txt, 'subsequent sync HELLO failed')
    return s


def test_async_025_with_data():
    words = [0x00000001, 0x00000002, 0x00000003]
    s = _run_async_case(True, words)
    txt = s.screen_text()
    check('sending param1: 0x00000001' in txt, 'param1 data missing (0x00000001)')
    check('sending param2: 0x00000002' in txt, 'param2 data missing (0x00000002)')
    check('sending param3: 0x00000003' in txt, 'param3 data missing (0x00000003)')
    check('< [notif] 28' in txt, '[notif] 28 missing')
    check('< [param0] 00000F0F' in txt, '[param0] 00000F0F missing')
    check('< success :)' in txt, 'async 0x25 with data failed')
    s.run_command(CMD_SYSTEM_STATUS, settle_frames=4)
    txt = s.screen_text()
    check('< [device id]' in txt, 'subsequent SystemStatus failed')
    check('< success :)' in txt, 'subsequent SystemStatus not success')
    return s


TESTS = [
    ('boot', test_boot),
    ('reset_adapter', test_reset_adapter),
    ('sync_commands', test_sync_commands),
    ('wait_and_sync_data', test_wait_and_sync_data),
    ('async_025_no_data', test_async_025_no_data),
    ('async_025_with_data', test_async_025_with_data),
]


def main(argv):
    flt = None
    verbose = False
    i = 1
    while i < len(argv):
        if argv[i] == '-k' and i + 1 < len(argv):
            flt = argv[i + 1]
            i += 2
        elif argv[i] == '-v':
            verbose = True
            i += 1
        else:
            i += 1
    failures = 0
    ran = 0
    for name, fn in TESTS:
        if flt and flt not in name:
            continue
        ran += 1
        t0 = time.time()
        session = None
        try:
            # Run and keep session for diagnostics if test returns one.
            session = fn()
            dt = time.time() - t0
            print('PASS %-24s (%.2fs)' % (name, dt))
        except Exception as e:
            failures += 1
            dt = time.time() - t0
            print('FAIL %-24s (%.2fs): %s' % (name, dt, e))
            if verbose:
                traceback.print_exc()
    print('%d/%d passed' % (ran - failures, ran))
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
