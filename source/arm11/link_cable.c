/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   Virtual GBA link cable: relocation-aware code fingerprints for Pokémon
 *   Ruby/Sapphire/Emerald/FireRed/LeafGreen (all 47 retail revisions), ported
 *   from GBARunner3's Rfu.cpp (GPL-3.0; fingerprint tables originally adapted
 *   from Shinygati's contribution in ColtinDS/GBARunner-3-Celio, commit
 *   b0125966).
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 */

#include <string.h>
#include "types.h"
#include "arm11/link_cable.h"
#include "shim_config.h"

typedef struct
{
	u8 offset;
	u8 length;
} RomRelocation;

typedef struct
{
	u32 prefix;
	u16 size;
	u8 relocationCount;
	u8 pad;
	RomRelocation relocations[10];
	u32 hash;
} CodeFingerprint;

// Indices:
//   0..2: RS-specific (DisableSerial, EnableSerial, GetMultiplayerId)
//   3..5: Emerald/FRLG-specific (DisableSerial, EnableSerial, GetMultiplayerId)
//   6..8: shared by all 47 versions (LinkMain1, LinkMain2, GetSioMultiSi)
static const CodeFingerprint kLinkFp[9] =
{
	{0xb081b530u, 0x060u, 2u, 0u, {{0x34,0x4}, {0x40,0x20}}, 0x8e730eedu},
	{0xb081b5f0u, 0x0bcu, 2u, 0u, {{0x50,0x4}, {0x78,0x44}}, 0x866099ecu},
	{0x68004802u, 0x010u, 1u, 0u, {{0x0c,0x4}}, 0x775cd261u},
	{0xb081b500u, 0x058u, 3u, 0u, {{0x06,0x4}, {0x36,0x4}, {0x40,0x18}}, 0x0e9414dbu},
	{0xb081b530u, 0x094u, 4u, 0u, {{0x06,0x4}, {0x26,0x4}, {0x38,0x4}, {0x60,0x34}}, 0x807b582au},
	{0x4804b500u, 0x028u, 1u, 0u, {{0x14,0x0c}}, 0xff9b4d2bu},
	{0x1c04b5f0u, 0x12au, 10u, 0u, {{0x1c,0x20}, {0x44,0x4}, {0x4e,0x4}, {0x5c,0x4}, {0x6a,0x4}, {0x84,0x4}, {0x94,0x0c}, {0xa8,0x4}, {0xae,0x4}, {0xec,0x4}}, 0x84b0c49bu},
	{0x1c04b530u, 0x078u, 4u, 0u, {{0x10,0x4}, {0x44,0x4}, {0x50,0x8}, {0x64,0x14}}, 0xc35875aeu},
	{0x88004802u, 0x010u, 1u, 0u, {{0x0c,0x4}}, 0x8f61a7e4u},
};

static inline u16 rd16(const u8 *const rom, const u32 off)
{
	return (u16)(rom[off] | ((u16)rom[off + 1u] << 8));
}

static inline u32 rd32(const u8 *const rom, const u32 off)
{
	return (u32)rom[off] | ((u32)rom[off + 1u] << 8) |
	       ((u32)rom[off + 2u] << 16) | ((u32)rom[off + 3u] << 24);
}

static inline void wr16(u8 *const rom, const u32 off, const u16 val)
{
	rom[off] = (u8)val;
	rom[off + 1u] = (u8)(val >> 8);
}

static inline void wr32(u8 *const rom, const u32 off, const u32 val)
{
	rom[off] = (u8)val;
	rom[off + 1u] = (u8)(val >> 8);
	rom[off + 2u] = (u8)(val >> 16);
	rom[off + 3u] = (u8)(val >> 24);
}

