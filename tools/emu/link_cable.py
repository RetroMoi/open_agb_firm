"""Pure-Python port of source/arm11/link_cable.c for the emulator harness.

Finds the Pokémon Gen-3 link functions on a pristine padded ROM (relocation-
aware FNV-1a fingerprints, 47 retail RS/E/FRLG revisions, same table as
GBARunner3's Rfu.cpp / source/arm11/link_cable.c) and applies the same SWI /
LinkMain2 / GetSioMultiSi patches plus the ShimCableConfig block that the
ARM11 firmware writes to the cave.

Only offsets and hashes are stored here; no ROM data is bundled.
"""

import struct

SHIM_CAVE_BASE = 0x09F00000
SHIM_BLOB_MAX = 0x00008000
SHIM_CABLE_CFG_ADDR = SHIM_CAVE_BASE + SHIM_BLOB_MAX - 0x100
SHIM_CABLE_CFG_MAGIC = 0x4C424143  # 'CABL'
SHIM_CABLE_CFG_VERSION = 1
SHIM_CABLE_FLAG_ENABLED = 1
SHIM_CABLE_FLAG_TRANSPOSED = 2

FN_DISABLE, FN_ENABLE, FN_LINKMAIN1, FN_GETMPID, FN_LINKMAIN2, FN_GETSIOMSI = range(6)

# prefix, size, relocations[(offset, length)], fnv1a hash
FINGERPRINTS = [
    (0xB081B530, 0x060, [(0x34, 0x4), (0x40, 0x20)], 0x8E730EED),  # RS DisableSerial
    (0xB081B5F0, 0x0BC, [(0x50, 0x4), (0x78, 0x44)], 0x866099EC),  # RS EnableSerial
    (0x68004802, 0x010, [(0x0C, 0x4)], 0x775CD261),                # RS GetMultiplayerId
    (0xB081B500, 0x058, [(0x06, 0x4), (0x36, 0x4), (0x40, 0x18)], 0x0E9414DB),  # EF DisableSerial
    (0xB081B530, 0x094, [(0x06, 0x4), (0x26, 0x4), (0x38, 0x4), (0x60, 0x34)], 0x807B582A),  # EF EnableSerial
    (0x4804B500, 0x028, [(0x14, 0x0C)], 0xFF9B4D2B),               # EF GetMultiplayerId
    (0x1C04B5F0, 0x12A, [(0x1C, 0x20), (0x44, 0x4), (0x4E, 0x4), (0x5C, 0x4), (0x6A, 0x4),
                         (0x84, 0x4), (0x94, 0x0C), (0xA8, 0x4), (0xAE, 0x4), (0xEC, 0x4)],
     0x84B0C49B),                                                  # LinkMain1 (shared)
    (0x1C04B530, 0x078, [(0x10, 0x4), (0x44, 0x4), (0x50, 0x8), (0x64, 0x14)], 0xC35875AE),  # LinkMain2
    (0x88004802, 0x010, [(0x0C, 0x4)], 0x8F61A7E4),                # GetSioMultiSi (EF)
]


def _rd16(buf, off):
    return buf[off] | (buf[off + 1] << 8)


def _rd32(buf, off):
    return struct.unpack_from('<I', buf, off)[0]


def _fnv_fingerprint(buf, off, size, relocs):
    h = 2166136261
    i = 0
    nxt = 0
    while i < size:
        if nxt < len(relocs) and i == relocs[nxt][0]:
            i += relocs[nxt][1]
            nxt += 1
        else:
            h = ((h ^ buf[off + i]) * 16777619) & 0xFFFFFFFF
            i += 1
    return h


def find_code(rom: bytes, fp_index: int):
    prefix, size, relocs, want = FINGERPRINTS[fp_index]
    if len(rom) < 0xC0 + size:
        return None
    low = prefix & 0xFFFF
    high = (prefix >> 16) & 0xFFFF
    found = None
    for off in range(0xC0, len(rom) - size + 1, 2):
        if _rd16(rom, off) != low or _rd16(rom, off + 2) != high:
            continue
        if _fnv_fingerprint(rom, off, size, relocs) != want:
            continue
        if found is not None:
            return None  # ambiguous
        found = off
    return found


