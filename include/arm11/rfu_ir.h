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

// RFU packet transport over the Nintendo 3DS infrared hardware (NXP SC16IS750
// I2C UART bridge in IrDA SIR mode, 115200 bps). Pure C99 + no OS dependencies;
// the hardware access is abstracted through RfuIrHwOps so the transport logic
// (framing, RX decoder, TX queue, IRQ-driven FIFO service) can be tested on
// the host with a simulated SC16IS750.
//
// Wire format (half-duplex IR, broadcast medium):
//   SLIP framing (delimiter 0x7E, escapes 0x7D 0x5E / 0x7D 0x5D) around:
//     u8  version (1)
//     u16 src node id (LE)
//     u16 dst node id (LE, 0xFFFF = broadcast)
//     u8  payload length (1..LINK_RFU_MAX_PKT)
//     u8  payload[len] (RFU1 packet from the wireless adapter model)
//     u16 crc16-ccitt-false (LE) over version..payload
//
// The SC16IS750 has a 64 byte RX and TX FIFO. RX is interrupt driven (RHR +
// receiver line status interrupts; the chip's active-low IRQ pin is routed to
// GPIO3_1 / IRQ_IR_NXP). TX starts in rfuIrPoll() with the first FIFO chunk
// and is fed by the THR-empty interrupt; when the last chunk has been queued
// the ISR waits for TEMT (<=8 bytes remain due to the TX trigger level),
// re-enables the receiver and lets the next frame start. While transmitting,
// the receiver is disabled to avoid self-echo (the SC16IS750 can loop its own
// transmission back into the RX FIFO); collisions between consoles are
// recovered by the RFU retransmission protocol.
// Chunks are bounded (32 bytes) so an I2C burst in the IRQ handler or in the
// core 1 main loop does not stall the KEYCNT link channel for long.

#include <stdbool.h>
#include <stdint.h>
#include "../link_proto.h"