// Finds the unique function matching a relocation-aware fingerprint. Every
// candidate scan starts at 0xC0 (past the cartridge header) and steps by 2.
static u32 findCode(const u8 *const rom, const u32 size, const CodeFingerprint *const fp)
{
	if(fp->size == 0u || size < 0xC0u + fp->size) return 0u;
	const u16 low = (u16)(fp->prefix & 0xFFFFu);
	const u16 high = (u16)(fp->prefix >> 16);
	u32 found = 0u;
	for(u32 off = 0xC0u; off + fp->size <= size; off += 2u)
	{
		if(rd16(rom, off) != low || rd16(rom, off + 2u) != high) continue;
		u32 hash = 2166136261u;
		unsigned next = 0u;
		for(unsigned i = 0u; i < fp->size;)
		{
			if(next < fp->relocationCount && i == fp->relocations[next].offset)
				i += fp->relocations[next++].length;
			else
				hash = (hash ^ rom[off + i++]) * 16777619u;
		}
		if(hash != fp->hash) continue;
		if(found != 0u) return 0u; // ambiguous: refuse to patch
		found = off;
	}
	return found;
}

bool linkCableLocate(const u8 *const rom, const u32 size, LinkCableHooks *const out)
{
	if(out == NULL) return false;
	memset(out, 0, sizeof(*out));
	if(rom == NULL || size < 0x1000u) return false;

	unsigned baseIdx = 3u;
	bool emeraldFrlg = true;
	u32 fn[LINK_CABLE_FN_COUNT];
	memset(fn, 0, sizeof(fn));
	fn[LINK_CABLE_FN_DISABLE] = findCode(rom, size, &kLinkFp[3]);
	if(fn[LINK_CABLE_FN_DISABLE] == 0u)
	{
		baseIdx = 0u;
		emeraldFrlg = false;
		fn[LINK_CABLE_FN_DISABLE] = findCode(rom, size, &kLinkFp[0]);
		if(fn[LINK_CABLE_FN_DISABLE] == 0u) return false;
	}
	fn[LINK_CABLE_FN_ENABLE] = findCode(rom, size, &kLinkFp[baseIdx + 1u]);
	fn[LINK_CABLE_FN_LINKMAIN1] = findCode(rom, size, &kLinkFp[6]);
	fn[LINK_CABLE_FN_GETMPID] = findCode(rom, size, &kLinkFp[baseIdx + 2u]);
	fn[LINK_CABLE_FN_LINKMAIN2] = findCode(rom, size, &kLinkFp[7]);
	fn[LINK_CABLE_FN_GETSIOMSI] = findCode(rom, size, &kLinkFp[8]);
	for(unsigned i = 0; i < LINK_CABLE_FN_COUNT; i++)
		if(fn[i] == 0u) return false;

	const u32 lm1 = fn[LINK_CABLE_FN_LINKMAIN1];
	if(lm1 + 0x20u > size) return false;
	const u32 gLink = rd32(rom, lm1 + 0x1Cu);
	if(gLink < 0x03000000u || (gLink & 3u) != 0u || gLink > 0x03008000u - 0xFC0u)
		return false;

	u32 wirelessCommType = 0u;
	u32 rfuGetMpId = 0u;
	if(emeraldFrlg)
	{
		const u32 getId = fn[LINK_CABLE_FN_GETMPID];
		if(getId + 0x20u > size) return false;
		wirelessCommType = rd32(rom, getId + 0x14u);
		if(wirelessCommType < 0x03000000u || wirelessCommType >= 0x03008000u ||
		   (wirelessCommType >= gLink && wirelessCommType < gLink + 0xFC0u))
			return false;
		const u16 blHi = rd16(rom, getId + 0x1Cu);
		const u16 blLo = rd16(rom, getId + 0x1Eu);
		if((blHi & 0xF800u) != 0xF000u || (blLo & 0xF800u) != 0xF800u)
			return false;
		u32 disp = ((u32)(blHi & 0x7FFu) << 12) | ((u32)(blLo & 0x7FFu) << 1);
		if(disp & (1u << 22)) disp |= 0xFF800000u;
		const u32 target = 0x08000000u + getId + 0x20u + disp;
		if(target < 0x080000C0u || target >= 0x08000000u + size) return false;
		rfuGetMpId = target;
	}

	u32 lo = fn[LINK_CABLE_FN_DISABLE];
	u32 hi = lo;
	for(unsigned i = LINK_CABLE_FN_ENABLE; i <= LINK_CABLE_FN_GETMPID; i++)
	{
		if(fn[i] < lo) lo = fn[i];
		if(fn[i] > hi) hi = fn[i];
	}
	// LinkMain2 BL range check (Thumb BL ±4 MiB around PC+4 at idRead+4).
	const u32 idRead = fn[LINK_CABLE_FN_LINKMAIN2] + 0x3Cu;
	if(idRead + 8u > size) return false;
	const s32 disp = (s32)(fn[LINK_CABLE_FN_GETMPID] - (idRead + 4u));
	if(disp < -0x400000 || disp > 0x3FFFFE) return false;

	out->valid = true;
	out->emeraldFrlg = emeraldFrlg;
	// GBARunner3: rsRecvTransposed = !cable.emeraldFrlg. FireRed/LeafGreen/
	// Emerald use the linear receive layout; Ruby/Sapphire the transposed one.
	out->transposed = !emeraldFrlg;
	for(unsigned i = 0; i < LINK_CABLE_FN_COUNT; i++) out->fn[i] = fn[i];
	out->gLink = gLink;
	out->wirelessCommType = wirelessCommType;
	out->rfuGetMultiplayerId = rfuGetMpId;
	out->cableLo = lo;
	out->cableHi = hi + 0x10u;
	return true;
}

