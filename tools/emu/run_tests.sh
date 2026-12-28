#!/bin/bash
# Runs all automated tests of the virtual GBA harness:
#   - test_demo.py: single console scenarios (reset, sync commands, async 0x25)
#   - test_wireless.py: two virtual consoles over the RFU link medium
#     (broadcast/discovery, connect, data exchange, async with peer)
# Usage: bash tools/emu/run_tests.sh [-k filter] [-v]
set -e
cd "$(dirname "$0")"
[ -f liboaf_link.so ] || bash build_sim.sh
python3 test_demo.py "$@"
python3 test_wireless.py "$@"