#ifdef __cplusplus
extern "C" {
#endif

#define RFU_IR_VERSION          (1u)
#define RFU_IR_MAX_PAYLOAD      (LINK_RFU_MAX_PKT) // 104
// version(1) + src(2) + dst(2) + len(1) + payload + crc(2)
#define RFU_IR_MAX_BODY         (6u + RFU_IR_MAX_PAYLOAD + 2u) // 112
// start delimiter + worst case 2x escaped body + end delimiter
#define RFU_IR_MAX_WIRE         (2u + 2u * RFU_IR_MAX_BODY)    // 226
#define RFU_IR_TX_QUEUE         8u
#define RFU_IR_TX_CHUNK         32u
#define RFU_IR_RX_CHUNK         32u
// SC16IS750 raw I2C register addresses (internal register << 3).
#define IR_REG_FIFO     0x00u // RHR (read) / THR (write), 64-byte FIFO burst
#define IR_REG_IER      0x08u
#define IR_REG_FCR      0x10u // write: FCR, read: IIR
#define IR_REG_IIR      0x10u
#define IR_REG_EFR      0x10u // when LCR == 0xBF
#define IR_REG_LCR      0x18u
#define IR_REG_MCR      0x20u
#define IR_REG_LSR      0x28u
#define IR_REG_MSR      0x30u
#define IR_REG_TLR      0x38u // when MCR[2] & EFR[4]
#define IR_REG_TXLVL    0x40u
#define IR_REG_RXLVL    0x48u
#define IR_REG_IODIR    0x50u
#define IR_REG_IOSTATE  0x58u
#define IR_REG_IOCTL    0x70u
#define IR_REG_EFCR     0x78u
#define IR_REG_DLL      0x00u // when LCR[7] == 1
#define IR_REG_DLH      0x08u // when LCR[7] == 1

#define RFU_IR_ID_BROADCAST     0xFFFFu
#define RFU_IR_SLIP_END         0x7Eu
#define RFU_IR_SLIP_ESC         0x7Du
#define RFU_IR_SLIP_ESC_END     0x5Eu
#define RFU_IR_SLIP_ESC_ESC     0x5Du

typedef struct RfuIr RfuIr;
typedef void (*RfuIrDeliverFn)(void *ctx, uint16_t src, const uint8_t *data, unsigned len);
typedef void (*RfuIrIrqFn)(void *arg);

// Hardware abstraction (one per console; ctx is passed through). All I2C
// register accesses use the SC16IS750 raw register addresses (internal
// register << 3), including the 64-byte FIFO burst at register 0.
typedef struct RfuIrHwOps
{
	// Configure IR GPIOs and hook `irqFn(irqArg)` to the chip IRQ pin.
	bool (*init)(void *ctx, RfuIrIrqFn irqFn, void *irqArg);
	void (*shutdown)(void *ctx);
	bool (*write)(void *ctx, uint8_t reg, const uint8_t *data, uint32_t len);
	bool (*read)(void *ctx, uint8_t reg, uint8_t *data, uint32_t len);
	uint32_t (*criticalEnter)(void *ctx);
	void (*criticalLeave)(void *ctx, uint32_t state);
	uint32_t (*nowUs)(void *ctx);
	void (*delayUs)(void *ctx, uint32_t us);
} RfuIrHwOps;

typedef struct RfuIr
{
	const RfuIrHwOps *hw;
	void *hwCtx;
	uint16_t localId;
	RfuIrDeliverFn deliver;
	void *deliverCtx;
	bool ready;

	// RX SLIP frame decoder.
	uint8_t  rxBuf[RFU_IR_MAX_BODY];
	uint16_t rxLen;
	bool     rxInFrame;
	bool     rxEscape;
	bool     rxOverflow;

	// TX queue (core1 main -> poll) and active frame (poll -> IRQ).
	uint8_t  txQueue[RFU_IR_TX_QUEUE][RFU_IR_MAX_WIRE];
	uint16_t txQueueLen[RFU_IR_TX_QUEUE];
	uint8_t  txHead;
	uint8_t  txTail;
	uint8_t  txCount;
	uint8_t  txFrame[RFU_IR_MAX_WIRE];
	uint16_t txLen;
	uint16_t txPos;
	volatile bool txActive;
	bool     txBackoffArmed;
	uint32_t txStartAtUs;
	uint32_t lastRxUs;
	uint32_t rngState;

	// Statistics.
	uint32_t txFramesSent;
	uint32_t txFramesDropped;
	uint32_t txBytes;
	uint32_t txQueueOverflow;
	uint32_t rxBytes;
	uint32_t rxDelivered;
	uint32_t rxBadFrame;
	uint32_t rxBadCrc;
	uint32_t i2cErrors;
	uint32_t irqCount;
} RfuIr;

// Encode an RFU1 packet into a complete SLIP wire frame (with delimiters).
// Returns the wire length, or 0 on invalid arguments / insufficient space.
unsigned rfuIrEncodeFrame(uint16_t src, uint16_t dst, const void *payload,
                          unsigned len, uint8_t *out, unsigned outCap);

// Initialize the transport (core 1, after hardware ops init). Software-resets
// the SC16IS750 (known state on New 3DS too), then configures 115200 baud,
// 8N1, IrDA SIR 3/16 pulse, FIFOs, transceiver awake and RX IRQs.
bool rfuIrInit(RfuIr *ir, const RfuIrHwOps *hw, void *hwCtx, uint16_t localId,
               RfuIrDeliverFn deliver, void *deliverCtx);

// Queue an RFU1 packet for transmission (non-blocking; returns false if the
// transport is not ready or the TX queue is full).
bool rfuIrSend(RfuIr *ir, uint16_t dst, const void *data, unsigned len);

// Core 1 main loop: starts queued frames when the medium is idle (jitter +
// listen-before-talk). Cheap when nothing is queued.
void rfuIrPoll(RfuIr *ir);

// Hardware IRQ entry (GPIO3_1 / SC16IS750 IRQ): services RX and TX FIFOs.
void rfuIrIrq(RfuIr *ir);

// Stops the transport and releases the hardware (core 1 exit).
void rfuIrShutdown(RfuIr *ir);

#ifndef RFU_IR_HOST_TEST
// Real 3DS hardware implementation (libn3ds I2C/GPIO/IRQ/PMU).
extern const RfuIrHwOps rfuIrFirmwareHw;
#endif

#ifdef __cplusplus
}
#endif
