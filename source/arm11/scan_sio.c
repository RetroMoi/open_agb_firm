/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   Static scanner for GBA ARM/Thumb instructions accessing the SIO block.
 *   Port of tools/sio_trap/scan_sio.py with forward-branch state propagation:
 *   whenever a B/Bcc target is forward, the current register-constant state
 *   is recorded and applied when the linear scan reaches that address. This
 *   recovers accesses in loop headers / merged blocks that a plain linear
 *   sweep with resets at branches misses (seen with GCC -O2 code).
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "arm11/scan_sio.h"

#define PEND_SLOTS 128u

typedef struct
{
	uint32_t v[13];
	uint16_t known; // bit r => v[r] is a known constant (r = 0..12)
} Regs;

typedef struct
{
	uint32_t addr; // 0xFFFFFFFF = empty
	Regs regs;
} Pending;

typedef struct
{
	const uint8_t *rom;
	uint32_t size;
	uint32_t base;
	SioScanList *out;
	uint8_t mode;
	uint32_t curAddr;
	Pending pend[PEND_SLOTS];
} Ctx;

static Ctx g_ctx;

// ---------------------------------------------------------------------------
// ROM access helpers.
// ---------------------------------------------------------------------------
static inline bool rd8(Ctx *c, uint32_t addr, uint8_t *out)
{
	if(addr < c->base || addr - c->base >= c->size) return false;
	*out = c->rom[addr - c->base];
	return true;
}

