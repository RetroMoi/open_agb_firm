/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   Virtual SIO register model + SWI trap site instruction emulation.
 *   Serial behavior follows gpSP serial.c (GPLv2+), adapted to the ARM7 shim:
 *   the real SIO block is never used for data, only the shadow registers are.
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "shim_config.h"
#include "sio_model.h"
#include "rfu_model.h"

__attribute__((weak)) void cable_frame_update(void) {}

#define SIO_REG_BASE   0x04000120u
#define RCNT_REG_ADDR  0x04000134u

#define SERIAL_MODE_NORMAL 0u
#define SERIAL_MODE_MULTI  1u
#define SERIAL_MODE_GPIO   3u

// One scanline is 1232 CPU cycles (16.78 MHz / 60 Hz / 228 lines).
#define CYCLES_PER_LINE 1232u
#define LINES_PER_FRAME 228u

typedef struct
{
	u32 magic;
	u16 siocnt;
	u16 rcnt;
	u32 siodata32;
	u16 siodata8;
	u16 lastVCount;
	u32 ticks;
	u32 trapCount;
	u32 lastTrapLr;    // LR_svc of the last trap (instruction addr + 2/4)
	u32 lastTrapSpsr;  // Caller CPSR at the last trap
	u32 lastTrapImm;   // SWI imm8 of the last trap
	u8  vcountValid;
	u8  irqMode;       // 0 = nenhum, 1 = one-shot (IRQ de jogo), 2 = tick em voo
	u8  forwardOnTick; // tick em voo deve ser encaminhado ao jogo
	u8  trapFromIrq;   // trap atual veio de modo IRQ (ISR do jogo)
} SioState;

#define SIO ((SioState*)SHIM_STATE_BASE)

// SioState must stay inside the first SHIM_RFU_STATE_OFFSET bytes of state.
typedef char sio_state_fits[(sizeof(SioState) <= SHIM_RFU_STATE_OFFSET) ? 1 : -1];

// Real SIO block, used only as an IRQ/timer generator (never for data).
#ifdef SHIM_HOST_TEST
static u32 g_hSiodata32;
static u16 g_hSiocnt, g_hSiodata8, g_hRcnt, g_hIe, g_hIf, g_hIme;
#define REG_SIODATA32_R (g_hSiodata32)
#define REG_SIOCNT_R    (g_hSiocnt)
#define REG_SIODATA8_R  (g_hSiodata8)
#define REG_RCNT_R      (g_hRcnt)
#define REG_IE_R        (g_hIe)
#define REG_IF_R        (g_hIf)
#define REG_IME_R       (g_hIme)
#else
#define REG_SIODATA32_R (*(volatile u32*)0x04000120u)
#define REG_SIOCNT_R    (*(volatile u16*)0x04000128u)
#define REG_SIODATA8_R  (*(volatile u16*)0x0400012Au)
#define REG_RCNT_R      (*(volatile u16*)0x04000134u)
#define REG_IE_R        (*(volatile u16*)0x04000200u)
#define REG_IF_R        (*(volatile u16*)0x04000202u)
#define REG_IME_R       (*(volatile u16*)0x04000208u)
#endif

// Provided by the platform (channel stub / host harness).
__attribute__((weak)) void rfu_net_send(u16 client_id, const void *buf, unsigned len)
{
	(void)client_id; (void)buf; (void)len;
}

__attribute__((weak)) void rfu_net_poll(void)
{
}
__attribute__((weak)) void rfu_net_poll_cmd(void)
{
}

__attribute__((weak)) void rfu_net_diag_tick(void)
{
}

static inline u32 ror32(u32 v, u32 n)
{
	n &= 31u;
	return n ? ((v >> n) | (v << (32u - n))) : v;
}

static u32 armShift(u32 v, u32 type, u32 amount)
{
	switch (type)
	{
		case 0: // LSL
			return (amount >= 32u) ? 0u : (v << amount);
		case 1: // LSR
			if (amount == 0u) amount = 32u;
			return (amount >= 32u) ? 0u : (v >> amount);
		case 2: // ASR
			if (amount == 0u) amount = 32u;
			if (amount >= 32u) return (v & 0x80000000u) ? 0xFFFFFFFFu : 0u;
			return (u32)((int32_t)v >> amount);
		default: // ROR (RRX approximated)
			if (amount == 0u) return (v >> 1);
			return ror32(v, amount);
	}
}

