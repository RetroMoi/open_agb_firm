/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   RFU (GBA Wireless Adapter) state machine.
 *   Ported from gpSP rfu.c:
 *     Copyright (C) 2023 David Guillen Fandres <david@davidgf.net>, GPLv2+.
 *   Stripped of link_bus/netplay/savestate code; network I/O goes through the
 *   rfu_net_send()/rfu_net_poll() hooks, and the SIO registers live in the
 *   virtual SIO model (sio_model.c).
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 */

#include <string.h>
#include "rfu_model.h"
#include "shim_config.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))

// Virtual SIO register accessors (implemented in sio_model.c).
extern u16 shim_sio_hw_get_siocnt(void);
extern void shim_sio_hw_set_siocnt(u16 val);
extern void shim_sio_hw_set_siodata32(u32 val);
extern u32 shim_get_ticks(void);

// ---------------------------------------------------------------------------
// Tunables / limits (smaller than gpSP to fit the 8 KiB EWRAM state area).
// ---------------------------------------------------------------------------
#define MAX_RFU_PEERS       16u  // Must be a power of two (index modulo).
#define RFU_PKT_QUEUE_SIZE  16u
#define RFU_PKT_QUEUE_MASK  (RFU_PKT_QUEUE_SIZE - 1u)

#define RFU_DEF_TIMEOUT     32u  // Frames (~533 ms).
#define RFU_DEF_RTXMAX      4u
// Retry interval for CONNECT_REQ while the game polls ISCONNECTED (busy loop
// in LinkWireless::keepConnecting). In 16.78 MHz cycles (0.125 s).
#define RFU_CONNECT_RETRY_CYCLES (16777216u / 8u)
#define BCST_ANNOUNCE_VB    30u
#define RFU_HOST_TTL        240u
#define RFU_POLL_CYCLES     4096u
#define RFU_CLIENT_BACKLOG  4u

#define RFU_CONN_INPROGRESS 0x01000000u
#define RFU_CONN_FAILED     0x02000000u
#define RFU_CONN_COMP_FAIL  0x01000000u

#define RFU_CMD_INIT1       0x10u
#define RFU_CMD_INIT2       0x3du
#define RFU_CMD_SYSCFG      0x17u
#define RFU_CMD_LINKPWR     0x11u
#define RFU_CMD_SYSVER      0x12u
#define RFU_CMD_SYSSTAT     0x13u
#define RFU_CMD_SLOTSTAT    0x14u
#define RFU_CMD_BCST_DATA   0x16u
#define RFU_CMD_HOST_START  0x19u
#define RFU_CMD_HOST_ACCEPT 0x1au
#define RFU_CMD_HOST_STOP   0x1bu
#define RFU_CMD_BCRD_START  0x1cu
#define RFU_CMD_BCRD_FETCH  0x1du
#define RFU_CMD_BCRD_STOP   0x1eu
#define RFU_CMD_CONNECT     0x1fu
#define RFU_CMD_ISCONNECTED 0x20u
#define RFU_CMD_CONCOMPL    0x21u
#define RFU_CMD_SEND_DATA   0x24u
#define RFU_CMD_SEND_DATAW  0x25u
#define RFU_CMD_RECV_DATA   0x26u
#define RFU_CMD_WAIT        0x27u
#define RFU_CMD_RTX_WAIT    0x37u
#define RFU_CMD_DISCONNECT  0x30u
#define RFU_CMD_RESP_TIMEO  0x27u
#define RFU_CMD_RESP_DATA   0x28u
#define RFU_CMD_RESP_DISC   0x29u

#define RFU_COMSTATE_RESET     0u
#define RFU_COMSTATE_HANDSHAKE 1u
#define RFU_COMSTATE_WAITCMD   2u
#define RFU_COMSTATE_WAITDAT   3u
#define RFU_COMSTATE_RESPCMD   4u
#define RFU_COMSTATE_RESPDAT   5u
#define RFU_COMSTATE_RESPERR   6u
#define RFU_COMSTATE_RESPERR2  7u
#define RFU_COMSTATE_WAITEVENT 8u
#define RFU_COMSTATE_WAITRESP  9u

#define RFU_STATE_IDLE       0u
#define RFU_STATE_HOST       1u
#define RFU_STATE_CONNECTING 2u
#define RFU_STATE_CLIENT     3u

#define NET_RFU_HEADER       0x52465531u // "RFU1"
#define NET_RFU_BROADCAST    0x00u
#define NET_RFU_CONNECT_REQ  0x01u
#define NET_RFU_CONNECT_ACK  0x02u
#define NET_RFU_CONNECT_NACK 0x03u
#define NET_RFU_DISCONNECT   0x04u
#define NET_RFU_HOST_SEND    0x05u
#define NET_RFU_CLIENT_SEND  0x06u
#define NET_RFU_CLIENT_ACK   0x07u

// ---------------------------------------------------------------------------
// All mutable state lives in EWRAM (SHIM_STATE_BASE + SHIM_RFU_STATE_OFFSET),
// never in the cave blob (FCRAM may be read-only for the GBA).
// ---------------------------------------------------------------------------
typedef struct
{
	u32 datalen;
	u8  data[16];
} RfuHostPkt;

typedef struct
{
	u16 client_id;
	u16 devid;
	u16 clttl;
	u8  qhead;
	u8  qcount;
	RfuHostPkt pkts[RFU_PKT_QUEUE_SIZE];
} RfuHostClient;

typedef struct
{
	u16 hblen;
	u8  hdata[128];
} RfuClientPkt;

typedef struct
{
	u8  valid;
	u8  ttl;
	u16 client_id;
	u16 device_id;
	u32 data[6];
} RfuPeerBcst;

typedef struct
{
	u32 prev_data;
	u32 comstate, cnt, state;
	// RFU STWI commands carry at most 28 parameter words (rfu cmd 0x24/0x25)
	// and responses at most 1+16 words; 32 words (was 255) is ample and frees
	// ~900 bytes for the link-cable state.
	u32 buf[32];
	u8  cmd, plen;
	u32 timeout_cycles, resp_timeout;
	u32 late_cycles;
	u32 poll_cycles;
	u8  timeout, rtx_max;
	struct
	{
		u32 buf[23];
		u8  blen;
	} tx_buf;
	struct
	{
		u16 devid;
		u8  tx_ttl;
		u8  bcast_pending; // Broadcast announcement deferred to trap context.
		u32 bdata[6];
		RfuHostClient clients[4];
	} host;
	struct
	{
		u16 devid;
		u16 clnum;
		u16 host_id;
		u16 reqid;          // Requested host device id (for CONNECT retries).
		u32 last_req_ticks; // Tick time of the last CONNECT_REQ send.
		u8  frame_reads;
		u8  qhead;
		u8  qcount;
		u8  pad;
		RfuClientPkt pkts[RFU_PKT_QUEUE_SIZE];
	} client;
	RfuPeerBcst peer_bcst[MAX_RFU_PEERS];
	u32 rngState;
} RfuState;

