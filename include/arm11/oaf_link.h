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

#include "types.h"
#include "link_rfu.h"
#include "shim_diag.h"
#include "oaf_wifi.h"


#ifdef __cplusplus
extern "C"
{
#endif

// Runs the GBA <-> ARM11 channel (see link_proto.h) on core 1.
// Core 1 is also used for color profiles so only one of them can be active.

/**
 * @brief      Starts the channel. From here on only core 1 touches the GBA key overrides.
 *
 * @param[in]  inputSelect  The keys to override outside of link frames.
 * @param[in]  diagEnabled  Advertise LINK_INFO_FLAG_SHIM_DIAG so the shim
 *                          pushes periodic diagnostic snapshots.
 */
void OAF_linkInit(const u16 inputSelect, const bool diagEnabled);

/**
 * @brief      Sets the pressed keys. Replaces LGY11_setInputState() while the channel runs.
 *
 * @param[in]  pressed  The pressed keys.
 */
void OAF_linkSetInputState(const u16 pressed);

void OAF_linkExit(void);

// RFU packet relay (wireless adapter emulation). Transports override the weak
// OAF_linkRfuTransmit()/OAF_linkRfuId() hooks and push received packets with
// OAF_linkRfuPush().
u16 OAF_linkRfuId(void);
bool OAF_linkRfuTransmit(void *ctx, u16 from, u16 to, const void *data, unsigned len);
void OAF_linkRfuPush(u16 src, const void *data, unsigned len);

// Diagnostic snapshot (core 0 reads; core 1 updates). Only for debugging
// real-hardware issues; fields are plain counters and may be momentarily
// inconsistent while core 1 is running.
typedef struct
{
	u32 core1Loops;
	u32 linkFrames, linkCrcErrors, linkTimeouts, linkAborts, linkGlitches;
	u32 linkState, linkActive, linkLastCmd, linkPos, linkOut;
	u32 rfuId, rfuSent, rfuSendErrors, rfuReceived, rfuDropped, rfuQueued;
	u32 irReady, irTxActive, irTxFramesSent, irTxFramesDropped, irTxBytes;
	u32 irTxQueueOverflow, irTxQueueCount, irTxLen, irTxPos;
	u32 irRxBytes, irRxDelivered, irRxBadFrame, irRxBadCrc;
	u32 irI2cErrors, irIrqCount;
	u32 shimDiagValid;
	ShimDiag shimDiag;
	u32 wirelessTransport; // 0 = IR, 1 = Wi-Fi (active backend)
	OafWifiDiag wifi;
} OafLinkDiag;

void OAF_linkGetDiag(OafLinkDiag *out);

#ifdef __cplusplus
} // extern "C"
#endif
