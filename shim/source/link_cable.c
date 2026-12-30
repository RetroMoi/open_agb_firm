/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   Virtual GBA link cable for Pokémon Gen-3 (all 47 retail RS/E/FRLG
 *   revisions). Port of the round-based link protocol and function hooks from
 *   GBARunner3's Rfu.cpp (GPL-3.0), adapted to run natively in the ARM7 shim:
 *     - game link functions are patched to SWI traps (0x60..0x63) by the ARM11;
 *     - commands from each round (4x32-bit game commands) are exchanged as
 *       5-word records over the existing link-channel network transport;
 *     - when the game is in Wireless Adapter mode (gWirelessCommType == 1 on
 *       Emerald/FireRed/LeafGreen), GetMultiplayerId tail-calls the game's own
 *       RFU function and the cable state machine stops advertising, so the
 *       RFU adapter model (rfu_model.c) owns the session.
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "shim_config.h"
#include "sio_model.h"
#include "rfu_model.h"
#include "link_cable.h"

// Local cable sessions use a send window of at most 2 records; 8 ring slots
// and 16 queued commands are ample and leave room for the full 16-entry RFU
// packet queues in the shared 6 KiB state window (no online relay mode here).
#define CABLE_RING_SLOTS   8u
#define CABLE_RING_MASK    (CABLE_RING_SLOTS - 1u)
#define CABLE_TXQ_SLOTS    16u
#define CABLE_TXQ_MASK     (CABLE_TXQ_SLOTS - 1u)
#define CABLE_WINDOW_MAX   CABLE_RING_SLOTS
#define CABLE_MAX_WORDS    10u
#define CABLE_MAGIC        0x4C424143u // "CABL"
#define CABLE_GLLINK_SIZE  0xFC0u
#define CABLE_PEER_LIFE    180u
#define CABLE_LEAVE_GRACE  45u
#define CABLE_GLOBAL_TIME  0xFFFFFFFFu // disabled: local mode has no online flags

enum
{
	CABLE_MSG_ADVERTISEMENT = 1,
	CABLE_MSG_JOIN          = 2,
	CABLE_MSG_JOINED        = 3,
	CABLE_MSG_PAYLOAD       = 4,
	CABLE_MSG_LEAVE         = 5,
};

#define CABLE_ADV_MAGIC 0x52534C4Bu // "RSLK"
#define CABLE_GO_MAGIC  0x5253474Fu // "RSGO"
#define CABLE_CAP_WIN2  0x56350002u // "V5" + win=2 capable

typedef struct
{
	uint32_t tick, lastPeer, joinAt, lastTxTick, peerLeftAt;
	uint32_t peer, joining, roundSeq, sendSeq;
	uint32_t linkState, txHead, txTail;
	uint32_t parent, peerLeft, peerWin2;
	uint32_t id;        // (local link node id << 4) | generation
	uint32_t generation;
	uint32_t pendingTick;
	uint32_t myRing[CABLE_RING_SLOTS][5];
	uint32_t peerRing[CABLE_RING_SLOTS][4];
	uint32_t peerSeq[CABLE_RING_SLOTS];
	uint32_t retxTick[CABLE_RING_SLOTS];
	uint32_t txQueue[CABLE_TXQ_SLOTS][4];
} CableState;

#define CABLE ((CableState*)(SHIM_STATE_BASE + SHIM_CABLE_STATE_OFFSET))

typedef struct
{
	uint32_t magic;
	uint32_t sender;
	uint32_t recipient;
	uint32_t typeLen; // type in bits 0..7, word length in bits 8..15
	uint32_t words[CABLE_MAX_WORDS];
} CableWire;

typedef struct
{
	uint32_t type, sender, recipient, length;
	uint32_t words[CABLE_MAX_WORDS];
} CableMsg;

typedef char cable_state_fits[(SHIM_CABLE_STATE_OFFSET + sizeof(CableState) <= SHIM_NET_STATE_OFFSET) ? 1 : -1];

