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
#include "arm11/rfu_transport.h"

bool rfuTransportInit(RfuTransport *const t, const RfuTransportOps *const ops, void *const ctx,
                      const uint16_t localId, const RfuTransportDeliverFn deliver,
                      void *const deliverCtx)
{
	if(t == NULL || ops == NULL || ops->send == NULL || localId == 0 ||
	   localId == 0xFFFFu)
		return false;
	memset(t, 0, sizeof(*t));
	t->ops = ops;
	t->ctx = ctx;
	t->localId = localId;
	t->deliver = deliver;
	t->deliverCtx = deliverCtx;
	if(ops->init != NULL && !ops->init(ctx, localId, deliver, deliverCtx))
		return false;
	t->ready = true;
	return true;
}

void rfuTransportShutdown(RfuTransport *const t)
{
	if(t == NULL) return;
	if(t->ready && t->ops != NULL && t->ops->shutdown != NULL)
		t->ops->shutdown(t->ctx);
	t->ready = false;
}

bool rfuTransportSend(RfuTransport *const t, const uint16_t from, const uint16_t to,
                      const void *const data, const unsigned len)
{
	if(t == NULL || !t->ready || t->ops == NULL || t->ops->send == NULL)
		return false;
	return t->ops->send(t->ctx, from, to, data, len);
}

void rfuTransportPoll(RfuTransport *const t)
{
	if(t == NULL || !t->ready || t->ops == NULL || t->ops->poll == NULL)
		return;
	t->ops->poll(t->ctx);
}
