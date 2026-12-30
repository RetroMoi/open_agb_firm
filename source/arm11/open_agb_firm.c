/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2024 derrek, profi200
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 *   You should have received a copy of the GNU General Public License
 *   along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdlib.h>
#include <string.h>
#include "types.h"
#include "util.h"
#include "arm11/fast_rom_padding.h"
#include "oaf_error_codes.h"
#include "fs.h"
#include "arm11/fmt.h"
#include "arm11/drivers/mcu.h"
#include "drivers/gfx.h"
#include "arm11/drivers/hid.h"
#include "fsutil.h"
#include "arm11/filebrowser.h"
#include "arm11/config.h"
#include "arm11/save_type.h"
#include "arm11/patch.h"
#include "arm11/drivers/codec.h"
#include "drivers/lgy_common.h"
#include "arm11/oaf_video.h"
#include "arm11/oaf_link.h"
#include "arm11/oaf_wifi.h"
#include "arm11/drivers/lgy11.h"
#include "arm11/drivers/performance_monitor.h"
#include "arm11/drivers/pdn.h"
#include "drivers/pxi.h"
#include "ipc_handler.h"
#include "kernel.h"
#include "kevent.h"
#include "shim_blob.h"
#include "shim_config.h"
#include "arm11/scan_sio.h"
#include "arm11/link_cable.h"


static KHandle g_frameReadyEvent = 0;



static u32 fixRomPadding(const u32 romFileSize)
{
	// Pad unused ROM area with 0xFFs (trimmed ROMs).
	// Smallest retail ROM chip is 8 Mbit (1 MiB).
	u32 romSize = nextPow2(romFileSize);
	romSize = (romSize < 0x100000 ? 0x100000 : romSize);
	const uintptr_t romLoc = LGY_ROM_LOC;
	memset((void*)(romLoc + romFileSize), 0xFF, romSize - romFileSize);

	u32 mirroredSize = romSize;
	if(romSize == 0x100000) // 1 MiB.
	{
		// ROM mirroring for Classic NES Series/others with 8 Mbit ROM.
		// The ROM is mirrored exactly 4 times.
		// Thanks to endrift for discovering this.
		mirroredSize = 0x400000; // 4 MiB.
		uintptr_t mirrorLoc = romLoc + romSize;
		do
		{
			memcpy((void*)mirrorLoc, (void*)romLoc, romSize);
			mirrorLoc += romSize;
		} while(mirrorLoc < romLoc + mirroredSize);
	}

	// Fake "open bus" padding.
	if(romSize < LGY_MAX_ROM_SIZE)
		makeOpenBusPaddingFast((u32*)(romLoc + mirroredSize));

	// We don't return the mirrored size because the db hashes are over unmirrored dumps.
	return romSize;
}

// Procura no ROM carregado o descritor "OAFLSWH1" + handler do swi_probe.
static u32 findSwiHookHandler(const u32 *const rom, const u32 size)
{
	const u32 words = size / 4u;
	for(u32 i = 0; i + 2u < words; i++)
	{
		if(rom[i] == 0x4C46414Fu && rom[i + 1u] == 0x31485753u)
			return rom[i + 2u];
	}
	return 0;
}

// Probe 4 (shim RFU): se o ROM tiver o descritor "OAFLRFU1" + tabela de sites
// pre-gerada, copia o shim e a tabela para a cave na FCRAM, patcheia as
// instrucoes de acesso SIO para SWI e retorna o endereco do handler.
static u32 setupRfuShim(const u32 *const rom, const u32 size)
{
	const u32 words = size / 4u;
	for(u32 i = 0; i + 4u < words; i++)
	{
		if(rom[i] != 0x4C46414Fu || rom[i + 1u] != 0x31554652u) continue;

		const u32 tableAddr  = rom[i + 2u];
		const u32 countThumb = rom[i + 3u];
		const u32 countArm   = rom[i + 4u];
		const u32 romOff     = tableAddr - 0x08000000u;
		if(tableAddr < 0x08000000u || romOff >= size ||
		   romOff + sizeof(ShimSiteTable) > size ||
		   countThumb > SHIM_MAX_SITES || countArm > SHIM_MAX_SITES ||
		   size > (SHIM_CAVE_BASE - 0x08000000u))
			return 0;

		const ShimSiteTable *const srcTable =
			(const ShimSiteTable*)(uintptr_t)(LGY_ROM_LOC + romOff);
		if(srcTable->magic != SHIM_SITE_TABLE_MAGIC || srcTable->version != 1u)
			return 0;
		if(SHIM_BLOB_SIZE > SHIM_BLOB_MAX || g_shimBlob[0] != 0x4Fu ||
		   g_shimBlob[1] != 0x41u || g_shimBlob[2] != 0x46u || g_shimBlob[3] != 0x53u)
			return 0;

		// GBA addresses mapped into the FCRAM window seen by the ARM11 (LGY_ROM_LOC = 0x20000000).
		u8 *const cave    = (u8*)(uintptr_t)(LGY_ROM_LOC + (SHIM_CAVE_BASE - 0x08000000u));
		u8 *const siteTbl = (u8*)(uintptr_t)(LGY_ROM_LOC + (SHIM_SITE_TABLE_BASE - 0x08000000u));
		memcpy(cave, g_shimBlob, SHIM_BLOB_SIZE);
		memcpy(siteTbl, srcTable, sizeof(ShimSiteTable));

		for(u32 s = 0; s < SHIM_MAX_SITES; s++)
		{
			if(s < countThumb)
			{
				const u32 addr = srcTable->thumb[s].addr;
				if(addr >= 0x08000000u && addr + 2u <= 0x08000000u + size)
				{
					volatile u16 *const p = (volatile u16*)(uintptr_t)(LGY_ROM_LOC + (addr - 0x08000000u));
					*p = (u16)(0xDF00u | (SHIM_SWI_BASE + s));
				}
			}
			if(s < countArm)
			{
				const u32 addr = srcTable->arm[s].addr;
				if(addr >= 0x08000000u && addr + 4u <= 0x08000000u + size)
				{
					volatile u32 *const p = (volatile u32*)(uintptr_t)(LGY_ROM_LOC + (addr - 0x08000000u));
					*p = (srcTable->arm[s].origInstr & 0xF0000000u) |
					     0x0F000000u | ((SHIM_SWI_BASE + s) << 16);
				}
			}
		}

		const ShimHeader *const hdr = (const ShimHeader*)cave;
		if(hdr->magic != SHIM_MAGIC || hdr->version != SHIM_VERSION) return 0;
		return hdr->handlerAddr;
	}
	return 0;
}

