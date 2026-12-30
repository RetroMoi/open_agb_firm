#pragma once

/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   ARM11 side of the virtual GBA link cable: locates the Pokémon Gen-3 link
 *   functions by relocation-aware code fingerprints (47 retail RS/E/FRLG
 *   revisions, ported from GBARunner3) and patches their entries to SWI traps
 *   handled by shim/source/link_cable.c.
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 */

#include <stdbool.h>
#include "types.h"

#ifdef __cplusplus
extern "C"
{
#endif

#define LINK_CABLE_FN_DISABLE   0u
#define LINK_CABLE_FN_ENABLE    1u
#define LINK_CABLE_FN_LINKMAIN1 2u
#define LINK_CABLE_FN_GETMPID   3u
#define LINK_CABLE_FN_LINKMAIN2 4u
#define LINK_CABLE_FN_GETSIOMSI 5u
#define LINK_CABLE_FN_COUNT     6u

typedef struct LinkCableHooks
{
	bool valid;
	bool emeraldFrlg;
	bool transposed; // GBARunner3 rsRecvTransposed: true for RS, false for Emerald/FRLG
	u32 fn[LINK_CABLE_FN_COUNT]; // ROM offsets (relative to 0x08000000)
	u32 gLink;            // 0x03xxxxxx RAM pointer
	u32 wirelessCommType; // 0x03xxxxxx RAM pointer (0 on RS)
	u32 rfuGetMultiplayerId; // 0x08xxxxxx Thumb function (0 on RS)
	u32 cableLo, cableHi; // patched range in ROM offsets
} LinkCableHooks;

// Locates the link functions in a pristine ROM image (GBA address space at
// rom). Does not modify the ROM. Returns true and fills *out when all
// required fingerprints match; false (out->valid=false) otherwise.
bool linkCableLocate(const u8 *rom, const u32 size, LinkCableHooks *out);

// Applies the ROM patches (SWI traps + LinkMain2 BL + GetSioMultiSi stub) and
// writes the ShimCableConfig block for the ARM7 shim at SHIM_CABLE_CFG_ADDR in
// the ROM cave. `rom` is the ARM11 FCRAM window (LGY_ROM_LOC) where the GBA
// image lives. Call after linkCableLocate and after the shim blob is copied.
bool linkCableApply(u8 *rom, const u32 size, const LinkCableHooks *hooks);

#ifdef __cplusplus
}
#endif