#define S ((RfuState*)(SHIM_STATE_BASE + SHIM_RFU_STATE_OFFSET))

// Handshake diagnostics live in their own state region and are NOT cleared by
// rfu_reset(): after a CHECK_ERRORS -> activate() reset, ir_debug.txt still
// shows the counters and the event ring of the failed connection attempt.
typedef struct
{
	u32 host0NetDevid;
	u32 host0Clttl;
	u32 clientReqHost;
	u32 linkPwrLast;
	u32 isConnLast;
	u32 compLast;
	u16 cReqTx, cReqRx, cAckTx, cAckRx, cNackTx, cNackRx;
	u16 cHostTx, cHostRx, cCliTx, cCliRx, cCliAckTx, cCliAckRx;
	u16 linkPwrCnt, connectCmdCnt, connectCmdFound, connectRetryCnt;
	u16 discTx, discRx, bcastRx, hostStartCnt;
	u32 evSeq;
	u16 ev[16];
	u32 lastBcastDevid;
	u32 lastLinkPwrLogged;
} RfuDiagState;

#define D ((RfuDiagState*)(SHIM_STATE_BASE + SHIM_DIAG_STATE_OFFSET))

// RfuState/RfuNetState/RfuDiagState/CableState must not overlap each other or
// the stack. RfuState comes before the cable state (link_cable.c).
typedef char rfu_state_fits[(SHIM_RFU_STATE_OFFSET + sizeof(RfuState) <= SHIM_CABLE_STATE_OFFSET &&
                             SHIM_CABLE_STATE_OFFSET <= SHIM_NET_STATE_OFFSET) ? 1 : -1];
typedef char rfu_diag_state_fits[(SHIM_DIAG_STATE_OFFSET + sizeof(RfuDiagState) <= SHIM_STATE_SIZE) ? 1 : -1];

#define rfu_prev_data      (S->prev_data)
#define rfu_comstate       (S->comstate)
#define rfu_cnt            (S->cnt)
#define rfu_state          (S->state)
#define rfu_buf            (S->buf)
#define rfu_cmd            (S->cmd)
#define rfu_plen           (S->plen)
#define rfu_timeout_cycles (S->timeout_cycles)
#define rfu_resp_timeout   (S->resp_timeout)
#define rfu_late_cycles    (S->late_cycles)
#define rfu_poll_cycles    (S->poll_cycles)
#define rfu_timeout        (S->timeout)
#define rfu_rtx_max        (S->rtx_max)
#define rfu_tx_buf         (S->tx_buf)
#define rfu_host           (S->host)
#define rfu_client         (S->client)
#define rfu_peer_bcst      (S->peer_bcst)

// ---------------------------------------------------------------------------
// Small deterministic PRNG (xorshift32).
// ---------------------------------------------------------------------------
static void rfu_randSeed(u32 seed)
{
	S->rngState = seed ? seed : 0x12345678u;
}

static u32 rfu_randGen(void)
{
	u32 x = S->rngState;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	S->rngState = x;
	return x;
}

// ---------------------------------------------------------------------------
// Helpers.
// ---------------------------------------------------------------------------
static inline u32 upack32(const u8 *ptr)
{
	return (u32)ptr[3] | ((u32)ptr[2] << 8) | ((u32)ptr[1] << 16) | ((u32)ptr[0] << 24);
}

static inline u32 leupack32(const u8 *ptr)
{
	return (u32)ptr[0] | ((u32)ptr[1] << 8) | ((u32)ptr[2] << 16) | ((u32)ptr[3] << 24);
}

static inline u32 netorder32(u32 v)
{
	return ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8) |
	       ((v >> 8) & 0xFF00u) | ((v >> 24) & 0xFFu);
}

#define rfu_host_pkt(c, n) \
	(rfu_host.clients[c].pkts[(rfu_host.clients[c].qhead + (n)) & RFU_PKT_QUEUE_MASK])
#define rfu_client_pkt(n) \
	(rfu_client.pkts[(rfu_client.qhead + (n)) & RFU_PKT_QUEUE_MASK])

static inline u32 rfu_host_front_len(u32 c)
{
	return rfu_host.clients[c].qcount ? rfu_host_pkt(c, 0).datalen : 0u;
}

static inline u32 rfu_client_front_len(void)
{
	return rfu_client.qcount ? rfu_client_pkt(0).hblen : 0u;
}

static bool rfu_devid_taken(u16 n)
{
	u32 i;
	if (n == rfu_host.devid)
		return true;
	for (i = 0; i < 4; i++)
		if (rfu_host.clients[i].devid == n)
			return true;
	return false;
}

static u16 new_devid(void)
{
	while (1)
	{
		u16 n = (u16)(rfu_randGen() ^ (u16)shim_get_ticks());
		if (n && n != 0xFFFFu && !rfu_devid_taken(n))
			return n;
	}
}

static void rfu_event(u16 ev)
{
	D->ev[D->evSeq & 15u] = ev;
	D->evSeq++;
}

static void rfu_count(u16 *const c)
{
	if (*c != 0xFFFFu)
		(*c)++;
}

// Counts every occurrence; logs only the first few into the small event ring
// so handshake events are not evicted by steady-state data traffic.
static void rfu_count_event(u16 *const c, u16 ev)
{
	rfu_count(c);
	if (*c <= 3u)
		rfu_event(ev);
}

static void rfu_send(u16 client_id, const u32 *pkt, unsigned len)
{
	rfu_net_send(client_id, pkt, len);
}

static void rfu_net_send_cmd(u16 client_id, u32 ptype, u32 h)
{
	u32 pkt[4] = {
		netorder32(NET_RFU_HEADER),
		netorder32(ptype),
		netorder32(h),
		0
	};
	rfu_send(client_id, pkt, 16);
}