def locate_cable(rom: bytes):
    """Returns a dict with hook offsets or None. `rom` must be the pristine
    padded ROM starting at GBA 0x08000000."""
    size = len(rom)
    if size < 0x1000:
        return None
    def locate_set(base_idx):
        fn = [0] * 6
        fn[FN_DISABLE] = find_code(rom, base_idx)
        if fn[FN_DISABLE] is None:
            return None
        fn[FN_ENABLE] = find_code(rom, base_idx + 1)
        fn[FN_LINKMAIN1] = find_code(rom, 6)
        fn[FN_GETMPID] = find_code(rom, base_idx + 2)
        fn[FN_LINKMAIN2] = find_code(rom, 7)
        fn[FN_GETSIOMSI] = find_code(rom, 8)
        if any(v is None for v in fn):
            return None
        return fn

    emerald = True
    fn = locate_set(3)
    if fn is None:
        emerald = False
        fn = locate_set(0)
        if fn is None:
            return None

    lm1 = fn[FN_LINKMAIN1]
    if lm1 + 0x20 > size:
        return None
    g_link = _rd32(rom, lm1 + 0x1C)
    if g_link < 0x03000000 or (g_link & 3) or g_link > 0x03008000 - 0xFC0:
        return None

    wct = 0
    rfu_mpid = 0
    if emerald:
        get_id = fn[FN_GETMPID]
        if get_id + 0x20 > size:
            return None
        wct = _rd32(rom, get_id + 0x14)
        if wct < 0x03000000 or wct >= 0x03008000 or (g_link <= wct < g_link + 0xFC0):
            return None
        bl_hi = _rd16(rom, get_id + 0x1C)
        bl_lo = _rd16(rom, get_id + 0x1E)
        if (bl_hi & 0xF800) != 0xF000 or (bl_lo & 0xF800) != 0xF800:
            return None
        disp = ((bl_hi & 0x7FF) << 12) | ((bl_lo & 0x7FF) << 1)
        if disp & (1 << 22):
            disp -= (1 << 23)
        target = 0x08000000 + get_id + 0x20 + disp
        if target < 0x080000C0 or target >= 0x08000000 + size:
            return None
        rfu_mpid = target

    lo = fn[FN_DISABLE]
    hi = lo
    for i in range(FN_ENABLE, FN_GETMPID + 1):
        lo = min(lo, fn[i])
        hi = max(hi, fn[i])
    id_read = fn[FN_LINKMAIN2] + 0x3C
    if id_read + 8 > size:
        return None
    disp = fn[FN_GETMPID] - (id_read + 4)
    if disp < -0x400000 or disp > 0x3FFFFE:
        return None

    return {
        'emeraldFrlg': emerald,
        # GBARunner3: rsRecvTransposed = !cable.emeraldFrlg (RS transposed,
        # Emerald/FireRed/LeafGreen linear).
        'transposed': not emerald,
        'fn': fn,
        'gLink': g_link,
        'wirelessCommType': wct,
        'rfuGetMultiplayerId': rfu_mpid,
        'cableLo': lo,
        'cableHi': hi + 0x10,
    }


def cable_config_bytes(cable, rom_base=0x08000000):
    # Runtime cave config is written by the ARM11 with GBA ROM window base
    # replaced by LGY_ROM_LOC; cable offsets are GBA addresses.
    flags = SHIM_CABLE_FLAG_ENABLED | (SHIM_CABLE_FLAG_TRANSPOSED if cable['transposed'] else 0)
    return struct.pack('<8I', SHIM_CABLE_CFG_MAGIC, SHIM_CABLE_CFG_VERSION, flags,
                       cable['gLink'], cable['wirelessCommType'], cable['rfuGetMultiplayerId'],
                       cable['cableLo'], cable['cableHi'])


def patch_cable_image(image: bytearray, cable, rom_base=0x08000000):
    """Apply the same patches as linkCableApply() to a 32 MiB ROM-window
    bytearray (GBA 0x08000000 at offset 0). Returns True on success."""
    if cable is None:
        return False
    size = len(image)
    fn = cable['fn']
    for a in fn:
        if a < 0xC0 or a + 0x10 > size:
            return False
    id_read = fn[FN_LINKMAIN2] + 0x3C
    if id_read + 8 > size:
        return False

    # fn[] entries are ROM-relative offsets (same as linkCableHooks in C).
    def w16(off, val):
        struct.pack_into('<H', image, off, val)

    def w32(off, val):
        struct.pack_into('<I', image, off, val)

    w16(fn[FN_DISABLE], 0xDF60)
    w16(fn[FN_ENABLE], 0xDF61)
    w16(fn[FN_LINKMAIN1], 0xDF62)
    w16(fn[FN_GETMPID], 0xDF63)
    disp = fn[FN_GETMPID] - (id_read + 4)
    w16(id_read, 0xF000 | ((disp >> 12) & 0x7FF))
    w16(id_read + 2, 0xF800 | ((disp >> 1) & 0x7FF))
    w32(id_read + 4, 0x46C046C0)
    if cable['emeraldFrlg']:
        w32(fn[FN_GETSIOMSI], 0x47702000)
    cfg = cable_config_bytes(cable)
    off = SHIM_CABLE_CFG_ADDR - rom_base
    image[off:off + len(cfg)] = cfg
    return True
