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

// Wi-Fi transport bring-up for the RFU1 link (transport for the GBA Wireless
// Adapter emulation): loads the NWM firmware blobs from the SD card, boots the
// AR6014, joins the configured 2.4 GHz AP (open or WPA2-PSK) and runs DHCP on
// core 0 before core 1 starts. After that, OAF_wifiTransportOps() exposes the
// prepared station through the RFU/UDP envelope layer (wifi_rfu.c). If bring-up
// fails, the caller falls back to the IR transport and the reason is kept in
// OAF_wifiGetDiag() for boot_debug.txt/ir_debug.txt.

#include <stdbool.h>
#include "types.h"
#include "arm11/rfu_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OAF_WIFI_ERR_NONE    0u
#define OAF_WIFI_ERR_CONFIG  1u
#define OAF_WIFI_ERR_FW      2u
#define OAF_WIFI_ERR_INIT    3u
#define OAF_WIFI_ERR_BOOT    4u
#define OAF_WIFI_ERR_WMI     5u
#define OAF_WIFI_ERR_STATION 6u
#define OAF_WIFI_ERR_LOCAL   7u // local-link spike left the firmware unusable

typedef struct OafWifiDiag
{
	u32 prepared;
	u32 active;
	u32 errorStage;
	char error[48];
	u32 ssidLen;
	u32 fwMainSize;

	// AR6014 driver core.
	u32 arStage;
	u32 arLastError;
	u32 arBusErrors;
	u32 arFwVersion;
	u32 arHtcCredit;
	u32 arHtcTxFrames;
	u32 arFwAsserted;
	u32 sdioClockDiv;
	u32 sdioCmdErrors;
	u32 sdioDataErrors;
	u32 sdioTimeouts;

	// Station (WMI scan/connect/WPA2/DHCP).
	u32 stStage;
	u32 stLastError;
	u32 stEvents;
	u32 stScanEvents;
	u32 stBssCount;
	u32 stLinkUp;
	u32 stDisconnectReason;
	u32 stCmdErrors;
	u32 stLastCmdError;
	u32 stChannel;
	u32 stRssi;
	u32 stSec;
	u32 stUseWpa;
	u32 stWpaM1;
	u32 stWpaM3;
	u32 stWpaMicErrors;
	u32 stWpaHaveGtk;
	u32 stWpaComplete;

	// IPv4 / UDP statistics.
	u32 ip;
	u32 mask;
	u32 gw;
	u32 mac0; // bytes 0..3, big-endian packed in the low 32 bits for logging
	u32 mac1; // bytes 4..5
	u32 netTxFrames;
	u32 netRxFrames;
	u32 netRxBad;
	u32 netTxDrops;
	u32 netArpReq;
	u32 netRxDhcp;

	// RFU/UDP transport statistics.
	u32 udpTxPackets;
	u32 udpTxUnicast;
	u32 udpTxBroadcast;
	u32 udpTxFallback;
	u32 udpTxErrors;
	u32 udpRxPackets;
	u32 udpRxDelivered;
	u32 udpRxIgnored;
	u32 udpRxOwn;
	u32 udpRxBad;
	u32 udpRxErrors;
	u32 queueDropped;
	u32 polls;

	// AR6014 local-link spike (wifiLocalProbe; 0 = not run).
	u32 localMode;
	u32 localIbssRc;
	u32 localIbssEvents;
	u32 localIbssCmdErrors;
	u32 localApRc;
	u32 localApVariant;
	u32 localApEvents;
	u32 localApCmdErrors;
	u32 localP2pRc;
	u32 localP2pCmdErrors;
	u32 localFwAsserted;
} OafWifiDiag;

// Prepares the Wi-Fi transport on core 0 (after LGY_prepareGbaMode, before
// OAF_linkInit). Uses g_oafConfig for SSID/password/security/firmware type.
// Safe to call only when wirelessShim=true and wirelessTransport=wifi.
bool OAF_wifiPrepare(void);

bool OAF_wifiIsPrepared(void);

// RfuTransport backend for the prepared station; ctx is ignored (the module
// owns the WifiRfu instance and the core 1 millisecond clock).
const RfuTransportOps *OAF_wifiTransportOps(void);

// Releases the station/RFU glue (core 1 shutdown) and powers down the Wi-Fi
// subsystem. Does not free anything if Wi-Fi was never prepared.
void OAF_wifiShutdown(void);

void OAF_wifiGetDiag(OafWifiDiag *out);

#ifdef __cplusplus
}
#endif
