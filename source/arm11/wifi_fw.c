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

#include <stdlib.h>
#include <string.h>
#include "arm11/wifi_fw.h"
#include "arm11/fmt.h"
#include "fs.h"

typedef struct
{
	const char *name;
	u32 minSize;
	u32 maxSize;
	bool required;
	u8 **dst;
	u32 *sizeOut;
} FwEntry;

static bool loadFile(const FwEntry *const e, const char *const baseDir,
                     char *const err, const unsigned errCap)
{
	char path[128];
	ee_snprintf(path, sizeof(path), "%s/%s", baseDir, e->name);

	FHandle f;
	Result res = fOpen(&f, path, FA_OPEN_EXISTING | FA_READ);
	if(res != RES_OK)
	{
		if(e->required)
		{
			ee_snprintf(err, errCap, "missing %s", e->name);
			return false;
		}
		return true;
	}

	const u32 size = fSize(f);
	if(size < e->minSize || size > e->maxSize)
	{
		fClose(f);
		ee_snprintf(err, errCap, "bad size %s (%u)", e->name, (unsigned)size);
		return false;
	}

	u8 *const buf = (u8*)malloc(size);
	if(buf == NULL)
	{
		fClose(f);
		ee_snprintf(err, errCap, "out of memory for %s", e->name);
		return false;
	}
	u32 read = 0;
	res = fRead(f, buf, size, &read);
	fClose(f);
	if(res != RES_OK || read != size)
	{
		free(buf);
		ee_snprintf(err, errCap, "read failed %s (%u/%u)", e->name, (unsigned)read, (unsigned)size);
		return false;
	}
	*e->dst = buf;
	*e->sizeOut = size;
	return true;
}

void wifiFwFree(WifiFw *const fw)
{
	if(fw == NULL) return;
	free(fw->stubData);
	free(fw->stubCode);
	free(fw->database);
	free(fw->mainType1);
	free(fw->mainType4);
	free(fw->mainType5);
	memset(fw, 0, sizeof(*fw));
}

bool wifiFwLoad(WifiFw *const fw, const u8 requestedType, char *const err, const unsigned errCap)
{
	if(fw == NULL) return false;
	memset(fw, 0, sizeof(*fw));
	if(err != NULL && errCap > 0) err[0] = '\0';

	// Type4 is required: the NWM database BDIFF patch is relocated for the
	// type4 main image (type1 with this database fails right after BMI_DONE;
	// type5 has no normal station mode). Alternate mains are only loaded when
	// explicitly requested to keep the boot heap footprint small.
	const bool wantT1 = requestedType == 1u;
	const bool wantT5 = requestedType == 5u;
	const FwEntry entries[] = {
		{"stubdata.bin",   WIFI_FW_STUBDATA_SIZE, WIFI_FW_STUBDATA_SIZE, true,  &fw->stubData,  &fw->stubDataSize},
		{"stubcode.bin",   WIFI_FW_STUBCODE_SIZE, WIFI_FW_STUBCODE_SIZE, true,  &fw->stubCode,  &fw->stubCodeSize},
		{"database.bin",   WIFI_FW_DATABASE_SIZE, WIFI_FW_DATABASE_SIZE, true,  &fw->database,  &fw->databaseSize},
		{"main_type4.bin", WIFI_FW_MAIN_MIN_SIZE, WIFI_FW_MAIN_MAX_SIZE, true,  &fw->mainType4, &fw->mainType4Size},
		{"main_type1.bin", WIFI_FW_MAIN_MIN_SIZE, WIFI_FW_MAIN_MAX_SIZE, false, &fw->mainType1, &fw->mainType1Size},
		{"main_type5.bin", WIFI_FW_MAIN_MIN_SIZE, WIFI_FW_MAIN_MAX_SIZE, false, &fw->mainType5, &fw->mainType5Size},
	};

	for(unsigned i = 0; i < sizeof(entries) / sizeof(entries[0]); i++)
	{
		if(&fw->mainType1 == entries[i].dst && !wantT1) continue;
		if(&fw->mainType5 == entries[i].dst && !wantT5) continue;
		if(!loadFile(&entries[i], WIFI_FW_DIR, err, errCap))
		{
			wifiFwFree(fw);
			return false;
		}
	}
	return true;
}

const u8 *wifiFwGetMain(const WifiFw *const fw, const u8 requested, u32 *const sizeOut)
{
	if(fw == NULL) return NULL;

	const u8 *img = NULL;
	u32 size = 0;
	if(requested == 1u && fw->mainType1 != NULL) { img = fw->mainType1; size = fw->mainType1Size; }
	else if(requested == 5u && fw->mainType5 != NULL) { img = fw->mainType5; size = fw->mainType5Size; }
	else if(fw->mainType4 != NULL) { img = fw->mainType4; size = fw->mainType4Size; }
	else if(fw->mainType1 != NULL) { img = fw->mainType1; size = fw->mainType1Size; }

	if(sizeOut != NULL) *sizeOut = size;
	return img;
}
