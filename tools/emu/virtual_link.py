#!/usr/bin/env python3
"""Virtual ARM11 link channel + RFU packet medium for the GBA emulator tests.

Each VirtualLinkNode wraps the *real* C state machine from the firmware
(source/arm11/link_channel.c + source/arm11/link_rfu.c, compiled into
tools/emu/liboaf_link.so) through ctypes. A VirtualMedium routes RFU packets
between nodes (unicast by node id, broadcast 0xFFFF to everyone else).

The GBA side is the real ARM7 shim code (shim/source/rfu_net.c +
source/gba/link7.c) running inside the emulated GBA and bit-banging KEYCNT /
reading KEYINPUT, which gba.py connects to the node (on_keycnt/tick/active/out).
"""

import ctypes
import os

_HERE = os.path.dirname(os.path.abspath(__file__))
_LIB_PATH = os.path.join(_HERE, 'liboaf_link.so')

SEND_FN = ctypes.CFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_uint16,
                           ctypes.c_uint16, ctypes.c_void_p, ctypes.c_uint)

_lib = None


def _load_lib():
    global _lib
    if _lib is None:
        lib = ctypes.CDLL(_LIB_PATH)
        lib.simInit.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint16,
                                SEND_FN, ctypes.c_void_p]
        lib.simInit.restype = None
        lib.simStep.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32]
        lib.simStep.restype = ctypes.c_int
        lib.simOut.argtypes = [ctypes.c_void_p]
        lib.simOut.restype = ctypes.c_uint32
        lib.simPush.argtypes = [ctypes.c_void_p, ctypes.c_uint16, ctypes.c_void_p,
                                ctypes.c_uint]
        lib.simPush.restype = None
        lib.simQueued.argtypes = [ctypes.c_void_p]
        lib.simQueued.restype = ctypes.c_uint32
        lib.simSent.argtypes = [ctypes.c_void_p]
        lib.simSent.restype = ctypes.c_uint32
        lib.simRecv.argtypes = [ctypes.c_void_p]
        lib.simRecv.restype = ctypes.c_uint32
        lib.simDropped.argtypes = [ctypes.c_void_p]
        lib.simDropped.restype = ctypes.c_uint32
        lib.simSendErr.argtypes = [ctypes.c_void_p]
        lib.simSendErr.restype = ctypes.c_uint32
        _lib = lib
    return _lib


class VirtualMedium:
    """Shared RFU air medium between virtual consoles."""

    def __init__(self):
        self.nodes = {}
        self.tx_unicast = 0
        self.tx_broadcast = 0
        self.tx_missed = 0

    def attach(self, node):
        if node.id in self.nodes:
            raise ValueError('duplicate node id %d' % node.id)
        self.nodes[node.id] = node

    def transmit(self, frm, to, data):
        if to == 0xFFFF:
            self.tx_broadcast += 1
            for nid, n in self.nodes.items():
                if nid != frm:
                    n.push(frm, data)
            return True
        self.tx_unicast += 1
        dst = self.nodes.get(to)
        if dst is None:
            self.tx_missed += 1
            return False
        dst.push(frm, data)
        return True


class VirtualLinkNode:
    """ARM11 side of one console's KEYCNT link channel (real C state machine)."""

    def __init__(self, node_id, medium=None, timeout=500000):
        self.lib = _load_lib()
        self.id = node_id
        self.medium = medium
        self.active = 0
        self.out = 0
        # SimLink is ~2.5 KB; reserve plenty.
        self._state = ctypes.create_string_buffer(16384)
        self._send_cb = SEND_FN(self._send)
        self.lib.simInit(self._state, timeout, node_id, self._send_cb, None)
        if medium is not None:
            medium.attach(self)

    def _send(self, ctx, frm, to, data_ptr, length):
        if self.medium is None:
            return False
        data = ctypes.string_at(data_ptr, length) if length else b''
        return self.medium.transmit(frm, to, data)

    def _update(self, wire, now):
        a = self.lib.simStep(self._state, wire & 0x3FF, now & 0xFFFFFFFF)
        self.active = int(a)
        if self.active:
            self.out = self.lib.simOut(self._state) & 0x3FF
        else:
            self.out = 0

    # Gba callbacks -----------------------------------------------------
    def on_keycnt(self, wire, now):
        self._update(wire, now)

    def tick(self, now, wire):
        self._update(wire, now)

    # Medium callback ---------------------------------------------------
    def push(self, src, data):
        buf = ctypes.create_string_buffer(data, len(data))
        self.lib.simPush(self._state, src, buf, len(data))

    def stats(self):
        return {
            'sent': self.lib.simSent(self._state),
            'recv': self.lib.simRecv(self._state),
            'dropped': self.lib.simDropped(self._state),
            'send_err': self.lib.simSendErr(self._state),
            'queued': self.lib.simQueued(self._state),
        }
