#!/bin/bash
# Runs all automated tests of the virtual GBA harness:
#   - test_demo.py: LinkRawWireless_demo single-console scenarios
#   - test_wireless.py: LinkRawWireless_demo over two virtual consoles
#     (broadcast/discovery, connect, data exchange, async with peer)
#   - test_linkwireless.py: LinkWireless_demo over two virtual consoles
#     (serve/search/connect, messageLoop counters, ACKs, no errors)
#   - test_ir_wireless.py: same demo over the REAL rfu_ir.c transport with a
#     simulated SC16IS750 + 115200 bps IrDA medium (LBT/jitter/collisions)
#   - test_udp_wireless.py: same demo over the portable RFU/UDP transport
#     (rfu_udp.c) over an in-process LAN datagram medium, 2 and 3 consoles
#   - test_wifi_wireless.py: same demo over the W4 Wi-Fi transport path
#     (RfuTransport + wifi_rfu.c + rfu_udp.c, stub WifiStation over virtual LAN)
# Usage: bash tools/emu/run_tests.sh [-k filter] [-v]
set -e
cd "$(dirname "$0")"
# Always rebuild so the ctypes shim reflects the current ARM11 C sources.
bash build_sim.sh >/dev/null
python3 test_demo.py "$@"
python3 test_wireless.py "$@"
python3 test_linkwireless.py "$@"
python3 test_ir_wireless.py "$@"
python3 test_udp_wireless.py "$@"
python3 test_wifi_wireless.py "$@"
python3 test_link_cable.py "$@"
python3 test_shim_diag.py "$@"
python3 test_perf_probe.py "$@"
python3 test_arm7tdmi_hazards.py "$@"
python3 test_irq_trap_lr.py "$@"
