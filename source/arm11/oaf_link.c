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
#include "arm11/rfu_ir.h"
#include "arm11/rfu_transport.h"
#include "arm11/oaf_wifi.h"
#include "arm11/config.h"
#include "arm11/drivers/lgy11.h"
#include "arm11/drivers/performance_monitor.h"
#include "arm11/drivers/timer.h"
#include "drivers/prng.h"
#include "system.h"


#define CPU_FREQ        (TIMER_BASE_FREQ * 2)
#define FRAME_TIMEOUT   (CPU_FREQ / 1000 * 50) // 50 ms in CPU cycles.
#define IDLE_SLEEP_US   (20u)

// Local RFU node id: random 16-bit value from the ARM9 hardware PRNG, never
// 0 (invalid) or 0xFFFF (broadcast). Called once on core 0 before booting
// core 1, so the id is ready for LinkRfu and the IR transport.
u16 OAF_linkRfuId(void)
{
	for(unsigned i = 0; i < 8u; i++)
	{
		const u16 id = (u16)PRNG_GetRand0();
		if(id != 0u && id != LINK_RFU_ID_BROADCAST) return id;
	}
	return 1;
}


static LinkChannel g_channel; // Only accessed by core 1.
static LinkRfu g_rfu;         // RFU packet relay (channel commands 0x10/0x11).
static RfuIr g_ir;            // IR transport backend (core 1).
static RfuTransport g_transport; // Active RFU transport (IR today; Wi-Fi later).
static u16 g_inputSelect = 0;
static volatile u16 g_pressed = 0;
static volatile bool g_stop = false;
static volatile bool g_running = false;
static volatile u32 g_core1Loops = 0;
static bool g_diagEnabled = false;
static bool g_useWifiTransport = false;

static volatile u32 g_oafActiveWifi = 0;

// Transport TX hook: called from core 1 when the GBA sends an RFU packet.
// Enqueues into the IR transport TX queue (non-blocking); the RFU protocol
// handles losses/retransmissions if the queue is full.
bool OAF_linkRfuTransmit(void *const ctx, const u16 from, const u16 to,
                         const void *const data, const unsigned len)
{
	(void)ctx;
	return rfuTransportSend(&g_transport, from, to, data, len);
}

static void rfuDeliver(void *const ctx, const uint16_t src, const uint8_t *const data,
                       const unsigned len)
{
	(void)ctx;
	linkRfuPush(&g_rfu, src, data, len);
}

// IR backend: wraps the SC16IS750 IrDA transport behind RfuTransportOps.
static bool irTransportInit(void *const ctx, const uint16_t localId,
                            const RfuTransportDeliverFn deliver, void *const deliverCtx)
{
	(void)ctx;
	return rfuIrInit(&g_ir, &rfuIrFirmwareHw, NULL, localId, deliver, deliverCtx);
}

static void irTransportShutdown(void *const ctx)
{
	(void)ctx;
	rfuIrShutdown(&g_ir);
}

static bool irTransportSend(void *const ctx, const uint16_t from, const uint16_t to,
                            const void *const data, const unsigned len)
{
	(void)ctx;
	(void)from;
	return rfuIrSend(&g_ir, to, data, len);
}

static void irTransportPoll(void *const ctx)
{
	(void)ctx;
	rfuIrPoll(&g_ir);
}