static void rfu_net_send_bcast(u32 ptype, u32 h, const u32 *pload)
{
	u32 i;
	u32 pkt[9] = {
		netorder32(NET_RFU_HEADER),
		netorder32(ptype),
		netorder32(h),
	};
	for (i = 0; i < 6; i++)
		pkt[i + 3] = netorder32(pload[i]);
	rfu_send(0xFFFFu, pkt, sizeof(pkt));
}

static void rfu_net_send_data(u16 client_id, u32 ptype, u32 h, const u32 *pload, unsigned plen)
{
	u32 i;
	struct
	{
		u32 header[3];
		u8  data8[92];
	} pkt = {
		{
			netorder32(NET_RFU_HEADER),
			netorder32(ptype),
			netorder32(h),
		},
	};
	for (i = 0; i < plen; i++)
		pkt.data8[i] = (u8)(pload[i / 4u] >> (8u * (i & 3u)));
	// Send only header + real payload bytes (12 + plen); the receiver accepts
	// any len >= 12 + blen and zero padding is unnecessary (much less airtime
	// for the real IR transport and the KEYCNT link).
	rfu_send(client_id, pkt.header, 12u + plen);
}

// Sends (or retransmits) CONNECT_REQ to the cached host node id. host_id ==
// 0xFFFF is a broadcast probe when the requested host was not in the peer
// cache; the matching host ACKs with its real node id.
static void rfu_send_connect_req(void)
{
	const u16 dst = rfu_client.host_id ? rfu_client.host_id : 0xFFFFu;
	rfu_net_send_cmd(dst, NET_RFU_CONNECT_REQ, rfu_client.reqid);
	rfu_client.last_req_ticks = shim_get_ticks();
	rfu_count(&D->cReqTx);
	rfu_event((u16)(SHIM_DIAG_EVT_CONNECT_REQ_TX | (rfu_client.reqid & 0x0FFFu)));
}

bool rfu_is_waiting(void)
{
	return rfu_comstate == RFU_COMSTATE_WAITEVENT || rfu_comstate == RFU_COMSTATE_WAITRESP;
}

void rfu_get_diag(ShimDiag *const d)
{
	u32 i, peers = 0;
	for (i = 0; i < MAX_RFU_PEERS; i++)
		if (rfu_peer_bcst[i].valid)
			peers++;
	d->rfuComstate = rfu_comstate;
	d->rfuState = rfu_state;
	d->rfuCmd = rfu_cmd;
	d->rfuPlen = rfu_plen;
	d->rfuHostDevid = rfu_host.devid;
	d->rfuClientDevid = rfu_client.devid;
	d->rfuClientClnum = rfu_client.clnum;
	d->rfuClientHostId = rfu_client.host_id;
	d->rfuClientQcount = rfu_client.qcount;
	d->rfuPeerValid = peers;
	d->rfuHostClient0NetDevid = ((u32)rfu_host.clients[0].client_id << 16) | rfu_host.clients[0].devid;
	d->rfuHostClient0Ttl = rfu_host.clients[0].clttl;
	d->rfuClientReqidHostId = ((u32)rfu_client.reqid << 16) | rfu_client.host_id;
	d->rfuLinkPwrLast = D->linkPwrLast;
	d->rfuIsConnLast = D->isConnLast;
	d->rfuCompLast = D->compLast;
	d->rfuCntA = ((u32)D->cReqTx << 16) | D->cReqRx;
	d->rfuCntB = ((u32)D->cAckTx << 16) | D->cAckRx;
	d->rfuCntC = ((u32)D->cNackTx << 16) | D->cNackRx;
	d->rfuCntD = ((u32)D->cHostTx << 16) | D->cHostRx;
	d->rfuCntE = ((u32)D->cCliTx << 16) | D->cCliRx;
	d->rfuCntF = ((u32)D->cCliAckTx << 16) | D->cCliAckRx;
	d->rfuCntG = ((u32)D->linkPwrCnt << 16) | D->connectCmdCnt;
	d->rfuCntH = ((u32)D->connectCmdFound << 16) | D->connectRetryCnt;
	d->rfuCntI = ((u32)D->discTx << 16) | D->discRx;
	d->rfuCntJ = ((u32)D->bcastRx << 16) | D->hostStartCnt;
	d->rfuEvSeq = D->evSeq;
	for (i = 0; i < 16; i++)
	{
		const u16 ev = D->ev[(D->evSeq - 16u + i) & 15u];
		d->rfuEvPack[i >> 1] |= (u32)ev << ((i & 1u) ? 16u : 0u);
	}
}

void rfu_reset(void)
{
	rfu_prev_data = 0;
	rfu_cnt = 0;
	rfu_state = RFU_STATE_IDLE;
	rfu_comstate = RFU_COMSTATE_RESET;
	rfu_timeout_cycles = 0;
	rfu_resp_timeout = 0;
	rfu_late_cycles = 0;
	rfu_timeout = RFU_DEF_TIMEOUT;
	rfu_rtx_max = RFU_DEF_RTXMAX;
	memset(&rfu_host, 0, sizeof(rfu_host));
	memset(&rfu_client, 0, sizeof(rfu_client));
	memset(rfu_peer_bcst, 0, sizeof(rfu_peer_bcst));
	memset(&rfu_tx_buf, 0, sizeof(rfu_tx_buf));
	rfu_randSeed(shim_get_ticks());
}

