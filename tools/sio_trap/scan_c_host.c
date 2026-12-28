// Host test CLI for the C SIO scanner (source/arm11/scan_sio.c).
// Build: gcc -std=c99 -O2 -I../../include scan_c_host.c ../../source/arm11/scan_sio.c -o scan_c_host
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "arm11/scan_sio.h"

int main(int argc, char **argv)
{
	if(argc < 2)
	{
		fprintf(stderr, "uso: %s ROM.gba [--base 0x08000000]\n", argv[0]);
		return 2;
	}
	uint32_t base = 0x08000000u;
	for(int i = 2; i < argc; i++)
		if(strcmp(argv[i], "--base") == 0 && i + 1 < argc)
			base = (uint32_t)strtoul(argv[++i], NULL, 0);

	FILE *f = fopen(argv[1], "rb");
	if(!f) { perror("fopen"); return 2; }
	fseek(f, 0, SEEK_END);
	long fsz = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *rom = (uint8_t*)malloc((size_t)fsz);
	if(!rom) { fclose(f); return 2; }
	if(fread(rom, 1, (size_t)fsz, f) != (size_t)fsz) { fclose(f); free(rom); return 2; }
	fclose(f);

	static SioSite sites[65536];
	SioScanList list = { sites, 65536u, 0u, 0u, 0u };
	sioScanRom(rom, (uint32_t)fsz, base, &list);

	for(uint32_t i = 0; i < list.count; i++)
	{
		const SioSite *const s = &sites[i];
		printf("%s %08X %08X %08X %u %u %u %u %u %u %u %d %u\n",
		       s->mode ? "arm" : "thumb", (unsigned)s->address, (unsigned)s->rawInsn,
		       (unsigned)s->effectiveAddr, (unsigned)s->size, (unsigned)s->load,
		       (unsigned)s->signedLoad, (unsigned)s->cond, (unsigned)s->rd,
		       (unsigned)s->baseReg, (unsigned)s->writeback, (int)s->offset,
		       (unsigned)s->swp);
	}
	fprintf(stderr, "count=%u dropped=%u pendingHits=%u\n",
	        (unsigned)list.count, (unsigned)list.dropped, (unsigned)list.pendingHits);
	free(rom);
	return 0;
}
