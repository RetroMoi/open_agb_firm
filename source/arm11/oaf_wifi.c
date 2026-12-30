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
#include "arm11/oaf_wifi.h"
#include "arm11/config.h"
#include "arm11/fmt.h"
#include "arm11/wifi_fw.h"
#include "arm11/wifi_rfu.h"
#include "arm11/drivers/timer.h"
#include "arm11/drivers/wifi/wifi.h"
#include "arm11/drivers/wifi/sdio.h"
#include "arm11/drivers/wifi/ar6014.h"
#include "arm11/drivers/wifi/wifi_station.h"
#include "arm11/drivers/wifi/wifi_local.h"

// Core 1 millisecond clock from the MPCore private timer: 134,055,928 Hz / 134
// = 1,000,417 Hz, treated as ~1000 ticks/ms (0.04% error, irrelevant for
// DHCP/ARP/peer-TTL timeouts). Wraps every ~71.6 minutes and extends cleanly.
#define WIFI_NOW_PRESCALER 134u
#define WIFI_NOW_TICKS_PER_MS 1000u
#define WIFI_NOW_WRAP_MS ((0xFFFFFFFFu / WIFI_NOW_TICKS_PER_MS) + 1u)

static WifiFw g_fw;
static Ar6014 g_chip;
static WifiStation g_station;
static WifiRfu g_wifiRfu;
static WifiLocalProbeResult g_localProbe;

static bool g_prepared;
static bool g_transportActive;
static u32 g_errorStage;
static char g_error[48];
static u32 g_fwMainSize;

static bool g_timerStarted;
static u32 g_timerHighMs;
static u32 g_timerLastRaw;

static void setError(const u32 stage, const char *text)
{
	g_errorStage = stage;
	if(text == NULL) text = "";
	strncpy(g_error, text, sizeof(g_error) - 1);
	g_error[sizeof(g_error) - 1] = '\0';
}

static u32 wifiNowMs(void *const ctx)
{
	(void)ctx;
	if(!g_timerStarted) return 0u;
	const u32 raw = TIMER_getTicks();
	if(raw < g_timerLastRaw)
		g_timerHighMs += WIFI_NOW_WRAP_MS;
	g_timerLastRaw = raw;
	return g_timerHighMs + raw / WIFI_NOW_TICKS_PER_MS;
}

static void wifiTimerStart(void)
{
	g_timerHighMs = 0;
	g_timerLastRaw = 0;
	TIMER_start(WIFI_NOW_PRESCALER, 0xFFFFFFFFu, TIMER_AUTO_RELOAD);
	g_timerLastRaw = TIMER_getTicks();
	g_timerStarted = true;
}

static void wifiResetState(void)
{
	memset(&g_station, 0, sizeof(g_station));
	memset(&g_chip, 0, sizeof(g_chip));
	memset(&g_wifiRfu, 0, sizeof(g_wifiRfu));
	memset(&g_localProbe, 0, sizeof(g_localProbe));
	g_prepared = false;
	g_transportActive = false;
	g_errorStage = OAF_WIFI_ERR_NONE;
	g_error[0] = '\0';
	g_fwMainSize = 0;
}

