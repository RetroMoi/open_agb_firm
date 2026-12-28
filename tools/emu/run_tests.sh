#!/bin/bash
# Runs all automated tests of the virtual GBA harness:
#   - test_demo.py: LinkRawWireless_demo single-console scenarios
#   - test_wireless.py: LinkRawWireless_demo over two virtual consoles
#     (broadcast/discovery, connect, data exchange, async with peer)
#   - test_linkwireless.py: LinkWireless_demo over two virtual consoles
#     (serve/search/connect, messageLoop counters, ACKs, no errors)
# Usage: bash tools/emu/run_tests.sh [-k filter] [-v]
set -e
cd "$(dirname "$0")"
[ -f liboaf_link.so ] || bash build_sim.sh
python3 test_demo.py "$@"
python3 test_wireless.py "$@"
python3 test_linkwireless.py "$@"