// Shim boot diagnostics (written to boot_debug.txt when irDebugLog=true).
typedef struct
{
	u32 romSize;
	u32 source;      // 0 = none, 1 = OAFLRFU1 descriptor, 2 = C scanner, 3 = OAFLSWH1 hook.
	u32 handler;
	u32 buildRelease; // 1 = NO_DEBUG=1 (release), 0 = debug (-fno-inline, stack protector).
	u32 cpuMhz;      // Actual ARM11 clock from PDN lgr_socmode (268/536/804).
	u32 loadCycles, patchCycles, scanCycles, prepareCycles;
	u32 count, dropped, pendingHits, cap, retried;
	u32 v3, thumbCls, armCls, mallocFail;
	u32 cable;         // 1 = virtual link cable hooks installed.
	u32 cableFp;       // 2 = Emerald/FRLG fingerprints, 1 = RS fingerprints.
	u32 cableLo, cableHi;
} ShimBootDiag;

// Generic path (wirelessShim=true): runs the C SIO scanner on the loaded ROM,
// copies the shim blob to the cave, builds a v3 (class-indexed) site table with
// a v2 (address-keyed) fallback at SHIM_SITE_TABLE_BASE, patches every site to
// SWI and returns the handler address. Diagnostics go into *diag.
#define SHIM_GENERIC_MAX_SITES 4096u
static u32 setupRfuShimScanned(const u8 *const rom, const u32 size, ShimBootDiag *const diag)
{
	if(size > (SHIM_CAVE_BASE - 0x08000000u)) return 0; // Cave must be free (ROM <= 16 MiB).
	if(SHIM_BLOB_SIZE > SHIM_BLOB_MAX || g_shimBlob[0] != 0x4Fu ||
	   g_shimBlob[1] != 0x41u || g_shimBlob[2] != 0x46u || g_shimBlob[3] != 0x53u)
		return 0;

	const u32 tableBytesAvail = 0x0A000000u - SHIM_SITE_TABLE_BASE - sizeof(ShimSiteTableHeader);
	const u32 maxByCave = tableBytesAvail / sizeof(ShimSiteV2);
	u32 maxSites = (maxByCave < SHIM_GENERIC_MAX_SITES) ? maxByCave : SHIM_GENERIC_MAX_SITES;
	if(maxSites > SHIM_SITE_TABLE_MAX_ENTRIES) maxSites = SHIM_SITE_TABLE_MAX_ENTRIES;

	// AXI RAM is only 512 KiB and the scanner workspace is large, so start
	// with a 2048-site buffer (57 KiB, enough for the reference ROMs) and
	// retry with the full capacity only if a ROM really has more SIO sites.
	u32 cap = maxSites < 2048u ? maxSites : 2048u;
	diag->cap = cap;
	SioSite *sites = (SioSite*)malloc(cap * sizeof(SioSite));
	if(sites == NULL) { diag->mallocFail = 1u; return 0; }
	SioScanList list = { sites, cap, 0u, 0u, 0u };
	sioScanRom(rom, size, 0x08000000u, &list);
	diag->count = list.count;
	diag->dropped = list.dropped;
	diag->pendingHits = list.pendingHits;
	if(list.dropped != 0u && cap < maxSites)
	{
		free(sites);
		cap = maxSites;
		diag->retried = 1u;
		diag->cap = cap;
		sites = (SioSite*)malloc(cap * sizeof(SioSite));
		if(sites == NULL) { diag->mallocFail = 2u; return 0; }
		list.sites = sites;
		list.capacity = cap;
		list.count = 0u;
		list.dropped = 0u;
		list.pendingHits = 0u;
		sioScanRom(rom, size, 0x08000000u, &list);
		diag->count = list.count;
		diag->dropped = list.dropped;
		diag->pendingHits = list.pendingHits;
	}

	u32 handler = 0u;
	if(list.count > 0u && list.dropped == 0u)
	{
		u8 *const cave = (u8*)(uintptr_t)(LGY_ROM_LOC + (SHIM_CAVE_BASE - 0x08000000u));
		u8 *const tbl  = (u8*)(uintptr_t)(LGY_ROM_LOC + (SHIM_SITE_TABLE_BASE - 0x08000000u));
		memcpy(cave, g_shimBlob, SHIM_BLOB_SIZE);

		// Preferred v3 table: class-indexed traps. Each unique original SIO
		// instruction gets a class id encoded in the SWI opcode itself
		// (Thumb: 0xDF80|class, max 128 classes; ARM: imm24 = 0x800000|class).
		// No runtime address lookup, so code copied by games into IWRAM/EWRAM
		// (hot ISRs etc.) keeps trapping correctly.
		ShimSiteTableHeader *const th = (ShimSiteTableHeader*)tbl;
		u16 *const thumbOrig = (u16*)(tbl + SHIM_SITE_TABLE_V3_THUMB_OFFSET);
		u32 *const armOrig   = (u32*)(tbl + SHIM_SITE_TABLE_V3_ARM_OFFSET);
		u32 countThumb = 0u, countArm = 0u;
		bool v3ok = true;
		for(u32 i = 0; i < list.count && v3ok; i++)
		{
			const SioSite *const s = &sites[i];
			if(s->mode == SIO_SCAN_MODE_THUMB)
			{
				const u16 raw = (u16)(s->rawInsn & 0xFFFFu);
				u32 cls = 0u;
				while(cls < countThumb && thumbOrig[cls] != raw) cls++;
				if(cls == countThumb)
				{
					if(countThumb >= SHIM_SITE_TABLE_V3_MAX_THUMB) { v3ok = false; break; }
					thumbOrig[countThumb++] = raw;
				}
			}
			else
			{
				const u32 raw = s->rawInsn;
				u32 cls = 0u;
				while(cls < countArm && armOrig[cls] != raw) cls++;
				if(cls == countArm)
				{
					if(countArm >= 0x10000u) { v3ok = false; break; }
					armOrig[countArm++] = raw;
				}
			}
		}

		diag->v3 = v3ok ? 1u : 0u;
		diag->thumbCls = countThumb;
		diag->armCls = countArm;
		if(v3ok)
		{
			for(u32 i = 0; i < list.count; i++)
			{
				const SioSite *const s = &sites[i];
				const u32 off = s->address - 0x08000000u;
				if(s->mode == SIO_SCAN_MODE_THUMB)
				{
					if(off + 2u > size) continue;
					const u16 raw = (u16)(s->rawInsn & 0xFFFFu);
					u32 cls = 0u;
					while(thumbOrig[cls] != raw) cls++;
					*(volatile u16*)(uintptr_t)(LGY_ROM_LOC + off) =
						(u16)(0xDF00u | (SHIM_SWI_BASE + cls));
				}
				else
				{
					if(off + 4u > size) continue;
					const u32 raw = s->rawInsn;
					u32 cls = 0u;
					while(armOrig[cls] != raw) cls++;
					*(volatile u32*)(uintptr_t)(LGY_ROM_LOC + off) =
						(raw & 0xF0000000u) | 0x0F000000u | 0x00800000u | cls;
				}
			}
			th->magic = SHIM_SITE_TABLE_MAGIC;
			th->version = SHIM_SITE_TABLE_VERSION3;
			th->countThumb = countThumb;
			th->countArm = countArm;
			const ShimHeader *const sh = (const ShimHeader*)cave;
			if(sh->magic == SHIM_MAGIC && sh->version == SHIM_VERSION)
				handler = sh->handlerAddr;
		}
		else
		{
			// v2 fallback (address-keyed table) for ROMs with more than 128
			// unique Thumb SIO instructions.
			u32 countT = 0u, countA = 0u;
			for(u32 i = 0; i < list.count; i++)
			{
				if(sites[i].mode == SIO_SCAN_MODE_THUMB) countT++;
				else                                     countA++;
			}
			diag->thumbCls = countT;
			diag->armCls = countA;
			if(countT <= maxByCave && countA <= maxByCave &&
			   (u64)(countT + countA) * sizeof(ShimSiteV2) + sizeof(ShimSiteTableHeader) <= tableBytesAvail)
			{
				th->magic = SHIM_SITE_TABLE_MAGIC;
				th->version = SHIM_SITE_TABLE_VERSION2;
				th->countThumb = 0u;
				th->countArm = 0u;
				ShimSiteV2 *const thumbArr = (ShimSiteV2*)(tbl + sizeof(ShimSiteTableHeader));
				ShimSiteV2 *const armArr = thumbArr + countT;

				for(u32 i = 0; i < list.count; i++)
				{
					const SioSite *const s = &sites[i];
					const u32 off = s->address - 0x08000000u;
					if(s->mode == SIO_SCAN_MODE_THUMB)
					{
						if(off + 2u > size) continue;
						const u32 n = th->countThumb++;
						thumbArr[n].addr = s->address;
						thumbArr[n].origInstr = s->rawInsn & 0xFFFFu;
						volatile u16 *const p = (volatile u16*)(uintptr_t)(LGY_ROM_LOC + off);
						*p = 0xDF80u;
					}
					else
					{
						if(off + 4u > size) continue;
						const u32 n = th->countArm++;
						armArr[n].addr = s->address;
						armArr[n].origInstr = s->rawInsn;
						volatile u32 *const p = (volatile u32*)(uintptr_t)(LGY_ROM_LOC + off);
						*p = (s->rawInsn & 0xF0000000u) | 0x0F800000u;
					}
				}

				const ShimHeader *const sh = (const ShimHeader*)cave;
				if(sh->magic == SHIM_MAGIC && sh->version == SHIM_VERSION)
					handler = sh->handlerAddr;
			}
		}
	}

	free(sites);
	return handler;
}

