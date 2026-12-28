/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   RFU packet transport over the 3DS infrared hardware (NXP SC16IS750 I2C
 *   UART bridge, IrDA SIR 115200 bps). See include/rfu_ir.h for the protocol
 *   and the hardware abstraction.
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 */

#include <stddef.h>
#include <string.h>
#include "link_proto.h"
#include "arm11/rfu_ir.h"

// LCR bits
#define IR_LCR_WORD8    0x03u
#define IR_LCR_DLAB     0x80u
#define IR_LCR_CFG      0xBFu

// EFR bit 4: enhanced functions enable (MCR[7:5], IER[7:4], FCR[5:4])
#define IR_EFR_ENH      0x10u

// MCR bits: bit2 TCR/TLR enable, bit6 IrDA mode, bit7 clock prescaler /4
#define IR_MCR_TCRTLR   0x04u
#define IR_MCR_IRDA     0x40u
#define IR_MCR_VALUE    (IR_MCR_TCRTLR | IR_MCR_IRDA)

// FCR bits
#define IR_FCR_FIFO_EN  0x01u
#define IR_FCR_RX_RESET 0x02u
#define IR_FCR_TX_RESET 0x04u

// EFCR bits
#define IR_EFCR_RXDIS   0x02u
#define IR_EFCR_TXDIS   0x04u

// IER bits
#define IR_IER_RHR      0x01u
#define IR_IER_THR      0x02u
#define IR_IER_RLS      0x04u
#define IR_IER_SLEEP    0x10u

// LSR bits
#define IR_LSR_TEMT     0x40u

// 18.432 MHz crystal / 16 / 10 = 115200 baud.
#define IR_DIVISOR_115200 10u
// TLR = N/4 (granularity 4): RX trigger 8 chars (2), TX trigger 56 spaces (14).
#define IR_TLR_VALUE    ((2u << 4) | 14u)

// Transmission scheduling: jitter avoids repeated collisions when both
// consoles enqueue at the same time; LBT/IFG avoids transmitting over an
// incoming frame. The gap is measured after the last RX byte was drained or
// after our own TX finished, so 600 us is several byte times of silence.
#define IR_TX_JITTER_US 500u
#define IR_TX_IFG_US    600u

#define IR_RX_IRQ_MASK  (IR_IER_RHR | IR_IER_RLS)
#define IR_TX_IRQ_MASK  (IR_IER_THR)


// ---------------------------------------------------------------------------
// SLIP framing + decoder
// ---------------------------------------------------------------------------
static uint32_t irRand(RfuIr *const ir)
{
	uint32_t x = ir->rngState;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	if(x == 0) x = 0x12345678u;
	ir->rngState = x;
	return x;
}

unsigned rfuIrEncodeFrame(const uint16_t src, const uint16_t dst, const void *const payload,
                          const unsigned len, uint8_t *const out, const unsigned outCap)
{
	if(payload == NULL || out == NULL || len == 0 || len > RFU_IR_MAX_PAYLOAD)
		return 0;

	uint8_t body[RFU_IR_MAX_BODY];
	body[0] = RFU_IR_VERSION;
	body[1] = (uint8_t)(src & 0xFFu);
	body[2] = (uint8_t)(src >> 8);
	body[3] = (uint8_t)(dst & 0xFFu);
	body[4] = (uint8_t)(dst >> 8);
	body[5] = (uint8_t)len;
	memcpy(&body[6], payload, len);
	const unsigned bodyLen = 6u + len + 2u;

	unsigned crc = LINK_CRC_INIT;
	for(unsigned i = 0; i < 6u + len; i++) crc = linkCrc16(crc, body[i]);
	body[6u + len] = (uint8_t)(crc & 0xFFu);
	body[7u + len] = (uint8_t)(crc >> 8);

	unsigned p = 0;
	if(p >= outCap) return 0;
	out[p++] = RFU_IR_SLIP_END;
	for(unsigned i = 0; i < bodyLen; i++)
	{
		const uint8_t b = body[i];
		if(b == RFU_IR_SLIP_END || b == RFU_IR_SLIP_ESC)
		{
			if(p + 2u > outCap) return 0;
			out[p++] = RFU_IR_SLIP_ESC;
			out[p++] = (b == RFU_IR_SLIP_END) ? RFU_IR_SLIP_ESC_END : RFU_IR_SLIP_ESC_ESC;
		}
		else
		{
			if(p + 1u > outCap) return 0;
			out[p++] = b;
		}
	}
	if(p >= outCap) return 0;
	out[p++] = RFU_IR_SLIP_END;
	return p;
}