static s32 rfu_process_command(void)
{
	u32 i, j, cnt = 0;

	// Drain packets that arrived from peers before evaluating the command, so
	// status/scan/data commands observe fresh peer state (broadcasts,
	// connection requests, queued data). This ignores the periodic throttle
	// and drains the full LinkRfu queue (bounded by 16 entries), because a
	// search wait may perform no SIO accesses at all.
	rfu_net_poll_cmd();

	switch (rfu_cmd)
	{
		case RFU_CMD_INIT1:
		case RFU_CMD_INIT2:
			return 0;

		case RFU_CMD_SYSCFG:
			rfu_timeout  = (u8)rfu_buf[0];
			rfu_rtx_max  = (u8)(rfu_buf[0] >> 8);
			return 0;

		case RFU_CMD_SYSVER:
			rfu_buf[0] = 0x00830117u;
			return 1;

		case RFU_CMD_SYSSTAT:
			if (rfu_state == RFU_STATE_HOST)
				rfu_buf[0] = (1u << 24) | rfu_host.devid;
			else if (rfu_state == RFU_STATE_CLIENT)
				rfu_buf[0] = (5u << 24) | ((1u << rfu_client.clnum) << 16) | rfu_client.devid;
			else
				rfu_buf[0] = 0;
			return 1;

		case RFU_CMD_SLOTSTAT:
			if (rfu_state == RFU_STATE_HOST)
			{
				rfu_buf[cnt++] = 0;
				for (i = 0; i < 4; i++)
					if (rfu_host.clients[i].devid)
					{
						rfu_buf[0]++;
						rfu_buf[cnt++] = rfu_host.clients[i].devid | (i << 16);
					}
				return (s32)cnt;
			}
			return 0;

		case RFU_CMD_LINKPWR:
			if (rfu_state == RFU_STATE_HOST)
				rfu_buf[0] = (rfu_host.clients[0].devid ? 0x000000ffu : 0u) |
				             (rfu_host.clients[1].devid ? 0x0000ff00u : 0u) |
				             (rfu_host.clients[2].devid ? 0x00ff0000u : 0u) |
				             (rfu_host.clients[3].devid ? 0xff000000u : 0u);
			else if (rfu_state == RFU_STATE_CLIENT)
				rfu_buf[0] = 0xffffffffu;
			else
				rfu_buf[0] = 0;
			D->linkPwrLast = rfu_buf[0];
			rfu_count(&D->linkPwrCnt);
			if (D->linkPwrLast != D->lastLinkPwrLogged)
			{
				D->lastLinkPwrLogged = D->linkPwrLast;
				rfu_event((u16)(SHIM_DIAG_EVT_LINKPWR | (D->linkPwrLast ? 1u : 0u)));
			}
			return 1;

		case RFU_CMD_BCRD_START:
			return 0;

		case RFU_CMD_BCRD_STOP:
		case RFU_CMD_BCRD_FETCH:
			i = rfu_randGen() % MAX_RFU_PEERS;
			for (j = 0, cnt = 0; cnt < 4 * 7 && j < MAX_RFU_PEERS; j++)
			{
				u32 entry = (i + j) % MAX_RFU_PEERS;
				if (rfu_peer_bcst[entry].valid)
				{
					rfu_buf[cnt++] = rfu_peer_bcst[entry].device_id;
					memcpy(&rfu_buf[cnt], rfu_peer_bcst[entry].data,
					       sizeof(rfu_peer_bcst[entry].data));
					cnt += 6;
				}
			}
			return (s32)cnt;

		case RFU_CMD_BCST_DATA:
			if (rfu_plen == 6)
				memcpy(rfu_host.bdata, rfu_buf, sizeof(rfu_host.bdata));
			return 0;

		case RFU_CMD_HOST_START:
			if (rfu_state == RFU_STATE_CLIENT)
				return -1;
			if (rfu_state == RFU_STATE_IDLE)
			{
				rfu_host.devid = new_devid();
				memset(rfu_host.clients, 0, sizeof(rfu_host.clients));
				rfu_state = RFU_STATE_HOST;
				rfu_count(&D->hostStartCnt);
			}
			rfu_host.tx_ttl = 0xff;
			return 0;

		case RFU_CMD_HOST_STOP:
			if (rfu_state == RFU_STATE_IDLE)
				return -1;
			if (rfu_state == RFU_STATE_HOST)
			{
				for (i = 0; i < 4; i++)
					if (rfu_host.clients[i].devid)
						return 0;
				rfu_state = RFU_STATE_IDLE;
			}
			return 0;

		case RFU_CMD_HOST_ACCEPT:
			if (rfu_state == RFU_STATE_IDLE)
				return -1;
			for (i = 0; i < 4; i++)
				if (rfu_host.clients[i].devid)
					rfu_buf[cnt++] = rfu_host.clients[i].devid | (i << 16);
			return (s32)cnt;

		case RFU_CMD_CONNECT:
			if (rfu_state == RFU_STATE_HOST)
				return -1;
			{
				const u16 reqid = (u16)(rfu_buf[0] & 0xffffu);
				u16 host_id = 0;
				// Match even a stale cache entry (broadcast expired) so a
				// server shown in the menu stays connectable. Peer slots keep
				// their client_id/device_id after valid is cleared.
				for (i = 0; i < MAX_RFU_PEERS; i++)
				{
					if (rfu_peer_bcst[i].client_id &&
					    rfu_peer_bcst[i].device_id == reqid)
					{
						host_id = rfu_peer_bcst[i].client_id;
						rfu_peer_bcst[i].valid = 1;
						rfu_peer_bcst[i].ttl = 0xff;
						break;
					}
				}
				rfu_client.reqid = reqid;
				rfu_client.host_id = host_id ? host_id : 0xFFFFu;
				rfu_state = RFU_STATE_CONNECTING;
				rfu_count(&D->connectCmdCnt);
				if (host_id)
					rfu_count(&D->connectCmdFound);
				rfu_event((u16)(SHIM_DIAG_EVT_CONNECT_CMD | (host_id ? 1u : 0u)));
				rfu_send_connect_req();
			}
			return 0;

		case RFU_CMD_ISCONNECTED:
			if (rfu_state == RFU_STATE_HOST)
				return -1;
			if (rfu_state == RFU_STATE_CONNECTING)
			{
				// The game polls ISCONNECTED in a tight loop; retransmit
				// CONNECT_REQ when the IR link drops the request or the ACK.
				const u32 now = shim_get_ticks();
				if ((s32)(now - rfu_client.last_req_ticks) >= (s32)RFU_CONNECT_RETRY_CYCLES)
				{
					rfu_count(&D->connectRetryCnt);
					rfu_event(SHIM_DIAG_EVT_CONNECT_RETRY);
					rfu_send_connect_req();
				}
				rfu_buf[0] = RFU_CONN_INPROGRESS;
			}
			else if (rfu_state == RFU_STATE_IDLE)
			{
				rfu_buf[0] = RFU_CONN_FAILED;
				D->isConnLast = rfu_buf[0];
				rfu_event(SHIM_DIAG_EVT_ISCONN_DONE | 1u);
			}
			else
			{
				rfu_buf[0] = rfu_client.devid | ((u32)rfu_client.clnum << 16);
				D->isConnLast = rfu_buf[0];
				rfu_event(SHIM_DIAG_EVT_ISCONN_DONE | 2u);
			}
			return 1;

		case RFU_CMD_CONCOMPL:
			if (rfu_state == RFU_STATE_HOST)
				return -1;
			if (rfu_state == RFU_STATE_CLIENT)
			{
				rfu_buf[0] = rfu_client.devid | ((u32)rfu_client.clnum << 16);
				D->compLast = rfu_buf[0];
				rfu_event(SHIM_DIAG_EVT_CONCOMPL | 1u);
			}
			else
			{
				rfu_buf[0] = RFU_CONN_COMP_FAIL;
				rfu_state = RFU_STATE_IDLE;
				D->compLast = rfu_buf[0];
				rfu_event(SHIM_DIAG_EVT_CONCOMPL);
			}
			return 1;

		case RFU_CMD_SEND_DATAW:
		case RFU_CMD_SEND_DATA:
			if (!rfu_plen)
				return 0;
			if (rfu_state == RFU_STATE_HOST)
			{
				rfu_tx_buf.blen = (u8)(rfu_buf[0] & 0x7Fu);
				memcpy(rfu_tx_buf.buf, &rfu_buf[1],
				       MIN(rfu_plen - 1u, sizeof(rfu_tx_buf.buf) / sizeof(u32)) * sizeof(u32));
			}
			else if (rfu_state == RFU_STATE_CLIENT)
			{
				rfu_tx_buf.blen = (u8)((rfu_buf[0] >> (8u + rfu_client.clnum * 5u)) & 0x1Fu);
				memcpy(rfu_tx_buf.buf, &rfu_buf[1],
				       MIN(rfu_plen - 1u, sizeof(rfu_tx_buf.buf) / sizeof(u32)) * sizeof(u32));
			}
			/* fallthrough */ // gpSP: both SendData and SendDataAndWait transmit now.
		case RFU_CMD_RTX_WAIT:
			if (rfu_state == RFU_STATE_HOST)
			{
				if (rfu_tx_buf.blen <= 90u)
				{
					for (i = 0; i < 4; i++)
						if (rfu_host.clients[i].devid)
						{
							rfu_count_event(&D->cHostTx, SHIM_DIAG_EVT_HOST_SEND_TX);
							rfu_net_send_data(rfu_host.clients[i].client_id,
								NET_RFU_HOST_SEND, rfu_tx_buf.blen, rfu_tx_buf.buf,
								rfu_tx_buf.blen);
						}
				}
			}
			else if (rfu_state == RFU_STATE_CLIENT)
			{
				if (rfu_tx_buf.blen <= 16u)
				{
					rfu_count_event(&D->cCliTx, SHIM_DIAG_EVT_CLIENT_SEND_TX);
					rfu_net_send_data(rfu_client.host_id, NET_RFU_CLIENT_SEND,
						((u32)rfu_tx_buf.blen << 24) |
						((u32)rfu_client.clnum << 16) | rfu_client.devid,
						rfu_tx_buf.buf, rfu_tx_buf.blen);
				}
			}
			else
				return -1;
			break;

		case RFU_CMD_RECV_DATA:
			if (rfu_state == RFU_STATE_HOST)
			{
				u32 cnt2 = 1, bufbytes = 0;
				rfu_buf[0] = 0;
				for (i = 0; i < 4; i++)
				{
					u32 dlen = MIN(16u, rfu_host_front_len(i));
					if (rfu_host.clients[i].devid && dlen != 0)
					{
						const u8 *pdata = rfu_host_pkt(i, 0).data;
						for (j = 0; j < dlen; j++, bufbytes++)
						{
							u32 *word = &rfu_buf[1 + bufbytes / 4u];
							if (!(bufbytes & 3u))
								*word = 0;
							*word |= (u32)pdata[j] << (8u * (bufbytes & 3u));
						}
						rfu_buf[0] |= dlen << (8u + i * 5u);
						rfu_host.clients[i].qhead = (u8)((rfu_host.clients[i].qhead + 1u) & RFU_PKT_QUEUE_MASK);
						rfu_host.clients[i].qcount--;
					}
				}
				return (s32)(cnt2 + (bufbytes + 3u) / 4u);
			}
			else if (rfu_state == RFU_STATE_CLIENT)
			{
				u32 cnt2 = 0;
				u32 dlen = rfu_client_front_len();
				if (dlen)
					rfu_client.frame_reads++;
				rfu_buf[cnt2++] = dlen;
				for (j = 0; j < (dlen + 3u) / 4u; j++)
					rfu_buf[cnt2++] = leupack32(&rfu_client_pkt(0).hdata[j * 4u]);
				if (dlen & 3u)
					rfu_buf[cnt2 - 1u] &= 0xFFFFFFFFu >> (8u * (4u - (dlen & 3u)));
				if (dlen)
				{
					rfu_client.qhead = (u8)((rfu_client.qhead + 1u) & RFU_PKT_QUEUE_MASK);
					rfu_client.qcount--;
				}
				return (s32)cnt2;
			}
			break;

		case RFU_CMD_WAIT:
			return 0;

		case RFU_CMD_DISCONNECT:
			if (rfu_state == RFU_STATE_CLIENT)
			{
				rfu_net_send_cmd(rfu_client.host_id, NET_RFU_DISCONNECT,
					rfu_client.devid | ((u32)rfu_client.clnum << 16));
				rfu_count(&D->discTx);
				rfu_state = RFU_STATE_IDLE;
			}
			else if (rfu_state == RFU_STATE_HOST)
			{
				for (i = 0; i < 4; i++)
					if (rfu_buf[0] & (1u << i))
					{
						rfu_net_send_cmd(rfu_host.clients[i].client_id, NET_RFU_DISCONNECT,
							rfu_host.clients[i].devid | (i << 16));
						rfu_count(&D->discTx);
						memset(&rfu_host.clients[i], 0, sizeof(rfu_host.clients[i]));
					}
			}
			return 0;

		default:
			break;
	}
	return 0;
}

