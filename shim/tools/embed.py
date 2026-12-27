#!/usr/bin/env python3
"""Embed the shim blob: patches header.blobSize and writes shim_blob.h."""
import struct
import sys

bin_path = sys.argv[1] if len(sys.argv) > 1 else 'shim.bin'
hdr_path = sys.argv[2] if len(sys.argv) > 2 else 'shim_blob.h'

d = bytearray(open(bin_path, 'rb').read())
size = len(d)
magic, version, handler = struct.unpack_from('<III', d, 0)
if magic != 0x5346414F:
    raise SystemExit('bad shim header magic %08X' % magic)
struct.pack_into('<I', d, 20, size)
open(bin_path, 'wb').write(d)
print('shim.bin size %d header v%u handler %08X' % (size, version, handler))

with open(hdr_path, 'w') as f:
    f.write('// Auto-generated from shim.bin - do not edit.\n')
    f.write('#pragma once\n#include <stdint.h>\n')
    f.write('#define SHIM_BLOB_SIZE %du\n' % size)
    f.write('static const uint8_t g_shimBlob[%d] = {\n' % size)
    for i in range(0, size, 16):
        f.write('\t' + ','.join('0x%02X' % b for b in d[i:i + 16]) + ',\n')
    f.write('};\n')