static inline bool rd16(Ctx *c, uint32_t addr, uint16_t *out)
{
	if(addr < c->base || addr - c->base + 2u > c->size) return false;
	const uint8_t *p = &c->rom[addr - c->base];
	*out = (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
	return true;
}

static inline bool rd32(Ctx *c, uint32_t addr, uint32_t *out)
{
	if(addr < c->base || addr - c->base + 4u > c->size) return false;
	const uint8_t *p = &c->rom[addr - c->base];
	*out = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
	return true;
}

static inline bool inSioRange(uint32_t addr, uint32_t size)
{
	const uint32_t end = addr + size - 1u;
	return (addr >= SIO_SCAN_RANGE1_START && addr <= SIO_SCAN_RANGE1_END && end <= SIO_SCAN_RANGE1_END) ||
	       (addr >= SIO_SCAN_RANGE2_START && addr <= SIO_SCAN_RANGE2_END && end <= SIO_SCAN_RANGE2_END);
}

static void addSite(Ctx *c, uint32_t addr, uint32_t insn, uint32_t eff, uint32_t off,
                    bool load, uint8_t size, bool sign, uint8_t cond, uint8_t rd,
                    uint8_t baseReg, uint8_t writeback, bool swp)
{
	if(c->out->count >= c->out->capacity)
	{
		c->out->dropped++;
		return;
	}
	SioSite *const s = &c->out->sites[c->out->count++];
	s->address = addr;
	s->rawInsn = insn;
	s->effectiveAddr = eff;
	s->offset = off;
	s->mode = c->mode;
	s->load = load ? 1u : 0u;
	s->size = size;
	s->signedLoad = sign ? 1u : 0u;
	s->cond = cond;
	s->rd = rd;
	s->baseReg = baseReg;
	s->writeback = writeback;
	s->swp = swp ? 1u : 0u;
}

// ---------------------------------------------------------------------------
// Register constants.
// ---------------------------------------------------------------------------
static inline void regsReset(Regs *r)
{
	r->known = 0;
}

// Calls only clobber caller-saved registers (AAPCS: r0-r3, r12). Callee-saved
// registers (r4-r11) commonly keep SIO base addresses across calls.
static inline void regsResetCaller(Regs *r)
{
	r->known &= (uint16_t)~((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 12));
}

static inline bool regRead(const Regs *r, uint32_t reg, uint32_t pcValue, uint32_t *val)
{
	if(reg == 15u) { *val = pcValue; return true; }
	if(reg >= 13u) return false;
	if(!((r->known >> reg) & 1u)) return false;
	*val = r->v[reg];
	return true;
}

static inline void regWrite(Regs *r, uint32_t reg, bool ok, uint32_t val, bool uncond)
{
	if(reg >= 13u) return;
	const uint16_t bit = (uint16_t)(1u << reg);
	if(uncond && ok)
	{
		r->v[reg] = val;
		r->known |= bit;
	}
	else
		r->known &= (uint16_t)~bit;
}

static inline void regWriteUnknown(Regs *r, uint32_t reg)
{
	regWrite(r, reg, false, 0, false);
}

// ---------------------------------------------------------------------------
// Pending branch-target states (forward branches only).
// ---------------------------------------------------------------------------
static void pendingClear(Ctx *c)
{
	for(uint32_t i = 0; i < PEND_SLOTS; i++)
		c->pend[i].addr = 0xFFFFFFFFu;
}

static void pendingRecord(Ctx *c, uint32_t target, const Regs *r)
{
	// Only forward targets that are inside the image and properly aligned.
	if(target <= c->curAddr || target < c->base) return;
	const uint32_t end = c->base + c->size;
	const uint32_t need = (c->mode == SIO_SCAN_MODE_THUMB) ? 2u : 4u;
	if(target >= end || end - target < need) return;
	if(c->mode == SIO_SCAN_MODE_THUMB ? (target & 1u) : (target & 3u)) return;

	const uint32_t h = (target * 2654435761u) & (PEND_SLOTS - 1u);
	int32_t empty = -1;
	for(uint32_t i = 0; i < PEND_SLOTS; i++)
	{
		Pending *const p = &c->pend[(h + i) & (PEND_SLOTS - 1u)];
		if(p->addr == target)
		{
			// Merge: keep only constants agreed by all known predecessors.
			uint16_t k = (uint16_t)(p->regs.known & r->known);
			for(uint32_t reg = 0; reg < 13u; reg++)
			{
				const uint16_t bit = (uint16_t)(1u << reg);
				if((k & bit) && p->regs.v[reg] != r->v[reg])
					k &= (uint16_t)~bit;
			}
			p->regs.known = k;
			return;
		}
		if(empty < 0 && p->addr == 0xFFFFFFFFu) empty = (int32_t)((h + i) & (PEND_SLOTS - 1u));
	}

	const uint32_t slot = (empty >= 0) ? (uint32_t)empty : h;
	Pending *const p = &c->pend[slot];
	p->addr = target;
	p->regs = *r;
}

static bool pendingTake(Ctx *c, uint32_t addr, Regs *r)
{
	const uint32_t h = (addr * 2654435761u) & (PEND_SLOTS - 1u);
	for(uint32_t i = 0; i < PEND_SLOTS; i++)
	{
		Pending *const p = &c->pend[(h + i) & (PEND_SLOTS - 1u)];
		if(p->addr == addr)
		{
			*r = p->regs;
			p->addr = 0xFFFFFFFFu;
			c->out->pendingHits++;
			return true;
		}
		if(p->addr == 0xFFFFFFFFu) break;
	}
	return false;
}

// ---------------------------------------------------------------------------
// Shift helpers (mirror scan_sio.py semantics).
// ---------------------------------------------------------------------------
static inline uint32_t ror32(uint32_t v, uint32_t n)
{
	n &= 31u;
	return n ? ((v >> n) | (v << (32u - n))) : v;
}

static inline uint32_t armExpandImm(uint32_t imm12)
{
	return ror32(imm12 & 0xFFu, ((imm12 >> 8) & 0xFu) * 2u);
}

static bool shiftValue(uint32_t value, uint32_t type, uint32_t amount, uint32_t *out)
{
	value &= 0xFFFFFFFFu;
	switch(type)
	{
		case 0: // LSL
			*out = (amount < 32u) ? (value << amount) : 0u;
			return true;
		case 1: // LSR
			if(amount == 0u) { *out = 0u; return true; }
			*out = (amount < 32u) ? (value >> amount) : 0u;
			return true;
		case 2: // ASR
			if(amount == 0u) { *out = 0u; return true; }
			{
				const int32_t sv = (int32_t)value;
				const uint32_t a = (amount < 31u) ? amount : 31u;
				*out = (uint32_t)(sv >> a);
			}
			return true;
		default: // ROR / RRX
			if(amount == 0u) return false;
			*out = ror32(value, amount & 31u);
			return true;
	}
}

static inline int32_t signExtend(uint32_t v, uint32_t bits)
{
	const uint32_t sign = 1u << (bits - 1u);
	return (int32_t)((v ^ sign) - sign);
}

// ---------------------------------------------------------------------------
// ARM emulation/scan.
// ---------------------------------------------------------------------------
static void armMemoryAccess(Ctx *c, uint32_t addr, uint32_t insn, Regs *r,
                            uint32_t cond, bool uncond, uint32_t rn, uint32_t rd,
                            bool haveOffset, uint32_t offset, bool load, uint8_t size,
                            bool sign, bool p, bool w, bool literalLoad,
                            bool haveLiteral, uint32_t literalVal, bool swp)
{
	uint32_t base = 0;
	const bool baseKnown = regRead(r, rn, addr + 8u, &base);
	const bool U = ((insn >> 23) & 1u) != 0;

	if(!haveOffset || (!baseKnown && rn != 15u))
	{
		if(load)
		{
			if(rd == 15u) { if(uncond) regsReset(r); }
			else regWriteUnknown(r, rd);
		}
		if(rn != 15u && (w || !p)) regWriteUnknown(r, rn);
		return;
	}

	const uint32_t signedOff = U ? offset : (0u - offset);
	uint32_t eff, newBase;
	if(p)
	{
		eff = base + signedOff;
		newBase = w ? eff : base;
	}
	else
	{
		eff = base;
		newBase = base + signedOff;
	}

	if(rn == 15u && literalLoad)
	{
		if(haveLiteral) regWrite(r, rd, true, literalVal, uncond);
		else regWriteUnknown(r, rd);
		return;
	}

	if(inSioRange(eff, size))
	{
		const uint8_t wb = (p && w) ? 1u : (!p ? 2u : 0u);
		addSite(c, addr, insn, eff, signedOff, load, size, sign, (uint8_t)cond,
		        (uint8_t)rd, (uint8_t)rn, wb, swp);
	}

	if(load)
	{
		if(rd == 15u) { if(uncond) regsReset(r); }
		else regWriteUnknown(r, rd);
	}
	if(rn != 15u && (w || !p))
	{
		if(load && rd == rn) regWriteUnknown(r, rn);
		else regWrite(r, rn, true, newBase, uncond);
	}
}

static void armSingle(Ctx *c, uint32_t addr, uint32_t insn, Regs *r, uint32_t cond, bool uncond)
{
	const uint32_t I = (insn >> 25) & 1u;
	const uint32_t P = (insn >> 24) & 1u;
	const uint32_t U = (insn >> 23) & 1u;
	const uint32_t B = (insn >> 22) & 1u;
	const uint32_t W = (insn >> 21) & 1u;
	const uint32_t L = (insn >> 20) & 1u;
	const uint32_t rn = (insn >> 16) & 0xFu;
	const uint32_t rd = (insn >> 12) & 0xFu;

	bool have = false;
	uint32_t offset = 0;
	if(I)
	{
		const uint32_t rm = insn & 0xFu;
		const uint32_t shiftImm = (insn >> 7) & 0x1Fu;
		const uint32_t shiftType = (insn >> 5) & 3u;
		uint32_t rmVal;
		if(regRead(r, rm, addr + 8u, &rmVal))
		{
			if(shiftImm == 0u && shiftType == 0u) { offset = rmVal; have = true; }
			else have = shiftValue(rmVal, shiftType, shiftImm, &offset);
		}
	}
	else
	{
		offset = insn & 0xFFFu;
		have = true;
	}

	const bool literalLoad = (L && rn == 15u && P && !W && have);
	bool haveLiteral = false;
	uint32_t literalVal = 0;
	if(literalLoad)
	{
		const uint32_t base = addr + 8u;
		const uint32_t eff = base + (U ? offset : (0u - offset));
		if(B) { uint8_t b; if(rd8(c, eff, &b)) { literalVal = b; haveLiteral = true; } }
		else   { uint32_t v; if(rd32(c, eff & ~3u, &v)) { literalVal = v; haveLiteral = true; } }
	}

	armMemoryAccess(c, addr, insn, r, cond, uncond, rn, rd, have, offset,
	                L != 0, B ? 1u : 4u, false, P != 0, W != 0,
	                literalLoad, haveLiteral, literalVal, false);
}

static void armHalfword(Ctx *c, uint32_t addr, uint32_t insn, Regs *r, uint32_t cond, bool uncond)
{
	const uint32_t P = (insn >> 24) & 1u;
	const uint32_t I = (insn >> 22) & 1u;
	const uint32_t W = (insn >> 21) & 1u;
	const uint32_t L = (insn >> 20) & 1u;
	const uint32_t rn = (insn >> 16) & 0xFu;
	const uint32_t rd = (insn >> 12) & 0xFu;
	const uint32_t op = (insn >> 5) & 3u;

	bool have = false;
	uint32_t offset = 0;
	// Bit 22 (I) == 1: immediate (immH:immL); 0: register (Rm).
	if(I) { offset = ((insn >> 4) & 0xF0u) | (insn & 0xFu); have = true; }
	else  have = regRead(r, insn & 0xFu, addr + 8u, &offset);

	uint8_t size;
	bool sign;
	if(op == 1u) { size = 2; sign = false; }
	else if(op == 2u) { size = 1; sign = true; }
	else { size = 2; sign = true; }

	armMemoryAccess(c, addr, insn, r, cond, uncond, rn, rd, have, offset,
	                L != 0, size, sign, P != 0, W != 0, false, false, 0, false);
}

static void armBlock(Ctx *c, uint32_t addr, uint32_t insn, Regs *r, bool uncond)
{
	(void)c;
	const uint32_t U = (insn >> 23) & 1u;
	const uint32_t W = (insn >> 21) & 1u;
	const uint32_t L = (insn >> 20) & 1u;
	const uint32_t rn = (insn >> 16) & 0xFu;
	const uint32_t rlist = insn & 0xFFFFu;
	uint32_t count = 0;
	for(uint32_t i = 0; i < 16u; i++) if(rlist & (1u << i)) count++;

	if(L && (rlist & 0x8000u))
	{
		if(uncond) regsReset(r);
		return;
	}

	if(W)
	{
		uint32_t base;
		if(!regRead(r, rn, addr + 8u, &base))
			regWriteUnknown(r, rn);
		else
		{
			uint32_t delta = 4u * count;
			if(!U) delta = 0u - delta;
			const uint32_t newBase = base + delta;
			if(L && (rlist & (1u << rn))) regWriteUnknown(r, rn);
			else if(rn != 15u) regWrite(r, rn, true, newBase, uncond);
		}
	}
	if(L)
	{
		for(uint32_t reg = 0; reg < 13u; reg++)
			if(rlist & (1u << reg)) regWriteUnknown(r, reg);
	}
}

static void armDataProc(Ctx *c, uint32_t addr, uint32_t insn, Regs *r, bool uncond)
{
	(void)c;
	const uint32_t I = (insn >> 25) & 1u;
	const uint32_t opcode = (insn >> 21) & 0xFu;
	const uint32_t S = (insn >> 20) & 1u;
	const uint32_t rn = (insn >> 16) & 0xFu;
	const uint32_t rd = (insn >> 12) & 0xFu;

	if(opcode >= 8u && opcode <= 11u) return; // TST/TEQ/CMP/CMN

	bool haveOp2 = false;
	uint32_t op2 = 0;
	if(I) { op2 = armExpandImm(insn & 0xFFFu); haveOp2 = true; }
	else
	{
		const uint32_t rm = insn & 0xFu;
		const uint32_t shiftImm = (insn >> 7) & 0x1Fu;
		const uint32_t shiftType = (insn >> 5) & 3u;
		uint32_t rmVal;
		if(regRead(r, rm, addr + 8u, &rmVal))
		{
			if(shiftImm == 0u && shiftType == 0u) { op2 = rmVal; haveOp2 = true; }
			else haveOp2 = shiftValue(rmVal, shiftType, shiftImm, &op2);
		}
	}

	bool haveRes = false;
	uint32_t res = 0;
	if(haveOp2)
	{
		if(opcode == 13u) { res = op2; haveRes = true; }
		else if(opcode == 15u) { res = ~op2; haveRes = true; }
		else
		{
			uint32_t a;
			if(regRead(r, rn, addr + 8u, &a))
			{
				switch(opcode)
				{
					case 0u:  res = a & op2; haveRes = true; break;
					case 1u:  res = a ^ op2; haveRes = true; break;
					case 2u:  res = a - op2; haveRes = true; break;
					case 3u:  res = op2 - a; haveRes = true; break;
					case 4u:  res = a + op2; haveRes = true; break;
					case 12u: res = a | op2; haveRes = true; break;
					case 14u: res = a & ~op2; haveRes = true; break;
					default: break;
				}
			}
		}
	}

	if(rd == 15u)
	{
		if(uncond && S && !haveRes) regsReset(r);
		else if(uncond && opcode == 13u) regsReset(r);
		return;
	}
	regWrite(r, rd, haveRes, res, uncond);
}

static void armStep(Ctx *c, uint32_t addr, uint32_t insn, Regs *r)
{
	const uint32_t cond = (insn >> 28) & 0xFu;
	if(cond == 0xFu) return;
	const bool uncond = (cond == 0xEu);

	// Branch / Branch with link.
	if((insn & 0x0E000000u) == 0x0A000000u)
	{
		const bool link = (insn & 0x01000000u) != 0;
		if(uncond)
		{
			if(link)
				regsResetCaller(r);
			else
			{
				const int32_t off = signExtend(insn & 0x00FFFFFFu, 24u) * 4;
				pendingRecord(c, addr + 8u + (uint32_t)off, r);
				regsReset(r);
			}
		}
		else if(!link)
		{
			const int32_t off = signExtend(insn & 0x00FFFFFFu, 24u) * 4;
			pendingRecord(c, addr + 8u + (uint32_t)off, r);
		}
		return;
	}

	// BX / BLX register.
	if((insn & 0x0FFFFFF0u) == 0x012FFF10u || (insn & 0x0FFFFFF0u) == 0x012FFF30u)
	{
		if(uncond) regsReset(r);
		return;
	}

	// Halfword / signed byte transfer (bits 27-25 = 000, bits 7,4 = 1, op != 0).
	if((insn & 0x0E000000u) == 0u && (insn & 0x90u) == 0x90u && ((insn >> 5) & 3u) != 0u)
	{
		armHalfword(c, addr, insn, r, cond, uncond);
		return;
	}

	// Multiply / Multiply long.
	if((insn & 0x0FC000F0u) == 0x00000090u)
	{
		regWriteUnknown(r, (insn >> 16) & 0xFu);
		return;
	}
	if((insn & 0x0F8000F0u) == 0x00800090u)
	{
		regWriteUnknown(r, (insn >> 16) & 0xFu);
		regWriteUnknown(r, (insn >> 12) & 0xFu);
		return;
	}

	// SWP / SWPB.
	if((insn & 0x0FB00FF0u) == 0x01000090u)
	{
		const uint32_t rn = (insn >> 16) & 0xFu;
		const uint32_t rd = (insn >> 12) & 0xFu;
		const bool load = ((insn >> 20) & 1u) != 0;
		armMemoryAccess(c, addr, insn, r, cond, uncond, rn, rd, true, 0u,
		                load, 4u, false, true, false, false, false, 0u, true);
		regWriteUnknown(r, rd);
		return;
	}

	// Single data transfer (bits 27-26 = 01).
	if((insn & 0x0C000000u) == 0x04000000u)
	{
		armSingle(c, addr, insn, r, cond, uncond);
		return;
	}

	// Block data transfer (bits 27-25 = 100).
	if((insn & 0x0E000000u) == 0x08000000u)
	{
		armBlock(c, addr, insn, r, uncond);
		return;
	}

	// Data processing (bits 27-26 = 00).
	if((insn & 0x0C000000u) == 0x00000000u)
	{
		armDataProc(c, addr, insn, r, uncond);
		return;
	}
}

// ---------------------------------------------------------------------------
// Thumb emulation/scan.
// ---------------------------------------------------------------------------
static inline void tWrite(Regs *r, uint32_t rd, bool ok, uint32_t val)
{
	regWrite(r, rd, ok, val, true);
}

static void thumbStep(Ctx *c, uint32_t addr, uint16_t hw, Regs *r)
{
	// Format 1/2: move shifted register / add-subtract.
	if((hw & 0xE000u) == 0x0000u)
	{
		if((hw & 0xF800u) == 0x1800u)
		{
			const uint32_t I = (hw >> 10) & 1u;
			const uint32_t sub = (hw >> 9) & 1u;
			const uint32_t rnImm = (hw >> 6) & 7u;
			const uint32_t rs = (hw >> 3) & 7u;
			const uint32_t rd = hw & 7u;
			uint32_t rsVal, op2;
			const bool rsOk = regRead(r, rs, 0, &rsVal);
			const bool op2Ok = I ? (op2 = rnImm, true) : regRead(r, rnImm, 0, &op2);
			if(!I) op2 &= 0xFFFFFFFFu;
			if(rsOk && op2Ok) tWrite(r, rd, true, sub ? (rsVal - op2) : (rsVal + op2));
			else tWrite(r, rd, false, 0);
			return;
		}
		const uint32_t op = (hw >> 11) & 3u;
		const uint32_t amount = (hw >> 6) & 0x1Fu;
		const uint32_t rs = (hw >> 3) & 7u;
		const uint32_t rd = hw & 7u;
		uint32_t rsVal, res = 0;
		bool ok = false;
		if(regRead(r, rs, 0, &rsVal))
			ok = shiftValue(rsVal, op, amount, &res);
		tWrite(r, rd, ok, res);
		return;
	}

	// Format 3: mov/cmp/add/sub immediate.
	if((hw & 0xE000u) == 0x2000u)
	{
		const uint32_t op = (hw >> 11) & 3u;
		const uint32_t rd = (hw >> 8) & 7u;
		const uint32_t imm = hw & 0xFFu;
		if(op == 0u) tWrite(r, rd, true, imm);
		else if(op == 2u || op == 3u)
		{
			uint32_t old;
			if(regRead(r, rd, 0, &old))
				tWrite(r, rd, true, op == 2u ? (old + imm) : (old - imm));
			else
				tWrite(r, rd, false, 0);
		}
		return;
	}

	// Format 4: ALU operations.
	if((hw & 0xFC00u) == 0x4000u)
	{
		const uint32_t op = (hw >> 6) & 0xFu;
		const uint32_t rs = (hw >> 3) & 7u;
		const uint32_t rd = hw & 7u;
		uint32_t a, b;
		const bool aOk = regRead(r, rd, 0, &a);
		const bool bOk = regRead(r, rs, 0, &b);
		bool ok = false;
		uint32_t res = 0;
		if(op == 0u && aOk && bOk) { res = a & b; ok = true; }
		else if(op == 1u && aOk && bOk) { res = a ^ b; ok = true; }
		else if((op == 2u || op == 3u || op == 4u || op == 7u) && aOk && bOk)
		{
			uint32_t st = 0;
			if(op == 2u) st = 0; else if(op == 3u) st = 1; else if(op == 4u) st = 2; else st = 3;
			ok = shiftValue(a, st, b & 0xFFu, &res);
		}
		else if(op == 9u && aOk) { res = 0u - a; ok = true; }
		else if(op == 12u && aOk && bOk) { res = a | b; ok = true; }
		else if(op == 13u && aOk && bOk) { res = a * b; ok = true; }
		else if(op == 14u && aOk && bOk) { res = a & ~b; ok = true; }
		else if(op == 15u && bOk) { res = ~b; ok = true; }
		if(op == 8u || op == 10u || op == 11u) return;
		tWrite(r, rd, ok, res);
		return;
	}

	// Format 5: hi register ops / BX.
	if((hw & 0xFC00u) == 0x4400u)
	{
		const uint32_t op = (hw >> 8) & 3u;
		const uint32_t h1 = (hw >> 7) & 1u;
		const uint32_t h2 = (hw >> 6) & 1u;
		const uint32_t rs = (h2 << 3) | ((hw >> 3) & 7u);
		const uint32_t rd = (h1 << 3) | (hw & 7u);
		if(op == 3u) { regsReset(r); return; }
		if(op == 0u)
		{
			if(rd == 15u) { regsReset(r); return; }
			uint32_t a, b;
			const bool aOk = regRead(r, rd, 0, &a);
			const bool bOk = regRead(r, rs, 0, &b);
			tWrite(r, rd, aOk && bOk, a + b);
		}
		else if(op == 2u)
		{
			if(rd == 15u) { regsReset(r); return; }
			uint32_t b;
			const bool ok = regRead(r, rs, 0, &b);
			tWrite(r, rd, ok, b);
		}
		return;
	}

	// Format 6: PC-relative load.
	if((hw & 0xF800u) == 0x4800u)
	{
		const uint32_t rd = (hw >> 8) & 7u;
		const uint32_t imm = hw & 0xFFu;
		const uint32_t litAddr = ((addr + 4u) & ~3u) + (imm << 2);
		uint32_t val;
		if(rd32(c, litAddr, &val)) tWrite(r, rd, true, val);
		else tWrite(r, rd, false, 0);
		return;
	}

	// Format 7/8: load/store with register offset.
	if((hw & 0xF000u) == 0x5000u)
	{
		const uint32_t op = (hw >> 9) & 7u;
		const uint32_t ro = (hw >> 6) & 7u;
		const uint32_t rb = (hw >> 3) & 7u;
		const uint32_t rd = hw & 7u;
		uint32_t base, off;
		const bool baseOk = regRead(r, rb, 0, &base);
		const bool offOk = regRead(r, ro, 0, &off);
		bool load = false, sign = false;
		uint8_t size = 4;
		switch(op)
		{
			case 0: load = false; size = 4; sign = false; break;
			case 1: load = false; size = 2; sign = false; break;
			case 2: load = false; size = 1; sign = false; break;
			case 3: load = true;  size = 1; sign = true;  break;
			case 4: load = true;  size = 4; sign = false; break;
			case 5: load = true;  size = 2; sign = false; break;
			case 6: load = true;  size = 1; sign = false; break;
			default: load = true; size = 2; sign = true; break;
		}
		if(baseOk && offOk)
		{
			const uint32_t eff = base + off;
			if(inSioRange(eff, size))
				addSite(c, addr, hw, eff, off, load, size, sign, 0xEu,
				        (uint8_t)rd, (uint8_t)rb, 0, false);
		}
		if(load) tWrite(r, rd, false, 0);
		return;
	}

	// Format 9: load/store with immediate offset.
	if((hw & 0xE000u) == 0x6000u)
	{
		const uint32_t B = (hw >> 12) & 1u;
		const uint32_t L = (hw >> 11) & 1u;
		const uint32_t imm5 = (hw >> 6) & 0x1Fu;
		const uint32_t rb = (hw >> 3) & 7u;
		const uint32_t rd = hw & 7u;
		const uint8_t size = B ? 1u : 4u;
		const uint32_t off = B ? imm5 : (imm5 << 2);
		uint32_t base;
		if(regRead(r, rb, 0, &base))
		{
			const uint32_t eff = base + off;
			if(inSioRange(eff, size))
				addSite(c, addr, hw, eff, off, L != 0, size, false, 0xEu,
				        (uint8_t)rd, (uint8_t)rb, 0, false);
		}
		if(L) tWrite(r, rd, false, 0);
		return;
	}

	// Format 10: halfword load/store immediate.
	if((hw & 0xF000u) == 0x8000u)
	{
		const uint32_t L = (hw >> 11) & 1u;
		const uint32_t imm5 = (hw >> 6) & 0x1Fu;
		const uint32_t rb = (hw >> 3) & 7u;
		const uint32_t rd = hw & 7u;
		const uint32_t off = imm5 << 1;
		uint32_t base;
		if(regRead(r, rb, 0, &base))
		{
			const uint32_t eff = base + off;
			if(inSioRange(eff, 2u))
				addSite(c, addr, hw, eff, off, L != 0, 2u, false, 0xEu,
				        (uint8_t)rd, (uint8_t)rb, 0, false);
		}
		if(L) tWrite(r, rd, false, 0);
		return;
	}

	// Format 11: SP-relative load/store.
	if((hw & 0xF000u) == 0x9000u)
	{
		const uint32_t L = (hw >> 11) & 1u;
		const uint32_t rd = (hw >> 8) & 7u;
		if(L) tWrite(r, rd, false, 0);
		return;
	}

	// Format 12: load address.
	if((hw & 0xF000u) == 0xA000u)
	{
		const uint32_t sp = (hw >> 11) & 1u;
		const uint32_t rd = (hw >> 8) & 7u;
		const uint32_t imm = (hw & 0xFFu) << 2;
		if(sp) tWrite(r, rd, false, 0);
		else tWrite(r, rd, true, ((addr + 4u) & ~3u) + imm);
		return;
	}

	// Format 13: add offset to SP.
	if((hw & 0xFF00u) == 0xB000u) return;

	// Format 14: push/pop.
	if((hw & 0xF600u) == 0xB400u)
	{
		const uint32_t L = (hw >> 11) & 1u;
		const uint32_t rlist = hw & 0xFFu;
		if(L)
		{
			if(rlist & 0x80u) { regsReset(r); return; }
			for(uint32_t reg = 0; reg < 8u; reg++)
				if(rlist & (1u << reg)) tWrite(r, reg, false, 0);
		}
		return;
	}

	// Format 15: multiple load/store.
	if((hw & 0xF000u) == 0xC000u)
	{
		const uint32_t L = (hw >> 11) & 1u;
		const uint32_t rb = (hw >> 8) & 7u;
		const uint32_t rlist = hw & 0xFFu;
		if(L)
		{
			for(uint32_t reg = 0; reg < 8u; reg++)
				if(rlist & (1u << reg)) tWrite(r, reg, false, 0);
			tWrite(r, rb, false, 0);
		}
		else
			tWrite(r, rb, false, 0);
		return;
	}

	// Format 16/17: conditional branch / SWI.
	if((hw & 0xF000u) == 0xD000u)
	{
		const uint32_t cond = (hw >> 8) & 0xFu;
		if(cond == 0xFu) return; // SWI
		if(cond == 0xEu)
		{
			const int32_t off = signExtend(hw & 0x7FFu, 11u) * 2;
			pendingRecord(c, addr + 4u + (uint32_t)off, r);
			regsReset(r);
			return;
		}
		const int32_t off = signExtend(hw & 0xFFu, 8u) * 2;
		pendingRecord(c, addr + 4u + (uint32_t)off, r);
		return;
	}

	// Format 18: unconditional branch.
	if((hw & 0xF800u) == 0xE000u)
	{
		const int32_t off = signExtend(hw & 0x7FFu, 11u) * 2;
		pendingRecord(c, addr + 4u + (uint32_t)off, r);
		regsReset(r);
		return;
	}

	// Format 19: BL/BLX prefix. Only caller-saved regs are clobbered.
	if((hw & 0xF800u) == 0xF000u)
	{
		regsResetCaller(r);
		return;
	}
}

// ---------------------------------------------------------------------------
// Public entry point.
// ---------------------------------------------------------------------------
uint32_t sioScanRom(const uint8_t *rom, uint32_t size, uint32_t base, SioScanList *list)
{
	Ctx *const c = &g_ctx;
	c->rom = rom;
	c->size = size;
	c->base = base;
	c->out = list;
	list->count = 0;
	list->dropped = 0;
	list->pendingHits = 0;

	// ARM pass (word aligned).
	c->mode = SIO_SCAN_MODE_ARM;
	pendingClear(c);
	Regs regs;
	regsReset(&regs);
	for(uint32_t addr = base & ~3u; addr - base + 4u <= size; addr += 4u)
	{
		c->curAddr = addr;
		Regs pend;
		if(pendingTake(c, addr, &pend))
		{
			uint16_t add = (uint16_t)(pend.known & ~regs.known);
			uint16_t both = (uint16_t)(pend.known & regs.known);
			bool conflict = false;
			for(uint32_t reg = 0; reg < 13u && !conflict; reg++)
				if((both >> reg) & 1u) conflict = pend.v[reg] != regs.v[reg];
			if(add && !conflict) regs = pend;
		}
		uint32_t insn;
		if(!rd32(c, addr, &insn)) continue;
		armStep(c, addr, insn, &regs);
	}

	// Thumb pass (halfword aligned).
	c->mode = SIO_SCAN_MODE_THUMB;
	pendingClear(c);
	regsReset(&regs);
	for(uint32_t addr = base & ~1u; addr - base + 2u <= size; addr += 2u)
	{
		c->curAddr = addr;
		Regs pend;
		if(pendingTake(c, addr, &pend))
		{
			uint16_t add = (uint16_t)(pend.known & ~regs.known);
			uint16_t both = (uint16_t)(pend.known & regs.known);
			bool conflict = false;
			for(uint32_t reg = 0; reg < 13u && !conflict; reg++)
				if((both >> reg) & 1u) conflict = pend.v[reg] != regs.v[reg];
			if(add && !conflict) regs = pend;
		}
		uint16_t hw;
		if(!rd16(c, addr, &hw)) continue;
		thumbStep(c, addr, hw, &regs);
	}

	return list->count;
}
