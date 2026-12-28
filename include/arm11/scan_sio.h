/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   Static scanner for GBA ARM/Thumb instructions that access the SIO
 *   registers used by the Wireless Adapter:
 *     0x04000120..0x0400012F  (SIODATA32/SIOMULTI/SIOCNT/SIODATA8)
 *     0x04000134..0x0400013F  (RCNT/JOYCNT/...)
 *
 *   Port of tools/sio_trap/scan_sio.py plus forward-branch state propagation
 *   (pending register states at branch targets), which recovers accesses in
 *   loop headers / merged blocks that a plain linear sweep with resets misses.
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>

#define SIO_SCAN_RANGE1_START 0x04000120u
#define SIO_SCAN_RANGE1_END   0x0400012Fu
#define SIO_SCAN_RANGE2_START 0x04000134u
#define SIO_SCAN_RANGE2_END   0x0400013Fu

enum
{
	SIO_SCAN_MODE_THUMB = 0,
	SIO_SCAN_MODE_ARM   = 1
};

typedef struct
{
	uint32_t address;       // GBA address of the access instruction
	uint32_t rawInsn;       // Original instruction bits
	uint32_t effectiveAddr; // Effective SIO address
	uint32_t offset;        // Signed offset applied to base register
	uint8_t  mode;          // SIO_SCAN_MODE_*
	uint8_t  load;          // 1 = load, 0 = store
	uint8_t  size;          // 1, 2 or 4 bytes
	uint8_t  signedLoad;    // LDRSB/LDRSH
	uint8_t  cond;          // ARM condition (0..14); 0x0E for unconditional/Thumb
	uint8_t  rd;            // Data register
	uint8_t  baseReg;       // Base register
	uint8_t  writeback;     // 0 = none, 1 = pre, 2 = post
	uint8_t  swp;           // SWP/SWPB pseudo-site
} SioSite;

typedef struct
{
	SioSite *sites;  // Caller-provided array
	uint32_t capacity;
	uint32_t count;
	uint32_t dropped;

	// Diagnostics (optional, filled during scan).
	uint32_t pendingHits;
} SioScanList;

// Scans the ROM image (rom[0] corresponds to GBA address `base`) and fills
// `list`. Returns list->count.
uint32_t sioScanRom(const uint8_t *rom, uint32_t size, uint32_t base,
                    SioScanList *list);