bool OAF_wifiPrepare(void)
{
	if(g_prepared) return true;
	wifiResetState();

	const OafConfig *const cfg = &g_oafConfig;
	const size_t ssidLen = strlen(cfg->wifiSsid);
	const char *password = cfg->wifiPassword;
	if(cfg->wifiSecurity == OAF_WIFI_SEC_OPEN) password = "";
	const size_t passLen = strlen(password);

	if(ssidLen == 0 || ssidLen > WIFI_STATION_SSID_MAX)
	{
		setError(OAF_WIFI_ERR_CONFIG, "wifiSsid empty or >32 bytes");
		return false;
	}
	if(cfg->wifiSecurity == OAF_WIFI_SEC_WPA2 && passLen == 0)
	{
		setError(OAF_WIFI_ERR_CONFIG, "wifiSecurity=wpa2 needs wifiPassword");
		return false;
	}
	if(passLen != 0 && (passLen < WIFI_STATION_PASS_MIN || passLen > WIFI_STATION_PASS_MAX))
	{
		setError(OAF_WIFI_ERR_CONFIG, "wifiPassword must be 8..63 bytes");
		return false;
	}

	// NWM firmware blobs come from the user's own SD card dump; they are only
	// needed during upload and released right after ar6014Boot().
	char fwErr[40];
	fwErr[0] = '\0';
	if(!wifiFwLoad(&g_fw, cfg->wifiFirmwareType, fwErr, sizeof(fwErr)))
	{
		setError(OAF_WIFI_ERR_FW, fwErr[0] != '\0' ? fwErr : "wifi firmware load failed");
		return false;
	}

	u32 mainSize = 0;
	const u8 *const mainImg = wifiFwGetMain(&g_fw, cfg->wifiFirmwareType, &mainSize);
	g_fwMainSize = mainSize;
	if(mainImg == NULL || mainSize == 0)
	{
		wifiFwFree(&g_fw);
		setError(OAF_WIFI_ERR_FW, "no Wi-Fi main firmware image");
		return false;
	}

	if(!WIFI_init())
	{
		wifiFwFree(&g_fw);
		setError(OAF_WIFI_ERR_INIT, "WIFI_init failed");
		return false;
	}

	ar6014Init(&g_chip, WIFI_getBus(), NULL);
	if(!ar6014SetFirmware(&g_chip, g_fw.stubData, g_fw.stubDataSize,
	                      g_fw.stubCode, g_fw.stubCodeSize,
	                      g_fw.database, g_fw.databaseSize,
	                      mainImg, mainSize))
	{
		wifiFwFree(&g_fw);
		WIFI_deinit();
		setError(OAF_WIFI_ERR_FW, "ar6014SetFirmware failed");
		return false;
	}

	const bool bootOk = ar6014Boot(&g_chip);
	wifiFwFree(&g_fw); // Target RAM now holds the running firmware.
	if(!bootOk)
	{
		char msg[48];
		ee_snprintf(msg, sizeof(msg), "ar6014Boot err=%u stage=%u busErr=%u",
		            (unsigned)g_chip.lastError, (unsigned)g_chip.stage,
		            (unsigned)g_chip.busErrors);
		WIFI_deinit();
		setError(OAF_WIFI_ERR_BOOT, msg);
		return false;
	}

	if(!ar6014WmiStart(&g_chip))
	{
		char msg[48];
		ee_snprintf(msg, sizeof(msg), "ar6014WmiStart err=%u stage=%u",
		            (unsigned)g_chip.lastError, (unsigned)g_chip.stage);
		WIFI_deinit();
		setError(OAF_WIFI_ERR_WMI, msg);
		return false;
	}

	// Timeboxed AR6014 local-link spike: opt-in via wifiLocalProbe; logs what
	// the NWM Type4 firmware accepts before the normal station join.
	if(cfg->wifiLocalProbe != WIFI_LOCAL_PROBE_OFF)
	{
		wifiLocalRunProbe(&g_chip, cfg->wifiLocalProbe, &g_localProbe);
		if(g_chip.fwAsserted)
		{
			WIFI_deinit();
			setError(OAF_WIFI_ERR_LOCAL, "wifiLocalProbe: firmware asserted");
			return false;
		}
	}

	if(!wifiStationConnect(&g_station, &g_chip, cfg->wifiSsid, password, RFU_UDP_PORT,
	                       NULL, NULL))
	{
		char msg[48];
		ee_snprintf(msg, sizeof(msg), "station err=%u stage=%u cmdErr=%u",
		            (unsigned)g_station.lastError, (unsigned)g_station.stage,
		            (unsigned)g_station.cmdErrors);
		WIFI_deinit();
		setError(OAF_WIFI_ERR_STATION, msg);
		return false;
	}

	// The station is joined; switch to the fastest safe SD clock before the
	// high-rate core 1 RX polling loop starts (boot/join stay at 523 kHz).
	(void)wifiSdioFastClock();

	g_prepared = true;
	setError(OAF_WIFI_ERR_NONE, "");
	return true;
}

bool OAF_wifiIsPrepared(void)
{
	return g_prepared;
}

static bool wifiTransportInit(void *const ctx, const uint16_t localId,
                              const RfuTransportDeliverFn deliver, void *const deliverCtx)
{
	(void)ctx;
	if(!g_prepared) return false;
	wifiTimerStart();
	if(!wifiRfuInit(&g_wifiRfu, &g_station, RFU_UDP_PORT, wifiNowMs, NULL,
	                localId, deliver, deliverCtx))
		return false;
	g_transportActive = true;
	return true;
}

static void wifiTransportShutdown(void *const ctx)
{
	(void)ctx;
	if(!g_transportActive) return;
	wifiRfuShutdown(&g_wifiRfu);
	g_transportActive = false;
}

static bool wifiTransportSend(void *const ctx, const uint16_t from, const uint16_t to,
                              const void *const data, const unsigned len)
{
	(void)ctx;
	return wifiRfuSend(&g_wifiRfu, from, to, data, len);
}

static void wifiTransportPoll(void *const ctx)
{
	(void)ctx;
	wifiRfuPoll(&g_wifiRfu);
}

static const RfuTransportOps g_wifiTransportOps =
{
	.init     = wifiTransportInit,
	.shutdown = wifiTransportShutdown,
	.send     = wifiTransportSend,
	.poll     = wifiTransportPoll,
};

const RfuTransportOps *OAF_wifiTransportOps(void)
{
	return &g_wifiTransportOps;
}