static void irRxProcessFrame(RfuIr *const ir)
{
	const uint8_t *const b = ir->rxBuf;
	const unsigned n = ir->rxLen;
	if(ir->rxOverflow || ir->rxEscape)
	{
		ir->rxBadFrame++;
		return;
	}
	// Minimum: version + src + dst + len + 1 payload + crc.
	if(n < 9u)
	{
		ir->rxBadFrame++;
		return;
	}
	if(b[0] != RFU_IR_VERSION)
	{
		ir->rxBadFrame++;
		return;
	}
	const unsigned plen = b[5];
	if(plen == 0u || plen > RFU_IR_MAX_PAYLOAD || n != 6u + plen + 2u)
	{
		ir->rxBadFrame++;
		return;
	}
	unsigned crc = LINK_CRC_INIT;
	for(unsigned i = 0; i < n - 2u; i++) crc = linkCrc16(crc, b[i]);
	const unsigned got = (unsigned)b[n - 2u] | ((unsigned)b[n - 1u] << 8);
	if(crc != got)
	{
		ir->rxBadCrc++;
		return;
	}
	const uint16_t src = (uint16_t)(b[1] | ((uint16_t)b[2] << 8));
	const uint16_t dst = (uint16_t)(b[3] | ((uint16_t)b[4] << 8));
	if(src == 0u || src == RFU_IR_ID_BROADCAST || src == ir->localId) return; // ignore self/echo
	if(dst != RFU_IR_ID_BROADCAST && dst != ir->localId) return;

	ir->rxDelivered++;
	if(ir->deliver != NULL) ir->deliver(ir->deliverCtx, src, &b[6], plen);
}

static void irRxFeed(RfuIr *const ir, const uint8_t *data, unsigned len)
{
	for(unsigned i = 0; i < len; i++)
	{
		uint8_t b = data[i];
		if(b == RFU_IR_SLIP_END)
		{
			if(ir->rxInFrame && (ir->rxLen != 0u || ir->rxOverflow || ir->rxEscape))
				irRxProcessFrame(ir);
			ir->rxInFrame = true;
			ir->rxLen = 0;
			ir->rxEscape = false;
			ir->rxOverflow = false;
			continue;
		}
		if(!ir->rxInFrame) continue; // wait for start delimiter
		if(ir->rxEscape)
		{
			ir->rxEscape = false;
			if(b == RFU_IR_SLIP_ESC_END) b = RFU_IR_SLIP_END;
			else if(b == RFU_IR_SLIP_ESC_ESC) b = RFU_IR_SLIP_ESC;
			else { ir->rxOverflow = true; continue; }
		}
		else if(b == RFU_IR_SLIP_ESC)
		{
			ir->rxEscape = true;
			continue;
		}
		if(ir->rxLen >= RFU_IR_MAX_BODY)
		{
			ir->rxOverflow = true;
			continue;
		}
		ir->rxBuf[ir->rxLen++] = b;
	}
}


// ---------------------------------------------------------------------------
// SC16IS750 access helpers
// ---------------------------------------------------------------------------
static bool irHwWrite(RfuIr *const ir, const uint8_t reg, const uint8_t *const data,
                      const uint32_t len)
{
	if(!ir->hw->write(ir->hwCtx, reg, data, len))
	{
		ir->i2cErrors++;
		return false;
	}
	return true;
}

static bool irHwRead(RfuIr *const ir, const uint8_t reg, uint8_t *const data,
                     const uint32_t len)
{
	if(!ir->hw->read(ir->hwCtx, reg, data, len))
	{
		ir->i2cErrors++;
		return false;
	}
	return true;
}

static bool irWriteU8(RfuIr *const ir, const uint8_t reg, const uint8_t val)
{
	return irHwWrite(ir, reg, &val, 1u);
}