static Result loadGbaRom(const char *const path, u32 *const romSizeOut)
{
	FHandle f;
	Result res = fOpen(&f, path, FA_OPEN_EXISTING | FA_READ);
	if(res == RES_OK)
	{
		u32 fileSize = fSize(f);
		if(fileSize > LGY_MAX_ROM_SIZE)
		{
			fileSize = LGY_MAX_ROM_SIZE;
			ee_puts("Warning: ROM file is too big. Expect crashes.");
		}

		u32 read;
		res = fRead(f, (void*)LGY_ROM_LOC, fileSize, &read);
		fClose(f);

		if(read == fileSize) *romSizeOut = fixRomPadding(fileSize);

	}

	return res;
}

void changeBacklight(s16 amount)
{
	u8 min, max;
	if(MCU_getSystemModel() >= 4)
	{
		min = 16;
		max = 142;
	}
	else
	{
		min = 20;
		max = 117;
	}

	s16 newVal = g_oafConfig.backlight + amount;
	newVal = (newVal > max ? max : newVal);
	newVal = (newVal < min ? min : newVal);
	g_oafConfig.backlight = (u8)newVal;

	GFX_setLcdLuminance(newVal);
}

static void updateBacklight(void)
{
	// Check for special button combos.
	const u32 kHeld = hidKeysHeld();
	static bool backlightOn = true;
	if(hidKeysDown() && kHeld)
	{
		// Adjust LCD brightness up.
		const s16 steps = g_oafConfig.backlightSteps;
		if(kHeld == (KEY_X | KEY_DUP))
			changeBacklight(steps);

		// Adjust LCD brightness down.
		if(kHeld == (KEY_X | KEY_DDOWN))
			changeBacklight(-steps);

		// Disable backlight switching in debug builds on 2DS.
		const GfxBl lcd = (MCU_getSystemModel() != SYS_MODEL_2DS ? GFX_BL_TOP : GFX_BL_BOT);
#ifndef NDEBUG
		if(lcd != GFX_BL_BOT)
#endif
		{
			// Turn off backlight.
			if(backlightOn && kHeld == (KEY_X | KEY_DLEFT))
			{
				backlightOn = false;
				GFX_powerOffBacklight(lcd);
			}

			// Turn on backlight.
			if(!backlightOn && kHeld == (KEY_X | KEY_DRIGHT))
			{
				backlightOn = true;
				GFX_powerOnBacklight(lcd);
			}
		}
	}
}