static bool rfu_host_client_late(u32 c)
{
	u32 bits = 0, n = 0;
	if (!rfu_host.clients[c].devid || rfu_host_front_len(c))
		return false;
	// A single bit per read was not tracked in the stripped model: a client
	// counts as "steady" once its slot is connected and the slot has answered
	// at least once (approximated by clttl == 0).
	(void)bits;
	n = (rfu_host.clients[c].clttl == 0) ? RFU_HOST_TTL : 0;
	return n >= 14u;
}

static bool rfu_host_late(void)
{
	u32 i;
	if (!rfu_late_cycles)
		return false;
	for (i = 0; i < 4; i++)
		if (rfu_host_client_late(i))
			return true;
	return false;
}

static bool rfu_data_avail(void)
{
	if (rfu_state == RFU_STATE_CLIENT)
	{
		if (!rfu_client_front_len())
			return false;
		if (!rfu_client.frame_reads)
			return true;
		return rfu_client.frame_reads < 2u && rfu_client.qcount > RFU_CLIENT_BACKLOG;
	}
	else if (rfu_state == RFU_STATE_HOST)
	{
		u32 i;
		bool any = false;
		for (i = 0; i < 4; i++)
			if (rfu_host.clients[i].devid && rfu_host_front_len(i))
				any = true;
		return any && !rfu_host_late();
	}
	return false;
}