static bool irReadU8(RfuIr *const ir, const uint8_t reg, uint8_t *const val)
{
	return irHwRead(ir, reg, val, 1u);
}

static bool irSetRxIrqs(RfuIr *const ir)
{
	// Keep the transceiver awake: never set IER[4] (sleep), IOState[0] = 0.
	return irWriteU8(ir, IR_REG_IER, IR_RX_IRQ_MASK);
}


// ---------------------------------------------------------------------------
// TX hardware handling (called with IRQs already disabled for poll path)
// ---------------------------------------------------------------------------
static void irAbortTx(RfuIr *const ir)
{
	(void)irWriteU8(ir, IR_REG_IER, 0u);
	(void)irWriteU8(ir, IR_REG_EFCR, IR_EFCR_RXDIS | IR_EFCR_TXDIS);
	ir->txActive = false;
	ir->txBackoffArmed = false;
	ir->txFramesDropped++;
}

// Completes the active TX frame from the IRQ handler.
static void irFinishTxFromIrq(RfuIr *const ir)
{
	// Disable the THR interrupt first: when the FIFO empties the chip would
	// assert it again while we are waiting for TEMT.
	(void)irWriteU8(ir, IR_REG_IER, 0u);
	// All bytes are in the FIFO; TX trigger = 56 spaces means at most 8 bytes
	// (0.7 ms at 115200) remain. Wait for the transmitter to drain completely
	// before re-enabling the receiver.
	uint8_t lsr = 0;
	for(unsigned i = 0; i < 64u; i++)
	{
		if(!irReadU8(ir, IR_REG_LSR, &lsr)) break;
		if(lsr & IR_LSR_TEMT) break;
	}
	(void)irWriteU8(ir, IR_REG_EFCR, 0u);
	(void)irSetRxIrqs(ir);
	ir->lastRxUs = ir->hw->nowUs(ir->hwCtx); // enforce IFG after our own TX
	ir->txActive = false;
	ir->txBackoffArmed = false;
	ir->txFramesSent++;
}

static void irTxIrq(RfuIr *const ir)
{
	if(!ir->txActive) return;

	uint8_t spaces = 0;
	if(!irReadU8(ir, IR_REG_TXLVL, &spaces))
	{
		irAbortTx(ir);
		return;
	}
	if(spaces > 64u) spaces = 64u;

	const uint16_t remain = (uint16_t)(ir->txLen - ir->txPos);
	if(remain != 0u)
	{
		uint32_t n = spaces;
		if(n > remain) n = remain;
		if(n > RFU_IR_TX_CHUNK) n = RFU_IR_TX_CHUNK;
		if(n == 0u) return; // wait for the next TX trigger
		if(!irHwWrite(ir, IR_REG_FIFO, &ir->txFrame[ir->txPos], n))
		{
			irAbortTx(ir);
			return;
		}
		ir->txPos = (uint16_t)(ir->txPos + n);
		ir->txBytes += n;
		return; // next THR IRQ when the FIFO has drained enough
	}
	// The THR IRQ fired after the last chunk (FIFO has <= 8 bytes left).
	irFinishTxFromIrq(ir);
}

