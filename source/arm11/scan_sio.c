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

/*
 * Static scanner for GBA ARM/Thumb instructions accessing the SIO block.
 * Port of tools/sio_trap/scan_sio.py with forward-branch state propagation:
 * whenever a B/Bcc target is forward, the current register-constant state
 * is recorded and merged when the linear scan reaches that address. This
 * recovers accesses in loop headers / merged blocks that a plain linear
 * sweep with resets at branches misses (seen with GCC -O2 code).
 *
 * Register constants are optimistic sets of possible values (finite abstract
 * domain): conditional instructions add alternatives instead of overwriting
 * or clearing values, and pending branch states merge alternatives. Compiler
 * idioms that select between two base pointers by condition code, e.g.:
 *     moveq r2, #0x04000000
 *     ldrne r2, =0x04000100
 *     streq r3, [r2, #0x120]
 *     strhne r3, [r2, #0x2a]
 * therefore expose both SIO accesses. Extra trap sites are harmless because
 * the trap handler emulates the original instruction with the real runtime
 * registers.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include "arm11/scan_sio.h"

// Forward-branch state table. The linear sweep interprets both ARM and Thumb
// halves of the ROM, so data/mixed code produces many bogus forward branches;
// keep enough slots that real pending states are not displaced, and never
// evict an existing state when the table is full (see pendingRecord).
#define PEND_SLOTS      1024u
#define PEND_BUCKETS    2048u // chained hash buckets (load factor <= 0.5)
#define PEND_BLOOM_WORDS 2048u // 65536 bits: fast negative filter for misses
// Rebuild the Bloom filter from the live pending table after this many inserts
// (the filter is never cleared on take, so without rebuilding it saturates
// after tens of thousands of inserts from data interpreted as code and every
// lookup becomes a false positive).
#define PEND_BLOOM_REBUILD 2048u
#define REG_COUNT       13u
#define REG_MAX_VALS    4u

typedef struct
{
	uint8_t  n[REG_COUNT];                  // 0 = unknown, else number of possible values
	uint32_t v[REG_COUNT][REG_MAX_VALS];    // possible constant values
} Regs;

typedef struct
{
	Regs regs;
	uint32_t addr;
	uint16_t next;     // next node in bucket / free list, 0xFFFF = end
	uint16_t pad;
} PendNode;

typedef struct
{
	const uint8_t *rom;
	uint32_t size;
	uint32_t base;
	SioScanList *out;
	uint8_t mode;
	uint32_t curAddr;
	uint32_t pendUsed;                 // live nodes in pendNodes
	uint32_t pendInsSinceRebuild;      // inserts since the last Bloom rebuild
	uint16_t pendFreeHead;             // free node list, 0xFFFF = empty
	uint16_t pendHead[PEND_BUCKETS];   // bucket heads (node index), 0xFFFF = empty
	uint32_t pendBloom[PEND_BLOOM_WORDS]; // 65536-bit Bloom filter (set on insert)
	PendNode pendNodes[PEND_SLOTS];    // payload, only touched on record/merge/take
} Ctx;

// The scanner workspace (mostly the 1024-entry pending table, ~233 KiB) is
// allocated temporarily in sioScanRom(). Keeping it out of .bss matters on the
// 3DS: the ARM11 code/data/bss and the heap share the 512 KiB AXI RAM, and the
// file browser needs a ~204 KiB DirList allocation from that heap.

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
                    bool load, uint8_t size, uint8_t sign, uint8_t cond, uint8_t rd,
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
// Register constant sets.
// ---------------------------------------------------------------------------
static inline void regsReset(Regs *r)
{
	for(uint32_t i = 0; i < REG_COUNT; i++) r->n[i] = 0;
}

// Calls only clobber caller-saved registers (AAPCS: r0-r3, r12). Callee-saved
// registers (r4-r11) commonly keep SIO base addresses across calls.
static inline void regsResetCaller(Regs *r)
{
	r->n[0] = 0;
	r->n[1] = 0;
	r->n[2] = 0;
	r->n[3] = 0;
	r->n[12] = 0;
}

static inline bool regsAny(const Regs *r)
{
	for(uint32_t i = 0; i < REG_COUNT; i++)
		if(r->n[i] != 0) return true;
	return false;
}

// Add a value to a local result set (deduplicated, capped).
static inline void setAdd(uint32_t *vals, uint32_t *count, uint32_t val)
{
	for(uint32_t i = 0; i < *count; i++)
		if(vals[i] == val) return;
	if(*count < REG_MAX_VALS) vals[(*count)++] = val;
}

// Writes a set of possible constant values to a register.
// replace = true (unconditional write): previous values are discarded.
// replace = false (conditional write): values are merged into the existing
// set (the instruction may not execute on some paths).
static inline void regSetValues(Regs *r, uint32_t reg, const uint32_t *vals,
                                uint32_t nvals, bool replace)
{
	if(reg >= REG_COUNT) return;
	uint32_t n = replace ? 0u : r->n[reg];
	for(uint32_t i = 0; i < nvals && n < REG_MAX_VALS; i++)
	{
		uint32_t j = 0;
		for(; j < n; j++)
			if(r->v[reg][j] == vals[i]) break;
		if(j == n) r->v[reg][n++] = vals[i];
	}
	r->n[reg] = (uint8_t)n;
}

static inline void regSetOne(Regs *r, uint32_t reg, uint32_t val, bool replace)
{
	regSetValues(r, reg, &val, 1u, replace);
}

// A write whose result is not known. Unconditional writes make the register
// unknown; conditional writes keep the previous possible values (optimistic:
// the instruction may be skipped).
static inline void regUnknown(Regs *r, uint32_t reg, bool replace)
{
	if(reg < REG_COUNT && replace) r->n[reg] = 0;
}

static inline uint32_t regGetValues(const Regs *r, uint32_t reg, uint32_t pcValue,
                                    uint32_t out[REG_MAX_VALS])
{
	if(reg == 15u)
	{
		out[0] = pcValue;
		return 1u;
	}
	if(reg >= REG_COUNT) return 0u;
	const uint32_t n = r->n[reg];
	for(uint32_t i = 0; i < n; i++) out[i] = r->v[reg][i];
	return n;
}

// Merge possible values from src into dst (optimistic union).
static void regsMerge(Regs *dst, const Regs *src)
{
	for(uint32_t reg = 0; reg < REG_COUNT; reg++)
		if(src->n[reg] != 0)
			regSetValues(dst, reg, src->v[reg], src->n[reg], false);
}

// ---------------------------------------------------------------------------
// Pending branch-target states (forward branches only).
// ---------------------------------------------------------------------------
// Pending states live in a chained hash table: the bucket heads (4 KiB) are
// separate from the nodes (Regs + addr + next, ~232 bytes each) so lookup and
// insert touch only the bucket array plus one node. The linear scanner does one
// lookup per instruction (12.6M for a 16 MiB ROM), so the common miss path is a
// Bloom filter test on an 8 KiB array and nothing else. An open-addressed table
// was previously used, but linear probing at load factor ~1 made every insert
// scan all 1024 slots (~72M probe iterations for FireRed); chains stay O(1).
static void pendingClear(Ctx *c)
{
	for(uint32_t i = 0; i < PEND_BUCKETS; i++)
		c->pendHead[i] = 0xFFFFu;
	for(uint32_t i = 0; i < PEND_BLOOM_WORDS; i++)
		c->pendBloom[i] = 0u;
	for(uint32_t i = 0; i < PEND_SLOTS; i++)
		c->pendNodes[i].next = (uint16_t)((i + 1u < PEND_SLOTS) ? (i + 1u) : 0xFFFFu);
	c->pendFreeHead = 0u;
	c->pendUsed = 0u;
	c->pendInsSinceRebuild = 0u;
}

// Bloom filter bits for an address. The filter has no false negatives and is
// not cleared on take (only on pendingClear), so a "definitely absent" result
// avoids probing the full table on the common miss path; a rare false positive
// just falls through to the exact probe. Without it, once the 1024 slots fill
// with unreached bogus states from data interpreted as code, every miss scans
// all 1024 slots (12.6M lookups per 16 MiB ROM -> tens of seconds on ARM11).
// Two 16-bit indices from one multiply: this runs once per scanned instruction
// (12.6M times for a 16 MiB ROM), so saving the second multiply matters on the
// in-order ARM11. The filter is kept sparse by pendBloomRebuild().
static inline void pendBloomIdx(uint32_t addr, uint32_t *i1, uint32_t *i2)
{
	const uint32_t h = addr * 2654435761u;
	*i1 = h >> 16;
	*i2 = (h ^ (h >> 16)) & 0xFFFFu;
}

static inline void pendBloomAdd(Ctx *c, uint32_t addr)
{
	uint32_t i1, i2;
	pendBloomIdx(addr, &i1, &i2);
	c->pendBloom[i1 >> 5] |= 1u << (i1 & 31u);
	c->pendBloom[i2 >> 5] |= 1u << (i2 & 31u);
}

static inline bool pendBloomMaybe(const Ctx *c, uint32_t addr)
{
	uint32_t i1, i2;
	pendBloomIdx(addr, &i1, &i2);
	return ((c->pendBloom[i1 >> 5] >> (i1 & 31u)) & 1u) &&
	       ((c->pendBloom[i2 >> 5] >> (i2 & 31u)) & 1u);
}

static inline uint32_t pendBucket(uint32_t addr)
{
	return (addr * 2654435761u) >> 21; // 2048 buckets
}

static void pendBloomRebuild(Ctx *c)
{
	for(uint32_t i = 0; i < PEND_BLOOM_WORDS; i++)
		c->pendBloom[i] = 0u;
	for(uint32_t b = 0; b < PEND_BUCKETS; b++)
	{
		for(uint32_t n = c->pendHead[b]; n != 0xFFFFu; n = c->pendNodes[n].next)
			pendBloomAdd(c, c->pendNodes[n].addr);
	}
	c->pendInsSinceRebuild = 0u;
}

static void pendingRecord(Ctx *c, uint32_t target, const Regs *r)
{
	// A state with no known register constants cannot propagate anything.
	if(!regsAny(r)) return;
	// Only forward targets that are inside the image and properly aligned.
	if(target <= c->curAddr || target < c->base) return;
	const uint32_t end = c->base + c->size;
	const uint32_t need = (c->mode == SIO_SCAN_MODE_THUMB) ? 2u : 4u;
	if(target >= end || end - target < need) return;
	if(c->mode == SIO_SCAN_MODE_THUMB ? (target & 1u) : (target & 3u)) return;

	if(c->pendInsSinceRebuild >= PEND_BLOOM_REBUILD)
		pendBloomRebuild(c);

	const uint32_t b = pendBucket(target);
	// The Bloom filter has no false negatives: if the target is definitely not
	// pending there is no chain to search, only the insert below.
	if(pendBloomMaybe(c, target))
	{
		for(uint32_t n = c->pendHead[b]; n != 0xFFFFu; n = c->pendNodes[n].next)
		{
			if(c->pendNodes[n].addr == target)
			{
				// Merge possible values from all known predecessors.
				regsMerge(&c->pendNodes[n].regs, r);
				return;
			}
		}
	}

	// Drop the new state if the table is full instead of evicting an older
	// (possibly real) pending state.
	if(c->pendFreeHead == 0xFFFFu) return;
	const uint32_t slot = c->pendFreeHead;
	PendNode *const node = &c->pendNodes[slot];
	c->pendFreeHead = node->next;
	node->addr = target;
	node->regs = *r;
	node->next = c->pendHead[b];
	c->pendHead[b] = (uint16_t)slot;
	c->pendUsed++;
	pendBloomAdd(c, target);
	c->pendInsSinceRebuild++;
}

static bool pendingTake(Ctx *c, uint32_t addr, Regs *r)
{
	if(!pendBloomMaybe(c, addr)) return false;

	const uint32_t b = pendBucket(addr);
	uint32_t prev = 0xFFFFu;
	for(uint32_t n = c->pendHead[b]; n != 0xFFFFu; prev = (uint16_t)n, n = c->pendNodes[n].next)
	{
		PendNode *const node = &c->pendNodes[n];
		if(node->addr != addr) continue;
		*r = node->regs;
		if(prev == 0xFFFFu) c->pendHead[b] = node->next;
		else                c->pendNodes[prev].next = node->next;
		node->next = c->pendFreeHead;
		c->pendFreeHead = (uint16_t)n;
		c->pendUsed--;
		c->out->pendingHits++;
		return true;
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
                            const uint32_t *offsets, uint32_t noffsets,
                            bool load, uint8_t size, bool sign, bool p, bool w,
                            bool literalLoad, bool haveLiteral, uint32_t literalVal,
                            bool swp)
{
	const bool U = ((insn >> 23) & 1u) != 0;

	if(literalLoad)
	{
		if(haveLiteral) regSetOne(r, rd, literalVal, uncond);
		else regUnknown(r, rd, uncond);
		return;
	}

	uint32_t bases[REG_MAX_VALS];
	const uint32_t nbases = regGetValues(r, rn, addr + 8u, bases);

	if(noffsets == 0u || nbases == 0u)
	{
		if(load)
		{
			if(rd == 15u) { if(uncond) regsReset(r); }
			else regUnknown(r, rd, uncond);
		}
		if(rn != 15u && (w || !p)) regUnknown(r, rn, uncond);
		return;
	}

	bool siteAdded = false;
	uint32_t newBases[REG_MAX_VALS];
	uint32_t nNewBases = 0;
	for(uint32_t bi = 0; bi < nbases; bi++)
	{
		for(uint32_t oi = 0; oi < noffsets; oi++)
		{
			const uint32_t signedOff = U ? offsets[oi] : (0u - offsets[oi]);
			uint32_t eff, newBase;
			if(p)
			{
				eff = bases[bi] + signedOff;
				newBase = w ? eff : bases[bi];
			}
			else
			{
				eff = bases[bi];
				newBase = bases[bi] + signedOff;
			}

			if(!siteAdded && inSioRange(eff, size))
			{
				const uint8_t wb = (p && w) ? 1u : (!p ? 2u : 0u);
				addSite(c, addr, insn, eff, signedOff, load, size, sign, (uint8_t)cond,
				        (uint8_t)rd, (uint8_t)rn, wb, swp);
				siteAdded = true;
			}
			if(w || !p) setAdd(newBases, &nNewBases, newBase);
		}
	}

	if(load)
	{
		// Conditional loads keep the optimistic linear values: the
		// opposite-condition path is often the one reaching the next access.
		if(rd == 15u) { if(uncond) regsReset(r); }
		else regUnknown(r, rd, uncond);
	}
	if(rn != 15u && (w || !p))
	{
		if(load && rd == rn)
			regUnknown(r, rn, uncond);
		else if(nNewBases != 0u)
			regSetValues(r, rn, newBases, nNewBases, uncond);
		else
			regUnknown(r, rn, uncond);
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

	uint32_t offsets[REG_MAX_VALS];
	uint32_t noffsets = 0;
	if(I)
	{
		const uint32_t rm = insn & 0xFu;
		const uint32_t shiftImm = (insn >> 7) & 0x1Fu;
		const uint32_t shiftType = (insn >> 5) & 3u;
		uint32_t rmVals[REG_MAX_VALS];
		const uint32_t nrm = regGetValues(r, rm, addr + 8u, rmVals);
		for(uint32_t i = 0; i < nrm; i++)
		{
			uint32_t v = 0;
			if(shiftImm == 0u && shiftType == 0u) v = rmVals[i];
			else if(!shiftValue(rmVals[i], shiftType, shiftImm, &v)) continue;
			setAdd(offsets, &noffsets, v);
		}
	}
	else
	{
		offsets[0] = insn & 0xFFFu;
		noffsets = 1u;
	}

	const bool literalLoad = (L && rn == 15u && P && !W && noffsets != 0u);
	bool haveLiteral = false;
	uint32_t literalVal = 0;
	if(literalLoad)
	{
		const uint32_t base = addr + 8u;
		const uint32_t eff = base + (U ? offsets[0] : (0u - offsets[0]));
		if(B) { uint8_t b; if(rd8(c, eff, &b)) { literalVal = b; haveLiteral = true; } }
		else   { uint32_t v; if(rd32(c, eff & ~3u, &v)) { literalVal = v; haveLiteral = true; } }
	}

	armMemoryAccess(c, addr, insn, r, cond, uncond, rn, rd, offsets, noffsets,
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

	uint32_t offsets[REG_MAX_VALS];
	uint32_t noffsets = 0;
	// Bit 22 (I) == 1: immediate (immH:immL); 0: register (Rm).
	if(I)
	{
		offsets[0] = ((insn >> 4) & 0xF0u) | (insn & 0xFu);
		noffsets = 1u;
	}
	else
	{
		noffsets = regGetValues(r, insn & 0xFu, addr + 8u, offsets);
	}

	uint8_t size;
	bool sign;
	if(op == 1u) { size = 2; sign = false; }
	else if(op == 2u) { size = 1; sign = true; }
	else { size = 2; sign = true; }

	armMemoryAccess(c, addr, insn, r, cond, uncond, rn, rd, offsets, noffsets,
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
		uint32_t bases[REG_MAX_VALS];
		const uint32_t nbases = regGetValues(r, rn, addr + 8u, bases);
		if(nbases == 0u || (L && (rlist & (1u << rn))))
		{
			regUnknown(r, rn, uncond);
		}
		else
		{
			uint32_t newBases[REG_MAX_VALS];
			uint32_t nNewBases = 0;
			uint32_t delta = 4u * count;
			if(!U) delta = 0u - delta;
			for(uint32_t i = 0; i < nbases; i++)
				setAdd(newBases, &nNewBases, bases[i] + delta);
			if(rn != 15u) regSetValues(r, rn, newBases, nNewBases, uncond);
		}
	}
	if(L && uncond)
	{
		for(uint32_t reg = 0; reg < REG_COUNT; reg++)
			if(rlist & (1u << reg)) r->n[reg] = 0;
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

	// Operand 2 values.
	uint32_t op2[REG_MAX_VALS];
	uint32_t nop2 = 0;
	if(I)
	{
		op2[0] = armExpandImm(insn & 0xFFFu);
		nop2 = 1u;
	}
	else
	{
		const uint32_t rm = insn & 0xFu;
		const uint32_t shiftImm = (insn >> 7) & 0x1Fu;
		const uint32_t shiftType = (insn >> 5) & 3u;
		uint32_t rmVals[REG_MAX_VALS];
		const uint32_t nrm = regGetValues(r, rm, addr + 8u, rmVals);
		for(uint32_t i = 0; i < nrm; i++)
		{
			uint32_t v = 0;
			if(shiftImm == 0u && shiftType == 0u) v = rmVals[i];
			else if(!shiftValue(rmVals[i], shiftType, shiftImm, &v)) continue;
			setAdd(op2, &nop2, v);
		}
	}

	uint32_t results[REG_MAX_VALS];
	uint32_t nresults = 0;
	if(nop2 != 0u)
	{
		if(opcode == 13u) // MOV
		{
			for(uint32_t i = 0; i < nop2; i++) setAdd(results, &nresults, op2[i]);
		}
		else if(opcode == 15u) // MVN
		{
			for(uint32_t i = 0; i < nop2; i++) setAdd(results, &nresults, ~op2[i]);
		}
		else
		{
			uint32_t rnVals[REG_MAX_VALS];
			const uint32_t nrn = regGetValues(r, rn, addr + 8u, rnVals);
			for(uint32_t a = 0; a < nrn; a++)
			{
				for(uint32_t b = 0; b < nop2; b++)
				{
					uint32_t res = 0;
					bool ok = true;
					switch(opcode)
					{
						case 0u:  res = rnVals[a] & op2[b]; break; // AND
						case 1u:  res = rnVals[a] ^ op2[b]; break; // EOR
						case 2u:  res = rnVals[a] - op2[b]; break; // SUB
						case 3u:  res = op2[b] - rnVals[a]; break; // RSB
						case 4u:  res = rnVals[a] + op2[b]; break; // ADD
						case 12u: res = rnVals[a] | op2[b]; break; // ORR
						case 14u: res = rnVals[a] & ~op2[b]; break; // BIC
						default:  ok = false; break;
					}
					if(ok) setAdd(results, &nresults, res);
				}
			}
		}
	}

	if(rd == 15u)
	{
		if(uncond && S && nresults == 0u) regsReset(r);
		else if(uncond && (opcode == 13u || opcode == 15u)) regsReset(r);
		return;
	}
	// Optimistic: conditional operations merge their possible results
	// instead of overwriting or clearing the register.
	regSetValues(r, rd, results, nresults, uncond);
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
		regUnknown(r, (insn >> 16) & 0xFu, uncond);
		return;
	}
	if((insn & 0x0F8000F0u) == 0x00800090u)
	{
		regUnknown(r, (insn >> 16) & 0xFu, uncond);
		regUnknown(r, (insn >> 12) & 0xFu, uncond);
		return;
	}

	// SWP / SWPB.
	if((insn & 0x0FB00FF0u) == 0x01000090u)
	{
		const uint32_t rn = (insn >> 16) & 0xFu;
		const uint32_t rd = (insn >> 12) & 0xFu;
		const bool load = ((insn >> 20) & 1u) != 0;
		static const uint32_t zero = 0u;
		armMemoryAccess(c, addr, insn, r, cond, uncond, rn, rd, &zero, 1u,
		                load, 4u, false, true, false, false, false, 0u, true);
		regUnknown(r, rd, uncond);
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
// Thumb instructions are unconditional: a computed set replaces the register;
// an empty/unknown result clears it.
static inline void tSet(Regs *r, uint32_t rd, const uint32_t *vals, uint32_t nvals)
{
	if(rd < REG_COUNT) regSetValues(r, rd, vals, nvals, true);
}

static inline void tClear(Regs *r, uint32_t rd)
{
	if(rd < REG_COUNT) r->n[rd] = 0;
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
			uint32_t rsVals[REG_MAX_VALS], op2Vals[REG_MAX_VALS], res[REG_MAX_VALS];
			const uint32_t nrs = regGetValues(r, rs, 0, rsVals);
			uint32_t nop2;
			if(I) { op2Vals[0] = rnImm; nop2 = 1u; }
			else nop2 = regGetValues(r, rnImm, 0, op2Vals);
			uint32_t nres = 0;
			for(uint32_t a = 0; a < nrs; a++)
				for(uint32_t b = 0; b < nop2; b++)
					setAdd(res, &nres, sub ? (rsVals[a] - op2Vals[b]) : (rsVals[a] + op2Vals[b]));
			tSet(r, rd, res, nres);
			return;
		}
		const uint32_t op = (hw >> 11) & 3u;
		const uint32_t amount = (hw >> 6) & 0x1Fu;
		const uint32_t rs = (hw >> 3) & 7u;
		const uint32_t rd = hw & 7u;
		uint32_t rsVals[REG_MAX_VALS], res[REG_MAX_VALS];
		const uint32_t nrs = regGetValues(r, rs, 0, rsVals);
		uint32_t nres = 0;
		for(uint32_t i = 0; i < nrs; i++)
		{
			uint32_t v = 0;
			if(shiftValue(rsVals[i], op, amount, &v)) setAdd(res, &nres, v);
		}
		tSet(r, rd, res, nres);
		return;
	}

	// Format 3: mov/cmp/add/sub immediate.
	if((hw & 0xE000u) == 0x2000u)
	{
		const uint32_t op = (hw >> 11) & 3u;
		const uint32_t rd = (hw >> 8) & 7u;
		const uint32_t imm = hw & 0xFFu;
		if(op == 0u)
		{
			const uint32_t v = imm;
			tSet(r, rd, &v, 1u);
		}
		else if(op == 2u || op == 3u)
		{
			uint32_t oldVals[REG_MAX_VALS], res[REG_MAX_VALS];
			const uint32_t nold = regGetValues(r, rd, 0, oldVals);
			uint32_t nres = 0;
			for(uint32_t i = 0; i < nold; i++)
				setAdd(res, &nres, op == 2u ? (oldVals[i] + imm) : (oldVals[i] - imm));
			tSet(r, rd, res, nres);
		}
		return;
	}

	// Format 4: ALU operations.
	if((hw & 0xFC00u) == 0x4000u)
	{
		const uint32_t op = (hw >> 6) & 0xFu;
		const uint32_t rs = (hw >> 3) & 7u;
		const uint32_t rd = hw & 7u;
		if(op == 8u || op == 10u || op == 11u) return; // TST/CMP/CMN
		uint32_t aVals[REG_MAX_VALS], bVals[REG_MAX_VALS], res[REG_MAX_VALS];
		const uint32_t na = regGetValues(r, rd, 0, aVals);
		const uint32_t nb = regGetValues(r, rs, 0, bVals);
		uint32_t nres = 0;
		if(op == 0u || op == 1u || op == 12u || op == 13u || op == 14u)
		{
			for(uint32_t i = 0; i < na; i++)
			{
				for(uint32_t j = 0; j < nb; j++)
				{
					uint32_t v = 0;
					if(op == 0u) v = aVals[i] & bVals[j];
					else if(op == 1u) v = aVals[i] ^ bVals[j];
					else if(op == 12u) v = aVals[i] | bVals[j];
					else if(op == 13u) v = aVals[i] * bVals[j];
					else v = aVals[i] & ~bVals[j];
					setAdd(res, &nres, v);
				}
			}
		}
		else if(op >= 2u && op <= 7u)
		{
			uint32_t st = 0;
			if(op == 2u) st = 0; else if(op == 3u) st = 1; else if(op == 4u) st = 2; else st = 3;
			for(uint32_t i = 0; i < na; i++)
			{
				for(uint32_t j = 0; j < nb; j++)
				{
					uint32_t v = 0;
					if(shiftValue(aVals[i], st, bVals[j] & 0xFFu, &v)) setAdd(res, &nres, v);
				}
			}
		}
		else if(op == 9u) // NEG Rd, Rs
		{
			for(uint32_t j = 0; j < nb; j++) setAdd(res, &nres, 0u - bVals[j]);
		}
		else if(op == 15u) // MVN Rd, Rs
		{
			for(uint32_t j = 0; j < nb; j++) setAdd(res, &nres, ~bVals[j]);
		}
		tSet(r, rd, res, nres);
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
			uint32_t aVals[REG_MAX_VALS], bVals[REG_MAX_VALS], res[REG_MAX_VALS];
			const uint32_t na = regGetValues(r, rd, 0, aVals);
			const uint32_t nb = regGetValues(r, rs, 0, bVals);
			uint32_t nres = 0;
			for(uint32_t i = 0; i < na; i++)
				for(uint32_t j = 0; j < nb; j++)
					setAdd(res, &nres, aVals[i] + bVals[j]);
			tSet(r, rd, res, nres);
		}
		else if(op == 2u)
		{
			if(rd == 15u) { regsReset(r); return; }
			uint32_t bVals[REG_MAX_VALS];
			const uint32_t nb = regGetValues(r, rs, 0, bVals);
			tSet(r, rd, bVals, nb);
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
		if(rd32(c, litAddr, &val)) tSet(r, rd, &val, 1u);
		else tClear(r, rd);
		return;
	}

	// Format 7/8: load/store with register offset.
	if((hw & 0xF000u) == 0x5000u)
	{
		const uint32_t op = (hw >> 9) & 7u;
		const uint32_t ro = (hw >> 6) & 7u;
		const uint32_t rb = (hw >> 3) & 7u;
		const uint32_t rd = hw & 7u;
		uint32_t baseVals[REG_MAX_VALS], offVals[REG_MAX_VALS];
		const uint32_t nb = regGetValues(r, rb, 0, baseVals);
		const uint32_t no = regGetValues(r, ro, 0, offVals);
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
		bool added = false;
		for(uint32_t i = 0; i < nb && !added; i++)
		{
			for(uint32_t j = 0; j < no; j++)
			{
				const uint32_t eff = baseVals[i] + offVals[j];
				if(inSioRange(eff, size))
				{
					addSite(c, addr, hw, eff, offVals[j], load, size, sign, 0xEu,
					        (uint8_t)rd, (uint8_t)rb, 0, false);
					added = true;
					break;
				}
			}
		}
		if(load) tClear(r, rd);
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
		uint32_t baseVals[REG_MAX_VALS];
		const uint32_t nb = regGetValues(r, rb, 0, baseVals);
		bool added = false;
		for(uint32_t i = 0; i < nb && !added; i++)
		{
			const uint32_t eff = baseVals[i] + off;
			if(inSioRange(eff, size))
			{
				addSite(c, addr, hw, eff, off, L != 0, size, false, 0xEu,
				        (uint8_t)rd, (uint8_t)rb, 0, false);
				added = true;
			}
		}
		if(L) tClear(r, rd);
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
		uint32_t baseVals[REG_MAX_VALS];
		const uint32_t nb = regGetValues(r, rb, 0, baseVals);
		bool added = false;
		for(uint32_t i = 0; i < nb && !added; i++)
		{
			const uint32_t eff = baseVals[i] + off;
			if(inSioRange(eff, 2u))
			{
				addSite(c, addr, hw, eff, off, L != 0, 2u, false, 0xEu,
				        (uint8_t)rd, (uint8_t)rb, 0, false);
				added = true;
			}
		}
		if(L) tClear(r, rd);
		return;
	}

	// Format 11: SP-relative load/store.
	if((hw & 0xF000u) == 0x9000u)
	{
		const uint32_t L = (hw >> 11) & 1u;
		const uint32_t rd = (hw >> 8) & 7u;
		if(L) tClear(r, rd);
		return;
	}

	// Format 12: load address.
	if((hw & 0xF000u) == 0xA000u)
	{
		const uint32_t sp = (hw >> 11) & 1u;
		const uint32_t rd = (hw >> 8) & 7u;
		const uint32_t imm = (hw & 0xFFu) << 2;
		if(sp) tClear(r, rd);
		else
		{
			const uint32_t v = ((addr + 4u) & ~3u) + imm;
			tSet(r, rd, &v, 1u);
		}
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
				if(rlist & (1u << reg)) tClear(r, reg);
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
				if(rlist & (1u << reg)) tClear(r, reg);
		}
		tClear(r, rb);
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
	if(list == NULL) return 0;
	if(rom == NULL || size < 4u)
	{
		list->count = 0;
		list->dropped = 0;
		list->pendingHits = 0;
		return 0;
	}

	Ctx *const c = (Ctx*)calloc(1, sizeof(Ctx));
	if(c == NULL)
	{
		list->count = 0;
		list->dropped = 0;
		list->pendingHits = 0;
		return 0;
	}
	c->rom = rom;
	c->size = size;
	c->base = base;
	c->out = list;
	list->count = 0;
	list->dropped = 0;
	list->pendingHits = 0;

	// ARM pass (word aligned). Fast path reads aligned 32-bit words directly
	// instead of four byte loads + bounds checks per instruction.
	c->mode = SIO_SCAN_MODE_ARM;
	pendingClear(c);
	Regs regs;
	regsReset(&regs);
	if(((base | (uintptr_t)rom) & 3u) == 0u && size >= 4u)
	{
		const uint32_t *const words = (const uint32_t*)(const void*)rom;
		const uint32_t nwords = size >> 2;
		for(uint32_t i = 0; i < nwords; i++)
		{
			const uint32_t addr = base + (i << 2);
			c->curAddr = addr;
			Regs pend;
			if(pendingTake(c, addr, &pend)) regsMerge(&regs, &pend);
			armStep(c, addr, words[i], &regs);
		}
	}
	else
	{
		for(uint32_t addr = base & ~3u; addr - base + 4u <= size; addr += 4u)
		{
			c->curAddr = addr;
			Regs pend;
			if(pendingTake(c, addr, &pend)) regsMerge(&regs, &pend);
			uint32_t insn;
			if(!rd32(c, addr, &insn)) continue;
			armStep(c, addr, insn, &regs);
		}
	}

	// Thumb pass (halfword aligned).
	c->mode = SIO_SCAN_MODE_THUMB;
	pendingClear(c);
	regsReset(&regs);
	if(((base | (uintptr_t)rom) & 1u) == 0u && size >= 2u)
	{
		const uint16_t *const half = (const uint16_t*)(const void*)rom;
		const uint32_t nhalf = size >> 1;
		for(uint32_t i = 0; i < nhalf; i++)
		{
			const uint32_t addr = base + (i << 1);
			c->curAddr = addr;
			Regs pend;
			if(pendingTake(c, addr, &pend)) regsMerge(&regs, &pend);
			thumbStep(c, addr, half[i], &regs);
		}
	}
	else
	{
		for(uint32_t addr = base & ~1u; addr - base + 2u <= size; addr += 2u)
		{
			c->curAddr = addr;
			Regs pend;
			if(pendingTake(c, addr, &pend)) regsMerge(&regs, &pend);
			uint16_t hw;
			if(!rd16(c, addr, &hw)) continue;
			thumbStep(c, addr, hw, &regs);
		}
	}

	const uint32_t count = list->count;
	free(c);
	return count;
}