static const RfuTransportOps g_irTransportOps =
{
	.init     = irTransportInit,
	.shutdown = irTransportShutdown,
	.send     = irTransportSend,
	.poll     = irTransportPoll,
};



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
	linkChannelSetInfoFlags(ch, g_diagEnabled ? LINK_INFO_FLAG_SHIM_DIAG : 0u);
	// Wi-Fi is the preferred backend when it was prepared on core 0; if its
	// transport init still fails, fall back to IR so the shim stays usable.
	bool wifiActive = false;
	const RfuTransportOps *ops = &g_irTransportOps;
	if(g_useWifiTransport)
	{
		ops = OAF_wifiTransportOps();
		wifiActive = true;
	}
	if(!rfuTransportInit(&g_transport, ops, NULL, g_rfu.id, rfuDeliver, NULL) && wifiActive)
	{
		wifiActive = false;
		(void)rfuTransportInit(&g_transport, &g_irTransportOps, NULL, g_rfu.id, rfuDeliver, NULL);
	}
	g_oafActiveWifi = wifiActive ? 1u : 0u;

	while(!g_stop)
	{
		g_core1Loops++;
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
			// Service the transport only between link channel frames so a
			// blocking I2C chunk write / network poll never delays a GBA byte.
			rfuTransportPoll(&g_transport);
			TIMER_sleepUs(IDLE_SLEEP_US); // Don't hammer the bus if there is nothing to do.
		}
	}

	rfuTransportShutdown(&g_transport);
	if(wifiActive) OAF_wifiShutdown();
	g_oafActiveWifi = 0;
	// Give the keys back.
	lgy11->pad_val = ~g_pressed;
	lgy11->pad_sel = g_inputSelect;
	__setPmnc(0);

	g_running = false;
	// Returning puts core 1 back in standby.
}

void OAF_linkInit(const u16 inputSelect, const bool diagEnabled)
{
	g_inputSelect = inputSelect;
	g_pressed     = 0;
	g_stop        = false;
	g_running     = true;
	g_diagEnabled = diagEnabled;
	g_useWifiTransport = (g_oafConfig.wirelessShim &&
	                      g_oafConfig.wirelessTransport == OAF_WIRELESS_TRANSPORT_WIFI &&
	                      OAF_wifiIsPrepared());
	g_oafActiveWifi = 0;
	linkRfuInit(&g_rfu, OAF_linkRfuId(), OAF_linkRfuTransmit, NULL);
	__systemBootCore1(linkCore1Main);
}

void OAF_linkRfuPush(const u16 src, const void *const data, const unsigned len)
{
	linkRfuPush(&g_rfu, src, data, len);
}

void OAF_linkGetDiag(OafLinkDiag *const out)
{
	if(out == NULL) return;
	out->core1Loops      = g_core1Loops;
	out->linkFrames      = g_channel.stats.frames;
	out->linkCrcErrors   = g_channel.stats.crcErrors;
	out->linkTimeouts    = g_channel.stats.timeouts;
	out->linkAborts      = g_channel.stats.aborts;
	out->linkGlitches    = g_channel.stats.glitches;
	out->linkState       = g_channel.state;
	out->linkActive      = g_channel.active ? 1u : 0u;
	out->linkLastCmd     = g_channel.lastCmd;
	out->linkPos         = g_channel.pos;
	out->linkOut         = g_channel.out;
	out->rfuId           = g_rfu.id;
	out->rfuSent         = g_rfu.stats.sent;
	out->rfuSendErrors   = g_rfu.stats.sendErrors;
	out->rfuReceived     = g_rfu.stats.received;
	out->rfuDropped      = g_rfu.stats.dropped;
	out->rfuQueued       = linkRfuQueued(&g_rfu);
	out->irReady         = g_ir.ready ? 1u : 0u;
	out->irTxActive      = g_ir.txActive ? 1u : 0u;
	out->irTxFramesSent  = g_ir.txFramesSent;
	out->irTxFramesDropped = g_ir.txFramesDropped;
	out->irTxBytes       = g_ir.txBytes;
	out->irTxQueueOverflow = g_ir.txQueueOverflow;
	out->irTxQueueCount  = g_ir.txCount;
	out->irTxLen         = g_ir.txLen;
	out->irTxPos         = g_ir.txPos;
	out->irRxBytes       = g_ir.rxBytes;
	out->irRxDelivered   = g_ir.rxDelivered;
	out->irRxBadFrame    = g_ir.rxBadFrame;
	out->irRxBadCrc      = g_ir.rxBadCrc;
	out->irI2cErrors     = g_ir.i2cErrors;
	out->irIrqCount      = g_ir.irqCount;
	out->shimDiagValid   = g_channel.diagValid ? 1u : 0u;
	out->shimDiag        = g_channel.diag;
	out->wirelessTransport = g_oafActiveWifi ? 1u : 0u;
	OAF_wifiGetDiag(&out->wifi);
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
