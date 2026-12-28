#!/bin/bash
# Compila o scanner C para host e valida contra o scanner Python:
#  - teste sintetico de propagacao por branch (test_pending.py)
#  - ROMs de referencia: o scanner C deve conter todos os sites do Python
set -e
cd "$(dirname "$0")"
gcc -std=c99 -O2 -Wall -Wextra -Werror -I../../include scan_c_host.c ../../source/arm11/scan_sio.c -o scan_c_host
python3 test_pending.py
rc=0
for rom in "$@"; do
	python3 compare_scan.py "$rom" || rc=1
done
exit $rc