static inline u32 sx(u32 v, u32 bits)
{
	const u32 sign = 1u << (bits - 1u);
	v &= (1u << bits) - 1u;
	return (v ^ sign) - sign;
}

// ---------------------------------------------------------------------------
// Image init (lazy, because RegisterRamReset can wipe EWRAM).
// ---------------------------------------------------------------------------
void shim_sio_reset_state(void);

void shim_sio_reset_state(void)
{
	memset((void*)SHIM_STATE_BASE, 0, SHIM_STATE_SIZE);
	SIO->magic = SHIM_STATE_MAGIC;
	rfu_reset();
}

static inline void sioEnsureInit(void)
{
	if (SIO->magic != SHIM_STATE_MAGIC)
		shim_sio_reset_state();
}

void shim_sio_ensure_init(void)
{
	sioEnsureInit();
}

// ---------------------------------------------------------------------------
// Raw SIO shadow accessors (no side effects) + time update.
// ---------------------------------------------------------------------------
u16 shim_sio_hw_get_siocnt(void)
{
	return SIO->siocnt;
}

void shim_sio_hw_set_siocnt(u16 val)
{
	SIO->siocnt = val;
}

void shim_sio_hw_set_siodata32(u32 val)
{
	SIO->siodata32 = val;
}

u32 shim_get_ticks(void)
{
	return SIO->ticks;
}

u8 shim_sio_trap_from_irq(void)
{
	return SIO->trapFromIrq;
}

static u32 getSerialMode(u16 siocnt, u16 rcnt)
{
	if (rcnt & 0x8000u)
		return (rcnt & 0x4000u) ? 2u /* JOYBUS */ : SERIAL_MODE_GPIO;

	if (siocnt & 0x2000u)
		return (siocnt & 0x1000u) ? 4u /* UART */ : SERIAL_MODE_MULTI;

	return SERIAL_MODE_NORMAL;
}

void shim_sio_update_time(void);
static void sioPostAccess(bool allowNet);

static void realSioArm(u16 cfg)
{
	REG_RCNT_R = 0;    // normal mode
	REG_SIOCNT_R = 0;  // stop anything pending
	if(cfg & 0x1000u) REG_SIODATA32_R = 0x80000000u;
	else              REG_SIODATA8_R = 0xFFu;
	REG_SIOCNT_R = cfg;
}

// Arms a short real SIO IRQ (8-bit, 2 MHz, ~67 cycles) so IF7 is raised for
// the game (master transfer completion / event word delivered).
static void requestGameIrq(void)
{
	if(SIO->magic != SHIM_STATE_MAGIC) return;
	if(SIO->irqMode == 0u && !SIO->forwardOnTick)
	{
		realSioArm(0x4083u); // IRQ | start | 2MHz | internal clock, 8-bit
		SIO->irqMode = 1u;
	}
	else if(SIO->irqMode == 2u)
	{
		SIO->forwardOnTick = 1u; // the tick in flight will forward IF7 to the game
	}
}

static void updateTickState(void)
{
	if(SIO->magic != SHIM_STATE_MAGIC) return;
	const bool waiting = rfu_is_waiting();
	const u16 sc = SIO->siocnt;
	// Nao exigir REG_IME aqui: o setup slave assincrono (transferAsync) roda
	// dentro do ISR serial do jogo e os dispatchers (libugba/tonc) zeram IME
	// ao chamar o handler do usuario. O IRQ real do tick fica pendente em IF
	// e e entregue assim que o ISR retorna e o IME e restaurado.
	// Exigir o start bit (0x80) evita armar tick durante os acks SO/SI
	// intermediarios (reverseAcknowledge) e no meio de um transfer master.
	const bool want = waiting && (sc & 0x4000u) && (sc & 0x0080u) &&
	                  !(sc & 0x0001u) && (REG_IE_R & 0x0080u);
	if(want)
	{
		if(SIO->irqMode == 0u && !SIO->forwardOnTick)
		{
			realSioArm(0x5081u); // IRQ | 32-bit | 256kHz | internal clock (~125 us)
			SIO->irqMode = 2u;
		}
	}
}

