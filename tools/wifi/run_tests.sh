#!/bin/bash
# Host tests for the Wi-Fi/UDP RFU transport (W0). Runs in WSL/Linux with gcc.
set -e
cd "$(dirname "$0")"
gcc -std=c99 -O2 -g -Wall -Wextra -Werror -I../../include \
	test_rfu_udp.c ../../source/arm11/rfu_udp.c ../../source/arm11/rfu_transport.c \
	-o test_rfu_udp
./test_rfu_udp
