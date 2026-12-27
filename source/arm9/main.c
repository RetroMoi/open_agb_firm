/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2021 derrek, profi200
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

// Experimental hardware probe (Marco 2b): ARM9 mailbox service.
// Runs while GBA mode is active and accesses the GBA EWRAM window at 0x080FF000.
// Only armed after the GBA mode switch (IPC_CMD9_PROBE_ARM) so the upper AHB RAM
// (used as ARM9 heap before GBA mode) is not touched while the firmware boots.
//
// The mailbox page (0x080FF000..0x080FFFFF) is remapped as uncached/non-buffered
// through MPU region 3 (which normally covers VRAM, unused by the ARM9). This
// avoids D-cache coherency problems with the ARM7 and bus-heavy cache invalidation.

#include "types.h"
#include "mem_map.h"
#include "arm.h"
#include "arm9/drivers/lgy9.h"
#include "drivers/cache.h"
#include "probe_mb.h"


#define GBA_VECTOR_BIOS_RESET  (0xEA000018u) // b 0x78 (reset -> BIOS reset path)
#define GBA_VECTOR_BIOS_SWI    (0xEA00004Cu) // b 0x140 (SWI -> BIOS handler)
#define GBA_VECTOR_BIOS_FIQ    (0xE59FD1A0u) // ldr pc, [pc, #0x1A0] (BIOS FIQ)
#define GBA_VECTOR_SWI_HOOK    (0xE59FF00Cu) // ldr pc, [pc, #0x0C] -> slot 0x1C

#define MAILBOX_PAGE_BASE      (0x080FF000u)
#define MPU_REGION_4KiB        (0b01011u)

#define PROBE_IWRAM_MARKER_A9  (0x080BFC00u) // GBA 0x03007C00 -> ARM9 IWRAM window.
#define PROBE_IWRAM_MARKER_GBA (0x03007C00u)
#define PROBE_IWRAM_MARKER_VAL (0xDEADC0DEu)

static volatile bool g_probeArmed = false;
static volatile u32 g_probeCount = 0;
static volatile u32 g_probeHbCount = 0;


// Called from the PXI IRQ handler (IPC_CMD9_PROBE_ARM), sent by ARM11 right
// after LGY11_switchMode().
void arm9ProbeArm(void)
{
	g_probeArmed = true;
}

// Called from the PXI IRQ handler (IPC_CMD9_PROBE_QUERY). Fills 8 u32 for the
// ARM11 diagnostic print: [armed, count, hbCount, magic, reqSeq, hb, iwramMarker, ackSeq].
void arm9ProbeQuery(u32 *const out)
{
	out[0] = g_probeArmed ? 1u : 0u;
	out[1] = g_probeCount;
	out[2] = g_probeHbCount;
	out[3] = *(volatile u32*)(PROBE_MB_A9_ADDR + 0u);
	out[4] = *(volatile u32*)(PROBE_MB_A9_ADDR + 4u);
	out[5] = *(volatile u32*)PROBE_HB_A9_ADDR;
	out[6] = *(volatile u32*)PROBE_IWRAM_MARKER_A9;
	out[7] = *(volatile u32*)(PROBE_MB_A9_ADDR + 32u);
}

// Remaps MPU region 3 to cover the mailbox page as uncached/non-buffered.
// Region 3 originally covers VRAM (0x18000000), which the ARM9 does not touch
// while running the probe. Region 3 has higher priority than region 1 (AHB RAM).
static void makeMailboxPageUncached(void)
{
	// Discard any stale (possibly dirty) D-cache lines for this page from the
	// pre-GBA-mode ARM9 heap before changing the attributes. Aligned range:
	// no clean of boundary lines, only invalidation.
	invalidateDCacheRange((const void*)MAILBOX_PAGE_BASE, 0x1000u);

	const u32 region = MAILBOX_PAGE_BASE | (MPU_REGION_4KiB << 1) | 1u;
	__asm__ volatile("mcr p15, 0, %0, c6, c3, 0" :: "r"(region) : "memory");

	u32 v;
	__asm__ volatile("mrc p15, 0, %0, c2, c0, 0" : "=r"(v));
	v &= ~(1u << 3); // Data cacheable: region 3 = no.
	__asm__ volatile("mcr p15, 0, %0, c2, c0, 0" :: "r"(v) : "memory");

	__asm__ volatile("mrc p15, 0, %0, c3, c0, 0" : "=r"(v));
	v &= ~(1u << 3); // Write bufferable: region 3 = no.
	__asm__ volatile("mcr p15, 0, %0, c3, c0, 0" :: "r"(v) : "memory");

	__asm__ volatile("mcr p15, 0, %0, c7, c10, 4" :: "r"(0) : "memory"); // Drain write buffer.
}