#ifdef SHIM_HOST_TEST
void shim_host_set_ie(u16 v) { REG_IE_R = v; }
void shim_host_set_ime(u16 v) { REG_IME_R = v; }
void shim_host_set_if(u16 v) { REG_IF_R = v; }
u16  shim_host_get_real_siocnt(void) { return REG_SIOCNT_R; }
u8   shim_host_get_irq_mode(void) { return SIO->irqMode; }
u8   shim_host_get_forward_on_tick(void) { return SIO->forwardOnTick; }
#endif

// Called from the IRQ vector hook (IRQ mode). Returns 0 to forward the IRQ to
// the BIOS dispatcher (0x128) or 1 to consume it internally (tick).
u32 shim_sio_irq_handler(void)
{
	if(SIO->magic != SHIM_STATE_MAGIC) return 0u;
	// Keep the RFU model clock/timers alive on ordinary game IRQs, but do NOT
	// poll the network here: rfu_net_poll() performs blocking KEYCNT link7
	// transfers. Polling on VBlank delayed the main loop past scanline 160
	// every frame, so LinkWireless::waitVBlanks() (which samples VCOUNT == 160
	// exactly) missed it for tens of seconds ("Searching." took ~50 s to show
	// and never animated); polling on Timer IRQs caused the same starvation.
	// Network progress now happens only in trap/command/tick contexts, and
	// rfu_process_command() force-drains the queued packets at command
	// boundaries.
	if(SIO->irqMode != 2u) shim_sio_update_time();
	if((REG_IF_R & 0x0080u) == 0u) return 0u; // not a serial IRQ
	if(SIO->irqMode == 2u)
	{
		SIO->irqMode = 0u;
		if(SIO->forwardOnTick)
		{
			SIO->forwardOnTick = 0u;
			return 0u; // forward IF7 to the game
		}
		REG_IF_R = 0x0080u; // clear the tick IF7 (write 1 to clear)
		shim_sio_update_time();
		sioPostAccess(false); // common IRQ context: no blocking link7Transfer
		updateTickState();
		return 1u; // swallow
	}
	if(SIO->irqMode == 1u)
	{
		SIO->irqMode = 0u;
		return 0u; // forward one-shot IF7 to the game
	}
	if(SIO->forwardOnTick)
	{
		SIO->forwardOnTick = 0u;
		return 0u;
	}
	return 0u;
}

// Advances the RFU model timers using VCOUNT as a wall-clock source.
void shim_sio_update_time(void)
{
	const u32 v = SHIM_VCOUNT();
	if (!SIO->vcountValid)
	{
		SIO->lastVCount = (u16)v;
		SIO->vcountValid = 1;
		return;
	}

	const u32 last = SIO->lastVCount;
	if (v == last)
		return;

	u32 lines;
	u32 frames = 0;
	if (v > last)
		lines = v - last;
	else
	{
		lines = (LINES_PER_FRAME - last) + v;
		frames = 1;
	}
	if (lines > LINES_PER_FRAME) lines = LINES_PER_FRAME;
	SIO->lastVCount = (u16)v;

	const u32 cycles = lines * CYCLES_PER_LINE;
	SIO->ticks += cycles;

	if (frames)
	{
		rfu_frame_update();
		cable_frame_update();
	}

	if (rfu_update(cycles)) requestGameIrq();
}

static void sioPostAccess(const bool allowNet)
{
	if (allowNet)
	{
		rfu_flush_deferred();
		if (rfu_update(0)) requestGameIrq();
		rfu_net_poll();
	}
	else
	{
		// IRQ context: keep the RFU timers alive but defer every network
		// operation to the next trap (see rfu_frame_update/rfu_update).
		if (rfu_update(0)) requestGameIrq();
	}
	updateTickState();
}