static const ShimCableConfig *cableCfg(void)
{
	return (const ShimCableConfig*)(uintptr_t)SHIM_CABLE_CFG_ADDR;
}

static bool cableEnabled(void)
{
	const ShimCableConfig *const cfg = cableCfg();
	return cfg->magic == SHIM_CABLE_CFG_MAGIC && cfg->version == SHIM_CABLE_CFG_VERSION &&
	       (cfg->flags & SHIM_CABLE_FLAG_ENABLED) != 0u;
}

// True while the game is using the cable link path. On Emerald/FireRed/
// LeafGreen gWirelessCommType == 1 means the library RFU (STWI) path is active
// and the game's own RFU GetMultiplayerId function must be used instead.
static bool cableMode(void)
{
	const ShimCableConfig *const cfg = cableCfg();
	if((cfg->flags & SHIM_CABLE_FLAG_ENABLED) == 0u) return false;
	if(cfg->wirelessCommTypeAddr != 0u &&
	   *(const volatile uint8_t*)(uintptr_t)cfg->wirelessCommTypeAddr == 1u)
		return false;
	return true;
}

static void cableEnsureId(void)
{
	if(CABLE->id != 0u) return;
	const uint16_t lid = shim_net_local_id();
	if(lid == 0u) return;
	CABLE->id = ((uint32_t)lid << 4) | (++CABLE->generation & 15u);
}

static void cableZeroGLink(void)
{
	const ShimCableConfig *const cfg = cableCfg();
	const uint32_t addr = cfg->gLinkAddr;
	if(addr == 0u) return;
	volatile uint32_t *const p = (volatile uint32_t*)(uintptr_t)addr;
	for(unsigned i = 0; i < CABLE_GLLINK_SIZE / 4u; i++)
		p[i] = 0;
}

// Sends one logical cable message. `recipient` is 0 for broadcast or a full
// remote endpoint id (node id << 4 | generation).
static bool cableSend(uint32_t type, uint32_t recipient, const uint32_t *const words,
                      const unsigned count)
{
	if(count > CABLE_MAX_WORDS) return false;
	cableEnsureId();
	if(CABLE->id == 0u) return false;
	const uint16_t dst = (recipient == 0u) ? 0xFFFFu : (uint16_t)(recipient >> 4);
	if(recipient != 0u && dst == 0u) return false;

	CableWire w;
	w.magic = CABLE_MAGIC;
	w.sender = CABLE->id;
	w.recipient = recipient;
	w.typeLen = (type & 0xFFu) | ((count & 0xFFu) << 8);
	for(unsigned i = 0; i < count; i++) w.words[i] = words[i];
	const unsigned len = 16u + count * 4u;
	// Use the link-channel transport directly; a missing ARM11/transport makes
	// send fail silently (single-console / no peer behavior).
	shim_net_send(dst, &w, len);
	return true;
}

static void rsFillWindow(void);

static void rsReset(const bool notifyPeer)
{
	CableState *const s = CABLE;
	if(notifyPeer && s->peer != 0u)
	{
		if(s->roundSeq > 1u)
		{
			const unsigned prevSlot = (s->roundSeq - 1u) & CABLE_RING_MASK;
			if(s->myRing[prevSlot][0] == s->roundSeq - 1u)
				cableSend(CABLE_MSG_PAYLOAD, s->peer, s->myRing[prevSlot], 5u);
		}
		(void)cableSend(CABLE_MSG_LEAVE, s->peer, NULL, 0u);
	}
	s->peer = 0u;
	s->joining = 0u;
	s->parent = 0u;
	s->linkState = 0u;
	s->roundSeq = 0u;
	s->sendSeq = 0u;
	s->txHead = s->txTail = 0u;
	s->peerLeft = 0u;
	s->peerWin2 = 0u;
	s->peerLeftAt = 0u;
	for(unsigned i = 0; i < CABLE_RING_SLOTS; i++)
	{
		s->myRing[i][0] = 0u;
		s->peerSeq[i] = 0u;
		s->retxTick[i] = s->tick - 6u;
	}
	if(cableMode())
	{
		const uint16_t lid = shim_net_local_id();
		s->id = lid ? (((uint32_t)lid << 4) | (++s->generation & 15u)) : 0u;
	}
}