static bool irStartNextTx(RfuIr *const ir, const uint32_t now)
{
	if(ir->txActive || ir->txCount == 0u) return true;

	// Listen-before-talk: if bytes are in the RX FIFO or recent activity was
	// seen, let the incoming frame finish and back off by a random amount.
	uint8_t rxLevel = 0;
	if(!irReadU8(ir, IR_REG_RXLVL, &rxLevel)) return false;
	if(rxLevel != 0u || (uint32_t)(now - ir->lastRxUs) < IR_TX_IFG_US)
	{
		ir->txStartAtUs = now + IR_TX_IFG_US + (irRand(ir) % 300u);
		return true;
	}

	const uint8_t slot = ir->txHead;
	const uint16_t len = ir->txQueueLen[slot];
	memcpy(ir->txFrame, ir->txQueue[slot], len);
	ir->txLen = len;
	ir->txPos = 0;
	ir->txHead = (uint8_t)((ir->txHead + 1u) % RFU_IR_TX_QUEUE);
	ir->txCount--;

	bool ok = irWriteU8(ir, IR_REG_FCR, IR_FCR_FIFO_EN | IR_FCR_RX_RESET | IR_FCR_TX_RESET);
	if(ok) ok = irWriteU8(ir, IR_REG_EFCR, IR_EFCR_RXDIS);

	uint32_t first = len;
	if(first > RFU_IR_TX_CHUNK) first = RFU_IR_TX_CHUNK;
	if(ok)
	{
		ok = irHwWrite(ir, IR_REG_FIFO, ir->txFrame, first);
		if(ok) ir->txPos = (uint16_t)first;
	}
	if(ok)
	{
		ir->txActive = true; // before enabling the interrupt
		ir->txBytes += first;
		ir->txBackoffArmed = false;
		ok = irWriteU8(ir, IR_REG_IER, IR_TX_IRQ_MASK);
	}
	if(!ok)
	{
		irAbortTx(ir);
		return false;
	}
	return true;
}


// ---------------------------------------------------------------------------
// RX IRQ handling
// ---------------------------------------------------------------------------
static void irRxIrq(RfuIr *const ir, const bool timeoutIrq)
{
	uint8_t lsr = 0;
	(void)irReadU8(ir, IR_REG_LSR, &lsr); // clear line status / get errors

	uint8_t count = 0;
	if(!irReadU8(ir, IR_REG_RXLVL, &count)) return;
	if(count > 64u) count = 64u;
	if(count == 0u)
	{
		// Silicon erratum (datasheet 18.1.4 / Linux driver): a receiver
		// time-out interrupt can fire with an empty FIFO; read one byte
		// from RHR to clear it, otherwise the IRQ line would stay asserted.
		if(timeoutIrq)
		{
			uint8_t dummy = 0;
			(void)irHwRead(ir, IR_REG_FIFO, &dummy, 1u);
		}
		return;
	}
	if(count > RFU_IR_RX_CHUNK) count = RFU_IR_RX_CHUNK;

	uint8_t buf[RFU_IR_RX_CHUNK];
	if(!irHwRead(ir, IR_REG_FIFO, buf, count)) return;
	ir->rxBytes += count;
	ir->lastRxUs = ir->hw->nowUs(ir->hwCtx);
	irRxFeed(ir, buf, count);
}


// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
static void irqThunk(void *const arg)
{
	rfuIrIrq((RfuIr*)arg);
}

static void irSoftReset(RfuIr *const ir)
{
	// SC16IS750 datasheet (IOControl bit 3, note [8]): the device performs
	// the software reset but intentionally returns NACK on the I2C write.
	// Do not count this expected NACK as an error and do not abort init.
	static const uint8_t sreset = 0x08u;
	(void)ir->hw->write(ir->hwCtx, IR_REG_IOCTL, &sreset, 1u);
	ir->hw->delayUs(ir->hwCtx, 10000u);
}