u32 rfu_transfer(u32 sent_value)
{
	u32 retval = 0x80000000u;

	switch (rfu_comstate)
	{
		case RFU_COMSTATE_RESET:
			retval = 0;
			if ((sent_value & 0xFFFFu) == 0x494Eu)
				rfu_comstate = RFU_COMSTATE_HANDSHAKE;
			break;

		case RFU_COMSTATE_HANDSHAKE:
			if (sent_value == 0xB0BB8001u)
				rfu_comstate = RFU_COMSTATE_WAITCMD;
			retval = (sent_value << 16) | ((~rfu_prev_data) & 0xFFFFu);
			break;

		case RFU_COMSTATE_WAITCMD:
			if ((sent_value >> 16) == 0x9966u)
			{
				rfu_plen = (u8)(sent_value >> 8);
				rfu_cmd  = (u8)(sent_value);
				rfu_cnt = 0;
				if (!rfu_plen)
				{
					s32 ret = rfu_process_command();
					if (ret < 0)
					{
						rfu_comstate = RFU_COMSTATE_RESPERR;
						rfu_cmd = (u8)(-ret);
						rfu_plen = 1;
					}
					else
					{
						rfu_comstate = RFU_COMSTATE_RESPCMD;
						rfu_plen = (u8)ret;
					}
				}
				else
					rfu_comstate = RFU_COMSTATE_WAITDAT;
			}
			break;

		case RFU_COMSTATE_WAITDAT:
			rfu_buf[rfu_cnt++] = sent_value;
			if (rfu_cnt == rfu_plen)
			{
				s32 ret = rfu_process_command();
				if (ret < 0)
				{
					rfu_comstate = RFU_COMSTATE_RESPERR;
					rfu_cmd = (u8)(-ret);
					rfu_plen = 1;
				}
				else
				{
					rfu_comstate = RFU_COMSTATE_RESPCMD;
					rfu_plen = (u8)ret;
				}
				rfu_cnt = 0;
			}
			break;

		case RFU_COMSTATE_RESPCMD:
			retval = 0x99660080u | rfu_cmd | ((u32)rfu_plen << 8);
			if (rfu_cmd == RFU_CMD_WAIT || rfu_cmd == RFU_CMD_RTX_WAIT ||
			    rfu_cmd == RFU_CMD_SEND_DATAW)
			{
				rfu_comstate = RFU_COMSTATE_WAITEVENT;
				rfu_poll_cycles = RFU_POLL_CYCLES;
				rfu_timeout_cycles = (u32)rfu_timeout * (16777216u / 60u);
				rfu_resp_timeout  = (u32)rfu_rtx_max * (16777216u / 60u / 6u);
				rfu_late_cycles   = 10u * (16777216u / 60u);
				if (rfu_late_cycles >= rfu_timeout_cycles)
					rfu_late_cycles = rfu_timeout_cycles ? rfu_timeout_cycles - 1u : 0u;
			}
			else
				rfu_comstate = rfu_plen ? RFU_COMSTATE_RESPDAT : RFU_COMSTATE_WAITCMD;
			break;

		case RFU_COMSTATE_RESPDAT:
			retval = rfu_buf[rfu_cnt++];
			if (rfu_cnt == rfu_plen)
				rfu_comstate = RFU_COMSTATE_WAITCMD;
			break;

		case RFU_COMSTATE_WAITEVENT:
		case RFU_COMSTATE_WAITRESP:
			break;

		case RFU_COMSTATE_RESPERR:
			retval = 0x996601eeu;
			rfu_comstate = RFU_COMSTATE_RESPERR2;
			break;

		case RFU_COMSTATE_RESPERR2:
			retval = rfu_cmd;
			rfu_comstate = RFU_COMSTATE_WAITCMD;
			break;

		default:
			break;
	}

	rfu_prev_data = sent_value;
	return retval;
}

void rfu_frame_update(void)
{
	rfu_client.frame_reads = 0;
	if (rfu_comstate != RFU_COMSTATE_RESET)
	{
		u32 i;
		for (i = 0; i < MAX_RFU_PEERS; i++)
		{
			if (rfu_peer_bcst[i].valid)
			{
				if (--rfu_peer_bcst[i].ttl == 0)
					rfu_peer_bcst[i].valid = 0;
			}
		}

		if (rfu_state == RFU_STATE_HOST)
		{
			if (rfu_host.tx_ttl++ >= BCST_ANNOUNCE_VB)
			{
				rfu_host.tx_ttl = 0;
				// rfu_frame_update() also runs from the common IRQ handler;
				// never block on the KEYCNT link there. The announcement is
				// queued and sent from the next trap context instead.
				rfu_host.bcast_pending = 1;
			}
		}

		if (rfu_state == RFU_STATE_HOST)
		{
			for (i = 0; i < 4; i++)
			{
				if (rfu_host.clients[i].devid)
				{
					if (++rfu_host.clients[i].clttl >= 240u)
						memset(&rfu_host.clients[i], 0, sizeof(rfu_host.clients[i]));
				}
			}
		}
	}
}