static Result showFileBrowser(char romAndSavePath[512])
{
	Result res;
	char *lastDir = (char*)calloc(512, 1);
	if(lastDir != NULL)
	{
		do
		{
			// Get last ROM launch path.
			res = fsLoadPathFromFile("lastdir.txt", lastDir);
			if(res != RES_OK)
			{
				if(res == RES_FR_NO_FILE) strcpy(lastDir, "sdmc:/");
				else                      break;
			}

			// Show file browser.
			*romAndSavePath = '\0';
			res = browseFiles(lastDir, romAndSavePath);
			if(res == RES_FR_NO_PATH)
			{
				// Second chance in case the last dir has been deleted.
				strcpy(lastDir, "sdmc:/");
				res = browseFiles(lastDir, romAndSavePath);
				if(res != RES_OK) break;
			}
			else if(res != RES_OK) break;

			size_t cmpLen = strrchr(romAndSavePath, '/') - romAndSavePath;
			if((size_t)(strchr(romAndSavePath, '/') - romAndSavePath) == cmpLen) cmpLen++; // Keep the first '/'.
			if(cmpLen < 512)
			{
				if(cmpLen < strlen(lastDir) || strncmp(lastDir, romAndSavePath, cmpLen) != 0)
				{
					strncpy(lastDir, romAndSavePath, cmpLen);
					lastDir[cmpLen] = '\0';
					res = fsQuickWrite("lastdir.txt", lastDir, cmpLen + 1);
				}
			}
		} while(0);

		free(lastDir);
	}
	else res = RES_OUT_OF_MEM;

	return res;
}

static void rom2GameCfgPath(char romPath[512])
{
	if (g_oafConfig.useSavesFolder)
	{
		// Extract the file name and change the extension.
		// For cfg2SavePath() we need to reserve 2 extra bytes/chars.
		char tmpIniFileName[256];
		safeStrcpy(tmpIniFileName, strrchr(romPath, '/') + 1, 256 - 2);
		strcpy(tmpIniFileName + strlen(tmpIniFileName) - 4, ".ini");

		// Construct the new path.
		strcpy(romPath, OAF_SAVE_DIR "/");
		strcat(romPath, tmpIniFileName);
	}
	else
	{
		// Change the extension to .ini.
		strcpy(romPath + strlen(romPath) - 4, ".ini");
	}
}

static void gameCfg2SavePath(char cfgPath[512], const u8 saveSlot)
{
	if(saveSlot > 9)
	{
		*cfgPath = '\0'; // Prevent using the ROM as save file.
		return;
	}

	static char numberedExt[7] = {'.', 'X', '.', 's', 'a', 'v', '\0'};

	// Change the extension.
	// This relies on rom2GameCfgPath() to reserve 2 extra bytes/chars.
	numberedExt[1] = '0' + saveSlot;
	strcpy(cfgPath + strlen(cfgPath) - 4, (saveSlot == 0 ? ".sav" : numberedExt));
}

Result oafParseConfigEarly(void)
{
	Result res;
	do
	{
		// Create the work dir and switch to it.
		res = fsMakePath(OAF_WORK_DIR);
		if(res != RES_OK && res != RES_FR_EXIST) break;

		res = fChdir(OAF_WORK_DIR);
		if(res != RES_OK) break;

		// Create the saves folder.
		res = fMkdir(OAF_SAVE_DIR);
		if(res != RES_OK && res != RES_FR_EXIST) break;

		// Create screenshots folder.
		res = fMkdir(OAF_SCREENSHOT_DIR);
		if(res != RES_OK && res != RES_FR_EXIST) break;

		// Parse the config.
		res = parseOafConfig("config.ini", &g_oafConfig, true);
	} while(0);

	return res;
}

static void writeBootDebugLog(const ShimBootDiag *const bd);

