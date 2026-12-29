#pragma once

/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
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

// Loader for the AR6014 Wi-Fi firmware blobs extracted from the console's own
// NWM system title (see tools/wifi/extract_nwm.py). The blobs live on the SD
// card under sdmc:/3ds/open_agb_firm/wifi/ and are never distributed with the
// firmware. Layout of the directory:
//   stubdata.bin, stubcode.bin, database.bin, main_type4.bin (required);
//   main_type1.bin / main_type5.bin are optional alternates loaded only when
//   wifiFirmwareType selects them.

#include <stdbool.h>
#include <stdint.h>
#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_FW_DIR           "sdmc:/3ds/open_agb_firm/wifi"
#define WIFI_FW_STUBDATA_SIZE 0x38u
#define WIFI_FW_STUBCODE_SIZE 0x316u
#define WIFI_FW_DATABASE_SIZE 0x1E8u
#define WIFI_FW_MAIN_MIN_SIZE 0x400u
#define WIFI_FW_MAIN_MAX_SIZE 0x20000u

typedef struct WifiFw
{
	u8 *stubData;
	u32 stubDataSize;
	u8 *stubCode;
	u32 stubCodeSize;
	u8 *database;
	u32 databaseSize;
	u8 *mainType1;
	u32 mainType1Size;
	u8 *mainType4;
	u32 mainType4Size;
	u8 *mainType5;
	u32 mainType5Size;
} WifiFw;

// Loads the firmware blobs from WIFI_FW_DIR into heap buffers. main_type4.bin
// is always required (the NWM database BDIFF patch is relocated for it); an
// alternate main_type1.bin/main_type5.bin is loaded only when requestedType is
// 1 or 5 and the file exists. On failure all allocations are released, *fw is
// zeroed and err receives a short reason.
bool wifiFwLoad(WifiFw *fw, u8 requestedType, char *err, unsigned errCap);
void wifiFwFree(WifiFw *fw);

// Selects a main firmware image: requested 0 = auto (type4, the only image
// compatible with the NWM database BDIFF patch), 1/4/5 = that type if loaded
// (falls back to type4 otherwise). Returns NULL when no main image is loaded.
const u8 *wifiFwGetMain(const WifiFw *fw, u8 requested, u32 *sizeOut);

#ifdef __cplusplus
}
#endif
