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
        lib.simInitIr.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint16]
        lib.simInitIr.restype = None
        lib.simIrWorldReset.argtypes = []
        lib.simIrWorldReset.restype = None
        lib.simIrStats.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32)]
        lib.simIrStats.restype = None
        lib.simIrNowUs.argtypes = []
        lib.simIrNowUs.restype = ctypes.c_uint32
        lib.simInitUdp.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint16]
        lib.simInitUdp.restype = None
        lib.simUdpWorldReset.argtypes = []
        lib.simUdpWorldReset.restype = None
        lib.simUdpStats.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32)]
        lib.simUdpStats.restype = None
        lib.simInitWifi.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint16]
        lib.simInitWifi.restype = None
        lib.simWifiWorldReset.argtypes = []
        lib.simWifiWorldReset.restype = None
        lib.simWifiStats.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32)]
        lib.simWifiStats.restype = None
        lib.simSetInfoFlags.argtypes = [ctypes.c_void_p, ctypes.c_uint8]
        lib.simSetInfoFlags.restype = None
        lib.simDiagValid.argtypes = [ctypes.c_void_p]
        lib.simDiagValid.restype = ctypes.c_uint32
        lib.simDiagCopy.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        lib.simDiagCopy.restype = None
        _lib = lib
    return _lib


class ShimDiag(ctypes.Structure):
    """Mirror of include/shim_diag.h ShimDiag (58 x uint32)."""
    _fields_ = [
        ('magic', ctypes.c_uint32),
        ('seq', ctypes.c_uint32),
        ('trapCount', ctypes.c_uint32),
        ('ticks', ctypes.c_uint32),
        ('lastTrapLr', ctypes.c_uint32),
        ('lastTrapSpsr', ctypes.c_uint32),
        ('lastTrapImm', ctypes.c_uint32),
        ('siocnt', ctypes.c_uint32),
        ('rcnt', ctypes.c_uint32),
        ('siodata32', ctypes.c_uint32),
        ('sioFlags', ctypes.c_uint32),
        ('rfuComstate', ctypes.c_uint32),
        ('rfuState', ctypes.c_uint32),
        ('rfuCmd', ctypes.c_uint32),
        ('rfuPlen', ctypes.c_uint32),
        ('rfuHostDevid', ctypes.c_uint32),
        ('rfuClientDevid', ctypes.c_uint32),
        ('rfuClientClnum', ctypes.c_uint32),
        ('rfuClientHostId', ctypes.c_uint32),
        ('rfuClientQcount', ctypes.c_uint32),
        ('rfuPeerValid', ctypes.c_uint32),
        ('rfuHostClient0NetDevid', ctypes.c_uint32),
        ('rfuHostClient0Ttl', ctypes.c_uint32),
        ('rfuClientReqidHostId', ctypes.c_uint32),
        ('rfuLinkPwrLast', ctypes.c_uint32),
        ('rfuIsConnLast', ctypes.c_uint32),
        ('rfuCompLast', ctypes.c_uint32),
        ('rfuCntA', ctypes.c_uint32),
        ('rfuCntB', ctypes.c_uint32),
        ('rfuCntC', ctypes.c_uint32),
        ('rfuCntD', ctypes.c_uint32),
        ('rfuCntE', ctypes.c_uint32),
        ('rfuCntF', ctypes.c_uint32),
        ('rfuCntG', ctypes.c_uint32),
        ('rfuCntH', ctypes.c_uint32),
        ('rfuCntI', ctypes.c_uint32),
        ('rfuCntJ', ctypes.c_uint32),
        ('rfuEvSeq', ctypes.c_uint32),
        ('rfuEvPack', ctypes.c_uint32 * 8),
        ('netFlags', ctypes.c_uint32),
        ('netSent', ctypes.c_uint32),
        ('netReceived', ctypes.c_uint32),
        ('netSendErrors', ctypes.c_uint32),
        ('netPollErrors', ctypes.c_uint32),
        ('netLinkSeq', ctypes.c_uint32),
        ('netLinkRetries', ctypes.c_uint32),
        ('netLinkReReads', ctypes.c_uint32),
        ('netNowTicks', ctypes.c_uint32),
        ('netRetryAfter', ctypes.c_uint32),
        ('netNextPoll', ctypes.c_uint32),
        ('diagSent', ctypes.c_uint32),
    ]


class VirtualIrMedium:
    """Shared half-duplex IR medium (real rfu_ir.c + simulated SC16IS750).

    Time is derived from the virtual consoles' GBA cycles inside simStep()
    (the C layer serializes bytes at 115200 bps and services IRQs/Poll)."""

    def __init__(self):
        self.lib = _load_lib()
        self.lib.simIrWorldReset()
        # Statistics kept for API compatibility with VirtualMedium.
        self.tx_unicast = 0
        self.tx_broadcast = 0
        self.tx_missed = 0

    def now_us(self):
        return int(self.lib.simIrNowUs())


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


