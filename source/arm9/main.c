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

static volatile bool g_probeArmed = false;
static volatile u32 g_probeCount = 0;


// Called from the PXI IRQ handler (IPC_CMD9_PROBE_ARM), sent by ARM11 right
// after LGY11_switchMode().
void arm9ProbeArm(void)
{
	g_probeArmed = true;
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

	// Write the response line and only then ackSeq, then clean+invalidate the
	// line so ARM7 sees everything in RAM.
	mb->status = status;
	mb->res0   = r0;
	mb->res1   = r1;
	mb->res2   = r2;
	mb->res3   = r3;
	__asm__ volatile("" ::: "memory");
	mb->ackSeq = mb->reqSeq;
	__asm__ volatile("" ::: "memory");
	flushDCacheRange((void*)&mb->ackSeq, 32);
}

int main(void)
{
	ProbeMailbox *const mb = (ProbeMailbox*)PROBE_MB_A9_ADDR;
	u32 lastSeq = 0;

	while(!g_probeArmed) __wfi();

	for(;;)
	{
		// Request line is written by ARM7 (no cache). Invalidate our cached
		// copy before reading it so we never see stale data.
		invalidateDCacheRange((const void*)mb, 32);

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