// ---------------------------------------------------------------------------
// Virtual serial registers.
// ---------------------------------------------------------------------------
static void writeSiocnt(u16 value)
{
	const u16 oldval = SIO->siocnt;
	u16 newval = (u16)((value & 0x7F8Bu) | (oldval & 0x0004u));
	const u32 pvmode = getSerialMode(oldval, SIO->rcnt);
	const u32 nwmode = getSerialMode(newval, SIO->rcnt);

	if (nwmode == SERIAL_MODE_NORMAL)
	{
		// Master mode (internal clock) + start bit: run the RFU SPI transfer.
		if ((newval & 0x0080u) && (newval & 0x0001u))
		{
			SIO->siodata32 = rfu_transfer(SIO->siodata32);
			// Immediate completion: clear start, set SI (bit 2) ready.
			newval = (u16)((newval & ~0x0080u) | 0x0004u);
			if(newval & 0x4000u) requestGameIrq(); // IF7 real para o jogo
		}

		// RFU SI/SO ack logic (same as gpSP serial.c).
		if (newval & 0x0001u)
		{ // Clock internal (GBA master)
			if ((newval & 0x0008u) && !(oldval & 0x0008u))
				newval &= (u16)~0x0004u;
		}
		else
		{ // Clock external (adapter master)
			if ((newval & 0x0008u) && !(oldval & 0x0008u))
				newval |= 0x0004u;
			if (!(newval & 0x0008u) && (oldval & 0x0008u))
				newval &= (u16)~0x0004u;
		}
	}
	else if (nwmode == SERIAL_MODE_MULTI)
	{
		if (pvmode != nwmode)
		{
			// multiplayer protocol not emulated
		}
		newval = (u16)((newval & 0xFF83u) | 0x0008u);
	}

	SIO->siocnt = newval;
}

static void writeRcnt(u16 value)
{
	const u16 siocnt = SIO->siocnt;
	const u16 oldval = SIO->rcnt;
	const u32 pvmode = getSerialMode(siocnt, oldval);
	const u32 nwmode = getSerialMode(siocnt, value);

	SIO->rcnt = value;

	switch (nwmode)
	{
		case SERIAL_MODE_GPIO:
			// Pulling SD as output low resets the RFU module (gpSP logic).
			if ((value & 0x0020u) && !(oldval & 0x0002u))
				rfu_reset();
			break;

		case SERIAL_MODE_MULTI:
			if (pvmode != nwmode)
			{
				// serialproto_reset not needed for RFU
			}
			SIO->siocnt = (u16)((SIO->siocnt & 0xFF83u) | 0x0008u);
			break;

		default:
			break;
	}
}

static u32 sioReadReg(u32 addr, u32 size)
{
	const u32 off = addr - SIO_REG_BASE; // 0..0x1F within mapped windows

	if (size == 4u)
	{
		if (addr == 0x04000120u)
			return SIO->siodata32;
		if (addr == 0x04000128u)
			return (u32)SIO->siocnt | ((u32)SIO->siodata8 << 16);
		if (addr == 0x04000134u)
			return SIO->rcnt;
	}
	if (size == 2u)
	{
		switch (addr)
		{
			case 0x04000120u: return SIO->siodata32 & 0xFFFFu;
			case 0x04000122u: return SIO->siodata32 >> 16;
			case 0x04000128u: return SIO->siocnt;
			case 0x0400012Au: return SIO->siodata8;
			case 0x04000134u: return SIO->rcnt;
			default: break;
		}
	}

	if (size == 1u)
	{
		switch (addr)
		{
			case 0x04000120u: return SIO->siodata32 & 0xFFu;
			case 0x04000121u: return (SIO->siodata32 >> 8) & 0xFFu;
			case 0x04000122u: return (SIO->siodata32 >> 16) & 0xFFu;
			case 0x04000123u: return (SIO->siodata32 >> 24) & 0xFFu;
			case 0x04000128u: return SIO->siocnt & 0xFFu;
			case 0x04000129u: return (SIO->siocnt >> 8) & 0xFFu;
			case 0x0400012Au: return SIO->siodata8 & 0xFFu;
			case 0x0400012Bu: return (SIO->siodata8 >> 8) & 0xFFu;
			case 0x04000134u: return SIO->rcnt & 0xFFu;
			case 0x04000135u: return (SIO->rcnt >> 8) & 0xFFu;
			default: break;
		}
	}

	(void)off;
	return 0u;
}