static void rsEnterEstablished(void)
{
	CableState *const s = CABLE;
	s->linkState = 4u;
	s->roundSeq = 1u;
	s->sendSeq = 1u;
	s->txHead = s->txTail = 0u;
	s->peerLeft = 0u;
	s->peerLeftAt = 0u;
	for(unsigned i = 0; i < CABLE_RING_SLOTS; i++)
	{
		s->myRing[i][0] = 0u;
		s->peerSeq[i] = 0u;
		s->retxTick[i] = s->tick - 6u;
	}
	s->lastPeer = s->tick;
	s->lastTxTick = s->tick;
}

static bool rsCanRetx(void)
{
	return true;
}

static void rsSendReply(const unsigned slot, const bool markReply)
{
	CableState *const s = CABLE;
	if(!rsCanRetx() || s->tick - s->retxTick[slot] < 1u) return;
	const bool setReplyBit = markReply && (s->peerWin2 != 0u);
	uint32_t tmp[5];
	tmp[0] = s->myRing[slot][0] | (setReplyBit ? 0x80000000u : 0u);
	for(unsigned i = 1; i < 5u; i++) tmp[i] = s->myRing[slot][i];
	if(cableSend(CABLE_MSG_PAYLOAD, s->peer, tmp, 5u))
	{
		s->retxTick[slot] = s->tick;
		if(slot == (s->roundSeq & CABLE_RING_MASK)) s->lastTxTick = s->tick;
	}
}