static void rfu_drop_peer(int client_id)
{
	u32 i;
	for (i = 0; i < MAX_RFU_PEERS; i++)
		if (client_id < 0 || rfu_peer_bcst[i].client_id == (u16)client_id)
			rfu_peer_bcst[i].valid = 0;

	if (rfu_state == RFU_STATE_CLIENT || rfu_state == RFU_STATE_CONNECTING)
	{
		if (client_id < 0 || client_id == rfu_client.host_id)
		{
			memset(&rfu_client, 0, sizeof(rfu_client));
			rfu_state = RFU_STATE_IDLE;
		}
	}
	else if (rfu_state == RFU_STATE_HOST)
	{
		for (i = 0; i < 4; i++)
		{
			if (rfu_host.clients[i].devid &&
			    (client_id < 0 || rfu_host.clients[i].client_id == (u16)client_id))
				memset(&rfu_host.clients[i], 0, sizeof(rfu_host.clients[i]));
		}
	}
}

void rfu_net_disconnect(int client_id)
{
	rfu_drop_peer(client_id);
}

// Trap-context only: send a host broadcast announcement queued by
// rfu_frame_update() while running inside an IRQ.
void rfu_flush_deferred(void)
{
	if (!rfu_host.bcast_pending)
		return;
	rfu_host.bcast_pending = 0;
	if (rfu_state == RFU_STATE_HOST && rfu_comstate != RFU_COMSTATE_RESET)
		rfu_net_send_bcast(NET_RFU_BROADCAST, rfu_host.devid, rfu_host.bdata);
}

static void rfu_receive(const u8 *buf8, unsigned len, u16 client_id)
{
	if (len >= 12)
	{
		u32 i, j;
		const u8 *payl = &buf8[12];
		u32 ptype = upack32(&buf8[4]);
		u32 hdata = upack32(&buf8[8]);

		switch (ptype)
		{
			case NET_RFU_BROADCAST:
				if (len >= 12 + 6 * 4)
				{
					u32 slot = 0;
					for (i = 0; i < MAX_RFU_PEERS; i++)
					{
						if (rfu_peer_bcst[i].valid && rfu_peer_bcst[i].client_id == client_id)
						{
							slot = i;
							break;
						}
						if (!rfu_peer_bcst[i].valid ||
						    (rfu_peer_bcst[slot].valid && rfu_peer_bcst[i].ttl < rfu_peer_bcst[slot].ttl))
							slot = i;
					}
					rfu_peer_bcst[slot].client_id = client_id;
					rfu_peer_bcst[slot].device_id = (u16)hdata;
					rfu_peer_bcst[slot].valid = 1;
					rfu_peer_bcst[slot].ttl = 0xff;
					for (j = 0; j < 6; j++)
						rfu_peer_bcst[slot].data[j] = upack32(&payl[j * 4]);
					rfu_count(&D->bcastRx);
					if (rfu_peer_bcst[slot].device_id != (u16)D->lastBcastDevid)
					{
						D->lastBcastDevid = rfu_peer_bcst[slot].device_id;
						rfu_event(SHIM_DIAG_EVT_BCAST_RX_NEW);
					}
				}
				break;

			case NET_RFU_CONNECT_REQ:
				if (rfu_state == RFU_STATE_HOST)
				{
					u32 slot = 0xFFu;
					for (i = 0; i < 4; i++)
						if (rfu_host.clients[i].devid &&
						    rfu_host.clients[i].client_id == client_id)
						{
							// Duplicate request (ACK was lost or the client
							// retried): re-send the same ACK idempotently.
							slot = i;
							break;
						}
					if (slot == 0xFFu)
						for (i = 0; i < 4; i++)
							if (!rfu_host.clients[i].devid)
							{
								slot = i;
								break;
							}
					rfu_count_event(&D->cReqRx,
						(u16)(SHIM_DIAG_EVT_CONNECT_REQ_RX | slot));
					if (slot != 0xFFu)
					{
						RfuHostClient *const c = &rfu_host.clients[slot];
						if (!c->devid)
						{
							c->devid = new_devid();
							c->client_id = client_id;
						}
						c->clttl = 0;
						rfu_count(&D->cAckTx);
						rfu_event((u16)(SHIM_DIAG_EVT_CONNECT_ACK_TX | slot));
						rfu_net_send_cmd(client_id, NET_RFU_CONNECT_ACK,
							c->devid | (slot << 16));
					}
					else
					{
						rfu_count(&D->cNackTx);
						rfu_event(SHIM_DIAG_EVT_CONNECT_NACK_TX);
						rfu_net_send_cmd(client_id, NET_RFU_CONNECT_NACK, 0);
					}
				}
				else
				{
					rfu_count_event(&D->cReqRx,
						(SHIM_DIAG_EVT_CONNECT_REQ_RX | 0xFFu));
					rfu_count(&D->cNackTx);
					rfu_event(SHIM_DIAG_EVT_CONNECT_NACK_TX);
					rfu_net_send_cmd(client_id, NET_RFU_CONNECT_NACK, 0);
				}
				break;

			case NET_RFU_CONNECT_ACK:
				if (rfu_state == RFU_STATE_CONNECTING &&
				    (client_id == rfu_client.host_id || rfu_client.host_id == 0xFFFFu))
				{
					rfu_count(&D->cAckRx);
					rfu_event((u16)(SHIM_DIAG_EVT_CONNECT_ACK_RX |
						((hdata >> 16) & 0x3u)));
					memset(&rfu_client, 0, sizeof(rfu_client));
					rfu_client.devid = (u16)(hdata & 0xffffu);
					rfu_client.clnum = (u16)((hdata >> 16) & 0x3u);
					rfu_client.host_id = client_id;
					rfu_state = RFU_STATE_CLIENT;
				}
				break;

			case NET_RFU_CONNECT_NACK:
				if (rfu_state == RFU_STATE_CONNECTING &&
				    (client_id == rfu_client.host_id || rfu_client.host_id == 0xFFFFu))
				{
					rfu_count(&D->cNackRx);
					rfu_event(SHIM_DIAG_EVT_CONNECT_NACK_RX);
					rfu_state = RFU_STATE_IDLE;
				}
				break;

			case NET_RFU_DISCONNECT:
				if (rfu_state == RFU_STATE_HOST)
				{
					u32 clnum = (hdata >> 16) & 0x3u;
					u16 cldid = (u16)(hdata & 0xffffu);
					if (rfu_host.clients[clnum].devid == cldid &&
					    rfu_host.clients[clnum].client_id == client_id)
					{
						rfu_count(&D->discRx);
						memset(&rfu_host.clients[clnum], 0, sizeof(rfu_host.clients[clnum]));
					}
				}
				else if (rfu_state == RFU_STATE_CLIENT && client_id == rfu_client.host_id)
				{
					rfu_count(&D->discRx);
					memset(&rfu_client, 0, sizeof(rfu_client));
					rfu_state = RFU_STATE_IDLE;
				}
				break;

			case NET_RFU_HOST_SEND:
				if (rfu_state == RFU_STATE_CLIENT && client_id == rfu_client.host_id)
				{
					u32 blen = hdata & 0x7fu;
					if (len >= blen + 12)
					{
						rfu_count_event(&D->cHostRx,
							(u16)(SHIM_DIAG_EVT_HOST_SEND_RX | (blen & 0x0FFFu)));
						rfu_count(&D->cCliAckTx);
						rfu_net_send_cmd(client_id, NET_RFU_CLIENT_ACK,
							rfu_client.devid | ((u32)rfu_client.clnum << 16));
						if (rfu_client.qcount < RFU_PKT_QUEUE_SIZE)
						{
							if (blen)
							{
								memcpy(rfu_client_pkt(rfu_client.qcount).hdata, payl, blen);
								rfu_client_pkt(rfu_client.qcount).hblen = (u16)blen;
								rfu_client.qcount++;
							}
						}
					}
				}
				break;

			case NET_RFU_CLIENT_SEND:
				if (rfu_state == RFU_STATE_HOST)
				{
					u16 cdevid = (u16)(hdata & 0xffffu);
					u32 clid = (hdata >> 16) & 0x3u;
					u32 blen = hdata >> 24;
					const bool valid = cdevid && clid < 4u &&
						rfu_host.clients[clid].devid == cdevid &&
						rfu_host.clients[clid].client_id == client_id &&
						blen <= sizeof(rfu_host.clients[clid].pkts[0].data) &&
						len >= blen + 12;
					rfu_count_event(&D->cCliRx,
						(u16)(SHIM_DIAG_EVT_CLIENT_SEND_RX | (valid ? clid : 0xFu)));
					if (valid)
					{
						rfu_host.clients[clid].clttl = 0;
						if (rfu_host.clients[clid].qcount < RFU_PKT_QUEUE_SIZE && blen)
						{
							const u32 q = rfu_host.clients[clid].qcount;
							memcpy(rfu_host_pkt(clid, q).data, payl, blen);
							rfu_host_pkt(clid, q).datalen = blen;
							rfu_host.clients[clid].qcount++;
						}
					}
				}
				break;

			case NET_RFU_CLIENT_ACK:
				if (rfu_state == RFU_STATE_HOST)
				{
					u32 devid = hdata & 0xffffu;
					u32 clid = (hdata >> 16) & 0x3u;
					rfu_count(&D->cCliAckRx);
					if (devid && rfu_host.clients[clid].devid == devid &&
					    rfu_host.clients[clid].client_id == client_id)
						rfu_host.clients[clid].clttl = 0;
				}
				break;

			default:
				break;
		}
	}
}