Result oafInitAndRun(void)
{
	Result res;
	char *const filePath = (char*)calloc(512, 1);
	if(filePath != NULL)
	{
		do
		{
			// Try to load the ROM path from autoboot.txt.
			// If this file doesn't exist show the file browser.
			res = fsLoadPathFromFile("autoboot.txt", filePath);
			if(res == RES_FR_NO_FILE)
			{
				res = showFileBrowser(filePath);
				if(res != RES_OK || *filePath == '\0') break;
				ee_puts("Loading...");
			}
			else if(res != RES_OK) break;

			//make copy of rom path
			char *const romFilePath = (char*)calloc(strlen(filePath)+1, 1);
			if(romFilePath == NULL) { res = RES_OUT_OF_MEM; break; }
			strcpy(romFilePath, filePath);

			// Enable the cycle counter once for the whole boot breakdown.
			ShimBootDiag bootDiag;
			memset(&bootDiag, 0, sizeof(bootDiag));
#ifdef NDEBUG
			bootDiag.buildRelease = 1u;
#endif
			const u16 socmode = (u16)(getPdnRegs()->lgr_socmode & SOCMODE_MASK);
			const u32 cpuMhz = (socmode == SOCMODE_LGR2_804MHZ) ? 804u :
			                   (socmode == SOCMODE_LGR1_536MHZ) ? 536u : 268u;
			bootDiag.cpuMhz = cpuMhz;
			const u32 pmnc = __getPmnc();
			__setPmnc(PM_CCNT_RST | PM_CCNT_NODIV | PM_EN);
			const u32 bootStart = __getCcnt();

			// Load the ROM file.
			u32 romSize;
			res = loadGbaRom(filePath, &romSize);
			if(res != RES_OK) break;
			const u32 loadEnd = __getCcnt();
			bootDiag.loadCycles = loadEnd - bootStart;
			bootDiag.romSize = romSize;

			// Load the per-game config.
			rom2GameCfgPath(filePath);
			res = parseOafConfig(filePath, &g_oafConfig, false);
			if(res != RES_OK && res != RES_FR_NO_FILE) break;

			// Adjust the path for the save file and get save type.
			gameCfg2SavePath(filePath, g_oafConfig.saveSlot);
			u16 saveType;
			if(g_oafConfig.saveType != 0xFF)
				saveType = g_oafConfig.saveType;
			else if(g_oafConfig.useGbaDb || g_oafConfig.saveOverride)
				saveType = getSaveType(&g_oafConfig, romSize, filePath);
			else
				saveType = detectSaveType(romSize, g_oafConfig.defaultSave);

			patchRom(romFilePath, &romSize);
			free(romFilePath);
			const u32 patchEnd = __getCcnt();
			bootDiag.patchCycles = patchEnd - loadEnd;

			// Virtual link cable: locate the Pokémon Gen-3 link functions on the
			// pristine ROM (before the SIO scanner patches instructions) and apply
			// the SWI hooks once the shim blob is in the cave.
			LinkCableHooks cableHooks;
			bool cableLocated = false;
			memset(&cableHooks, 0, sizeof(cableHooks));
			if(g_oafConfig.wirelessShim)
				cableLocated = linkCableLocate((const u8*)LGY_ROM_LOC, romSize, &cableHooks);

			// Probe 4: shim RFU (descritor OAFLRFU1 + tabela de sites) ou probe 3
			// (descritor OAFLSWH1). Com wirelessShim=true, qualquer ROM e'
			// varrida pelo scanner C (tabela v3/v2). O hook SWI via PXI e'
			// instalado apos o switchMode.
			u32 swiHookAddr = setupRfuShim((const u32*)LGY_ROM_LOC, romSize);
			if(swiHookAddr != 0u) bootDiag.source = 1u;
			if(swiHookAddr == 0u && g_oafConfig.wirelessShim)
			{
				swiHookAddr = setupRfuShimScanned((const u8*)LGY_ROM_LOC, romSize, &bootDiag);
				if(swiHookAddr != 0u) bootDiag.source = 2u;
			}
			if(swiHookAddr != 0u && cableLocated && bootDiag.source == 2u &&
			   linkCableApply((u8*)LGY_ROM_LOC, romSize, &cableHooks))
			{
				bootDiag.cable = 1u;
				bootDiag.cableFp = cableHooks.emeraldFrlg ? 2u : 1u;
				bootDiag.cableLo = cableHooks.cableLo;
				bootDiag.cableHi = cableHooks.cableHi;
			}
			if(swiHookAddr == 0u)
			{
				swiHookAddr = findSwiHookHandler((const u32*)LGY_ROM_LOC, romSize);
				if(swiHookAddr != 0u) bootDiag.source = 3u;
			}
			const u32 shimEnd = __getCcnt();
			bootDiag.scanCycles = shimEnd - patchEnd;
			bootDiag.handler = swiHookAddr;

			// Set audio output and volume.
			CODEC_setAudioOutput(g_oafConfig.audioOut);
			CODEC_setVolumeOverride(g_oafConfig.volume);

			// Prepare ARM9 for GBA mode + save loading.
			res = LGY_prepareGbaMode(g_oafConfig.directBoot, saveType, filePath);
			bootDiag.prepareCycles = __getCcnt() - shimEnd;
			__setPmnc(pmnc);
			// Wi-Fi transport bring-up runs on core 0 before core 1 starts so
			// firmware upload/scan/association never stalls the GBA link channel.
			if(res == RES_OK && g_oafConfig.wirelessShim &&
			   g_oafConfig.wirelessTransport == OAF_WIRELESS_TRANSPORT_WIFI)
				(void)OAF_wifiPrepare();
			if(g_oafConfig.irDebugLog) writeBootDebugLog(&bootDiag);
			if(res == RES_OK)
			{
				// The link channel needs core 1 which is otherwise used for color profiles.
				if(g_oafConfig.linkChannel) g_oafConfig.colorProfile = 0;

				// Initialize video output (frame capture, post processing ect.).
				g_frameReadyEvent = OAF_videoInit();

				// Setup button overrides.
				const u32 *const maps = g_oafConfig.buttonMaps;
				u16 overrides = 0;
				for(unsigned i = 0; i < 10; i++)
					if(maps[i] != 0) overrides |= 1u<<i;
				LGY11_selectInput(overrides);
				if(g_oafConfig.linkChannel) OAF_linkInit(overrides, g_oafConfig.irDebugLog);

				// Sync LgyCap start with LCD VBlank.
				GFX_waitForVBlank0();
				LGY11_switchMode();

				// Probe 3: instala o hook SWI via PXI (ARM11 -> ARM9 escreve a7_vector).
				if(swiHookAddr != 0u)
				{
					PXI_sendCmd(IPC_CMD9_SET_GBA_SWI_HOOK, (u32*)&swiHookAddr, 1);
				}
			}
		} while(0);
	}
	else res = RES_OUT_OF_MEM;

	free(filePath);

	return res;
}

