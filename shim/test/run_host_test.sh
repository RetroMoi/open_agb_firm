#!/bin/bash
set -e
cd "$(dirname "$0")/.."
gcc -std=c99 -O1 -Wall -Wextra -Wno-missing-field-initializers -DSHIM_HOST_TEST \
    -Iinclude -I../include source/rfu_model.c source/sio_model.c test/test_host.c -o /tmp/test_host
/tmp/test_host
# Virtual link cable: single-side traps + two forked peers over a socketpair
# (both Emerald/FRLG transposed and RS linear receive layouts).
gcc -std=c99 -O1 -Wall -Wextra -Wno-missing-field-initializers -DSHIM_HOST_TEST \
    -Iinclude -I../include source/link_cable.c source/sio_model.c source/rfu_model.c \
    test/test_cable.c -o /tmp/test_cable
/tmp/test_cable
