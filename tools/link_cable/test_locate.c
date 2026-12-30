/*
 * Host test/tool for the virtual link cable fingerprint scanner and patcher.
 * Reads a GBA ROM from disk (never bundled with the repository), runs
 * linkCableLocate(), optionally linkCableApply() on an in-memory copy and
 * prints the patched hooks. Usage: test_locate [--apply] rom.gba [...]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "arm11/link_cable.h"
#include "shim_config.h"

static unsigned g_failures;

static unsigned char *readFile(const char *const path, unsigned *const size)
{
	FILE *const f = fopen(path, "rb");
	if(f == NULL) { printf("FAIL open %s\n", path); g_failures++; return NULL; }
	fseek(f, 0, SEEK_END);
	const long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	if(n <= 0 || n > 32 * 1024 * 1024) { fclose(f); printf("FAIL size %s\n", path); g_failures++; return NULL; }
	unsigned char *const buf = (unsigned char*)malloc((size_t)n + 0x200000u);
	if(buf == NULL) { fclose(f); g_failures++; return NULL; }
	const size_t got = fread(buf, 1, (size_t)n, f);
	fclose(f);
	if(got != (size_t)n) { free(buf); g_failures++; return NULL; }
	*size = (unsigned)n;
	return buf;
}

int main(int argc, char **argv)
{
	int apply = 0;
	int first = 1;
	if(argc > 1 && strcmp(argv[1], "--apply") == 0) { apply = 1; first = 2; }
	for(int a = first; a < argc; a++)
	{
		unsigned size = 0;
		unsigned char *const rom = readFile(argv[a], &size);
		if(rom == NULL) continue;
		LinkCableHooks h;
		const bool ok = linkCableLocate(rom, size, &h);
		printf("%s: %s", argv[a], ok ? "MATCH" : "no match");
		if(ok)
		{
			printf(" fp=%s disable=%06X enable=%06X lm1=%06X getMpid=%06X lm2=%06X sioMsi=%06X"
			       " gLink=%08X wct=%08X rfuMpid=%08X range=%06X..%06X",
			       h.emeraldFrlg ? "EF" : "RS", h.fn[0], h.fn[1], h.fn[2], h.fn[3],
			       h.fn[4], h.fn[5], h.gLink, h.wirelessCommType, h.rfuGetMultiplayerId,
			       h.cableLo, h.cableHi);
			if(apply)
			{
				// Simulate the ROM/cave window at a 32 MiB buffer base so
				// SHIM_CABLE_CFG_ADDR (0x09F07F00) lands inside the buffer.
				unsigned char *const window = (unsigned char*)calloc(1, 32u * 1024u * 1024u);
				if(window == NULL) { g_failures++; free(rom); continue; }
				memcpy(window, rom, size);
				const bool ap = linkCableApply(window, size, &h);
				const ShimCableConfig *const cfg = (const ShimCableConfig*)(const void*)(
					window + (SHIM_CABLE_CFG_ADDR - 0x08000000u));
				printf(" apply=%d trunc=%04X/%04X/%04X/%04X lm2=%04X/%04X/%08X cfg=%08X/%u/%08X/%08X/%08X",
				       ap,
				       window[h.fn[0]] | (window[h.fn[0] + 1] << 8),
				       window[h.fn[1]] | (window[h.fn[1] + 1] << 8),
				       window[h.fn[2]] | (window[h.fn[2] + 1] << 8),
				       window[h.fn[3]] | (window[h.fn[3] + 1] << 8),
				       window[h.fn[4] + 0x3c] | (window[h.fn[4] + 0x3d] << 8),
				       window[h.fn[4] + 0x3e] | (window[h.fn[4] + 0x3f] << 8),
				       (unsigned)(window[h.fn[4] + 0x40] | (window[h.fn[4] + 0x41] << 8) |
				                  (window[h.fn[4] + 0x42] << 16) | (window[h.fn[4] + 0x43] << 24)),
				       cfg->magic, cfg->flags, cfg->gLinkAddr, cfg->wirelessCommTypeAddr,
				       cfg->rfuGetMultiplayerIdAddr);
				if(!ap || window[h.fn[0]] != 0x60 || window[h.fn[0] + 1] != 0xDF ||
				   window[h.fn[1]] != 0x61 || window[h.fn[2]] != 0x62 ||
				   window[h.fn[3]] != 0x63 || cfg->magic != SHIM_CABLE_CFG_MAGIC)
					g_failures++;
				free(window);
			}
		}
		printf("\n");
		free(rom);
	}
	if(g_failures) { printf("%u FAILURE(S)\n", g_failures); return 1; }
	printf("OK\n");
	return 0;
}