bool linkCableApply(u8 *const rom, const u32 size, const LinkCableHooks *const hooks)
{
	if(rom == NULL || hooks == NULL || !hooks->valid) return false;
	// Every patch must land inside the loaded ROM image.
	for(unsigned i = 0; i < LINK_CABLE_FN_COUNT; i++)
		if(hooks->fn[i] < 0xC0u || hooks->fn[i] + 0x10u > size) return false;
	const u32 idRead = hooks->fn[LINK_CABLE_FN_LINKMAIN2] + 0x3Cu;
	if(idRead + 8u > size) return false;

	// Function entry hooks -> SWI imm 0x60..0x63 (Thumb).
	wr16(rom, hooks->fn[LINK_CABLE_FN_DISABLE], 0xDF60u); // SWI 0x60 DisableSerial
	wr16(rom, hooks->fn[LINK_CABLE_FN_ENABLE], 0xDF61u);  // SWI 0x61 EnableSerial
	wr16(rom, hooks->fn[LINK_CABLE_FN_LINKMAIN1], 0xDF62u); // SWI 0x62 LinkMain1
	wr16(rom, hooks->fn[LINK_CABLE_FN_GETMPID], 0xDF63u); // SWI 0x63 GetMultiplayerId

	// LinkMain2: replace the GetMultiplayerId pointer load+BLX at +0x3C with
	// a direct Thumb BL to the (patched) GetMultiplayerId and two NOPs.
	const u32 disp = hooks->fn[LINK_CABLE_FN_GETMPID] - (idRead + 4u);
	wr16(rom, idRead, (u16)(0xF000u | ((disp >> 12) & 0x7FFu)));
	wr16(rom, idRead + 2u, (u16)(0xF800u | ((disp >> 1) & 0x7FFu)));
	wr32(rom, idRead + 4u, 0x46C046C0u); // nop; nop

	// Emerald/FireRed/LeafGreen: GetSioMultiSi returns 0 (movs r0,#0; bx lr).
	if(hooks->emeraldFrlg)
		wr32(rom, hooks->fn[LINK_CABLE_FN_GETSIOMSI], 0x47702000u);

	// Publish the parameters read by shim/source/link_cable.c. The shim cave
	// starts at 0x09F00000 (GBA address); the config block sits at the top of
	// the 32 KiB cave (0x09F07F00), well past the blob and site table.
	volatile ShimCableConfig *const cfg = (volatile ShimCableConfig*)(void*)(
		(uintptr_t)rom + (SHIM_CABLE_CFG_ADDR - 0x08000000u));
	cfg->magic = SHIM_CABLE_CFG_MAGIC;
	cfg->version = SHIM_CABLE_CFG_VERSION;
	cfg->flags = SHIM_CABLE_FLAG_ENABLED |
	             (hooks->transposed ? SHIM_CABLE_FLAG_TRANSPOSED : 0u);
	cfg->gLinkAddr = hooks->gLink;
	cfg->wirelessCommTypeAddr = hooks->wirelessCommType;
	cfg->rfuGetMultiplayerIdAddr = hooks->rfuGetMultiplayerId;
	cfg->cableLo = hooks->cableLo;
	cfg->cableHi = hooks->cableHi;
	return true;
}
