#!/bin/bash
# Setup for the virtual GBA test environment (WSL Ubuntu):
#  - python3-unicorn + python3-capstone (Unicorn 2.1.4 / Capstone 5)
#  - scanner host binary (tools/sio_trap/scan_c_host) and shim blob
#    (shim/shim.bin) are built with devkitARM-only tools for arm11/shim.
# Usage: bash tools/emu/setup_env.sh
set -e
cd "$(dirname "$0")/../.."

if ! python3 -c 'import unicorn, capstone' 2>/dev/null; then
	export DEBIAN_FRONTEND=noninteractive
	apt-get install -y --no-install-recommends python3-unicorn python3-capstone
fi
python3 -c "import unicorn, capstone; print('unicorn', unicorn.__version__, 'capstone', capstone.__version__)"

# Scanner host CLI (pure C, host gcc).
if [ ! -x tools/sio_trap/scan_c_host ] || [ tools/sio_trap/scan_c_host.c -nt tools/sio_trap/scan_c_host ] \
   || [ source/arm11/scan_sio.c -nt tools/sio_trap/scan_c_host ]; then
	gcc -std=c99 -O2 -Wall -Wextra -Werror -Iinclude \
		tools/sio_trap/scan_c_host.c source/arm11/scan_sio.c -o tools/sio_trap/scan_c_host
fi

# Shim blob (devkitARM).
if [ ! -f shim/shim.bin ]; then
	. /etc/profile.d/devkit-env.sh
	export PATH="$DEVKITARM/bin:$DEVKITPRO/tools/bin:$PATH"
	make -C shim
fi
ls -l tools/sio_trap/scan_c_host shim/shim.bin
echo "virtual GBA test environment ready: bash tools/emu/run_tests.sh"