static void handleProbeRequest(ProbeMailbox *const mb)
{
	const u32 cmd = mb->cmd;
	const u32 a0  = mb->arg0;
	const u32 a1  = mb->arg1;
	const u32 a2  = mb->arg2;

	u32 status = PROBE_STATUS_OK;
	u32 r0 = 0, r1 = 0, r2 = 0, r3 = 0;

	switch(cmd)
	{
		case PROBE_CMD_PING:
			r0 = a0 + 1u;
			r1 = a0 ^ 0xA5A5A5A5u;
			r2 = a1 + a2;
			r3 = ~a0;
			break;

		case PROBE_CMD_SET_SWI:
		{
			Lgy9 *const lgy9 = getLgy9Regs();
			// Reset vector de volta para o caminho da BIOS (o stub de direct
			// boot usava o slot 7 como ponteiro; restauramos o slot 0).
			lgy9->a7_vector[0] = GBA_VECTOR_BIOS_RESET;
			lgy9->a7_vector[7] = a0;                // slot 0x1C: endereco do handler
			__asm__ volatile("" ::: "memory");
			lgy9->a7_vector[2] = GBA_VECTOR_SWI_HOOK; // slot 0x08: ldr pc,[pc,#0x0C]
			__asm__ volatile("" ::: "memory");
			r0 = lgy9->a7_vector[2];
			r1 = lgy9->a7_vector[7];
			r2 = lgy9->a7_vector[0];
			r3 = lgy9->a7_vector[6];
			break;
		}

		case PROBE_CMD_CLR_SWI:
		{
			Lgy9 *const lgy9 = getLgy9Regs();
			lgy9->a7_vector[2] = GBA_VECTOR_BIOS_SWI;
			lgy9->a7_vector[7] = GBA_VECTOR_BIOS_FIQ;
			__asm__ volatile("" ::: "memory");
			r0 = lgy9->a7_vector[2];
			r1 = lgy9->a7_vector[7];
			break;
		}

		case PROBE_CMD_GET_VECT:
		{
			const Lgy9 *const lgy9 = getLgy9Regs();
			r0 = lgy9->a7_vector[2];
			r1 = lgy9->a7_vector[7];
			r2 = lgy9->a7_vector[0];
			r3 = lgy9->a7_vector[6];
			break;
		}

		case PROBE_CMD_STATS:
			r0 = g_probeCount;
			break;

		default:
			status = PROBE_STATUS_BADCMD;
			break;
	}

	g_probeCount++;

	// The mailbox page is uncached/non-buffered: writes go straight to RAM.
	mb->status = status;
	mb->res0   = r0;
	mb->res1   = r1;
	mb->res2   = r2;
	mb->res3   = r3;
	__asm__ volatile("" ::: "memory");
	mb->ackSeq = mb->reqSeq;
}

int main(void)
{
	ProbeMailbox *const mb = (ProbeMailbox*)PROBE_MB_A9_ADDR;
	volatile u32 *const hb = (volatile u32*)PROBE_HB_A9_ADDR;
	u32 lastSeq = 0;
	u32 hbCount = 0;

	while(!g_probeArmed) __wfi();

	makeMailboxPageUncached();

	for(;;)
	{
		// Heartbeat: prova para o GBA que este loop esta rodando e que a
		// escrita ARM9 -> EWRAM e visivel.
		g_probeHbCount = hbCount;
		if((++hbCount & 0x3Fu) == 0u) *hb = hbCount;

		if(mb->magic == PROBE_MB_MAGIC)
		{
			const u32 seq = mb->reqSeq;
			if(seq != 0u && seq != lastSeq)
			{
				lastSeq = seq;
				handleProbeRequest(mb);
			}
		}
	}

	return 0;
}