class VirtualUdpMedium:
    """Shared in-process datagram medium for the portable rfu_udp.c transport.

    Models a LAN broadcast domain: broadcast datagrams are queued at every
    endpoint (including the sender, which discards its own echo), unicast only
    at the matching address. No packet loss by default."""

    def __init__(self):
        self.lib = _load_lib()
        self.lib.simUdpWorldReset()
        # API compatibility with VirtualMedium.
        self.tx_unicast = 0
        self.tx_broadcast = 0
        self.tx_missed = 0


class VirtualWifiMedium:
    """Shared in-process virtual LAN for the W4 Wi-Fi transport mode.

    Each node runs the real RfuTransport + wifi_rfu.c + rfu_udp.c stack; a
    stub WifiStation in C routes datagrams between nodes like a LAN broadcast
    domain (broadcast reaches all stations including the sender; unicast by
    IP). IPs are 127.0.0.1..8, port 47800."""

    def __init__(self):
        self.lib = _load_lib()
        self.lib.simWifiWorldReset()
        # API compatibility with VirtualMedium / VirtualUdpMedium.
        self.tx_unicast = 0
        self.tx_broadcast = 0
        self.tx_missed = 0


class VirtualLinkNode:
    """ARM11 side of one console's KEYCNT link channel (real C state machine)."""

    def __init__(self, node_id, medium=None, timeout=500000, transport='direct'):
        self.lib = _load_lib()
        self.id = node_id
        self.medium = medium
        self.transport = transport
        self.active = 0
        self.out = 0
        # SimLink (LinkChannel + LinkRfu + RfuIr + RfuUdp + queues + chip) fits here.
        self._state = ctypes.create_string_buffer(32768)
        if transport == 'ir':
            if not isinstance(medium, VirtualIrMedium):
                raise ValueError("transport='ir' requires a VirtualIrMedium")
            self._send_cb = None
            self.lib.simInitIr(self._state, timeout, node_id)
        elif transport == 'udp':
            if medium is not None and not isinstance(medium, VirtualUdpMedium):
                raise ValueError("transport='udp' requires a VirtualUdpMedium")
            self._send_cb = None
            self.lib.simInitUdp(self._state, timeout, node_id)
        elif transport == 'wifi':
            if medium is not None and not isinstance(medium, VirtualWifiMedium):
                raise ValueError("transport='wifi' requires a VirtualWifiMedium")
            self._send_cb = None
            self.lib.simInitWifi(self._state, timeout, node_id)
        else:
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

    # Diagnostics -------------------------------------------------------
    def set_info_flags(self, flags):
        """Sets the LINK_INFO response flags (e.g. SHIM_DIAG=1)."""
        self.lib.simSetInfoFlags(self._state, flags)

    def diag(self):
        """Returns the last shim diagnostic snapshot (dict) and validity."""
        d = ShimDiag()
        self.lib.simDiagCopy(self._state, ctypes.byref(d))
        out = {}
        for name, _ in ShimDiag._fields_:
            v = getattr(d, name)
            if isinstance(v, ctypes.Array):
                out[name] = [int(x) for x in v]
            else:
                out[name] = int(v)
        out['valid'] = int(self.lib.simDiagValid(self._state))
        return out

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

    def ir_stats(self):
        out = (ctypes.c_uint32 * 12)()
        self.lib.simIrStats(self._state, out)
        keys = ('tx_frames', 'tx_dropped', 'tx_bytes', 'tx_queue_overflow',
                'rx_bytes', 'rx_delivered', 'rx_bad_frame', 'rx_bad_crc',
                'i2c_errors', 'irq_count', 'tx_fifo', 'rx_fifo')
        return dict(zip(keys, (int(v) for v in out)))

    def udp_stats(self):
        out = (ctypes.c_uint32 * 16)()
        self.lib.simUdpStats(self._state, out)
        keys = ('tx_packets', 'tx_unicast', 'tx_broadcast', 'tx_fallback',
                'tx_errors', 'tx_bytes', 'rx_packets', 'rx_delivered',
                'rx_ignored', 'rx_own', 'rx_bad_magic', 'rx_bad_version',
                'rx_bad_length', 'rx_errors', 'rx_bytes', 'rx_queue_drops')
        return dict(zip(keys, (int(v) for v in out)))

    def wifi_stats(self):
        out = (ctypes.c_uint32 * 16)()
        self.lib.simWifiStats(self._state, out)
        keys = ('tx_packets', 'tx_unicast', 'tx_broadcast', 'tx_fallback',
                'tx_errors', 'tx_bytes', 'rx_packets', 'rx_delivered',
                'rx_ignored', 'rx_own', 'rx_bad', 'rx_errors', 'rx_bytes',
                'queue_drops', 'polls', 'sta_tx')
        return dict(zip(keys, (int(v) for v in out)))
