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

#include "types.h"
#include "arm11/oaf_link.h"
#include "arm11/link_channel.h"
#include "arm11/drivers/lgy11.h"
#include "arm11/drivers/performance_monitor.h"
#include "arm11/drivers/timer.h"
#include "system.h"


#define CPU_FREQ        (TIMER_BASE_FREQ * 2)
#define FRAME_TIMEOUT   (CPU_FREQ / 1000 * 50) // 50 ms in CPU cycles.
#define IDLE_SLEEP_US   (20u)

// Local RFU node id. Unique per console is only required once a real network
// transport (multiple consoles) is active; keep it simple/valid for now.
__attribute__((weak)) u16 OAF_linkRfuId(void)
{
	return 1;
}


static LinkChannel g_channel; // Only accessed by core 1.
static LinkRfu g_rfu;         // RFU packet relay (channel commands 0x10/0x11).
static u16 g_inputSelect = 0;
static volatile u16 g_pressed = 0;
static volatile bool g_stop = false;
static volatile bool g_running = false;

// Transport TX hook: the physical network medium plugs in here (weak default
// just drops the packet; the RFU protocol handles losses). Called from core 1.
__attribute__((weak)) bool OAF_linkRfuTransmit(void *const ctx, const u16 from, const u16 to,
                                               const void *const data, const unsigned len)
{
	(void)ctx; (void)from; (void)to; (void)data; (void)len;
	return false;
}



// ARM7 and ARM11 are in different clock domains.
// Read until we get the same value twice so we never see half updated bits.
static u16 readKeycnt(const Lgy11 *const lgy11)
{
	u16 cur = lgy11->padcnt;
	u16 last;
	do
	{
		last = cur;
		cur = lgy11->padcnt;
	} while(cur != last);

	return cur;
}

static void linkCore1Main(void)
{
	Lgy11 *const lgy11 = getLgy11Regs();
	LinkChannel *const ch = &g_channel;

	// Core 1 has its own cycle counter.
	__setPmnc(PM_CCNT_RST | PM_CCNT_NODIV | PM_EN);
	linkChannelInit(ch, FRAME_TIMEOUT, &g_rfu);

	while(!g_stop)
	{
		if(linkChannelStep(ch, readKeycnt(lgy11), __getCcnt()))
		{
			if(ch->active)
			{
				// Value first. Otherwise the game sees the old value for a short time.
				lgy11->pad_val = ch->out;
				lgy11->pad_sel = LINK_WIRE_MASK;
			}
			else
			{
				lgy11->pad_val = ~g_pressed;
				lgy11->pad_sel = g_inputSelect;
			}
		}

		if(!ch->active)
		{
			lgy11->pad_val = ~g_pressed;
			TIMER_sleepUs(IDLE_SLEEP_US); // Don't hammer the bus if there is nothing to do.
		}
	}

	// Give the keys back.
	lgy11->pad_val = ~g_pressed;
	lgy11->pad_sel = g_inputSelect;
	__setPmnc(0);

	g_running = false;
	// Returning puts core 1 back in standby.
}

void OAF_linkInit(const u16 inputSelect)
{
	g_inputSelect = inputSelect;
	g_pressed     = 0;
	g_stop        = false;
	g_running     = true;
	linkRfuInit(&g_rfu, OAF_linkRfuId(), OAF_linkRfuTransmit, NULL);
	__systemBootCore1(linkCore1Main);
}

void OAF_linkRfuPush(const u16 src, const void *const data, const unsigned len)
{
	linkRfuPush(&g_rfu, src, data, len);
}

void OAF_linkSetInputState(const u16 pressed)
{
	g_pressed = pressed;
}

void OAF_linkExit(void)
{
	if(!g_running) return;

	g_stop = true;
	while(g_running);
}