bool rfuIrInit(RfuIr *const ir, const RfuIrHwOps *const hw, void *const hwCtx,
               const uint16_t localId, const RfuIrDeliverFn deliver, void *const deliverCtx)
{
	if(ir == NULL || hw == NULL || localId == 0u || localId == RFU_IR_ID_BROADCAST)
		return false;
	memset(ir, 0, sizeof(*ir));
	ir->hw = hw;
	ir->hwCtx = hwCtx;
	ir->localId = localId;
	ir->deliver = deliver;
	ir->deliverCtx = deliverCtx;
	ir->rngState = ((uint32_t)localId << 16) ^ 0x9E3779B9u;
	if(hw->nowUs != NULL) ir->rngState ^= hw->nowUs(hwCtx);

	if(!hw->init(hwCtx, irqThunk, ir)) return false;

	// Start from the datasheet defaults. The post-boot state of the chip can
	// differ between Old and New 3DS (UART vs IrDA mode, stale FIFO data);
	// software reset via IOControl[3] makes initialization deterministic.
	irSoftReset(ir);

	// SC16IS750 setup (NXP datasheet + 3DS IR module sequence): 115200 baud,
	// 8N1, IrDA SIR 3/16 pulse, FIFOs enabled, RX interrupts enabled, awake.
	bool ok = irWriteU8(ir, IR_REG_IER, 0u); // sleep mode off
	if(ok) ok = irWriteU8(ir, IR_REG_LCR, IR_LCR_CFG);
	if(ok) ok = irWriteU8(ir, IR_REG_EFR, IR_EFR_ENH);
	if(ok) ok = irWriteU8(ir, IR_REG_LCR, IR_LCR_WORD8);
	if(ok) ok = irWriteU8(ir, IR_REG_MCR, IR_MCR_VALUE);
	// Divisor latches.
	if(ok) ok = irWriteU8(ir, IR_REG_LCR, IR_LCR_WORD8 | IR_LCR_DLAB);
	if(ok) ok = irWriteU8(ir, IR_REG_DLL, IR_DIVISOR_115200);
	if(ok) ok = irWriteU8(ir, IR_REG_DLH, 0u);
	if(ok) ok = irWriteU8(ir, IR_REG_LCR, IR_LCR_WORD8);
	// Extra features, FIFOs, trigger levels, I/O setup.
	if(ok) ok = irWriteU8(ir, IR_REG_EFCR, 0u);
	if(ok) ok = irWriteU8(ir, IR_REG_FCR, IR_FCR_FIFO_EN | IR_FCR_RX_RESET | IR_FCR_TX_RESET);
	if(ok) ok = irWriteU8(ir, IR_REG_TLR, IR_TLR_VALUE);
	if(ok) ok = irWriteU8(ir, IR_REG_IOCTL, 0x01u); // input latch enable
	if(ok) ok = irWriteU8(ir, IR_REG_IODIR, 0x01u); // GPIO0 output (transceiver control)
	if(ok) ok = irWriteU8(ir, IR_REG_IOSTATE, 0x00u); // awake
	if(ok) ok = irWriteU8(ir, IR_REG_FCR, IR_FCR_FIFO_EN | IR_FCR_RX_RESET | IR_FCR_TX_RESET);
	if(!ok)
	{
		irWriteU8(ir, IR_REG_EFCR, IR_EFCR_RXDIS | IR_EFCR_TXDIS);
		irWriteU8(ir, IR_REG_IER, 0u);
		if(hw->shutdown != NULL) hw->shutdown(hwCtx);
		return false;
	}

	// Enable RX interrupts last (the IRQ handler is now ready).
	ir->ready = true;
	if(!irSetRxIrqs(ir))
	{
		ir->ready = false;
		if(hw->shutdown != NULL) hw->shutdown(hwCtx);
		return false;
	}
	return true;
}

bool rfuIrSend(RfuIr *const ir, const uint16_t dst, const void *const data, const unsigned len)
{
	if(ir == NULL || !ir->ready) return false;
	if(ir->txCount >= RFU_IR_TX_QUEUE)
	{
		ir->txQueueOverflow++;
		return false;
	}
	const uint8_t slot = ir->txTail;
	const unsigned n = rfuIrEncodeFrame(ir->localId, dst, data, len,
	                                    ir->txQueue[slot], RFU_IR_MAX_WIRE);
	if(n == 0u) return false;
	ir->txQueueLen[slot] = (uint16_t)n;
	ir->txTail = (uint8_t)((ir->txTail + 1u) % RFU_IR_TX_QUEUE);
	ir->txCount++;
	return true;
}

void rfuIrPoll(RfuIr *const ir)
{
	if(ir == NULL || !ir->ready) return;
	if(ir->txActive)
	{
		// TX completion is IRQ driven.
		return;
	}
	if(ir->txCount == 0u)
	{
		ir->txBackoffArmed = false;
		return;
	}

	const uint32_t now = ir->hw->nowUs(ir->hwCtx);
	if(!ir->txBackoffArmed)
	{
		ir->txStartAtUs = now + (irRand(ir) % (IR_TX_JITTER_US + 1u));
		ir->txBackoffArmed = true;
	}
	if((int32_t)(now - ir->txStartAtUs) < 0) return;

	const uint32_t saved = ir->hw->criticalEnter(ir->hwCtx);
	if(ir->ready && !ir->txActive && ir->txCount != 0u)
		(void)irStartNextTx(ir, now);
	ir->hw->criticalLeave(ir->hwCtx, saved);
}