static void rsReceive(const CableMsg *const msg)
{
	CableState *const s = CABLE;
	if(msg->sender == 0u || msg->sender == s->id || msg->length > CABLE_MAX_WORDS) return;
	if(msg->recipient != 0u && msg->recipient != s->id) return;
	if(s->peer != 0u && msg->sender == s->peer) s->lastPeer = s->tick;

	switch(msg->type)
	{
		case CABLE_MSG_ADVERTISEMENT:
			if(s->linkState == 2u && s->peer == 0u && msg->length >= 2u &&
			   msg->words[0] == CABLE_ADV_MAGIC)
			{
				// Lower endpoint id initiates the Join; higher id accepts.
				if(s->id < msg->sender)
				{
					s->joining = msg->sender;
					s->joinAt = s->tick;
					const uint32_t cap = CABLE_CAP_WIN2;
					(void)cableSend(CABLE_MSG_JOIN, s->joining, &cap, 1u);
				}
			}
			break;
		case CABLE_MSG_JOIN:
		{
			const uint32_t cap = CABLE_CAP_WIN2;
			if(msg->recipient == s->id && s->linkState == 2u &&
			   (s->peer == 0u || (s->parent != 0u && s->peer == msg->sender)) &&
			   s->id > msg->sender && cableSend(CABLE_MSG_JOINED, msg->sender, &cap, 1u))
			{
				s->peer = msg->sender;
				s->parent = 1u;
				s->peerWin2 = (msg->length >= 1u && msg->words[0] == CABLE_CAP_WIN2) ? 1u : 0u;
				s->joining = 0u;
				s->lastPeer = s->tick;
			}
			break;
		}
		case CABLE_MSG_JOINED:
			if(msg->recipient == s->id && s->linkState == 2u && s->joining == msg->sender)
			{
				s->peer = msg->sender;
				s->joining = 0u;
				s->parent = 0u;
				s->peerWin2 = (msg->length >= 1u && msg->words[0] == CABLE_CAP_WIN2) ? 1u : 0u;
				s->lastPeer = s->tick;
			}
			break;
		case CABLE_MSG_PAYLOAD:
			if(msg->recipient == s->id && s->peer == msg->sender)
			{
				if(msg->length == 1u && msg->words[0] == CABLE_GO_MAGIC)
				{
					if(s->parent == 0u && s->linkState == 2u) rsEnterEstablished();
				}
				else if(msg->length == 5u || msg->length == 9u)
				{
					const uint32_t rawSeq = msg->words[0];
					const bool isReply = (rawSeq & 0x80000000u) != 0u;
					const uint32_t seq = rawSeq & 0x7FFFFFFFu;
					if(s->parent == 0u && s->linkState == 2u && seq >= 1u && seq <= 8u)
						rsEnterEstablished();
					if(s->linkState == 4u)
					{
						if(msg->length == 9u && seq > 1u)
						{
							const uint32_t prevSeq = seq - 1u;
							const int32_t prevDiff = (int32_t)(prevSeq - s->roundSeq);
							if(prevDiff >= 0 && prevDiff < (int32_t)CABLE_WINDOW_MAX)
							{
								const unsigned prevSlot = prevSeq & CABLE_RING_MASK;
								if(s->peerSeq[prevSlot] != prevSeq)
								{
									for(unsigned i = 0; i < 4u; i++)
										s->peerRing[prevSlot][i] = msg->words[5u + i];
									s->peerSeq[prevSlot] = prevSeq;
								}
							}
						}
						const int32_t diff = (int32_t)(seq - s->roundSeq);
						const unsigned slot = seq & CABLE_RING_MASK;
						if(diff >= 0 && diff < (int32_t)CABLE_WINDOW_MAX)
						{
							if(s->peerSeq[slot] != seq)
							{
								for(unsigned i = 0; i < 4u; i++)
									s->peerRing[slot][i] = msg->words[1u + i];
								s->peerSeq[slot] = seq;
								if(diff > 0)
								{
									const unsigned curSlot = s->roundSeq & CABLE_RING_MASK;
									if(s->peerSeq[curSlot] != s->roundSeq &&
									   s->myRing[curSlot][0] == s->roundSeq)
										rsSendReply(curSlot, false);
								}
							}
						}
						else if(!isReply && diff < 0 && diff >= -(int32_t)CABLE_WINDOW_MAX &&
						        s->myRing[slot][0] == seq)
						{
							rsSendReply(slot, true);
						}
					}
				}
			}
			break;
		case CABLE_MSG_LEAVE:
			if(msg->recipient == s->id && s->peer == msg->sender)
			{
				if(s->linkState != 4u) s->peer = 0u;
				else if(s->peerLeft == 0u)
				{
					s->peerLeft = 1u;
					s->peerLeftAt = s->tick;
				}
			}
			break;
		default:
			break;
	}
}

static void rsVblank(void)
{
	CableState *const s = CABLE;
	cableEnsureId();
	if(s->id == 0u) return;
	s->tick++;
	if(s->linkState == 2u)
	{
		if(cableMode())
		{
			if(s->peer == 0u && (s->tick & 7u) == 0u)
			{
				const uint32_t adv[2] = {CABLE_ADV_MAGIC, 2u};
				(void)cableSend(CABLE_MSG_ADVERTISEMENT, 0u, adv, 2u);
			}
			if(s->joining != 0u && s->tick - s->joinAt > CABLE_PEER_LIFE)
				s->joining = 0u;
			if(s->joining != 0u && s->peer == 0u && (s->tick & 3u) == 0u)
			{
				const uint32_t cap = CABLE_CAP_WIN2;
				(void)cableSend(CABLE_MSG_JOIN, s->joining, &cap, 1u);
			}
		}
	}
	else if(s->linkState == 4u && s->peer != 0u)
	{
		const unsigned curSlot = s->roundSeq & CABLE_RING_MASK;
		const bool curReady = (s->peerSeq[curSlot] == s->roundSeq);
		if(s->tick - s->lastPeer > CABLE_PEER_LIFE)
		{
			s->peer = 0u;
			s->peerLeft = 0u;
			return;
		}
		if(s->peerLeft != 0u && !curReady && s->tick - s->peerLeftAt >= CABLE_LEAVE_GRACE)
		{
			s->peer = 0u;
			s->peerLeft = 0u;
			return;
		}
		if(s->parent != 0u && s->roundSeq == 1u && !curReady && (s->tick & 3u) == 0u)
		{
			const uint32_t go = CABLE_GO_MAGIC;
			(void)cableSend(CABLE_MSG_PAYLOAD, s->peer, &go, 1u);
		}
		if(s->sendSeq > s->roundSeq && !curReady &&
		   s->tick - s->lastTxTick >= 1u && s->tick - s->retxTick[curSlot] >= 1u)
		{
			if(s->myRing[curSlot][0] == s->roundSeq && rsCanRetx() &&
			   cableSend(CABLE_MSG_PAYLOAD, s->peer, s->myRing[curSlot], 5u))
			{
				s->lastTxTick = s->tick;
				s->retxTick[curSlot] = s->tick;
			}
		}
	}
}

