#!/bin/bash
# Runs the automated LinkRawWireless_demo scenarios on the virtual GBA
# (Unicorn-based) harness with the current shim/shim.bin.
# Usage: bash tools/emu/run_tests.sh [-k filter] [-v]
set -e
cd "$(dirname "$0")"
python3 test_demo.py "$@"