static void sioWriteReg(u32 addr, u32 size, u32 value)
{
	if (size == 4u)
	{
		if (addr == 0x04000120u)
		{
			SIO->siodata32 = value;
			return;
		}
		if (addr == 0x04000128u)
		{
			writeSiocnt((u16)value);
			SIO->siodata8 = (u16)(value >> 16);
			return;
		}
		if (addr == 0x04000134u)
		{
			writeRcnt((u16)value);
			return;
		}
	}

	if (size == 2u)
	{
		switch (addr)
		{
			case 0x04000120u:
				SIO->siodata32 = (SIO->siodata32 & 0xFFFF0000u) | (value & 0xFFFFu);
				return;
			case 0x04000122u:
				SIO->siodata32 = (SIO->siodata32 & 0x0000FFFFu) | ((value & 0xFFFFu) << 16);
				return;
			case 0x04000128u:
				writeSiocnt((u16)value);
				return;
			case 0x0400012Au:
				SIO->siodata8 = (u16)value;
				return;
			case 0x04000134u:
				writeRcnt((u16)value);
				return;
			default:
				return;
		}
	}

	if (size == 1u)
	{
		u32 shift;
		switch (addr)
		{
			case 0x04000120u: case 0x04000121u: case 0x04000122u: case 0x04000123u:
				shift = (addr - 0x04000120u) * 8u;
				SIO->siodata32 = (SIO->siodata32 & ~(0xFFu << shift)) | ((value & 0xFFu) << shift);
				return;
			case 0x04000128u: case 0x04000129u:
				shift = (addr - 0x04000128u) * 8u;
				writeSiocnt((u16)((SIO->siocnt & ~(0xFFu << shift)) | ((value & 0xFFu) << shift)));
				return;
			case 0x0400012Au: case 0x0400012Bu:
				shift = (addr - 0x0400012Au) * 8u;
				SIO->siodata8 = (u16)((SIO->siodata8 & ~(0xFFu << shift)) | ((value & 0xFFu) << shift));
				return;
			case 0x04000134u: case 0x04000135u:
				shift = (addr - 0x04000134u) * 8u;
				writeRcnt((u16)((SIO->rcnt & ~(0xFFu << shift)) | ((value & 0xFFu) << shift)));
				return;
			default:
				return;
		}
	}
}

static inline bool inSioRange(u32 addr, u32 size)
{
	const u32 end = addr + size - 1u;
	return (addr >= 0x04000120u && addr <= 0x0400012Fu && end <= 0x0400012Fu) ||
	       (addr >= 0x04000134u && addr <= 0x0400013Fu && end <= 0x0400013Fu);
}