static void rsFillWindow(void)
{
	CableState *const s = CABLE;
	const uint32_t win = s->peerWin2 ? 2u : 1u;
	while(s->sendSeq - s->roundSeq < win)
	{
		const uint32_t seq = s->sendSeq;
		uint32_t tmp[5];
		tmp[0] = seq;
		const bool hasTx = (s->txHead != s->txTail);
		if(hasTx)
		{
			const unsigned slot = s->txTail & CABLE_TXQ_MASK;
			for(unsigned i = 0; i < 4u; i++) tmp[1u + i] = s->txQueue[slot][i];
		}
		else
		{
			for(unsigned i = 0; i < 4u; i++) tmp[1u + i] = 0u;
		}
		if(s->peer != 0u && !cableSend(CABLE_MSG_PAYLOAD, s->peer, tmp, 5u))
			break;
		uint32_t *const dst = s->myRing[seq & CABLE_RING_MASK];
		for(unsigned i = 0; i < 5u; i++) dst[i] = tmp[i];
		if(hasTx) s->txTail++;
		s->sendSeq++;
		s->lastTxTick = s->tick;
	}
}

static void rsLinkMain1(uint32_t *const regs)
{
	CableState *const s = CABLE;
	volatile uint8_t *const shouldAdvance = (volatile uint8_t*)(uintptr_t)regs[0];
	volatile uint16_t *const sendCmd = (volatile uint16_t*)(uintptr_t)regs[1];
	volatile uint16_t *const recvCmds = (volatile uint16_t*)(uintptr_t)regs[2];
	const ShimCableConfig *const cfg = cableCfg();
	volatile uint8_t *const glink = (volatile uint8_t*)(uintptr_t)cfg->gLinkAddr;
	const uint8_t adv = *shouldAdvance;
	uint8_t receivedNothing = 0u;

	if(s->linkState == 0u)
	{
		rsReset(false);
		cableZeroGLink();
		s->linkState = 1u;
	}
	else if(s->linkState == 1u)
	{
		if(adv == 1u)
		{
			rsReset(false);
			cableZeroGLink();
			s->linkState = 2u;
			if(cableMode())
			{
				const uint32_t a[2] = {CABLE_ADV_MAGIC, 2u};
				(void)cableSend(CABLE_MSG_ADVERTISEMENT, 0u, a, 2u);
			}
		}
	}
	else if(s->linkState == 2u)
	{
		if(adv == 2u)
		{
			rsReset(true);
			cableZeroGLink();
			s->linkState = 0u;
		}
		else if(adv == 1u && s->peer != 0u && s->parent != 0u)
		{
			rsEnterEstablished();
			const uint32_t go = CABLE_GO_MAGIC;
			(void)cableSend(CABLE_MSG_PAYLOAD, s->peer, &go, 1u);
		}
	}
	else if(s->linkState == 4u)
	{
		if(adv == 2u)
		{
			rsReset(true);
			cableZeroGLink();
			s->linkState = 0u;
		}
		else
		{
			uint32_t cmd[4];
			uint32_t any = 0u;
			for(unsigned i = 0; i < 4u; i++)
			{
				const uint32_t lo = sendCmd[i * 2u];
				const uint32_t hi = sendCmd[i * 2u + 1u];
				cmd[i] = lo | (hi << 16);
				any |= cmd[i];
			}
			if(any != 0u && (uint8_t)(s->txHead - s->txTail) < CABLE_TXQ_SLOTS)
			{
				const unsigned slot = s->txHead++ & CABLE_TXQ_MASK;
				for(unsigned i = 0; i < 4u; i++)
				{
					s->txQueue[slot][i] = cmd[i];
					sendCmd[i * 2u] = 0u;
					sendCmd[i * 2u + 1u] = 0u;
				}
			}
			rsFillWindow();
			const unsigned curSlot = s->roundSeq & CABLE_RING_MASK;
			if(s->peerSeq[curSlot] == s->roundSeq && s->myRing[curSlot][0] == s->roundSeq)
			{
				const unsigned mySlot = s->parent ? 0u : 1u;
				const unsigned peerSlot = 1u - mySlot;
				const bool transposed = (cfg->flags & SHIM_CABLE_FLAG_TRANSPOSED) != 0u;
				for(unsigned i = 0; i < 4u; i++)
				{
					const uint32_t mw = s->myRing[curSlot][1u + i];
					const uint32_t pw = s->peerRing[curSlot][i];
					if(transposed)
					{
						const unsigned w0 = (i * 2u) * 4u;
						const unsigned w1 = (i * 2u + 1u) * 4u;
						recvCmds[w0 + mySlot] = (uint16_t)(mw & 0xFFFFu);
						recvCmds[w0 + peerSlot] = (uint16_t)(pw & 0xFFFFu);
						recvCmds[w0 + 2u] = 0u;
						recvCmds[w0 + 3u] = 0u;
						recvCmds[w1 + mySlot] = (uint16_t)(mw >> 16);
						recvCmds[w1 + peerSlot] = (uint16_t)(pw >> 16);
						recvCmds[w1 + 2u] = 0u;
						recvCmds[w1 + 3u] = 0u;
					}
					else
					{
						recvCmds[mySlot * 8u + i * 2u] = (uint16_t)(mw & 0xFFFFu);
						recvCmds[mySlot * 8u + i * 2u + 1u] = (uint16_t)(mw >> 16);
						recvCmds[peerSlot * 8u + i * 2u] = (uint16_t)(pw & 0xFFFFu);
						recvCmds[peerSlot * 8u + i * 2u + 1u] = (uint16_t)(pw >> 16);
						recvCmds[16u + i * 2u] = 0u;
						recvCmds[16u + i * 2u + 1u] = 0u;
						recvCmds[24u + i * 2u] = 0u;
						recvCmds[24u + i * 2u + 1u] = 0u;
					}
				}
				s->roundSeq++;
				rsFillWindow();
				receivedNothing = 0u;
			}
			else
			{
				for(unsigned i = 0; i < 32u; i++) recvCmds[i] = 0u;
				receivedNothing = 1u;
			}
		}
	}

	*shouldAdvance = 0u;
	const bool hwErr = (s->linkState == 4u && s->peer == 0u);
	const uint8_t playerCount = s->peer ? 2u : 0u;
	const uint8_t localId = (s->peer != 0u && s->parent == 0u) ? 1u : 0u;
	const bool transposed = (cfg->flags & SHIM_CABLE_FLAG_TRANSPOSED) != 0u;
	const uint8_t isMaster = ((!transposed && s->linkState == 2u && s->peer == 0u) ||
	                          (s->peer != 0u && s->parent != 0u)) ? 8u : 0u;
	glink[0] = isMaster;
	glink[1] = (uint8_t)s->linkState;
	glink[2] = localId;
	glink[3] = playerCount;
	glink[12] = receivedNothing;
	glink[14] = (s->linkState == 4u && s->parent != 0u) ? 1u : 0u;
	for(unsigned i = 15u; i <= 19u; i++) glink[i] = 0u;
	if(hwErr) glink[16] = 1u;

	uint32_t status = localId | ((uint32_t)playerCount << 2);
	if(isMaster == 8u) status |= 0x20u;
	if(s->linkState == 4u) status |= 0x40u;
	if(receivedNothing) status |= 0x100u;
	if(hwErr) status |= 0x1000u;
	regs[0] = status;
}

