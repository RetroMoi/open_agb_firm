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

#include <string.h>
#include "link_rfu.h"


void linkRfuInit(LinkRfu *const r, const uint16_t id, const LinkRfuSendFn send, void *const sendCtx)
{
	memset(r, 0, sizeof(*r));
	r->id      = id;
	r->send    = send;
	r->sendCtx = sendCtx;
}

bool linkRfuPush(LinkRfu *const r, const uint16_t src, const void *const data, const unsigned len)
{
	if(len == 0 || len > LINK_RFU_MAX_PKT || src == 0 || src == LINK_RFU_ID_BROADCAST)
	{
		r->stats.dropped++;
		return false;
	}

	const uint32_t head = r->head;
	if(head - r->tail >= LINK_RFU_QUEUE_LEN)
	{
		r->stats.dropped++;
		return false;
	}

	LinkRfuPkt *const p = &r->queue[head & (LINK_RFU_QUEUE_LEN - 1u)];
	p->src = src;
	p->len = (uint8_t)len;
	memcpy(p->data, data, len);
	__atomic_signal_fence(__ATOMIC_RELEASE);
	r->head = head + 1u;
	r->stats.received++;
	return true;
}

bool linkRfuPop(LinkRfu *const r, uint16_t *const src, void *const out, unsigned *const len)
{
	const uint32_t tail = r->tail;
	__atomic_signal_fence(__ATOMIC_ACQUIRE);
	if(tail == r->head) return false;

	const LinkRfuPkt *const p = &r->queue[tail & (LINK_RFU_QUEUE_LEN - 1u)];
	*src = p->src;
	*len = p->len;
	memcpy(out, p->data, p->len);
	r->tail = tail + 1u;
	return true;
}

bool linkRfuSendTo(LinkRfu *const r, const uint16_t dst, const void *const data, const unsigned len)
{
	if(len == 0 || len > LINK_RFU_MAX_PKT || dst == 0 || dst == r->id)
	{
		r->stats.sendErrors++;
		return false;
	}
	if(r->send == NULL)
	{
		r->stats.sendErrors++;
		return false;
	}

	if(!r->send(r->sendCtx, r->id, dst, data, len))
	{
		r->stats.sendErrors++;
		return false;
	}
	r->stats.sent++;
	return true;
}