static void writeBootDebugLog(const ShimBootDiag *const bd)
{
	char buf[768];
	memset(buf, ' ', sizeof(buf)); // avoid stale tail (fsQuickWrite doesn't truncate)
	const u32 cycPerMs = bd->cpuMhz * 1000u;
	const u32 div = cycPerMs ? cycPerMs : 268000u;
	const u32 loadMs = bd->loadCycles / div;
	const u32 patchMs = bd->patchCycles / div;
	const u32 scanMs = bd->scanCycles / div;
	const u32 prepMs = bd->prepareCycles / div;
	OafWifiDiag wd;
	OAF_wifiGetDiag(&wd);
	const u32 n = ee_snprintf(buf, sizeof(buf),
		"boot rom=%u wirelessShim=%u linkChannel=%u irDebugLog=%u colorProfile=%u build=%u cpuMhz=%u\n"
		"shim source=%u handler=%08X cycles load=%u patch=%u scan=%u prepare=%u ms load=%u patch=%u scan=%u prepare=%u\n"
		"scan count=%u dropped=%u pendingHits=%u cap=%u retried=%u v3=%u thumbCls=%u armCls=%u mallocFail=%u\n"
		"wifi transport=%u prepared=%u active=%u err=%u '%s' fw=%u ar.st=%u arErr=%u busErr=%u st=%u stErr=%u ip=%08X sdclk=%02X sdCErr=%u sdDErr=%u sdTO=%u\n"
		"wifi.local mode=%u ibss rc=%u ev=%u err=%u ap rc=%u v=%02X ev=%u err=%u p2p rc=%u err=%u assert=%u\n"
		"cable=%u fp=%u lo=%08X hi=%08X\n",
		(unsigned)bd->romSize, (unsigned)g_oafConfig.wirelessShim,
		(unsigned)g_oafConfig.linkChannel, (unsigned)g_oafConfig.irDebugLog,
		(unsigned)(g_oafConfig.linkChannel ? 0u : g_oafConfig.colorProfile),
		(unsigned)bd->buildRelease, (unsigned)bd->cpuMhz,
		(unsigned)bd->source, (unsigned)bd->handler,
		(unsigned)bd->loadCycles, (unsigned)bd->patchCycles,
		(unsigned)bd->scanCycles, (unsigned)bd->prepareCycles,
		(unsigned)loadMs, (unsigned)patchMs, (unsigned)scanMs, (unsigned)prepMs,
		(unsigned)bd->count, (unsigned)bd->dropped, (unsigned)bd->pendingHits,
		(unsigned)bd->cap, (unsigned)bd->retried, (unsigned)bd->v3,
		(unsigned)bd->thumbCls, (unsigned)bd->armCls, (unsigned)bd->mallocFail,
		(unsigned)g_oafConfig.wirelessTransport, (unsigned)wd.prepared,
		(unsigned)wd.active, (unsigned)wd.errorStage, wd.error,
		(unsigned)wd.fwMainSize, (unsigned)wd.arStage, (unsigned)wd.arLastError,
		(unsigned)wd.arBusErrors, (unsigned)wd.stStage, (unsigned)wd.stLastError,
		(unsigned)wd.ip, (unsigned)wd.sdioClockDiv & 0xFFu,
		(unsigned)wd.sdioCmdErrors, (unsigned)wd.sdioDataErrors, (unsigned)wd.sdioTimeouts,
		(unsigned)wd.localMode, (unsigned)wd.localIbssRc, (unsigned)wd.localIbssEvents,
		(unsigned)wd.localIbssCmdErrors, (unsigned)wd.localApRc,
		(unsigned)wd.localApVariant, (unsigned)wd.localApEvents,
		(unsigned)wd.localApCmdErrors, (unsigned)wd.localP2pRc,
		(unsigned)wd.localP2pCmdErrors, (unsigned)wd.localFwAsserted,
		(unsigned)bd->cable, (unsigned)bd->cableFp,
		(unsigned)bd->cableLo, (unsigned)bd->cableHi);
	if(n < sizeof(buf)) buf[n] = '\n'; // replace NUL; rest stays spaces
	fsQuickWrite("boot_debug.txt", buf, sizeof(buf));
}

