/*
 * Host test for the virtual link cable shim (shim/source/link_cable.c):
 *   - SWI trap behavior (Enable/Disable/GetMultiplayerId tail call/LinkMain1)
 *   - a full two-peer lockstep session for both receive layouts
 *     (linear for Emerald/FireRed/LeafGreen, transposed for Ruby/Sapphire,
 *     using two forked processes and a datagram socketpair as the network.
 * Build/run in WSL:
 *   gcc -std=c99 -O1 -Wall -Wextra -DSHIM_HOST_TEST -Iinclude \
 *       source/link_cable.c source/sio_model.c source/rfu_model.c \
 *       test/test_cable.c -o /tmp/test_cable && /tmp/test_cable
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include "shim_config.h"
#include "link_proto.h"
#include "shim_diag.h"
#include "sio_model.h"
#include "rfu_model.h"
#include "link_cable.h"

u16 shim_host_vcount = 0;

static int g_failures;
#define CHECK(cond) do { \
	if(!(cond)) { printf("FAIL %s:%d (pid %d): %s\n", __FILE__, __LINE__, (int)getpid(), #cond); g_failures++; } \
} while(0)

#define GAME_BASE     0x03003E00u
#define GAME_ADV      ((volatile u8*)(uintptr_t)(GAME_BASE + 0x00u))
#define GAME_SENDCMD  ((volatile u16*)(uintptr_t)(GAME_BASE + 0x10u))
#define GAME_RECVCMD  ((volatile u16*)(uintptr_t)(GAME_BASE + 0x40u))
#define GAME_WCT      ((volatile u8*)(uintptr_t)0x03003F00u)
#define GAME_GLINK    ((volatile u8*)(uintptr_t)0x03004000u)

static int g_sock = -1;
static u16 g_localId = 0x1111u;
static u16 g_peerId = 0x2222u;
static unsigned g_txCount, g_rxCount;
static unsigned g_txBytes;
static unsigned g_dropEvery, g_txSeq;

// Network hooks called by link_cable.c / rfu_net.c.
void shim_net_send(const u16 dst, const void *const buf, const unsigned len)
{
	(void)dst;
	if(len == 0 || len > LINK_RFU_MAX_PKT) return;
	if(g_dropEvery != 0u && (++g_txSeq % g_dropEvery) == 0u) return; // simulated loss
	if(g_sock >= 0)
	{
		const ssize_t n = send(g_sock, buf, len, 0);
		if(n == (ssize_t)len) { g_txCount++; g_txBytes += len; }
	}
	else
	{
		g_txCount++;
		g_txBytes += len;
	}
}

u16 shim_net_local_id(void) { return g_localId; }
void shim_net_poll_cmd(void) {}
void shim_net_poll(void) {}
void rfu_net_send(u16 client, const void *buf, unsigned len) { (void)client; (void)buf; (void)len; }
void rfu_net_poll(void) {}
void rfu_net_poll_cmd(void) {}

static void setupMmap(void)
{
	void *const m1 = mmap((void*)(uintptr_t)(SHIM_STATE_BASE & ~0xFFFu), 0x4000u,
	                      PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	void *const m2 = mmap((void*)(uintptr_t)(SHIM_SITE_TABLE_BASE & ~0xFFFu), 0x2000u,
	                      PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	void *const m3 = mmap((void*)(uintptr_t)0x03000000u, 0x8000u,
	                      PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	void *const m4 = mmap((void*)(uintptr_t)(SHIM_CABLE_CFG_ADDR & ~0xFFFu), 0x1000u,
	                      PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	if(m1 == MAP_FAILED || m2 == MAP_FAILED || m3 == MAP_FAILED || m4 == MAP_FAILED)
	{
		perror("mmap");
		exit(2);
	}
	// Clear the RFU/SIO state area so SIO magic is invalid and lazy-init resets.
	memset((void*)(uintptr_t)SHIM_STATE_BASE, 0, SHIM_STATE_SIZE);
}

static void setConfig(const bool transposed, const u32 wctAddr)
{
	ShimCableConfig *const cfg = (ShimCableConfig*)(uintptr_t)SHIM_CABLE_CFG_ADDR;
	memset(cfg, 0, sizeof(*cfg));
	cfg->magic = SHIM_CABLE_CFG_MAGIC;
	cfg->version = SHIM_CABLE_CFG_VERSION;
	cfg->flags = SHIM_CABLE_FLAG_ENABLED | (transposed ? SHIM_CABLE_FLAG_TRANSPOSED : 0u);
	cfg->gLinkAddr = (u32)(uintptr_t)GAME_GLINK;
	cfg->wirelessCommTypeAddr = wctAddr;
	cfg->rfuGetMultiplayerIdAddr = 0x08001234u;
	cfg->cableLo = 0x1000u;
	cfg->cableHi = 0x2000u;
}

static void resetGameRam(void)
{
	memset((void*)(uintptr_t)GAME_BASE, 0, 0x300u);
	memset((void*)(uintptr_t)GAME_GLINK, 0, 0x1000u);
}

static u32 callTrap(const u32 imm, u32 *const frame, const bool fillAdv)
{
	if(fillAdv) *GAME_ADV = 1u;
	frame[0] = (u32)(uintptr_t)GAME_ADV;
	frame[1] = (u32)(uintptr_t)GAME_SENDCMD;
	frame[2] = (u32)(uintptr_t)GAME_RECVCMD;
	const u32 r = cable_trap(imm, frame, 0x20u);
	return r;
}

static void testSingleSide(void)
{
	printf("-- single-side trap tests\n");
	resetGameRam();
	*GAME_WCT = 0u;
	setConfig(false, (u32)(uintptr_t)GAME_WCT);
	u32 frame[16];
	memset(frame, 0, sizeof(frame));

	// EnableSerial zeroes gLink.
	memset((void*)(uintptr_t)GAME_GLINK, 0xAA, 0xFC0u);
	CHECK(callTrap(SHIM_SWI_CABLE_ENABLE, frame, false) == 0u);
	CHECK(GAME_GLINK[0] == 0u && GAME_GLINK[0xFBF] == 0u);

	// GetMultiplayerId without wireless mode: returns 0 when no peer.
	frame[0] = 0xDEADBEEFu;
	CHECK(callTrap(SHIM_SWI_CABLE_MPID, frame, false) == 0u);
	CHECK(frame[0] == 0u);

	// GetMultiplayerId with gWirelessCommType == 1: tail-call RFU function.
	*GAME_WCT = 1u;
	frame[0] = 0x12345678u;
	frame[1] = (u32)(uintptr_t)GAME_SENDCMD;
	frame[2] = (u32)(uintptr_t)GAME_RECVCMD;
	const u32 tail = cable_trap(SHIM_SWI_CABLE_MPID, frame, 0x20u);
	CHECK(tail == (0x08001234u | 1u));
	CHECK(frame[0] == 0x12345678u); // frame untouched on tail call

	// LinkMain1 no peer: first call resets to state 1, second call advertising
	// state 2 with adv=1 sends an Advertisement broadcast.
	*GAME_WCT = 0u;
	g_txCount = 0;
	g_sock = -1;
	memset(frame, 0, sizeof(frame));
	(void)callTrap(SHIM_SWI_CABLE_LINK, frame, true);
	CHECK(GAME_GLINK[1] == 1u);
	(void)callTrap(SHIM_SWI_CABLE_LINK, frame, true);
	CHECK(GAME_GLINK[1] == 2u);
	CHECK(*GAME_ADV == 0u);
	CHECK(g_txCount >= 1u);
	CHECK((frame[0] & 0x20u) != 0u); // master/search status
	CHECK(((frame[0] >> 2) & 3u) == 0u); // playerCount 0 before peer

	// DisableSerial resets state and clears gLink.
	(void)callTrap(SHIM_SWI_CABLE_DISABLE, frame, false);
	CHECK(GAME_GLINK[1] == 0u && GAME_GLINK[0] == 0u);
}

static void childRun(const int side, const bool transposed, const int sockFd)
{
	g_sock = sockFd;
	fcntl(g_sock, F_SETFL, fcntl(g_sock, F_GETFL, 0) | O_NONBLOCK);
	g_localId = side == 0 ? 0x1111u : 0x2222u;
	g_peerId = side == 0 ? 0x2222u : 0x1111u;
	resetGameRam();
	// side 0 has the lower endpoint id -> child (localId 1, mySlot 1);
	// side 1 accepts the Join -> parent (localId 0, mySlot 0).
	const int isParent = side == 1;
	const int mySlot = isParent ? 0 : 1;
	const int peerSlot = 1 - mySlot;

	enum { MAX_CMDS = 64 };
	u32 myCmds[MAX_CMDS][4];
	unsigned mySubmit = 0, ownRecv = 0, peerRecv = 0, rounds = 0;
	u32 lastStatus = 0;
	int bad = 0;
	u8 pkt[256];

	for(unsigned f = 0; f < 120u; f++)
	{
		// Drain datagrams from the peer.
		for(;;)
		{
			const ssize_t n = recv(g_sock, pkt, sizeof(pkt), 0);
			if(n <= 0) break;
			g_rxCount++;
			cable_net_receive(pkt, (unsigned)n, g_peerId);
		}

		// Every frame the game asks LinkMain1 to advance (adv=1) and, once
		// established, submits one 4-word command per round.
		if(GAME_GLINK[1] == 4u && GAME_SENDCMD[0] == 0u && GAME_SENDCMD[1] == 0u &&
		   GAME_SENDCMD[2] == 0u && GAME_SENDCMD[3] == 0u && mySubmit < MAX_CMDS - 2)
		{
			const u32 base = (side == 0 ? 0xA0000000u : 0xB0000000u) | (mySubmit << 8);
			for(unsigned i = 0; i < 4u; i++)
			{
				myCmds[mySubmit][i] = base | (0x10u + i);
				GAME_SENDCMD[i * 2u] = (u16)(myCmds[mySubmit][i] & 0xFFFFu);
				GAME_SENDCMD[i * 2u + 1u] = (u16)(myCmds[mySubmit][i] >> 16);
			}
			mySubmit++;
		}

		cable_frame_update();
		u32 frame[16];
		memset(frame, 0, sizeof(frame));
		(void)callTrap(SHIM_SWI_CABLE_LINK, frame, true);
		lastStatus = frame[0]; // LinkMain1 returns its status in r0
		if(*GAME_ADV != 0u) { bad++; break; }

		if(GAME_GLINK[1] == 4u)
		{
			u32 mine[4], theirs[4];
			int any = 0;
			for(unsigned i = 0; i < 4u; i++)
			{
				if(transposed)
				{
					const unsigned w0 = i * 8u, w1 = i * 8u + 4u;
					mine[i] = (u32)GAME_RECVCMD[w0 + mySlot] |
					          ((u32)GAME_RECVCMD[w1 + mySlot] << 16);
					theirs[i] = (u32)GAME_RECVCMD[w0 + peerSlot] |
					            ((u32)GAME_RECVCMD[w1 + peerSlot] << 16);
					if(GAME_RECVCMD[w0 + 2u] || GAME_RECVCMD[w0 + 3u] ||
					   GAME_RECVCMD[w1 + 2u] || GAME_RECVCMD[w1 + 3u]) bad++;
				}
				else
				{
					mine[i] = (u32)GAME_RECVCMD[mySlot * 8u + i * 2u] |
					          ((u32)GAME_RECVCMD[mySlot * 8u + i * 2u + 1u] << 16);
					theirs[i] = (u32)GAME_RECVCMD[peerSlot * 8u + i * 2u] |
					            ((u32)GAME_RECVCMD[peerSlot * 8u + i * 2u + 1u] << 16);
					if(GAME_RECVCMD[16u + i * 2u] || GAME_RECVCMD[16u + i * 2u + 1u] ||
					   GAME_RECVCMD[24u + i * 2u] || GAME_RECVCMD[24u + i * 2u + 1u]) bad++;
				}
				if(mine[i] || theirs[i]) any = 1;
			}
			if(any)
			{
				rounds++;
				int mineAny = 0, theirsAny = 0;
				for(unsigned i = 0; i < 4u; i++) { if(mine[i]) mineAny = 1; if(theirs[i]) theirsAny = 1; }
				if(mineAny)
				{
					if(ownRecv >= MAX_CMDS) { bad++; }
					else
					{
						for(unsigned i = 0; i < 4u; i++)
							if(mine[i] != myCmds[ownRecv][i]) bad++;
						ownRecv++;
					}
				}
				if(theirsAny)
				{
					// The peer's commands follow the same generator (side 1-side)
					// in strict sequence order.
					const unsigned peerBase = ((1 - side) == 0 ? 0xA0000000u : 0xB0000000u) |
					                          (peerRecv << 8);
					for(unsigned i = 0; i < 4u; i++)
						if(theirs[i] != (peerBase | (0x10u + i))) bad++;
					peerRecv++;
				}
			}
		}
		usleep(1000);
	}

	const int ok = (bad == 0) && (GAME_GLINK[3] == 2u) && (GAME_GLINK[1] == 4u) &&
	               (GAME_GLINK[2] == (u8)(isParent ? 0 : 1)) &&
	               ((lastStatus & 0x40u) != 0u) && (((lastStatus >> 2) & 3u) == 2u) &&
	               (mySubmit >= 15u) && (ownRecv >= 12u) && (peerRecv >= 12u) &&
	               (g_txCount > 0u) && (g_rxCount > 0u);
	if(!ok)
		printf("FAIL pair side=%d transposed=%d bad=%d glink=%u/%u/%u/%u status=%08X submit=%u own=%u peer=%u tx=%u rx=%u\n",
		       side, (int)transposed, bad, GAME_GLINK[0], GAME_GLINK[1], GAME_GLINK[2],
		       GAME_GLINK[3], lastStatus, mySubmit, ownRecv, peerRecv, g_txCount, g_rxCount);
	else if(side == 0)
		printf("  pair side=%d transposed=%d OK submit=%u own=%u peer=%u rounds=%u tx=%u rx=%u\n",
		       side, (int)transposed, mySubmit, ownRecv, peerRecv, rounds, g_txCount, g_rxCount);
	_exit(ok ? 0 : 1);
}

static void runPair(const bool transposed, const unsigned dropEvery)
{
	int sv[2];
	if(socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) != 0) { perror("socketpair"); g_failures++; return; }
	memset((void*)(uintptr_t)SHIM_STATE_BASE, 0, SHIM_STATE_SIZE);
	setConfig(transposed, 0u);
	g_dropEvery = dropEvery;
	g_txSeq = 0;
	fflush(stdout);
	const pid_t p0 = fork();
	if(p0 == 0) { close(sv[1]); childRun(0, transposed, sv[0]); }
	const pid_t p1 = fork();
	if(p1 == 0) { close(sv[0]); childRun(1, transposed, sv[1]); }
	close(sv[0]); close(sv[1]);
	int st0 = 0, st1 = 0;
	(void)waitpid(p0, &st0, 0);
	(void)waitpid(p1, &st1, 0);
	if(!WIFEXITED(st0) || WEXITSTATUS(st0) != 0) { printf("FAIL child0 status=%d transposed=%d\n", st0, (int)transposed); g_failures++; }
	if(!WIFEXITED(st1) || WEXITSTATUS(st1) != 0) { printf("FAIL child1 status=%d transposed=%d\n", st1, (int)transposed); g_failures++; }
	if(WIFEXITED(st0) && WEXITSTATUS(st0) == 0 && WIFEXITED(st1) && WEXITSTATUS(st1) == 0)
		printf("  pair OK transposed=%d dropEvery=%u\n", (int)transposed, dropEvery);
}

int main(void)
{
	setupMmap();
	testSingleSide();
	printf("-- two-peer cable protocol tests\n");
	runPair(true, 0u);
	runPair(false, 0u);
	runPair(true, 7u); // every 7th packet dropped: retransmission recovery
	if(g_failures) { printf("%d FAILURE(S)\n", g_failures); return 1; }
	printf("all virtual link cable shim tests passed\n");
	return 0;
}