// Function-entry hooks replace the whole function, so the SWI must return to
// the caller's return address (frame[13], saved user LR) rather than to
// frame[14] (LR_svc = the instruction after the SWI). Copying it into the
// return slot makes the existing trap epilogue restore all registers/CPSR and
// execute `movs pc, lr` at the caller's LR. Tail calls (GetMultiplayerId)
// instead let the assembly overwrite frame[14] with the target.
static uint32_t cableReturnToCaller(uint32_t *const frame)
{
	frame[14] = frame[13];
	return 0u;
}

uint32_t cable_trap(const uint32_t imm, uint32_t *const frame, const uint32_t spsr)
{
	(void)spsr;
	shim_sio_ensure_init();
	shim_sio_update_time();
	if(!cableEnabled()) return cableReturnToCaller(frame);

	switch(imm)
	{
		case SHIM_SWI_CABLE_DISABLE:
			rsReset(cableMode());
			cableZeroGLink();
			return cableReturnToCaller(frame);
		case SHIM_SWI_CABLE_ENABLE:
			cableZeroGLink();
			return cableReturnToCaller(frame);
		case SHIM_SWI_CABLE_MPID:
		{
			const ShimCableConfig *const cfg = cableCfg();
			if(cfg->wirelessCommTypeAddr != 0u &&
			   *(const volatile uint8_t*)(uintptr_t)cfg->wirelessCommTypeAddr == 1u)
			{
				const uint32_t fn = cfg->rfuGetMultiplayerIdAddr;
				if(fn >= 0x080000C0u && fn < 0x0A000000u)
				{
					// Tail call: assembly replaces the return slot and keeps
					// frame[13] (caller LR) so the game's RFU function returns
					// straight to our caller.
					return fn | 1u;
				}
			}
			frame[0] = (CABLE->peer != 0u && CABLE->parent == 0u) ? 1u : 0u;
			return cableReturnToCaller(frame);
		}
		case SHIM_SWI_CABLE_LINK:
			// Command-boundary network drain (drains the ARM11 LinkRfu queue)
			// plus deferred per-frame vblank work, then the ported LinkMain1.
			shim_net_poll_cmd();
			if(CABLE->pendingTick != 0u)
			{
				CABLE->pendingTick = 0u;
				rsVblank();
			}
			rsLinkMain1(frame);
			return cableReturnToCaller(frame);
		default:
			return cableReturnToCaller(frame);
	}
}

void cable_net_receive(const void *const buf, const unsigned len, const uint16_t src)
{
	(void)src;
	if(!cableEnabled() || len < 16u) return;
	const CableWire *const w = (const CableWire*)buf;
	if(w->magic != CABLE_MAGIC) return;
	const unsigned count = (w->typeLen >> 8) & 0xFFu;
	if(count > CABLE_MAX_WORDS || len < 16u + count * 4u) return;
	if(w->sender == 0u) return;
	cableEnsureId();
	CableMsg m;
	m.type = w->typeLen & 0xFFu;
	m.sender = w->sender;
	m.recipient = w->recipient;
	m.length = count;
	for(unsigned i = 0; i < count; i++) m.words[i] = w->words[i];
	rsReceive(&m);
}

void cable_frame_update(void)
{
	if(!cableEnabled()) return;
	CABLE->pendingTick = 1u;
}
