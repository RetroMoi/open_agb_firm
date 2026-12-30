/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 */

// Shared constants between the ARM11 firmware (which patches the ROM and
// installs the shim) and the ARM7 shim blob running in the GBA ROM cave.

#pragma once

#include <stdint.h>

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t  s32;

#define SHIM_CAVE_BASE        0x09F00000u // Top of the GBA 32 MiB ROM window (FCRAM).
#define SHIM_BLOB_MAX         0x00008000u // Space reserved for the shim code/data.

#define SHIM_SITE_TABLE_BASE  0x09F08000u // Site table written by the ARM11.
#define SHIM_MAX_SITES        128u        // SWI imm8 index range: 0x80..0xFF.

// Top of EWRAM (8 KiB window: 0x0203E000..0x0203FFFF) split into:
//   [0x0203E000, +SHIM_STATE_SIZE)  mutable state (SioState + RfuState)
//   [SHIM_STACK_BASE, +SHIM_STACK_SIZE) dedicated shim stack (grows down from
//   SHIM_STACK_TOP), used for all C calls from the SWI trap / IRQ entry so the
//   GBA's tiny SVC (64 B) and IRQ stacks are never overrun (traps can run
//   inside a game IRQ handler, whose saved frame lives on the IRQ stack).
#define SHIM_STATE_BASE       0x0203E000u
#define SHIM_STATE_SIZE       0x00001800u
#define SHIM_STACK_BASE       (SHIM_STATE_BASE + SHIM_STATE_SIZE) // 0x0203F800
#define SHIM_STACK_SIZE       0x00000800u                          // 2 KiB
#define SHIM_STACK_TOP        (SHIM_STACK_BASE + SHIM_STACK_SIZE) // 0x02040000
#define SHIM_STATE_MAGIC      0x4D494853u // "SHIM"
#define SHIM_RFU_STATE_OFFSET 0x00000100u // RfuState starts here (SioState at base).
#define SHIM_CABLE_STATE_OFFSET 0x00001180u // Link-cable virtual link state (link_cable.c; RfuState ends at 0x1178).
#define SHIM_NET_STATE_OFFSET 0x00001500u // RfuNetState (link channel network transport).
#define SHIM_DIAG_STATE_OFFSET 0x00001700u // RfuDiagState (handshake counters/events).

// Link-cable SWI traps (imm8 0x60..0x6F; BIOS SWIs are 0x00..0x33, SIO site
// traps use 0x80..0xFF). Patched at the entry of the game's link functions.
#define SHIM_SWI_CABLE_BASE    0x60u
#define SHIM_SWI_CABLE_DISABLE 0x60u // DisableSerial()
#define SHIM_SWI_CABLE_ENABLE  0x61u // EnableSerial()
#define SHIM_SWI_CABLE_LINK    0x62u // LinkMain1()
#define SHIM_SWI_CABLE_MPID    0x63u // GetMultiplayerId()

// Fixed slot in the last 256 bytes of the shim cave (blob is ~18 KiB, the cave
// is 32 KiB): filled by the ARM11 when it installs the link-cable hooks.
#define SHIM_CABLE_CFG_ADDR   (SHIM_CAVE_BASE + SHIM_BLOB_MAX - 0x100u)
#define SHIM_CABLE_CFG_MAGIC  0x4C424143u // "CABL"
#define SHIM_CABLE_CFG_VERSION 1u
#define SHIM_CABLE_FLAG_ENABLED   (1u << 0)
#define SHIM_CABLE_FLAG_TRANSPOSED (1u << 1) // FireRed/LeafGreen etc. (not RS)

typedef struct
{
	u32 magic;
	u32 version;
	u32 flags;
	u32 gLinkAddr;            // GBA address of the game's link.c gLink struct.
	u32 wirelessCommTypeAddr; // GBA address of gWirelessCommType (0 if none).
	u32 rfuGetMultiplayerIdAddr; // GBA Thumb address of the game's RFU function.
	u32 cableLo, cableHi;     // ROM offset range of the patched link functions.
} ShimCableConfig;

#define SHIM_MAGIC            0x5346414Fu // "OAFS"
#define SHIM_VERSION          1u

// SWI traps: imm8 = 0x80 + site index (0..127).
// Thumb: low 8 bits of the 16-bit SWI opcode.
// ARM: bits 16-23 of the 24-bit immediate (ARM/GBA ABI).
#define SHIM_SWI_BASE         0x80u

typedef struct
{
	u32 magic;         // SHIM_MAGIC
	u32 version;       // SHIM_VERSION
	u32 handlerAddr;   // &shimSwiTrap
	u32 siteTableAddr; // SHIM_SITE_TABLE_BASE
	u32 stateAddr;     // SHIM_STATE_BASE
	u32 blobSize;      // total bytes to copy to SHIM_CAVE_BASE
	u32 reserved[2];
} ShimHeader;

typedef struct
{
	u32 origInstr; // Original instruction (Thumb: low 16 bits; ARM: 32 bits with cond).
	u32 addr;      // Original GBA address (diagnostics / PC-relative sites).
} ShimSite;

typedef struct
{
	u32 magic;     // 'SITE' = 0x45544953
	u32 version;   // 1
	u32 countThumb;
	u32 countArm;
	ShimSite thumb[SHIM_MAX_SITES];
	ShimSite arm[SHIM_MAX_SITES];
} ShimSiteTable;

#define SHIM_SITE_TABLE_MAGIC 0x45544953u
#define SHIM_SITE_TABLE_VERSION1 1u
#define SHIM_SITE_TABLE_VERSION2 2u
#define SHIM_SITE_TABLE_VERSION3 3u
#define SHIM_SITE_TABLE_MAX_ENTRIES 120000u

// v3 table: trap opcode encodes a class id for a unique original instruction
// (Thumb: SWI imm 0x80..0xFF -> classes 0..127; ARM: SWI imm24 = 0x800000|class
// -> up to 65536 classes). No address lookup at trap time, so code copied by
// the game into IWRAM/EWRAM keeps working. Layout after the 16-byte header:
//   +0x010: u16 thumbOrig[128]  (SHIM_SITE_TABLE_V3_MAX_THUMB classes)
//   +0x110: u32 armOrig[countArm]
#define SHIM_SITE_TABLE_V3_THUMB_OFFSET 0x010u
#define SHIM_SITE_TABLE_V3_ARM_OFFSET   0x110u
#define SHIM_SITE_TABLE_V3_MAX_THUMB    128u

// Common header for v1 (probe descriptor) and v2 (scanner/generic) tables.
typedef struct
{
	u32 magic;      // SHIM_SITE_TABLE_MAGIC ('SITE')
	u32 version;    // SHIM_SITE_TABLE_VERSION1/2
	u32 countThumb;
	u32 countArm;
} ShimSiteTableHeader;

// v2 table entry (arrays sorted by addr: thumb[countThumb] then arm[countArm]).
typedef struct
{
	u32 addr;       // GBA address of the patched instruction
	u32 origInstr;  // Original instruction bits
} ShimSiteV2;

// VCOUNT access (0x04000006 on GBA; overridden by the host test harness).
#ifndef SHIM_HOST_TEST
#define SHIM_VCOUNT() ((u32)(*(volatile u16*)0x04000006u & 0xFFu))
#else
extern u16 shim_host_vcount;
#define SHIM_VCOUNT() ((u32)(shim_host_vcount & 0xFFu))
#endif

// Descriptor embedded in a ROM to point the firmware at a prebuilt site table
// (used by probe ROMs before the generic C scanner exists):
// words: "OAFL"(0x4C46414F) "RFU1"(0x31554652) tableAddr countThumb countArm.