static void writeIrDebugLog(const u32 frame)
{
	OafLinkDiag d;
	OAF_linkGetDiag(&d);
	char buf[2048]; // worst-case width of all diagnostic lines
	memset(buf, ' ', sizeof(buf)); // avoid stale tail (fsQuickWrite doesn't truncate)
	// Event ring: 16 x 16-bit events packed two per word, oldest first.
	const u32 *const evp = d.shimDiag.rfuEvPack;
	const u32 n = ee_snprintf(buf, sizeof(buf),
		"frame=%u core1=%u link.frames=%u crc=%u to=%u ab=%u gl=%u st=%u act=%u cmd=%02X pos=%u out=%04X\n"
		"rfu.id=%u sent=%u sendErr=%u recv=%u drop=%u q=%u\n"
		"ir.ready=%u txAct=%u txFrames=%u txDrop=%u txBytes=%u txQOvf=%u txQ=%u txLen=%u txPos=%u\n"
		"ir.rxBytes=%u rxDel=%u badF=%u badCrc=%u i2cErr=%u irq=%u\n"
		"shim.v=%u seq=%u traps=%u ticks=%u lr=%08X spsr=%08X imm=%02X siocnt=%04X rcnt=%04X\n"
		"shim.rfu com=%u st=%u cmd=%02X plen=%u host=%04X cli=%04X/%u hid=%04X qc=%u peers=%u\n"
		"shim.hs h0=%08X ttl=%u cli=%08X lp=%08X ic=%08X cp=%08X cnt=%08X %08X %08X %08X %08X %08X %08X %08X %08X %08X\n"
		"shim.ev seq=%u %04X %04X %04X %04X %04X %04X %04X %04X %04X %04X %04X %04X %04X %04X %04X %04X\n"
		"shim.net fl=%u sent=%u recv=%u sErr=%u pErr=%u lseq=%u lret=%u lre=%u now=%u retry=%u next=%u dSent=%u\n"
		"wifi transport=%u prepared=%u active=%u err=%u ar.st=%u arErr=%u busErr=%u fw=%08X htcC=%u txF=%u assert=%u sdclk=%02X sdCErr=%u sdDErr=%u sdTO=%u\n"
		"wifi.st stage=%u err=%u ev=%u scan=%u bss=%u link=%u disc=%08X cmdErr=%u/%u ch=%u rssi=%d sec=%u wpa=%u m1=%u m3=%u mic=%u gtk=%u cmp=%u\n"
		"wifi.net ip=%08X mask=%08X gw=%08X mac=%08X/%04X tx=%u rx=%u bad=%u drop=%u arp=%u dhcp=%u\n"
		"wifi.udp tx=%u uni=%u bc=%u fb=%u err=%u rx=%u del=%u ign=%u own=%u bad=%u err2=%u qdrop=%u polls=%u\n",
		(unsigned)frame, (unsigned)d.core1Loops,
		(unsigned)d.linkFrames, (unsigned)d.linkCrcErrors, (unsigned)d.linkTimeouts,
		(unsigned)d.linkAborts, (unsigned)d.linkGlitches,
		(unsigned)d.linkState, (unsigned)d.linkActive, (unsigned)d.linkLastCmd & 0xFFu,
		(unsigned)d.linkPos, (unsigned)d.linkOut & 0xFFFFu,
		(unsigned)d.rfuId, (unsigned)d.rfuSent, (unsigned)d.rfuSendErrors,
		(unsigned)d.rfuReceived, (unsigned)d.rfuDropped, (unsigned)d.rfuQueued,
		(unsigned)d.irReady, (unsigned)d.irTxActive, (unsigned)d.irTxFramesSent,
		(unsigned)d.irTxFramesDropped, (unsigned)d.irTxBytes,
		(unsigned)d.irTxQueueOverflow, (unsigned)d.irTxQueueCount,
		(unsigned)d.irTxLen, (unsigned)d.irTxPos,
		(unsigned)d.irRxBytes, (unsigned)d.irRxDelivered, (unsigned)d.irRxBadFrame,
		(unsigned)d.irRxBadCrc, (unsigned)d.irI2cErrors, (unsigned)d.irIrqCount,
		(unsigned)d.shimDiagValid, (unsigned)d.shimDiag.seq,
		(unsigned)d.shimDiag.trapCount, (unsigned)d.shimDiag.ticks,
		(unsigned)d.shimDiag.lastTrapLr, (unsigned)d.shimDiag.lastTrapSpsr,
		(unsigned)d.shimDiag.lastTrapImm & 0xFFu,
		(unsigned)d.shimDiag.siocnt & 0xFFFFu, (unsigned)d.shimDiag.rcnt & 0xFFFFu,
		(unsigned)d.shimDiag.rfuComstate, (unsigned)d.shimDiag.rfuState,
		(unsigned)d.shimDiag.rfuCmd & 0xFFu, (unsigned)d.shimDiag.rfuPlen & 0xFFu,
		(unsigned)d.shimDiag.rfuHostDevid & 0xFFFFu,
		(unsigned)d.shimDiag.rfuClientDevid & 0xFFFFu,
		(unsigned)d.shimDiag.rfuClientClnum & 0xFFFFu,
		(unsigned)d.shimDiag.rfuClientHostId & 0xFFFFu,
		(unsigned)d.shimDiag.rfuClientQcount, (unsigned)d.shimDiag.rfuPeerValid,
		(unsigned)d.shimDiag.rfuHostClient0NetDevid, (unsigned)d.shimDiag.rfuHostClient0Ttl,
		(unsigned)d.shimDiag.rfuClientReqidHostId, (unsigned)d.shimDiag.rfuLinkPwrLast,
		(unsigned)d.shimDiag.rfuIsConnLast, (unsigned)d.shimDiag.rfuCompLast,
		(unsigned)d.shimDiag.rfuCntA, (unsigned)d.shimDiag.rfuCntB,
		(unsigned)d.shimDiag.rfuCntC, (unsigned)d.shimDiag.rfuCntD,
		(unsigned)d.shimDiag.rfuCntE, (unsigned)d.shimDiag.rfuCntF,
		(unsigned)d.shimDiag.rfuCntG, (unsigned)d.shimDiag.rfuCntH,
		(unsigned)d.shimDiag.rfuCntI, (unsigned)d.shimDiag.rfuCntJ,
		(unsigned)d.shimDiag.rfuEvSeq,
		(unsigned)(evp[0] & 0xFFFFu), (unsigned)(evp[0] >> 16),
		(unsigned)(evp[1] & 0xFFFFu), (unsigned)(evp[1] >> 16),
		(unsigned)(evp[2] & 0xFFFFu), (unsigned)(evp[2] >> 16),
		(unsigned)(evp[3] & 0xFFFFu), (unsigned)(evp[3] >> 16),
		(unsigned)(evp[4] & 0xFFFFu), (unsigned)(evp[4] >> 16),
		(unsigned)(evp[5] & 0xFFFFu), (unsigned)(evp[5] >> 16),
		(unsigned)(evp[6] & 0xFFFFu), (unsigned)(evp[6] >> 16),
		(unsigned)(evp[7] & 0xFFFFu), (unsigned)(evp[7] >> 16),
		(unsigned)d.shimDiag.netFlags, (unsigned)d.shimDiag.netSent,
		(unsigned)d.shimDiag.netReceived, (unsigned)d.shimDiag.netSendErrors,
		(unsigned)d.shimDiag.netPollErrors, (unsigned)d.shimDiag.netLinkSeq,
		(unsigned)d.shimDiag.netLinkRetries, (unsigned)d.shimDiag.netLinkReReads,
		(unsigned)d.shimDiag.netNowTicks, (unsigned)d.shimDiag.netRetryAfter,
		(unsigned)d.shimDiag.netNextPoll, (unsigned)d.shimDiag.diagSent,
		(unsigned)d.wirelessTransport, (unsigned)d.wifi.prepared, (unsigned)d.wifi.active,
		(unsigned)d.wifi.errorStage, (unsigned)d.wifi.arStage, (unsigned)d.wifi.arLastError,
		(unsigned)d.wifi.arBusErrors, (unsigned)d.wifi.arFwVersion,
		(unsigned)d.wifi.arHtcCredit, (unsigned)d.wifi.arHtcTxFrames,
		(unsigned)d.wifi.arFwAsserted, (unsigned)d.wifi.sdioClockDiv & 0xFFu,
		(unsigned)d.wifi.sdioCmdErrors, (unsigned)d.wifi.sdioDataErrors,
		(unsigned)d.wifi.sdioTimeouts,
		(unsigned)d.wifi.stStage, (unsigned)d.wifi.stLastError,
		(unsigned)d.wifi.stEvents, (unsigned)d.wifi.stScanEvents,
		(unsigned)d.wifi.stBssCount, (unsigned)d.wifi.stLinkUp,
		(unsigned)d.wifi.stDisconnectReason, (unsigned)d.wifi.stCmdErrors,
		(unsigned)d.wifi.stLastCmdError, (unsigned)d.wifi.stChannel,
		(int)(s32)d.wifi.stRssi, (unsigned)d.wifi.stSec, (unsigned)d.wifi.stUseWpa,
		(unsigned)d.wifi.stWpaM1, (unsigned)d.wifi.stWpaM3,
		(unsigned)d.wifi.stWpaMicErrors, (unsigned)d.wifi.stWpaHaveGtk,
		(unsigned)d.wifi.stWpaComplete,
		(unsigned)d.wifi.ip, (unsigned)d.wifi.mask, (unsigned)d.wifi.gw,
		(unsigned)d.wifi.mac0, (unsigned)d.wifi.mac1,
		(unsigned)d.wifi.netTxFrames, (unsigned)d.wifi.netRxFrames,
		(unsigned)d.wifi.netRxBad, (unsigned)d.wifi.netTxDrops,
		(unsigned)d.wifi.netArpReq, (unsigned)d.wifi.netRxDhcp,
		(unsigned)d.wifi.udpTxPackets, (unsigned)d.wifi.udpTxUnicast,
		(unsigned)d.wifi.udpTxBroadcast, (unsigned)d.wifi.udpTxFallback,
		(unsigned)d.wifi.udpTxErrors, (unsigned)d.wifi.udpRxPackets,
		(unsigned)d.wifi.udpRxDelivered, (unsigned)d.wifi.udpRxIgnored,
		(unsigned)d.wifi.udpRxOwn, (unsigned)d.wifi.udpRxBad,
		(unsigned)d.wifi.udpRxErrors, (unsigned)d.wifi.queueDropped,
		(unsigned)d.wifi.polls);
	if(n < sizeof(buf)) buf[n] = '\n'; // replace NUL; rest stays spaces
	fsQuickWrite("ir_debug.txt", buf, sizeof(buf));
}

void oafUpdate(void)
{
	const u32 *const maps = g_oafConfig.buttonMaps;
	const u32 kHeld = hidKeysHeld();
	u16 pressed = 0;
	for(unsigned i = 0; i < 10; i++)
	{
		if((kHeld & maps[i]) != 0)
			pressed |= 1u<<i;
	}
	if(g_oafConfig.linkChannel) OAF_linkSetInputState(pressed);
	else                        LGY11_setInputState(pressed);

	CODEC_runHeadphoneDetection();
	updateBacklight();
	waitForEvent(g_frameReadyEvent);
	clearEvent(g_frameReadyEvent);

	if(g_oafConfig.irDebugLog)
	{
		static u32 gbaFrames = 0;
		if((gbaFrames++ & 15u) == 0u) writeIrDebugLog(gbaFrames);
	}
}

void oafFinish(void)
{
	OAF_linkExit();

	// frameReadyEvent deleted by this function.
	OAF_videoExit();
	g_frameReadyEvent = 0;
	LGY11_deinit();
}