static u32 memRead(u32 addr, u32 size, bool signExt)
{
	if (inSioRange(addr, size))
	{
		u32 v = sioReadReg(addr, size);
		if (signExt && size == 1u) v = sx(v, 8);
		else if (signExt && size == 2u) v = sx(v, 16);
		return v;
	}

	const volatile u8 *const p = (const volatile u8*)(uintptr_t)addr;
	if (size == 1u) { u32 v = *p; return signExt ? sx(v, 8) : v; }
	if (size == 2u) { u32 v = p[0] | ((u32)p[1] << 8); return signExt ? sx(v, 16) : v; }
	return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static void memWrite(u32 addr, u32 size, u32 value)
{
	if (inSioRange(addr, size))
	{
		sioWriteReg(addr, size, value);
		return;
	}
	volatile u8 *const p = (volatile u8*)(uintptr_t)addr;
	p[0] = (u8)(value);
	if (size >= 2u) p[1] = (u8)(value >> 8);
	if (size == 4u)
	{
		p[2] = (u8)(value >> 16);
		p[3] = (u8)(value >> 24);
	}
}

// ---------------------------------------------------------------------------
// Trapped instruction emulation.
// ---------------------------------------------------------------------------
// Trap frame layout: frame[0..12] = r0..r12, frame[13] = caller LR (user-bank
// r14), frame[14] = SWI return address (LR_svc), frame[15] = shim scratch
// (saved sp_svc). Map ARM register numbers to frame slots: r14 (LR) aliases
// frame[13]. LR is a valid Rd/Rm operand for ARM load/store instructions
// (e.g. commercial games do `ldr lr, [r4]` with r4 = SIO base); indexing
// frame[14] would write past the register slots (the return address slot in
// the shim frame, corrupting the return path). r13 (SP) and r15 (PC) are not
// valid data operands for trapped SIO accesses: ignore writes and read as 0.
static inline u32 regGet(const u32 *const regs, const u32 r)
{
	if(r <= 12u) return regs[r];
	if(r == 14u) return regs[13];
	return 0u;
}

static inline void regSet(u32 *const regs, const u32 r, const u32 v)
{
	if(r <= 12u) regs[r] = v;
	else if(r == 14u) regs[13] = v;
}

static void thumbExec(u32 *const regs, u16 insn, u32 siteAddr)
{
	if ((insn & 0xF800u) == 0x4800u)
	{ // LDR Rd, [PC, #imm8*4]
		const u32 rd = (insn >> 8) & 7u;
		const u32 addr = ((siteAddr + 4u) & ~3u) + ((u32)(insn & 0xFFu) << 2);
		regs[rd] = memRead(addr, 4u, false);
		return;
	}

	if ((insn & 0xF000u) == 0x5000u)
	{ // Format 7/8: register offset load/store
		const u32 op = (insn >> 9) & 7u;
		const u32 ro = (insn >> 6) & 7u;
		const u32 rb = (insn >> 3) & 7u;
		const u32 rd = insn & 7u;
		const u32 addr = regs[rb] + regs[ro];
		if (op == 0u)      memWrite(addr, 4u, regs[rd]);
		else if (op == 1u) memWrite(addr, 2u, regs[rd]);
		else if (op == 2u) memWrite(addr, 1u, regs[rd]);
		else if (op == 3u) regs[rd] = memRead(addr, 1u, true);
		else if (op == 4u) regs[rd] = memRead(addr, 4u, false);
		else if (op == 5u) regs[rd] = memRead(addr, 2u, false);
		else if (op == 6u) regs[rd] = memRead(addr, 1u, false);
		else               regs[rd] = memRead(addr, 2u, true);
		return;
	}

	if ((insn & 0xF800u) == 0x8000u || (insn & 0xF800u) == 0x8800u)
	{ // STRH/LDRH, [Rb, #imm5*2]
		const u32 rd = insn & 7u;
		const u32 rb = (insn >> 3) & 7u;
		const u32 addr = regs[rb] + (((u32)(insn >> 6) & 0x1Fu) << 1);
		if (insn & 0x0800u) regs[rd] = memRead(addr, 2u, false);
		else                memWrite(addr, 2u, regs[rd]);
		return;
	}

	if ((insn & 0xF800u) == 0x6000u || (insn & 0xF800u) == 0x6800u)
	{ // STR/LDR word, [Rb, #imm5*4]
		const u32 rd = insn & 7u;
		const u32 rb = (insn >> 3) & 7u;
		const u32 addr = regs[rb] + (((u32)(insn >> 6) & 0x1Fu) << 2);
		if (insn & 0x0800u) regs[rd] = memRead(addr, 4u, false);
		else                memWrite(addr, 4u, regs[rd]);
		return;
	}

	if ((insn & 0xF800u) == 0x7000u || (insn & 0xF800u) == 0x7800u)
	{ // STRB/LDRB, [Rb, #imm5]
		const u32 rd = insn & 7u;
		const u32 rb = (insn >> 3) & 7u;
		const u32 addr = regs[rb] + ((u32)(insn >> 6) & 0x1Fu);
		if (insn & 0x0800u) regs[rd] = memRead(addr, 1u, false);
		else                memWrite(addr, 1u, regs[rd]);
		return;
	}
}

static void armExec(u32 *const regs, u32 insn, u32 siteAddr)
{
	(void)siteAddr;

	// Single data transfer: bits 27-26 == 01 (bit 25 is the I flag).
	if ((insn & 0x0C000000u) == 0x04000000u)
	{
		const u32 I = (insn >> 25) & 1u;
		const u32 P = (insn >> 24) & 1u;
		const u32 U = (insn >> 23) & 1u;
		const u32 B = (insn >> 22) & 1u;
		const u32 W = (insn >> 21) & 1u;
		const u32 L = (insn >> 20) & 1u;
		const u32 rn = (insn >> 16) & 0xFu;
		const u32 rd = (insn >> 12) & 0xFu;
		const u32 base = regGet(regs, rn);

		u32 offset;
		if (!I)
			offset = insn & 0xFFFu;
		else
		{
			const u32 rm = insn & 0xFu;
			const u32 type = (insn >> 5) & 3u;
			u32 amount;
			if (insn & 0x10u)
				amount = regGet(regs, (insn >> 8) & 0xFu) & 0xFFu;
			else
				amount = (insn >> 7) & 0x1Fu;
			offset = armShift(regGet(regs, rm), type, amount);
		}

		const u32 newBase = U ? (base + offset) : (base - offset);
		const u32 addr = P ? newBase : base;
		if (!P || W)
			regSet(regs, rn, newBase);

		const u32 size = B ? 1u : 4u;
		if (L)
			regSet(regs, rd, memRead(addr, size, false));
		else
			memWrite(addr, size, regGet(regs, rd));
		return;
	}

	// Halfword / signed byte transfer: bits 27-25 == 000, bits 7,4 == 1, op != 0.
	if ((insn & 0x0E000000u) == 0x00000000u && (insn & 0x90u) == 0x90u && ((insn >> 5) & 3u) != 0u)
	{
		const u32 P = (insn >> 24) & 1u;
		const u32 U = (insn >> 23) & 1u;
		const u32 I = (insn >> 22) & 1u;
		const u32 W = (insn >> 21) & 1u;
		const u32 L = (insn >> 20) & 1u;
		const u32 rn = (insn >> 16) & 0xFu;
		const u32 rd = (insn >> 12) & 0xFu;
		const u32 op = (insn >> 5) & 3u; // 1=H, 2=SB, 3=SH
		const u32 base = regGet(regs, rn);

		// ARM encoding of extra loads/stores: I (bit 22) == 1 means immediate
		// offset (immH:immL) and I == 0 means register offset (Rm).
		u32 offset;
		if (I)
			offset = (((insn >> 8) & 0xFu) << 4) | (insn & 0xFu);
		else
			offset = regGet(regs, insn & 0xFu);

		const u32 newBase = U ? (base + offset) : (base - offset);
		const u32 addr = P ? newBase : base;
		if (!P || W)
			regSet(regs, rn, newBase);

		if (L)
		{
			u32 v;
			if (op == 1u)      v = memRead(addr, 2u, false);
			else if (op == 2u) v = memRead(addr, 1u, true);
			else               v = memRead(addr, 2u, true);
			regSet(regs, rd, v);
		}
		else if (op == 1u)
			memWrite(addr, 2u, regGet(regs, rd));
		return;
	}

	// SWP / SWPB.
	if ((insn & 0x0FB00FF0u) == 0x01000090u)
	{
		const u32 rn = (insn >> 16) & 0xFu;
		const u32 rd = (insn >> 12) & 0xFu;
		const u32 rm = insn & 0xFu;
		const u32 size = (insn & 0x00400000u) ? 1u : 4u;
		const u32 addr = regGet(regs, rn);
		const u32 old = memRead(addr, size, false);
		memWrite(addr, size, regGet(regs, rm));
		regSet(regs, rd, old);
		return;
	}
}

static bool findSiteV2(const ShimSiteV2 *const arr, const u32 count,
                       const u32 addr, u32 *const origOut)
{
	u32 lo = 0, hi = count;
	while(lo < hi)
	{
		const u32 mid = (lo + hi) >> 1;
		const u32 a = arr[mid].addr;
		if(a == addr)
		{
			*origOut = arr[mid].origInstr;
			return true;
		}
		if(a < addr) lo = mid + 1u;
		else         hi = mid;
	}
	return false;
}

void shim_sio_site(u32 imm, u32 *frame, u32 spsr)
{
	sioEnsureInit();
	SIO->trapFromIrq = ((spsr & 0x1Fu) == 0x12u) ? 1u : 0u;
	shim_sio_update_time();

	SIO->lastTrapLr = frame[14];
	SIO->lastTrapSpsr = spsr;
	SIO->lastTrapImm = imm;

	const u32 idx = imm & 0x7Fu;
	const bool thumb = (spsr & 0x20u) != 0;
	const u8 *const tblBase = (const u8*)SHIM_SITE_TABLE_BASE;
	const ShimSiteTableHeader *const hdr = (const ShimSiteTableHeader*)tblBase;

	if(hdr->magic == SHIM_SITE_TABLE_MAGIC)
	{
		if(hdr->version == SHIM_SITE_TABLE_VERSION3)
		{
			// Class-indexed trap: the opcode itself identifies the unique
			// original instruction, so no runtime address lookup is needed.
			const u32 lr = frame[14]; // SWI return address (LR_svc)
			if(thumb)
			{
				const u32 classId = imm - SHIM_SWI_BASE;
				if(hdr->countThumb <= SHIM_SITE_TABLE_V3_MAX_THUMB && classId < hdr->countThumb)
				{
					const u16 *const thumbOrig = (const u16*)(tblBase + SHIM_SITE_TABLE_V3_THUMB_OFFSET);
					thumbExec(frame, thumbOrig[classId], (lr & ~1u) - 2u);
				}
			}
			else if(hdr->countArm <= 0x10000u)
			{
				const u32 word = *(const volatile u32*)(uintptr_t)(lr - 4u);
				const u32 classId = word & 0xFFFFu;
				if(classId < hdr->countArm)
				{
					const u32 *const armOrig = (const u32*)(tblBase + SHIM_SITE_TABLE_V3_ARM_OFFSET);
					armExec(frame, armOrig[classId], lr - 4u);
				}
			}
		}
		else if(hdr->version == SHIM_SITE_TABLE_VERSION2)
		{
			if(hdr->countThumb <= SHIM_SITE_TABLE_MAX_ENTRIES &&
			   hdr->countArm <= SHIM_SITE_TABLE_MAX_ENTRIES)
			{
				const ShimSiteV2 *const thumbArr = (const ShimSiteV2*)(tblBase + sizeof(ShimSiteTableHeader));
				const ShimSiteV2 *const armArr = thumbArr + hdr->countThumb;
				const u32 lr = frame[14]; // SWI return address (LR_svc)
				const u32 insnAddr = thumb ? ((lr & ~1u) - 2u) : (lr - 4u);
				u32 orig = 0;
				if(thumb)
				{
					if(findSiteV2(thumbArr, hdr->countThumb, insnAddr, &orig))
						thumbExec(frame, (u16)orig, insnAddr);
				}
				else
				{
					if(findSiteV2(armArr, hdr->countArm, insnAddr, &orig))
						armExec(frame, orig, insnAddr);
				}
			}
		}
		else if(hdr->version == SHIM_SITE_TABLE_VERSION1)
		{
			const ShimSiteTable *const tbl = (const ShimSiteTable*)tblBase;
			if(thumb)
			{
				if(idx < tbl->countThumb && idx < SHIM_MAX_SITES)
					thumbExec(frame, (u16)tbl->thumb[idx].origInstr, tbl->thumb[idx].addr);
			}
			else
			{
				if(idx < tbl->countArm && idx < SHIM_MAX_SITES)
					armExec(frame, tbl->arm[idx].origInstr, tbl->arm[idx].addr);
			}
		}
	}

	SIO->trapCount++;
	sioPostAccess(true);
	rfu_net_diag_tick();
}

void shim_sio_get_diag(ShimDiag *const d)
{
	d->trapCount = SIO->trapCount;
	d->ticks = SIO->ticks;
	d->lastTrapLr = SIO->lastTrapLr;
	d->lastTrapSpsr = SIO->lastTrapSpsr;
	d->lastTrapImm = SIO->lastTrapImm;
	d->siocnt = SIO->siocnt;
	d->rcnt = SIO->rcnt;
	d->siodata32 = SIO->siodata32;
	d->sioFlags = (SIO->vcountValid ? SHIM_DIAG_SIO_VCOUNT_VALID : 0u) |
	              ((u32)SIO->irqMode << SHIM_DIAG_SIO_SHIFT_IRQ) |
	              (SIO->forwardOnTick ? SHIM_DIAG_SIO_FORWARD_TICK : 0u) |
	              ((u32)(SIO->lastVCount & 0xFFu) << SHIM_DIAG_SIO_SHIFT_VCOUNT);
}