void rfuIrIrq(RfuIr *const ir)
{
	if(ir == NULL || !ir->ready) return;
	ir->irqCount++;

	// Read IIR and service pending sources until none remain. IIR bit0 = 1
	// means no interrupt pending; IIR[3:0] is the source ID.
	for(unsigned loop = 0; loop < 12u; loop++)
	{
		uint8_t iir = 0;
		if(!irReadU8(ir, IR_REG_IIR, &iir)) break;
		if(iir & 0x01u) break;
		const uint8_t code = iir & 0x0Fu;
		if(code == 0x02u) // THR empty / TX FIFO below trigger
		{
			irTxIrq(ir);
		}
		else if(code == 0x04u || code == 0x0Cu || code == 0x06u) // RHR / timeout / RLS
		{
			irRxIrq(ir, code == 0x0Cu);
		}
		else if(code == 0x00u) // modem status
		{
			uint8_t msr = 0;
			(void)irReadU8(ir, IR_REG_MSR, &msr);
		}
		else
		{
			break;
		}
	}
}

void rfuIrShutdown(RfuIr *const ir)
{
	if(ir == NULL) return;
	ir->ready = false;
	if(ir->hw == NULL) return;
	const uint32_t saved = ir->hw->criticalEnter(ir->hwCtx);
	(void)irWriteU8(ir, IR_REG_IER, 0u);
	(void)irWriteU8(ir, IR_REG_EFCR, IR_EFCR_RXDIS | IR_EFCR_TXDIS);
	if(ir->hw->shutdown != NULL) ir->hw->shutdown(ir->hwCtx);
	ir->txActive = false;
	ir->hw->criticalLeave(ir->hwCtx, saved);
}


// ---------------------------------------------------------------------------
// Real 3DS hardware ops (core 1; libn3ds I2C3 polling, GPIO3 IRQ, PMU time)
// ---------------------------------------------------------------------------
#ifndef RFU_IR_HOST_TEST

#include "arm.h"
#include "types.h"
#include "arm11/drivers/i2c.h"
#include "arm11/drivers/gpio.h"
#include "arm11/drivers/interrupt.h"
#include "arm11/drivers/performance_monitor.h"
#include "arm11/drivers/timer.h"

// I2C bus 3 device 13 (i2c::IR): SC16IS750 at 7-bit address 0x4D
// (write address 0x9A in the 3dbrew table). We poll the controller directly
// because core 1 has no kernel/event context and core 0 does not use this bus
// while a GBA game runs.
#define IR_I2C_DEV_WRITE 0x9Au
#define IR_I2C_DEV_READ  0x9Bu
#define IR_I2C_TIMEOUT   (268111u * 10u) // ~10 ms at 268 MHz

static bool irI2cWaitIdle(I2cBus *const bus)
{
	const u32 start = __getCcnt();
	while(bus->cnt & I2C_EN)
	{
		if((u32)(__getCcnt() - start) > IR_I2C_TIMEOUT)
		{
			bus->cnt = I2C_EN | I2C_ERROR | I2C_STOP;
			return false;
		}
	}
	return true;
}

static bool irI2cSend(I2cBus *const bus, const u8 data, const u8 flags)
{
	bus->data = data;
	bus->cnt = I2C_EN | I2C_DIR_S | flags;
	if(!irI2cWaitIdle(bus)) return false;
	if(!(bus->cnt & I2C_ACK))
	{
		bus->cnt = I2C_EN | I2C_ERROR | I2C_STOP;
		(void)irI2cWaitIdle(bus);
		return false;
	}
	return true;
}

static bool irI2cRecv(I2cBus *const bus, u8 *const out, const u8 flags)
{
	bus->cnt = I2C_EN | I2C_DIR_R | flags;
	if(!irI2cWaitIdle(bus)) return false;
	*out = bus->data;
	return true;
}