void rfu_net_receive(const void *buf, unsigned len, u16 client_id)
{
	// Network node ids are opaque 16-bit values (0 = invalid, 0xFFFF =
	// broadcast, never a sender). The model only compares/stores them.
	if (len >= 12 && client_id != 0u && client_id != 0xFFFFu &&
	    upack32((const u8*)buf) == NET_RFU_HEADER)
		rfu_receive((const u8*)buf, len, client_id);
}

int rfu_update(u32 cycles)
{
	if (rfu_comstate == RFU_COMSTATE_WAITEVENT)
	{
		rfu_poll_cycles += cycles;
		if (rfu_poll_cycles >= RFU_POLL_CYCLES)
			rfu_poll_cycles = 0;

		// Network polling is deliberately NOT done here: rfu_update() also
		// runs from the common IRQ handler (shim_sio_update_time), where a
		// blocking link7Transfer would delay VBlank/Timer IRQs. Traps call
		// rfu_net_poll() from sioPostAccess(true) with its own 2 ms throttle.
		rfu_timeout_cycles -= MIN(cycles, rfu_timeout_cycles);
		rfu_resp_timeout   -= MIN(cycles, rfu_resp_timeout);
		rfu_late_cycles    -= MIN(cycles, rfu_late_cycles);

		if ((shim_sio_hw_get_siocnt() & 0x1u) == 0)
		{
			if (rfu_state == RFU_STATE_IDLE)
			{
				rfu_buf[0] = 0x99660000u | (1u << 8) | RFU_CMD_RESP_DISC;
				rfu_buf[1] = 0xF;
				rfu_buf[2] = 0x80000000u;
				rfu_cnt = 0;
				rfu_plen = 3;
				rfu_comstate = RFU_COMSTATE_WAITRESP;
			}
			else if (rfu_data_avail())
			{
				rfu_buf[0] = 0x99660000u | RFU_CMD_RESP_DATA;
				rfu_buf[1] = 0x80000000u;
				rfu_cnt = 0;
				rfu_plen = 2;
				rfu_comstate = RFU_COMSTATE_WAITRESP;
			}
			else if (rfu_state == RFU_STATE_HOST && !rfu_resp_timeout && !rfu_host_late())
			{
				rfu_buf[0] = 0x99660000u | RFU_CMD_RESP_DATA | (1u << 8);
				rfu_buf[1] = 0x00000F0Fu;
				rfu_buf[2] = 0x80000000u;
				rfu_cnt = 0;
				rfu_plen = 3;
				rfu_comstate = RFU_COMSTATE_WAITRESP;
			}
			else if (!rfu_timeout_cycles)
			{
				rfu_buf[0] = 0x99660000u | RFU_CMD_RESP_TIMEO;
				rfu_buf[1] = 0x80000000u;
				rfu_cnt = 0;
				rfu_plen = 2;
				rfu_comstate = RFU_COMSTATE_WAITRESP;
			}
		}
	}

	if (rfu_comstate == RFU_COMSTATE_WAITRESP)
	{
		if ((shim_sio_hw_get_siocnt() & 0xCu) == 0 && (shim_sio_hw_get_siocnt() & 0x80u))
		{
			shim_sio_hw_set_siodata32(rfu_buf[rfu_cnt]);
			shim_sio_hw_set_siocnt(shim_sio_hw_get_siocnt() & ~0x80u);
			rfu_cnt++;
			if (rfu_cnt == rfu_plen)
				rfu_comstate = RFU_COMSTATE_WAITCMD;
			return (shim_sio_hw_get_siocnt() & 0x4000u) ? 1 : 0;
		}
	}

	return 0;
}