void OAF_wifiShutdown(void)
{
	if(g_transportActive)
	{
		wifiRfuShutdown(&g_wifiRfu);
		g_transportActive = false;
	}
	if(g_prepared)
	{
		g_prepared = false;
		WIFI_deinit();
	}
}

void OAF_wifiGetDiag(OafWifiDiag *const out)
{
	if(out == NULL) return;
	memset(out, 0, sizeof(*out));
	out->prepared = g_prepared ? 1u : 0u;
	out->active = g_transportActive ? 1u : 0u;
	out->errorStage = g_errorStage;
	strncpy(out->error, g_error, sizeof(out->error) - 1);
	out->error[sizeof(out->error) - 1] = '\0';
	out->ssidLen = (u32)strlen(g_oafConfig.wifiSsid);
	out->fwMainSize = g_fwMainSize;

	out->arStage = g_chip.stage;
	out->arLastError = g_chip.lastError;
	out->arBusErrors = g_chip.busErrors;
	out->arFwVersion = g_chip.fwVersion;
	out->arHtcCredit = g_chip.htcCredit;
	out->arHtcTxFrames = g_chip.htcTxFrames;
	out->arFwAsserted = g_chip.fwAsserted;
	WifiSdioStats sd;
	wifiSdioGetStats(&sd);
	out->sdioClockDiv = sd.clockDiv;
	out->sdioCmdErrors = sd.cmdErrors;
	out->sdioDataErrors = sd.dataErrors;
	out->sdioTimeouts = sd.cmdTimeouts + sd.dataTimeouts;

	out->stStage = g_station.stage;
	out->stLastError = g_station.lastError;
	out->stEvents = g_station.events;
	out->stScanEvents = g_station.scanEvents;
	out->stBssCount = g_station.bssCount;
	out->stLinkUp = g_station.linkUp ? 1u : 0u;
	out->stDisconnectReason = g_station.disconnectReason;
	out->stCmdErrors = g_station.cmdErrors;
	out->stLastCmdError = g_station.lastCmdError;
	out->stChannel = g_station.target.channel;
	out->stRssi = (u32)(s32)g_station.target.rssi;
	out->stSec = g_station.target.sec;
	out->stUseWpa = g_station.useWpa ? 1u : 0u;
	out->stWpaM1 = g_station.wpa.m1Count;
	out->stWpaM3 = g_station.wpa.m3Count;
	out->stWpaMicErrors = g_station.wpa.micErrors;
	out->stWpaHaveGtk = g_station.wpa.haveGtk ? 1u : 0u;
	out->stWpaComplete = g_station.wpa.complete ? 1u : 0u;

	out->ip = g_station.net.ip;
	out->mask = g_station.net.mask;
	out->gw = g_station.net.gw;
	out->mac0 = ((u32)g_chip.mac[0] << 24) | ((u32)g_chip.mac[1] << 16) |
	            ((u32)g_chip.mac[2] << 8) | (u32)g_chip.mac[3];
	out->mac1 = ((u32)g_chip.mac[4] << 8) | (u32)g_chip.mac[5];
	out->netTxFrames = g_station.net.txFrames;
	out->netRxFrames = g_station.net.rxFrames;
	out->netRxBad = g_station.net.rxBad;
	out->netTxDrops = g_station.net.txDrops;
	out->netArpReq = g_station.net.arpReqCount;
	out->netRxDhcp = g_station.net.rxDhcp;

	const RfuUdp *const u = &g_wifiRfu.udp;
	out->udpTxPackets = u->txPackets;
	out->udpTxUnicast = u->txUnicast;
	out->udpTxBroadcast = u->txBroadcast;
	out->udpTxFallback = u->txFallback;
	out->udpTxErrors = u->txErrors;
	out->udpRxPackets = u->rxPackets;
	out->udpRxDelivered = u->rxDelivered;
	out->udpRxIgnored = u->rxIgnored;
	out->udpRxOwn = u->rxOwn;
	out->udpRxBad = u->rxBadMagic + u->rxBadVersion + u->rxBadLength;
	out->udpRxErrors = u->rxErrors;
	out->queueDropped = g_wifiRfu.rxDropped;
	out->polls = g_wifiRfu.polls;

	out->localMode = g_localProbe.mode;
	out->localIbssRc = g_localProbe.ibssRc;
	out->localIbssEvents = g_localProbe.ibssEvents;
	out->localIbssCmdErrors = g_localProbe.ibssCmdErrors;
	out->localApRc = g_localProbe.apRc;
	out->localApVariant = g_localProbe.apVariant;
	out->localApEvents = g_localProbe.apEvents;
	out->localApCmdErrors = g_localProbe.apCmdErrors;
	out->localP2pRc = g_localProbe.p2pRc;
	out->localP2pCmdErrors = g_localProbe.p2pCmdErrors;
	out->localFwAsserted = g_localProbe.fwAsserted;
}
