#!/bin/bash
set -e
cd "$(dirname "$0")"
gcc -std=c99 -O2 -Wall -Wextra -I../../include scan_c_host.c ../../source/arm11/scan_sio.c -o scan_c_host
for rom in "$@"; do
	python3 compare_scan.py "$rom" --show-extra 5 || true
done
