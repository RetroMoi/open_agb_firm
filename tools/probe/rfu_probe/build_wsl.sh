#!/bin/bash
set -e
. /etc/profile.d/devkit-env.sh
export PATH="$DEVKITARM/bin:$DEVKITPRO/tools/bin:$PATH"
cd "$(dirname "$0")"
make clean
make
cp rfu_probe.gba build/rfu_probe_clean.gba
python3 ../../../tools/sio_trap/scan_sio.py build/rfu_probe_clean.gba --format json > build/sites.json
python3 append_sites.py build/rfu_probe_clean.gba build/sites.json rfu_probe.gba
ls -l rfu_probe.gba
python3 - <<'PY'
import struct
d = open('rfu_probe.gba', 'rb').read()
i = d.find(b'OAFLRFU1')
print('size', len(d), 'descriptor', hex(i) if i >= 0 else i)
if i >= 0:
    print('tableAddr=%08X thumb=%u arm=%u' % struct.unpack_from('<III', d, i + 8))
PY