static bool irI2cStart(I2cBus *const bus, const u8 reg, const bool read)
{
	for(unsigned tries = 0; tries < 8u; tries++)
	{
		if(!irI2cWaitIdle(bus)) continue;
		if(!irI2cSend(bus, IR_I2C_DEV_WRITE, I2C_START)) continue;
		if(!irI2cSend(bus, reg, 0u)) continue;
		if(read)
		{
			if(!irI2cSend(bus, IR_I2C_DEV_READ, I2C_START)) continue;
		}
		return true;
	}
	return false;
}

static bool fwWrite(void *const ctx, const u8 reg, const u8 *const data, const u32 len)
{
	(void)ctx;
	I2cBus *const bus = getI2cBusRegs(I2C_BUS3);
	if(!irI2cStart(bus, reg, false)) return false;
	for(u32 i = 0; i < len; i++)
	{
		const u8 flags = (i + 1u == len) ? I2C_STOP : 0u;
		if(!irI2cSend(bus, data[i], flags))
		{
			bus->cnt = I2C_EN | I2C_ERROR | I2C_STOP;
			(void)irI2cWaitIdle(bus);
			return false;
		}
	}
	return true;
}

static bool fwRead(void *const ctx, const u8 reg, u8 *const data, const u32 len)
{
	(void)ctx;
	if(len == 0u) return true;
	I2cBus *const bus = getI2cBusRegs(I2C_BUS3);
	if(!irI2cStart(bus, reg, true)) return false;
	for(u32 i = 0; i < len; i++)
	{
		const u8 flags = (i + 1u == len) ? I2C_STOP : I2C_ACK;
		if(!irI2cRecv(bus, &data[i], flags)) return false;
	}
	return true;
}

static RfuIrIrqFn g_irqFn;
static void *g_irqArg;

static void fwIrqIsr(u32 intSource)
{
	(void)intSource;
	const RfuIrIrqFn fn = g_irqFn;
	if(fn != NULL) fn(g_irqArg);
}

static bool fwInit(void *const ctx, const RfuIrIrqFn irqFn, void *const irqArg)
{
	(void)ctx;
	g_irqFn = irqFn;
	g_irqArg = irqArg;

	// GPIO3_4 = ROHM IR transceiver remote-control TX pin (kept low; normal
	// IrDA SIR traffic goes through the SC16IS750 TX/RX pins), GPIO3_5 = raw
	// IR RX (unused), GPIO3_1 = SC16IS750 active-low IRQ (falling edge).
	GPIO_config(GPIO_3_4, GPIO_OUTPUT);
	GPIO_write(GPIO_3_4, 0);
	GPIO_config(GPIO_3_5, GPIO_INPUT);
	GPIO_config(GPIO_IR_NXP_IRQ, GPIO_INPUT | GPIO_IRQ_FALLING);
	IRQ_registerIsr(IRQ_IR_NXP, 12, 0, fwIrqIsr);
	return true;
}

static void fwShutdown(void *const ctx)
{
	(void)ctx;
	IRQ_unregisterIsr(IRQ_IR_NXP);
	GPIO_config(GPIO_IR_NXP_IRQ, GPIO_INPUT);
	GPIO_write(GPIO_3_4, 0);
	g_irqFn = NULL;
	g_irqArg = NULL;
}

static u32 fwCriticalEnter(void *const ctx)
{
	(void)ctx;
	return enterCriticalSection();
}

static void fwCriticalLeave(void *const ctx, const u32 state)
{
	(void)ctx;
	leaveCriticalSection(state);
}

static u32 fwNowUs(void *const ctx)
{
	(void)ctx;
	return __getCcnt() / 268u; // PMU cycle counter ~268.111856 MHz
}

static void fwDelayUs(void *const ctx, const u32 us)
{
	(void)ctx;
	TIMER_sleepUs(us);
}

const RfuIrHwOps rfuIrFirmwareHw =
{
	.init            = fwInit,
	.shutdown        = fwShutdown,
	.write           = fwWrite,
	.read            = fwRead,
	.criticalEnter   = fwCriticalEnter,
	.criticalLeave   = fwCriticalLeave,
	.nowUs           = fwNowUs,
	.delayUs         = fwDelayUs,
};

#endif // !RFU_IR_HOST_TEST
