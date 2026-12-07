/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Clean-room Motorola 68000 / 68020 user-mode CPU interpreter.
 *
 * Runs classic 68k Macintosh CODE segments inside a bounds-checked guest
 * address space (MacVM). Line-A instructions (0xA000..0xAFFF) dispatch
 * directly to mac_trap(). All shifts and arithmetic avoid signed overflow
 * so host sanitizer builds (ASan/UBSan) run cleanly.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#ifdef __m68k__
#include <setjmp.h>
#include <signal.h>
#include <sys/time.h>
#include <ucontext.h>
#endif

#include "classic.h"

/* ---- Sign extension & bit helpers ---- */

static inline uint32_t mask_sz(int sz)
{
	return sz == 1 ? 0xFFu : sz == 2 ? 0xFFFFu : 0xFFFFFFFFu;
}

static inline uint32_t msb_sz(int sz)
{
	return sz == 1 ? 0x80u : sz == 2 ? 0x8000u : 0x80000000u;
}

static inline int32_t sext_sz(uint32_t v, int sz)
{
	if (sz == 1)
		return (int32_t)(int8_t)(v & 0xFFu);
	if (sz == 2)
		return (int32_t)(int16_t)(v & 0xFFFFu);
	return (int32_t)v;
}

static inline uint16_t fetch16(MacVM *vm)
{
	uint16_t v = vm_rd16(vm, vm->cpu.pc);

	vm->cpu.pc += 2;
	return v;
}

static inline uint32_t fetch32(MacVM *vm)
{
	uint32_t v = vm_rd32(vm, vm->cpu.pc);

	vm->cpu.pc += 4;
	return v;
}

static inline uint32_t rd_sz(const MacVM *vm, uint32_t addr, int sz)
{
	if (sz == 1)
		return vm_rd8(vm, addr);
	if (sz == 2)
		return vm_rd16(vm, addr);
	return vm_rd32(vm, addr);
}

static inline void wr_sz(MacVM *vm, uint32_t addr, int sz, uint32_t v)
{
	if (sz == 1)
		vm_wr8(vm, addr, (uint8_t)v);
	else if (sz == 2)
		vm_wr16(vm, addr, (uint16_t)v);
	else
		vm_wr32(vm, addr, v);
}

static inline void set_reg_sz(Cpu68k *c, int reg, int sz, uint32_t v)
{
	if (sz == 1)
		c->d[reg] = (c->d[reg] & 0xFFFFFF00u) | (v & 0xFFu);
	else if (sz == 2)
		c->d[reg] = (c->d[reg] & 0xFFFF0000u) | (v & 0xFFFFu);
	else
		c->d[reg] = v;
}

static inline void set_nz00(Cpu68k *c, uint32_t v, int sz)
{
	uint32_t m = v & mask_sz(sz);

	c->sr = (uint16_t)(c->sr & ~(SR_N | SR_Z | SR_V | SR_C));
	if (!m)
		c->sr |= SR_Z;
	if (m & msb_sz(sz))
		c->sr |= SR_N;
}

static inline int cond_ok(uint16_t sr, int cc)
{
	int c = !!(sr & SR_C);
	int v = !!(sr & SR_V);
	int z = !!(sr & SR_Z);
	int n = !!(sr & SR_N);

	switch (cc & 15) {
	case 0:  return 1;			/* T */
	case 1:  return 0;			/* F */
	case 2:  return !c && !z;		/* HI */
	case 3:  return c || z;			/* LS */
	case 4:  return !c;			/* CC */
	case 5:  return c;			/* CS */
	case 6:  return !z;			/* NE */
	case 7:  return z;			/* EQ */
	case 8:  return !v;			/* VC */
	case 9:  return v;			/* VS */
	case 10: return !n;			/* PL */
	case 11: return n;			/* MI */
	case 12: return n == v;			/* GE */
	case 13: return n != v;			/* LT */
	case 14: return !z && (n == v);		/* GT */
	case 15: return z || (n != v);		/* LE */
	}
	return 0;
}

/* ---- Effective Addressing ---- */

enum {
	EA_DREG,
	EA_AREG,
	EA_MEM,
	EA_IMM,
};

typedef struct {
	int kind;
	int reg;
	uint32_t addr;
	uint32_t imm;
} EA;

__attribute__((noinline))
static uint32_t eval_ext_index(MacVM *vm, uint32_t base, int base_valid)
{
	uint16_t ext = fetch16(vm);
	int xreg = (ext >> 12) & 7;
	int is_a = (ext >> 15) & 1;
	int is_l = (ext >> 11) & 1;
	int scale = (ext >> 9) & 3;
	uint32_t idx_val = is_a ? vm->cpu.a[xreg] : vm->cpu.d[xreg];
	int32_t idx = is_l ? (int32_t)idx_val : (int32_t)(int16_t)idx_val;
	uint32_t scaled = (uint32_t)idx << scale;

	if (!(ext & 0x0100u)) {
		int32_t disp = (int32_t)(int8_t)(ext & 0xFFu);

		return (base_valid ? base : 0u) + (uint32_t)disp + scaled;
	}
	/* 68020 full extension word. */
	{
		int bs = (ext >> 7) & 1;
		int is = (ext >> 6) & 1;
		int bd_sz = (ext >> 4) & 3;
		int iis = ext & 7;
		uint32_t bd = 0, od = 0, addr;

		if (bd_sz == 2)
			bd = (uint32_t)(int32_t)(int16_t)fetch16(vm);
		else if (bd_sz == 3)
			bd = fetch32(vm);
		addr = (bs || !base_valid ? 0u : base) + bd;
		if (!is && (iis == 0 || iis <= 3))
			addr += scaled;
		if (iis != 0) {
			/* Memory indirect. */
			addr = vm_rd32(vm, addr);
			if (!is && iis >= 5)
				addr += scaled;
			if ((iis & 3) == 2)
				od = (uint32_t)(int32_t)(int16_t)fetch16(vm);
			else if ((iis & 3) == 3)
				od = fetch32(vm);
			addr += od;
		}
		return addr;
	}
}

static inline EA decode_ea(MacVM *vm, int mode, int reg, int sz)
{
	EA ea = { EA_MEM, reg, 0, 0 };
	Cpu68k *c = &vm->cpu;
	uint32_t step = (sz == 1 && reg == 7) ? 2u : (uint32_t)sz;

	switch (mode) {
	case 0:
		ea.kind = EA_DREG;
		return ea;
	case 1:
		ea.kind = EA_AREG;
		return ea;
	case 2:
		ea.addr = c->a[reg];
		return ea;
	case 3:
		ea.addr = c->a[reg];
		c->a[reg] += step;
		return ea;
	case 4:
		c->a[reg] -= step;
		ea.addr = c->a[reg];
		return ea;
	case 5: {
		int16_t d = (int16_t)fetch16(vm);

		ea.addr = c->a[reg] + (uint32_t)(int32_t)d;
		return ea;
	}
	case 6:
		ea.addr = eval_ext_index(vm, c->a[reg], 1);
		return ea;
	case 7:
		switch (reg) {
		case 0:
			ea.addr = (uint32_t)(int32_t)(int16_t)fetch16(vm);
			return ea;
		case 1:
			ea.addr = fetch32(vm);
			return ea;
		case 2: {
			uint32_t base = c->pc;
			int16_t d = (int16_t)fetch16(vm);

			ea.addr = base + (uint32_t)(int32_t)d;
			return ea;
		}
		case 3: {
			uint32_t base = c->pc;

			ea.addr = eval_ext_index(vm, base, 1);
			return ea;
		}
		case 4:
			ea.kind = EA_IMM;
			if (sz == 1)
				ea.imm = fetch16(vm) & 0xFFu;
			else if (sz == 2)
				ea.imm = fetch16(vm);
			else
				ea.imm = fetch32(vm);
			return ea;
		}
		break;
	}
	return ea;
}

static inline uint32_t ea_read(const MacVM *vm, const EA *ea, int sz)
{
	switch (ea->kind) {
	case EA_DREG: return vm->cpu.d[ea->reg] & mask_sz(sz);
	case EA_AREG: return vm->cpu.a[ea->reg] & mask_sz(sz);
	case EA_IMM:  return ea->imm & mask_sz(sz);
	case EA_MEM:  return rd_sz(vm, ea->addr, sz);
	}
	return 0;
}

static inline void ea_write(MacVM *vm, const EA *ea, int sz, uint32_t v)
{
	switch (ea->kind) {
	case EA_DREG: set_reg_sz(&vm->cpu, ea->reg, sz, v); break;
	case EA_AREG: vm->cpu.a[ea->reg] = (sz == 2) ? (uint32_t)sext_sz(v, 2) : v; break;
	case EA_MEM:  wr_sz(vm, ea->addr, sz, v); break;
	case EA_IMM:  break;
	}
}

/* ---- Arithmetic & Flag Helpers ---- */

static inline uint32_t do_add(Cpu68k *c, uint32_t dst, uint32_t src, int sz,
			      int with_x, int set_x)
{
	uint32_t m = mask_sz(sz), msb = msb_sz(sz);
	uint32_t a = dst & m, b = src & m;
	uint32_t x = (with_x && (c->sr & SR_X)) ? 1u : 0u;
	uint32_t r;
	int carry, ovf;

	if (sz == 4) {
		r = a + b + x;
		carry = x ? (r <= a) : (r < a);
	} else {
		uint32_t sum = a + b + x;

		r = sum & m;
		carry = sum > m;
	}
	ovf = ((~(a ^ b) & (a ^ r)) & msb) != 0;

	c->sr = (uint16_t)(c->sr & ~(SR_N | SR_V | SR_C | (set_x ? SR_X : 0) |
				     (with_x ? 0 : SR_Z)));
	if (r)
		c->sr &= (uint16_t)~SR_Z;
	else if (!with_x)
		c->sr |= SR_Z;
	if (r & msb)
		c->sr |= SR_N;
	if (ovf)
		c->sr |= SR_V;
	if (carry) {
		c->sr |= SR_C;
		if (set_x)
			c->sr |= SR_X;
	}
	return r;
}

static inline uint32_t do_sub(Cpu68k *c, uint32_t dst, uint32_t src, int sz,
			      int with_x, int set_x)
{
	uint32_t m = mask_sz(sz), msb = msb_sz(sz);
	uint32_t a = dst & m, b = src & m;
	uint32_t x = (with_x && (c->sr & SR_X)) ? 1u : 0u;
	uint32_t r = (a - b - x) & m;
	int borrow = x ? (b >= a) : (b > a);
	int ovf = (((a ^ b) & (a ^ r)) & msb) != 0;

	c->sr = (uint16_t)(c->sr & ~(SR_N | SR_V | SR_C | (set_x ? SR_X : 0) |
				     (with_x ? 0 : SR_Z)));
	if (r)
		c->sr &= (uint16_t)~SR_Z;
	else if (!with_x)
		c->sr |= SR_Z;
	if (r & msb)
		c->sr |= SR_N;
	if (ovf)
		c->sr |= SR_V;
	if (borrow) {
		c->sr |= SR_C;
		if (set_x)
			c->sr |= SR_X;
	}
	return r;
}

static uint32_t do_shift(Cpu68k *c, uint32_t val, int sz, int kind, int left,
			 int cnt)
{
	uint32_t m = mask_sz(sz), msb = msb_sz(sz);
	uint32_t v = val & m;
	int bits = sz * 8;
	int last = 0, ovf = 0, i;

	c->sr &= (uint16_t)~(SR_N | SR_Z | SR_V | SR_C);
	if (cnt == 0) {
		if (kind == 2 && (c->sr & SR_X))
			c->sr |= SR_C;
		if (!v)
			c->sr |= SR_Z;
		if (v & msb)
			c->sr |= SR_N;
		return v;
	}
	for (i = 0; i < cnt; i++) {
		if (left) {
			int out = !!(v & msb);
			int x_in = !!(c->sr & SR_X);

			last = out;
			v = (v << 1) & m;
			if (kind == 0) {		/* ASL */
				if (out != !!(v & msb))
					ovf = 1;
			} else if (kind == 2) {		/* ROXL */
				if (x_in)
					v |= 1u;
			} else if (kind == 3) {		/* ROL */
				if (out)
					v |= 1u;
			}
			if (kind != 3) {
				if (out)
					c->sr |= SR_X;
				else
					c->sr &= (uint16_t)~SR_X;
			}
		} else {
			int out = (int)(v & 1u);
			int sign = !!(v & msb);
			int x_in = !!(c->sr & SR_X);

			last = out;
			v >>= 1;
			if (kind == 0 && sign)		/* ASR */
				v |= msb;
			else if (kind == 2 && x_in)	/* ROXR */
				v |= msb;
			else if (kind == 3 && out)	/* ROR */
				v |= msb;
			if (kind != 3) {
				if (out)
					c->sr |= SR_X;
				else
					c->sr &= (uint16_t)~SR_X;
			}
		}
	}
	(void)bits;
	if (!v)
		c->sr |= SR_Z;
	if (v & msb)
		c->sr |= SR_N;
	if (ovf)
		c->sr |= SR_V;
	if (last)
		c->sr |= SR_C;
	return v;
}

static void do_bit_op(MacVM *vm, int kind, int mode, int reg, uint32_t bitnum)
{
	int sz = (mode == 0) ? 4 : 1;
	uint32_t mask = 1u << (bitnum & (mode == 0 ? 31u : 7u));
	EA ea = decode_ea(vm, mode, reg, sz);
	uint32_t v = ea_read(vm, &ea, sz);

	if (v & mask)
		vm->cpu.sr &= (uint16_t)~SR_Z;
	else
		vm->cpu.sr |= SR_Z;
	if (kind == 1)
		ea_write(vm, &ea, sz, v ^ mask);
	else if (kind == 2)
		ea_write(vm, &ea, sz, v & ~mask);
	else if (kind == 3)
		ea_write(vm, &ea, sz, v | mask);
}

static uint8_t bcd_add(Cpu68k *c, uint8_t dst, uint8_t src)
{
	int x = (c->sr & SR_X) ? 1 : 0;
	int lo = (dst & 0x0F) + (src & 0x0F) + x;
	int hi = (dst >> 4) + (src >> 4);
	int carry = 0;

	if (lo > 9) {
		lo -= 10;
		hi++;
	}
	if (hi > 9) {
		hi -= 10;
		carry = 1;
	}
	uint8_t r = (uint8_t)((hi << 4) | (lo & 0x0F));

	c->sr &= (uint16_t)~(SR_C | SR_X);
	if (carry)
		c->sr |= SR_C | SR_X;
	if (r)
		c->sr &= (uint16_t)~SR_Z;
	return r;
}

static uint8_t bcd_sub(Cpu68k *c, uint8_t dst, uint8_t src)
{
	int x = (c->sr & SR_X) ? 1 : 0;
	int lo = (dst & 0x0F) - (src & 0x0F) - x;
	int hi = (dst >> 4) - (src >> 4);
	int borrow = 0;

	if (lo < 0) {
		lo += 10;
		hi--;
	}
	if (hi < 0) {
		hi += 10;
		borrow = 1;
	}
	uint8_t r = (uint8_t)((hi << 4) | (lo & 0x0F));

	c->sr &= (uint16_t)~(SR_C | SR_X);
	if (borrow)
		c->sr |= SR_C | SR_X;
	if (r)
		c->sr &= (uint16_t)~SR_Z;
	return r;
}

static void fault(MacVM *vm, uint32_t pc, uint16_t op, const char *why)
{
	snprintf(vm->cpu.fault, sizeof(vm->cpu.fault),
		 "%s at 0x%06X (op 0x%04X)", why, pc, op);
	vm->cpu.halted = 1;
	vm->cpu.exit_code = 1;
}

/* ---- Instruction Groups ---- */

static void exec_group0(MacVM *vm, uint16_t op, uint32_t opc_pc)
{
	Cpu68k *c = &vm->cpu;
	int mode = (op >> 3) & 7;
	int reg = op & 7;
	int sub = (op >> 8) & 15;

	/* MOVEP */
	if ((op & 0x0138u) == 0x0108u) {
		int dreg = (op >> 9) & 7;
		int opmode = (op >> 6) & 7;
		int16_t disp = (int16_t)fetch16(vm);
		uint32_t addr = c->a[reg] + (uint32_t)(int32_t)disp;

		if (opmode == 4) {		/* word mem -> reg */
			uint16_t v = ((uint16_t)vm_rd8(vm, addr) << 8) |
				     vm_rd8(vm, addr + 2);
			set_reg_sz(c, dreg, 2, v);
		} else if (opmode == 5) {	/* long mem -> reg */
			uint32_t v = ((uint32_t)vm_rd8(vm, addr) << 24) |
				     ((uint32_t)vm_rd8(vm, addr + 2) << 16) |
				     ((uint32_t)vm_rd8(vm, addr + 4) << 8) |
				     vm_rd8(vm, addr + 6);
			c->d[dreg] = v;
		} else if (opmode == 6) {	/* word reg -> mem */
			vm_wr8(vm, addr, (uint8_t)(c->d[dreg] >> 8));
			vm_wr8(vm, addr + 2, (uint8_t)c->d[dreg]);
		} else if (opmode == 7) {	/* long reg -> mem */
			vm_wr8(vm, addr, (uint8_t)(c->d[dreg] >> 24));
			vm_wr8(vm, addr + 2, (uint8_t)(c->d[dreg] >> 16));
			vm_wr8(vm, addr + 4, (uint8_t)(c->d[dreg] >> 8));
			vm_wr8(vm, addr + 6, (uint8_t)c->d[dreg]);
		}
		return;
	}
	/* Dynamic bit ops: BTST/BCHG/BCLR/BSET Dn, <ea> */
	if (op & 0x0100u) {
		int dreg = (op >> 9) & 7;
		int kind = (op >> 6) & 3;

		do_bit_op(vm, kind, mode, reg, c->d[dreg]);
		return;
	}
	/* Static bit ops: BTST/BCHG/BCLR/BSET #imm, <ea> */
	if (sub == 8) {
		int kind = (op >> 6) & 3;
		uint16_t bitnum = fetch16(vm);

		do_bit_op(vm, kind, mode, reg, bitnum);
		return;
	}
	/* Immediate ops to CCR / SR */
	if ((op & 0xFFu) == 0x3Cu || (op & 0xFFu) == 0x7Cu) {
		uint16_t imm = fetch16(vm);
		uint16_t m = (op & 0x40u) ? 0xFFFFu : SR_CCR_MASK;

		if (sub == 0)		/* ORI */
			c->sr |= (uint16_t)(imm & m);
		else if (sub == 2)	/* ANDI */
			c->sr &= (uint16_t)((imm & m) | ~m);
		else if (sub == 10)	/* EORI */
			c->sr ^= (uint16_t)(imm & m);
		return;
	}
	/* ORI, ANDI, SUBI, ADDI, EORI, CMPI */
	{
		static const int sz_tab[4] = { 1, 2, 4, 0 };
		int sz = sz_tab[(op >> 6) & 3];
		uint32_t imm;
		EA ea;
		uint32_t v, r;

		if (!sz) {
			fault(vm, opc_pc, op, "illegal group 0 op");
			return;
		}
		imm = (sz == 4) ? fetch32(vm) : (fetch16(vm) & mask_sz(sz));
		ea = decode_ea(vm, mode, reg, sz);
		v = ea_read(vm, &ea, sz);
		switch (sub) {
		case 0: /* ORI */
			r = (v | imm) & mask_sz(sz);
			set_nz00(c, r, sz);
			ea_write(vm, &ea, sz, r);
			return;
		case 2: /* ANDI */
			r = (v & imm) & mask_sz(sz);
			set_nz00(c, r, sz);
			ea_write(vm, &ea, sz, r);
			return;
		case 4: /* SUBI */
			r = do_sub(c, v, imm, sz, 0, 1);
			ea_write(vm, &ea, sz, r);
			return;
		case 6: /* ADDI */
			r = do_add(c, v, imm, sz, 0, 1);
			ea_write(vm, &ea, sz, r);
			return;
		case 10: /* EORI */
			r = (v ^ imm) & mask_sz(sz);
			set_nz00(c, r, sz);
			ea_write(vm, &ea, sz, r);
			return;
		case 12: /* CMPI */
			do_sub(c, v, imm, sz, 0, 0);
			return;
		}
	}
	fault(vm, opc_pc, op, "unimplemented group 0 op");
}

static inline void exec_move(MacVM *vm, uint16_t op, int sz)
{
	int smode = (op >> 3) & 7, sreg = op & 7;
	int dmode = (op >> 6) & 7, dreg = (op >> 9) & 7;
	EA sea = decode_ea(vm, smode, sreg, sz);
	uint32_t v = ea_read(vm, &sea, sz);
	EA dea = decode_ea(vm, dmode, dreg, sz);

	ea_write(vm, &dea, sz, v);
	if (dmode != 1)		/* MOVEA does not change CCR */
		set_nz00(&vm->cpu, v, sz);
}

static void exec_group4(MacVM *vm, uint16_t op, uint32_t opc_pc)
{
	Cpu68k *c = &vm->cpu;
	int mode = (op >> 3) & 7;
	int reg = op & 7;

	/* LEA <ea>, An */
	if ((op & 0x01C0u) == 0x01C0u) {
		EA ea = decode_ea(vm, mode, reg, 4);

		c->a[(op >> 9) & 7] = ea.addr;
		return;
	}
	/* CHK.W <ea>, Dn */
	if ((op & 0x01C0u) == 0x0180u) {
		EA ea = decode_ea(vm, mode, reg, 2);

		(void)ea_read(vm, &ea, 2);
		return;
	}
	/* 68020 MULU.L / MULS.L (0x4C00..0x4C3F) */
	if ((op & 0xFFC0u) == 0x4C00u) {
		uint16_t ext = fetch16(vm);
		EA ea = decode_ea(vm, mode, reg, 4);
		uint32_t src = ea_read(vm, &ea, 4);
		int dl = (ext >> 12) & 7;
		int dh = ext & 7;
		int is_signed = !!(ext & 0x0800u);
		int is_64 = !!(ext & 0x0400u);

		c->sr &= (uint16_t)~(SR_N | SR_Z | SR_V | SR_C);
		if (is_signed) {
			int64_t r = (int64_t)(int32_t)c->d[dl] *
				    (int64_t)(int32_t)src;
			c->d[dl] = (uint32_t)(uint64_t)r;
			if (is_64) {
				c->d[dh] = (uint32_t)((uint64_t)r >> 32);
				if (r < 0) c->sr |= SR_N;
				if (r == 0) c->sr |= SR_Z;
			} else {
				if ((int32_t)c->d[dl] < 0) c->sr |= SR_N;
				if (c->d[dl] == 0) c->sr |= SR_Z;
				if (r < -2147483648LL || r > 2147483647LL)
					c->sr |= SR_V;
			}
		} else {
			uint64_t r = (uint64_t)c->d[dl] * (uint64_t)src;

			c->d[dl] = (uint32_t)r;
			if (is_64) {
				c->d[dh] = (uint32_t)(r >> 32);
				if (r & (1ULL << 63)) c->sr |= SR_N;
				if (r == 0) c->sr |= SR_Z;
			} else {
				if (c->d[dl] & 0x80000000u) c->sr |= SR_N;
				if (c->d[dl] == 0) c->sr |= SR_Z;
				if (r > 0xFFFFFFFFULL) c->sr |= SR_V;
			}
		}
		return;
	}
	/* 68020 DIVU.L / DIVS.L (0x4C40..0x4C7F) */
	if ((op & 0xFFC0u) == 0x4C40u) {
		uint16_t ext = fetch16(vm);
		EA ea = decode_ea(vm, mode, reg, 4);
		uint32_t src = ea_read(vm, &ea, 4);
		int dq = (ext >> 12) & 7;
		int dr = ext & 7;
		int is_signed = !!(ext & 0x0800u);
		int is_64 = !!(ext & 0x0400u);

		if (src == 0) {
			fault(vm, opc_pc, op, "divide by zero");
			return;
		}
		c->sr &= (uint16_t)~(SR_N | SR_Z | SR_V | SR_C);
		if (is_signed) {
			int64_t num = is_64
				      ? (int64_t)(((uint64_t)c->d[dr] << 32) | c->d[dq])
				      : (int64_t)(int32_t)c->d[dq];
			int64_t den = (int64_t)(int32_t)src;
			int64_t q, rem;

			if (num == (-9223372036854775807LL - 1) && den == -1) {
				c->sr |= SR_V;
				return;
			}
			q = num / den;
			rem = num % den;
			if (q < -2147483648LL || q > 2147483647LL) {
				c->sr |= SR_V;
				return;
			}
			c->d[dr] = (uint32_t)(int32_t)rem;
			c->d[dq] = (uint32_t)(int32_t)q;
			set_nz00(c, c->d[dq], 4);
		} else {
			uint64_t num = is_64
				       ? (((uint64_t)c->d[dr] << 32) | c->d[dq])
				       : (uint64_t)c->d[dq];
			uint64_t q = num / src, rem = num % src;

			if (q > 0xFFFFFFFFULL) {
				c->sr |= SR_V;
				return;
			}
			c->d[dr] = (uint32_t)rem;
			c->d[dq] = (uint32_t)q;
			set_nz00(c, c->d[dq], 4);
		}
		return;
	}
	/* Fixed-pattern control/misc instructions. */
	if (op == 0x4E71u || op == 0x4E70u)		/* NOP / RESET */
		return;
	if (op == 0x4E75u) {				/* RTS */
		c->pc = vm_pop32(vm);
		return;
	}
	if (op == 0x4E77u) {				/* RTR */
		uint16_t ccr = vm_pop16(vm);

		c->sr = (uint16_t)((c->sr & ~SR_CCR_MASK) | (ccr & SR_CCR_MASK));
		c->pc = vm_pop32(vm);
		return;
	}
	if (op == 0x4E73u) {				/* RTE */
		c->sr = vm_pop16(vm);
		c->pc = vm_pop32(vm);
		return;
	}
	if ((op & 0xFFF8u) == 0x4E50u) {		/* LINK.W An, #disp */
		int16_t disp = (int16_t)fetch16(vm);

		vm_push32(vm, c->a[reg]);
		c->a[reg] = c->a[7];
		c->a[7] += (uint32_t)(int32_t)disp;
		return;
	}
	if ((op & 0xFFF8u) == 0x4808u) {		/* LINK.L An, #disp */
		int32_t disp = (int32_t)fetch32(vm);

		vm_push32(vm, c->a[reg]);
		c->a[reg] = c->a[7];
		c->a[7] += (uint32_t)disp;
		return;
	}
	if ((op & 0xFFF8u) == 0x4E58u) {		/* UNLK An */
		c->a[7] = c->a[reg];
		c->a[reg] = vm_pop32(vm);
		return;
	}
	if ((op & 0xFFF8u) == 0x4840u) {		/* SWAP Dn */
		c->d[reg] = (c->d[reg] >> 16) | (c->d[reg] << 16);
		set_nz00(c, c->d[reg], 4);
		return;
	}
	if ((op & 0xFFF8u) == 0x4880u) {		/* EXT.W Dn */
		uint32_t v = (uint32_t)(int32_t)(int8_t)c->d[reg];

		set_reg_sz(c, reg, 2, v);
		set_nz00(c, v, 2);
		return;
	}
	if ((op & 0xFFF8u) == 0x48C0u) {		/* EXT.L Dn */
		c->d[reg] = (uint32_t)(int32_t)(int16_t)c->d[reg];
		set_nz00(c, c->d[reg], 4);
		return;
	}
	if ((op & 0xFFF8u) == 0x49C0u) {		/* EXTB.L Dn (68020) */
		c->d[reg] = (uint32_t)(int32_t)(int8_t)c->d[reg];
		set_nz00(c, c->d[reg], 4);
		return;
	}
	if ((op & 0xFFC0u) == 0x4840u) {		/* PEA <ea> */
		EA ea = decode_ea(vm, mode, reg, 4);

		vm_push32(vm, ea.addr);
		return;
	}
	if ((op & 0xFFC0u) == 0x4E80u) {		/* JSR <ea> */
		EA ea = decode_ea(vm, mode, reg, 4);

		vm_push32(vm, c->pc);
		c->pc = ea.addr;
		return;
	}
	if ((op & 0xFFC0u) == 0x4EC0u) {		/* JMP <ea> */
		EA ea = decode_ea(vm, mode, reg, 4);

		c->pc = ea.addr;
		return;
	}
	if ((op & 0xFFF0u) == 0x4E40u) {		/* TRAP #n */
		return;
	}
	/* MOVEM */
	if ((op & 0xFB80u) == 0x4880u && mode >= 2) {
		int to_reg = !!(op & 0x0400u);
		int sz = (op & 0x0040u) ? 4 : 2;
		uint16_t mask = fetch16(vm);
		int i;

		if (!to_reg && mode == 4) {		/* reg -> -(An) */
			uint32_t addr = c->a[reg];

			for (i = 0; i < 16; i++) {
				if (!(mask & (1u << i)))
					continue;
				addr -= (uint32_t)sz;
				if (i < 8)
					wr_sz(vm, addr, sz, c->a[7 - i]);
				else
					wr_sz(vm, addr, sz, c->d[15 - i]);
			}
			c->a[reg] = addr;
			return;
		}
		if (to_reg && mode == 3) {		/* (An)+ -> reg */
			uint32_t addr = c->a[reg];

			for (i = 0; i < 16; i++) {
				uint32_t v;

				if (!(mask & (1u << i)))
					continue;
				v = rd_sz(vm, addr, sz);
				addr += (uint32_t)sz;
				if (sz == 2)
					v = (uint32_t)sext_sz(v, 2);
				if (i < 8)
					c->d[i] = v;
				else
					c->a[i - 8] = v;
			}
			c->a[reg] = addr;
			return;
		}
		{
			EA ea = decode_ea(vm, mode, reg, sz);
			uint32_t addr = ea.addr;

			for (i = 0; i < 16; i++) {
				if (!(mask & (1u << i)))
					continue;
				if (to_reg) {
					uint32_t v = rd_sz(vm, addr, sz);

					if (sz == 2)
						v = (uint32_t)sext_sz(v, 2);
					if (i < 8)
						c->d[i] = v;
					else
						c->a[i - 8] = v;
				} else {
					uint32_t v = i < 8 ? c->d[i] : c->a[i - 8];

					wr_sz(vm, addr, sz, v);
				}
				addr += (uint32_t)sz;
			}
		}
		return;
	}
	/* MOVE from SR / CCR, MOVE to CCR / SR */
	if ((op & 0xFFC0u) == 0x40C0u) {		/* MOVE SR, <ea> */
		EA ea = decode_ea(vm, mode, reg, 2);

		ea_write(vm, &ea, 2, c->sr);
		return;
	}
	if ((op & 0xFFC0u) == 0x42C0u) {		/* MOVE CCR, <ea> */
		EA ea = decode_ea(vm, mode, reg, 2);

		ea_write(vm, &ea, 2, c->sr & SR_CCR_MASK);
		return;
	}
	if ((op & 0xFFC0u) == 0x44C0u) {		/* MOVE <ea>, CCR */
		EA ea = decode_ea(vm, mode, reg, 2);

		c->sr = (uint16_t)((c->sr & ~SR_CCR_MASK) |
				   (ea_read(vm, &ea, 2) & SR_CCR_MASK));
		return;
	}
	if ((op & 0xFFC0u) == 0x46C0u) {		/* MOVE <ea>, SR */
		EA ea = decode_ea(vm, mode, reg, 2);

		c->sr = (uint16_t)ea_read(vm, &ea, 2);
		return;
	}
	/* NBCD */
	if ((op & 0xFFC0u) == 0x4800u) {
		EA ea = decode_ea(vm, mode, reg, 1);
		uint8_t r = bcd_sub(c, 0, (uint8_t)ea_read(vm, &ea, 1));

		ea_write(vm, &ea, 1, r);
		return;
	}
	/* TAS */
	if ((op & 0xFFC0u) == 0x4AC0u) {
		EA ea = decode_ea(vm, mode, reg, 1);
		uint32_t v = ea_read(vm, &ea, 1);

		set_nz00(c, v, 1);
		ea_write(vm, &ea, 1, v | 0x80u);
		return;
	}
	/* NEGX, CLR, NEG, NOT, TST */
	{
		static const int sz_tab[4] = { 1, 2, 4, 0 };
		int sz = sz_tab[(op >> 6) & 3];
		int hi = (op >> 8) & 15;
		EA ea;
		uint32_t v, r;

		if (sz) {
			ea = decode_ea(vm, mode, reg, sz);
			switch (hi) {
			case 0: /* NEGX */
				v = ea_read(vm, &ea, sz);
				r = do_sub(c, 0, v, sz, 1, 1);
				ea_write(vm, &ea, sz, r);
				return;
			case 2: /* CLR */
				ea_write(vm, &ea, sz, 0);
				set_nz00(c, 0, sz);
				return;
			case 4: /* NEG */
				v = ea_read(vm, &ea, sz);
				r = do_sub(c, 0, v, sz, 0, 1);
				ea_write(vm, &ea, sz, r);
				return;
			case 6: /* NOT */
				v = (~ea_read(vm, &ea, sz)) & mask_sz(sz);
				set_nz00(c, v, sz);
				ea_write(vm, &ea, sz, v);
				return;
			case 10: /* TST */
				v = ea_read(vm, &ea, sz);
				set_nz00(c, v, sz);
				return;
			}
		}
	}
	fault(vm, opc_pc, op, "unimplemented group 4 op");
}

static void exec_group5(MacVM *vm, uint16_t op)
{
	Cpu68k *c = &vm->cpu;
	int mode = (op >> 3) & 7, reg = op & 7;

	/* DBcc */
	if ((op & 0x00F8u) == 0x00C8u) {
		int cc = (op >> 8) & 15;
		uint32_t base = c->pc;
		int16_t disp = (int16_t)fetch16(vm);

		if (!cond_ok(c->sr, cc)) {
			uint16_t cnt = (uint16_t)((c->d[reg] & 0xFFFFu) - 1u);

			set_reg_sz(c, reg, 2, cnt);
			if (cnt != 0xFFFFu)
				c->pc = base + (uint32_t)(int32_t)disp;
		}
		return;
	}
	/* Scc */
	if ((op & 0x00C0u) == 0x00C0u) {
		int cc = (op >> 8) & 15;
		EA ea = decode_ea(vm, mode, reg, 1);

		ea_write(vm, &ea, 1, cond_ok(c->sr, cc) ? 0xFFu : 0x00u);
		return;
	}
	/* ADDQ / SUBQ */
	{
		static const int sz_tab[4] = { 1, 2, 4, 0 };
		int sz = sz_tab[(op >> 6) & 3];
		uint32_t data = (op >> 9) & 7;
		int is_sub = !!(op & 0x0100u);
		EA ea;

		if (!data)
			data = 8;
		if (mode == 1) {
			/* ADDQ/SUBQ to An: always 32-bit, no CCR change. */
			if (is_sub)
				c->a[reg] -= data;
			else
				c->a[reg] += data;
			return;
		}
		ea = decode_ea(vm, mode, reg, sz);
		{
			uint32_t v = ea_read(vm, &ea, sz);
			uint32_t r = is_sub ? do_sub(c, v, data, sz, 0, 1)
					    : do_add(c, v, data, sz, 0, 1);
			ea_write(vm, &ea, sz, r);
		}
	}
}

static void exec_group6(MacVM *vm, uint16_t op)
{
	Cpu68k *c = &vm->cpu;
	int cc = (op >> 8) & 15;
	uint32_t base = c->pc;
	int32_t disp = (int32_t)(int8_t)(op & 0xFFu);

	if (disp == 0)
		disp = (int32_t)(int16_t)fetch16(vm);
	else if (disp == -1)
		disp = (int32_t)fetch32(vm);	/* 68020 long branch */
	if (cc == 0) {				/* BRA */
		c->pc = base + (uint32_t)disp;
	} else if (cc == 1) {			/* BSR */
		vm_push32(vm, c->pc);
		c->pc = base + (uint32_t)disp;
	} else if (cond_ok(c->sr, cc)) {	/* Bcc */
		c->pc = base + (uint32_t)disp;
	}
}

static void exec_group8_or_C(MacVM *vm, uint16_t op, uint32_t opc_pc, int is_and)
{
	Cpu68k *c = &vm->cpu;
	int dreg = (op >> 9) & 7;
	int opmode = (op >> 6) & 7;
	int mode = (op >> 3) & 7, reg = op & 7;

	/* DIVU.W / DIVS.W (group 8) or MULU.W / MULS.W (group C) */
	if (opmode == 3 || opmode == 7) {
		EA ea = decode_ea(vm, mode, reg, 2);
		uint16_t src = (uint16_t)ea_read(vm, &ea, 2);

		if (is_and) {
			/* MULU / MULS */
			uint32_t r = (opmode == 7)
				     ? (uint32_t)((int32_t)(int16_t)c->d[dreg] *
						  (int32_t)(int16_t)src)
				     : ((c->d[dreg] & 0xFFFFu) * (uint32_t)src);
			c->d[dreg] = r;
			set_nz00(c, r, 4);
		} else {
			/* DIVU / DIVS */
			if (src == 0) {
				fault(vm, opc_pc, op, "divide by zero");
				return;
			}
			c->sr &= (uint16_t)~SR_C;
			if (opmode == 7) {
				int32_t num = (int32_t)c->d[dreg];
				int32_t den = (int32_t)(int16_t)src;
				int32_t q, rem;

				if (num == (-2147483647 - 1) && den == -1) {
					c->sr |= SR_V;
					return;
				}
				q = num / den;
				rem = num % den;
				if (q < -32768 || q > 32767) {
					c->sr |= SR_V;
					return;
				}
				c->d[dreg] = (((uint32_t)(uint16_t)rem) << 16) |
					     (uint16_t)q;
				set_nz00(c, (uint16_t)q, 2);
			} else {
				uint32_t num = c->d[dreg];
				uint32_t q = num / src, rem = num % src;

				if (q > 0xFFFFu) {
					c->sr |= SR_V;
					return;
				}
				c->d[dreg] = (rem << 16) | (q & 0xFFFFu);
				set_nz00(c, q, 2);
			}
		}
		return;
	}
	/* SBCD (group 8) / ABCD (group C) */
	if (opmode == 4 && (mode == 0 || mode == 1)) {
		if (mode == 0) {
			uint8_t r = is_and
				    ? bcd_add(c, (uint8_t)c->d[dreg], (uint8_t)c->d[reg])
				    : bcd_sub(c, (uint8_t)c->d[dreg], (uint8_t)c->d[reg]);
			set_reg_sz(c, dreg, 1, r);
		} else {
			c->a[reg]--;
			c->a[dreg]--;
			{
				uint8_t s = vm_rd8(vm, c->a[reg]);
				uint8_t d = vm_rd8(vm, c->a[dreg]);
				uint8_t r = is_and ? bcd_add(c, d, s) : bcd_sub(c, d, s);

				vm_wr8(vm, c->a[dreg], r);
			}
		}
		return;
	}
	/* EXG (group C) */
	if (is_and && ((op & 0x01F8u) == 0x0140u || (op & 0x01F8u) == 0x0148u ||
		       (op & 0x01F8u) == 0x0188u)) {
		uint32_t tmp;

		if ((op & 0xF8u) == 0x40u) {
			tmp = c->d[dreg]; c->d[dreg] = c->d[reg]; c->d[reg] = tmp;
		} else if ((op & 0xF8u) == 0x48u) {
			tmp = c->a[dreg]; c->a[dreg] = c->a[reg]; c->a[reg] = tmp;
		} else {
			tmp = c->d[dreg]; c->d[dreg] = c->a[reg]; c->a[reg] = tmp;
		}
		return;
	}
	/* OR / AND */
	{
		static const int sz_tab[4] = { 1, 2, 4, 0 };
		int sz = sz_tab[opmode & 3];
		int to_ea = !!(opmode & 4);
		EA ea = decode_ea(vm, mode, reg, sz);
		uint32_t a = ea_read(vm, &ea, sz);
		uint32_t b = c->d[dreg] & mask_sz(sz);
		uint32_t r = is_and ? (a & b) : (a | b);

		set_nz00(c, r, sz);
		if (to_ea)
			ea_write(vm, &ea, sz, r);
		else
			set_reg_sz(c, dreg, sz, r);
	}
}

static void exec_add_sub(MacVM *vm, uint16_t op, int is_sub)
{
	Cpu68k *c = &vm->cpu;
	int dreg = (op >> 9) & 7;
	int opmode = (op >> 6) & 7;
	int mode = (op >> 3) & 7, reg = op & 7;

	/* ADDA / SUBA */
	if (opmode == 3 || opmode == 7) {
		int sz = (opmode == 7) ? 4 : 2;
		EA ea = decode_ea(vm, mode, reg, sz);
		uint32_t v = (sz == 2) ? (uint32_t)sext_sz(ea_read(vm, &ea, 2), 2)
				       : ea_read(vm, &ea, 4);
		if (is_sub)
			c->a[dreg] -= v;
		else
			c->a[dreg] += v;
		return;
	}
	/* ADDX / SUBX */
	if ((opmode & 4) && (mode == 0 || mode == 1)) {
		static const int sz_tab[4] = { 1, 2, 4, 0 };
		int sz = sz_tab[opmode & 3];

		if (mode == 0) {
			uint32_t r = is_sub
				     ? do_sub(c, c->d[dreg], c->d[reg], sz, 1, 1)
				     : do_add(c, c->d[dreg], c->d[reg], sz, 1, 1);
			set_reg_sz(c, dreg, sz, r);
		} else {
			uint32_t step_s = (sz == 1 && reg == 7) ? 2u : (uint32_t)sz;
			uint32_t step_d = (sz == 1 && dreg == 7) ? 2u : (uint32_t)sz;
			uint32_t sv, dv, r;

			c->a[reg] -= step_s;
			c->a[dreg] -= step_d;
			sv = rd_sz(vm, c->a[reg], sz);
			dv = rd_sz(vm, c->a[dreg], sz);
			r = is_sub ? do_sub(c, dv, sv, sz, 1, 1)
				   : do_add(c, dv, sv, sz, 1, 1);
			wr_sz(vm, c->a[dreg], sz, r);
		}
		return;
	}
	/* ADD / SUB */
	{
		static const int sz_tab[4] = { 1, 2, 4, 0 };
		int sz = sz_tab[opmode & 3];
		int to_ea = !!(opmode & 4);
		EA ea = decode_ea(vm, mode, reg, sz);
		uint32_t v = ea_read(vm, &ea, sz);
		uint32_t r;

		if (to_ea) {
			r = is_sub ? do_sub(c, v, c->d[dreg], sz, 0, 1)
				   : do_add(c, v, c->d[dreg], sz, 0, 1);
			ea_write(vm, &ea, sz, r);
		} else {
			r = is_sub ? do_sub(c, c->d[dreg], v, sz, 0, 1)
				   : do_add(c, c->d[dreg], v, sz, 0, 1);
			set_reg_sz(c, dreg, sz, r);
		}
	}
}

static void exec_groupB(MacVM *vm, uint16_t op)
{
	Cpu68k *c = &vm->cpu;
	int dreg = (op >> 9) & 7;
	int opmode = (op >> 6) & 7;
	int mode = (op >> 3) & 7, reg = op & 7;

	/* CMPA */
	if (opmode == 3 || opmode == 7) {
		int sz = (opmode == 7) ? 4 : 2;
		EA ea = decode_ea(vm, mode, reg, sz);
		uint32_t v = (sz == 2) ? (uint32_t)sext_sz(ea_read(vm, &ea, 2), 2)
				       : ea_read(vm, &ea, 4);
		do_sub(c, c->a[dreg], v, 4, 0, 0);
		return;
	}
	/* CMPM (Ay)+, (Ax)+ */
	if ((opmode & 4) && mode == 1) {
		static const int sz_tab[4] = { 1, 2, 4, 0 };
		int sz = sz_tab[opmode & 3];
		uint32_t step_s = (sz == 1 && reg == 7) ? 2u : (uint32_t)sz;
		uint32_t step_d = (sz == 1 && dreg == 7) ? 2u : (uint32_t)sz;
		uint32_t sv = rd_sz(vm, c->a[reg], sz);
		uint32_t dv = rd_sz(vm, c->a[dreg], sz);

		c->a[reg] += step_s;
		c->a[dreg] += step_d;
		do_sub(c, dv, sv, sz, 0, 0);
		return;
	}
	/* CMP / EOR */
	{
		static const int sz_tab[4] = { 1, 2, 4, 0 };
		int sz = sz_tab[opmode & 3];
		EA ea = decode_ea(vm, mode, reg, sz);
		uint32_t v = ea_read(vm, &ea, sz);

		if (opmode & 4) {		/* EOR Dn, <ea> */
			uint32_t r = (v ^ c->d[dreg]) & mask_sz(sz);

			set_nz00(c, r, sz);
			ea_write(vm, &ea, sz, r);
		} else {			/* CMP <ea>, Dn */
			do_sub(c, c->d[dreg], v, sz, 0, 0);
		}
	}
}

static void exec_groupE(MacVM *vm, uint16_t op)
{
	Cpu68k *c = &vm->cpu;
	int left = !!(op & 0x0100u);

	/* Memory 1-bit word shifts */
	if ((op & 0x00C0u) == 0x00C0u) {
		int kind = (op >> 9) & 3;
		EA ea = decode_ea(vm, (op >> 3) & 7, op & 7, 2);
		uint32_t v = ea_read(vm, &ea, 2);
		uint32_t r = do_shift(c, v, 2, kind, left, 1);

		ea_write(vm, &ea, 2, r);
		return;
	}
	/* Register shifts */
	{
		static const int sz_tab[4] = { 1, 2, 4, 0 };
		int sz = sz_tab[(op >> 6) & 3];
		int kind = (op >> 3) & 3;
		int dreg = op & 7;
		int cnt;

		if (op & 0x0020u) {
			cnt = (int)(c->d[(op >> 9) & 7] & 63u);
		} else {
			cnt = (op >> 9) & 7;
			if (!cnt)
				cnt = 8;
		}
		set_reg_sz(c, dreg, sz,
			   do_shift(c, c->d[dreg], sz, kind, left, cnt));
	}
}

uint32_t cpu68k_stat[CPU68K_NSTAT];
uint32_t cpu68k_fault_pc[CPU68K_NFAULT], cpu68k_fault_n[CPU68K_NFAULT];
uint32_t cpu68k_fault_op[CPU68K_NFAULT], cpu68k_fault_a[CPU68K_NFAULT];

/* For S8_CLASSIC_STATS: which instructions it is that fault out of native
 * execution, and how often. */
static void __attribute__((unused)) cpu68k_fault_note(MacVM *vm, uint32_t pc)
{
	int i;

	for (i = 0; i < CPU68K_NFAULT; i++) {
		if (cpu68k_fault_n[i] && cpu68k_fault_pc[i] != pc)
			continue;
		if (!cpu68k_fault_n[i]) {
			cpu68k_fault_pc[i] = pc;
			cpu68k_fault_op[i] = vm_rd32(vm, pc);
			cpu68k_fault_a[i] = vm->cpu.a[(vm_rd16(vm, pc) & 7)];
		}
		cpu68k_fault_n[i]++;
		return;
	}
}

static inline void cpu68k_step_inline(MacVM *vm)
{
	Cpu68k *c = &vm->cpu;
	uint32_t opc_pc = c->pc;
	uint16_t op;

	if (__builtin_expect(opc_pc <= vm->ram_limit, 1)) {
		op = s8_be16(vm->ram + opc_pc);
		c->pc = opc_pc + 2u;
	} else if (vm->ram_size >= 2u && opc_pc <= vm->ram_size - 2u) {
		op = s8_be16(vm->ram + opc_pc);
		c->pc = opc_pc + 2u;
	} else {
		fault(vm, opc_pc, 0, "PC out of range");
		return;
	}
	vm->step_count++;
	cpu68k_stat[CPU68K_STAT_STEPS]++;

	switch (op >> 12) {
	case 0x0:
		exec_group0(vm, op, opc_pc);
		break;
	case 0x1:
		exec_move(vm, op, 1);
		break;
	case 0x2:
		exec_move(vm, op, 4);
		break;
	case 0x3:
		exec_move(vm, op, 2);
		break;
	case 0x4:
		exec_group4(vm, op, opc_pc);
		break;
	case 0x5:
		exec_group5(vm, op);
		break;
	case 0x6:
		exec_group6(vm, op);
		break;
	case 0x7: {				/* MOVEQ */
		int reg = (op >> 9) & 7;
		uint32_t v = (uint32_t)(int32_t)(int8_t)(op & 0xFFu);

		c->d[reg] = v;
		set_nz00(c, v, 4);
		break;
	}
	case 0x8:
		exec_group8_or_C(vm, op, opc_pc, 0);
		break;
	case 0x9:
		exec_add_sub(vm, op, 1);
		break;
	case 0xA:
		/* Classic Mac OS Line-A Trap! */
		mac_trap(vm, op);
		break;
	case 0xB:
		exec_groupB(vm, op);
		break;
	case 0xC:
		exec_group8_or_C(vm, op, opc_pc, 1);
		break;
	case 0xD:
		exec_add_sub(vm, op, 0);
		break;
	case 0xE:
		exec_groupE(vm, op);
		break;
	case 0xF:
		fault(vm, opc_pc, op, "unimplemented Line-F instruction");
		break;
	}
}

void cpu68k_step(MacVM *vm)
{
	if (!vm->cpu.halted)
		cpu68k_step_inline(vm);
}

#ifdef __m68k__
/*
 * Native 68020/68030/68040 direct execution engine for Linux/m68k.
 *
 * When guest RAM is mapped at virtual address 0x00000000 (vm->native_m68k),
 * guest 68k CODE segments execute directly on the host CPU at full hardware
 * speed. Line-A traps (0xA000..0xAFFF) and privileged 68000 instructions
 * (such as MOVE SR,<ea>) raise SIGILL, 24-bit/MMIO accesses raise SIGSEGV,
 * and a 60 Hz ITIMER_REAL SIGALRM preempts tight guest loops so VBL tasks,
 * Low-Memory Globals (LM_TICKS), and WindowServer events stay responsive.
 */
_Static_assert(offsetof(Cpu68k, d) == 0, "Cpu68k.d offset mismatch");
_Static_assert(offsetof(Cpu68k, a) == 32, "Cpu68k.a offset mismatch");
_Static_assert(offsetof(Cpu68k, pc) == 64, "Cpu68k.pc offset mismatch");
_Static_assert(offsetof(Cpu68k, sr) == 68, "Cpu68k.sr offset mismatch");

static uint8_t native_altstack[16384];
static int native_sigs_ready;
static volatile sig_atomic_t in_native_guest;
static volatile sig_atomic_t native_alarm_hit;
static volatile sig_atomic_t native_trap_sig;
static MacVM *volatile native_vm;
static sigjmp_buf *volatile native_jmp_cur;
static int native_depth;
static int native_timer_on;

void cpu68k_native_set_timer(int on)
{
	struct itimerval it;

	if (on == native_timer_on)
		return;
	memset(&it, 0, sizeof(it));
	if (on) {
		/* Keep a steady 10 ms (1-jiffy on CONFIG_HZ=100) interval timer
		 * running without disarm/re-arm drift; 16667 us reset per slice
		 * rounds up to 20-30 ms (~33 Hz) and starves 60.15 Hz VBLs. */
		it.it_interval.tv_sec = 0;
		it.it_interval.tv_usec = 10000;
		it.it_value.tv_sec = 0;
		it.it_value.tv_usec = 10000;
	}
	if (setitimer(ITIMER_REAL, &it, 0) == 0)
		native_timer_on = on;
}

static void __attribute__((noreturn, noinline))
m68k_enter_guest(const Cpu68k *c)
{
	__asm__ volatile(
		"moveal %0, %%a0\n\t"
		"moveal 60(%%a0), %%sp\n\t"
		"movel 64(%%a0), -(%%sp)\n\t"
		"movew 68(%%a0), %%d0\n\t"
		"andiw #0x001F, %%d0\n\t"
		"movew %%d0, -(%%sp)\n\t"
		"moveml (%%a0), %%d0-%%d7\n\t"
		"moveml 36(%%a0), %%a1-%%a6\n\t"
		"moveal 32(%%a0), %%a0\n\t"
		"rtr\n\t"
		:
		: "a"(c)
		: "memory");
	__builtin_unreachable();
}

/*
 * The way back from a callback (a VBL task, a filter procedure) without a
 * signal. Guest RAM and this program share one address space, so the word
 * a callback returns to, MAC_CALLBACK_RET, need not be an ILLEGAL for the
 * kernel to turn into SIGILL: it is a JMP to the stub below, which puts the
 * guest's registers where the signal handler would have and longjmps to
 * native_run_loop. A VBL task runs 60 times a second, and the kernel's
 * work to deliver a signal is most of what an idle one costs.
 */
Cpu68k *volatile s8_native_ret_cpu;
uint8_t s8_native_ret_stack[2048];
void s8_native_ret_stub(void);
void s8_native_ret_c(void);

__asm__(
	"	.text\n"
	"	.even\n"
	"	.globl	s8_native_ret_stub\n"
	"s8_native_ret_stub:\n"
	"	movel	%a0,-(%sp)\n"
	"	moveal	s8_native_ret_cpu,%a0\n"
	"	moveml	%d0-%d7,(%a0)\n"
	"	moveml	%a1-%a6,36(%a0)\n"
	"	movel	(%sp)+,32(%a0)\n"
	"	movel	%sp,60(%a0)\n"
	"	movew	%ccr,%d0\n"
	"	moveb	%d0,69(%a0)\n"
	"	lea	s8_native_ret_stack+2048,%sp\n"
	"	jsr	s8_native_ret_c\n"
);

void s8_native_ret_c(void)
{
	s8_native_ret_cpu->pc = MAC_CALLBACK_RET;
	s8_native_ret_cpu->sr &= (uint16_t)(0xFF00u | SR_CCR_MASK);
	native_trap_sig = 0;
	in_native_guest = 0;
	cpu68k_stat[CPU68K_STAT_RET]++;
	siglongjmp(*native_jmp_cur, 1);
}

void cpu68k_native_install_ret(MacVM *vm)
{
	uint32_t stub = (uint32_t)(uintptr_t)s8_native_ret_stub;

	vm_wr16(vm, MAC_CALLBACK_RET, 0x4EF9);		/* JMP (xxx).L */
	vm_wr32(vm, MAC_CALLBACK_RET + 2, stub);
}

static void native_sig_handler(int sig, siginfo_t *si, void *uctx)
{
	ucontext_t *uc = (ucontext_t *)uctx;
	uint32_t pc = (uint32_t)uc->uc_mcontext.gregs[R_PC];
	MacVM *vm = native_vm;

	(void)si;
	if (!in_native_guest || !vm || !native_jmp_cur) {
		if (sig == SIGALRM) {
			native_alarm_hit = 1;
			return;
		}
		signal(sig, SIG_DFL);
		raise(sig);
		return;
	}
	if (pc >= vm->ram_size) {
		if (sig == SIGALRM) {
			/* Timer fired in host entry stub before rtr. */
			native_alarm_hit = 1;
			return;
		}
		if (pc >= 0x80000000u) {
			/* Genuine host crash inside m68k_enter_guest. */
			signal(sig, SIG_DFL);
			raise(sig);
			return;
		}
	}
	{
		Cpu68k *c = &vm->cpu;
		int i;

		for (i = 0; i < 8; i++) {
			c->d[i] = (uint32_t)uc->uc_mcontext.gregs[R_D0 + i];
			c->a[i] = (uint32_t)uc->uc_mcontext.gregs[R_A0 + i];
		}
		c->pc = pc;
		/* The condition codes are the processor's; the rest of SR,
		 * the interrupt mask above all, is the guest's own idea,
		 * kept up by the interpreter when a (privileged) write to
		 * SR faults out to it. See vm_run_vbls. */
		c->sr = (uint16_t)((c->sr & ~SR_CCR_MASK) |
				   ((uint32_t)uc->uc_mcontext.gregs[R_PS] &
				    SR_CCR_MASK));
	}
	native_trap_sig = sig;
	in_native_guest = 0;
	siglongjmp(*native_jmp_cur, 1);
}

static int native_install_sigs(void)
{
	stack_t ss;
	struct sigaction sa;
	static const int sigs[] = { SIGILL, SIGSEGV, SIGBUS, SIGFPE, SIGALRM };
	size_t i;

	if (native_sigs_ready)
		return 0;
	ss.ss_sp = native_altstack;
	ss.ss_size = sizeof(native_altstack);
	ss.ss_flags = 0;
	if (sigaltstack(&ss, 0) != 0)
		return -1;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = native_sig_handler;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER | SA_RESTART;
	for (i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++) {
		if (sigaction(sigs[i], &sa, 0) != 0)
			return -1;
	}
	native_sigs_ready = 1;
	return 0;
}

static int native_run_loop(MacVM *vm, uint32_t stop_pc, int use_stop,
			   int max_exits)
{
	sigjmp_buf jb;
	sigjmp_buf *saved_jmp = native_jmp_cur;
	MacVM *saved_vm = native_vm;
	volatile int exits = 0;
	volatile int cb_alarms = 0;
	Cpu68k *c = &vm->cpu;

	if (native_install_sigs() != 0) {
		vm->native_m68k = 0;
		return -1;
	}

	if (native_depth == 0) {
		native_alarm_hit = 0;
		cpu68k_native_set_timer(1);
	}
	native_depth++;
	native_vm = vm;
	s8_native_ret_cpu = &vm->cpu;
	native_jmp_cur = &jb;

	while (!c->halted && exits < max_exits) {
		if (use_stop && c->pc == stop_pc)
			break;
		if (!use_stop && native_alarm_hit)
			break;

		if (c->pc >= vm->ram_size - 1u || (c->pc & 1u)) {
			fault(vm, c->pc, 0, "PC out of range");
			break;
		}

		/* Pre-dispatch Line-A traps without a kernel SIGILL round-trip. */
		{
			uint16_t op = s8_be16(vm->ram + c->pc);

			if ((op & 0xF000u) == 0xA000u) {
				c->pc += 2u;
				vm->step_count++;
				exits++;
				mac_trap(vm, op);
				continue;
			}
		}

		if (c->a[7] < 0x1000u || c->a[7] > vm->ram_size ||
		    (c->a[7] & 1u)) {
			cpu68k_step_inline(vm);
			exits++;
			continue;
		}

		vm->native_entries++;
		if (sigsetjmp(jb, 0) == 0) {
			in_native_guest = 1;
			m68k_enter_guest(c);
		}
		in_native_guest = 0;
		exits++;
		if (native_trap_sig)
			cpu68k_stat[native_trap_sig == SIGALRM
					    ? CPU68K_STAT_ALRM
					    : native_trap_sig == SIGILL
						      ? CPU68K_STAT_ILL
						      : CPU68K_STAT_SEGV]++;

		if (native_trap_sig == SIGALRM) {
			if (use_stop) {
				/* A callback is seen through to its end,
				 * however long the machine takes over it: to
				 * drop a VBL task half way leaves what it was
				 * in the middle of changing (a sound's
				 * pointers, say) as no program expects to
				 * find it. Only one that never returns is
				 * given up on, after five seconds. */
				native_alarm_hit = 1;
				if (++cb_alarms >= 500)
					break;
				continue;
			}
			native_alarm_hit = 1;
			break;
		}

		if (use_stop && c->pc == stop_pc)
			break;

		if (c->pc >= vm->ram_size - 1u || (c->pc & 1u)) {
			fault(vm, c->pc, 0, "PC out of range");
			break;
		}

		if (native_trap_sig == SIGILL) {
			uint16_t op = s8_be16(vm->ram + c->pc);

			if ((op & 0xF000u) == 0xA000u) {
				c->pc += 2u;
				vm->step_count++;
				mac_trap(vm, op);
				continue;
			}
			/* Privileged (e.g. MOVE SR,<ea>) or unimplemented op. */
			cpu68k_step_inline(vm);
			continue;
		}

		if (native_trap_sig == SIGSEGV || native_trap_sig == SIGBUS) {
			uint32_t before_pc = c->pc;

			cpu68k_fault_note(vm, before_pc);

			cpu68k_step_inline(vm);
			if (!c->halted && c->pc == before_pc) {
				fault(vm, before_pc, 0,
				      "native fault did not advance PC");
				break;
			}
			continue;
		}

		if (native_trap_sig == SIGFPE) {
			fault(vm, c->pc, 0, "divide by zero");
			break;
		}
	}

	in_native_guest = 0;
	native_jmp_cur = saved_jmp;
	native_vm = saved_vm;
	if (saved_vm)
		s8_native_ret_cpu = &saved_vm->cpu;
	native_depth--;
	return exits;
}
#else
void cpu68k_native_set_timer(int on)
{
	(void)on;
}

void cpu68k_native_install_ret(MacVM *vm)
{
	(void)vm;
}
#endif

int cpu68k_run(MacVM *vm, int max_steps)
{
#ifdef __m68k__
	if (vm->native_m68k) {
		int n = native_run_loop(vm, 0, 0, max_steps);

		if (n >= 0)
			return n;
	}
#endif
	{
		int n = 0;

		while (!vm->cpu.halted && n < max_steps) {
			cpu68k_step_inline(vm);
			n++;
		}
		return n;
	}
}

int vm_run_until(MacVM *vm, uint32_t stop_pc, int max_steps)
{
#ifdef __m68k__
	if (vm->native_m68k && stop_pc == MAC_CALLBACK_RET) {
		if (native_run_loop(vm, stop_pc, 1, max_steps) >= 0)
			return vm->cpu.pc == stop_pc ? 0 : -1;
	}
#endif
	{
		int n = 0;

		while (!vm->cpu.halted && vm->cpu.pc != stop_pc &&
		       n < max_steps) {
			cpu68k_step_inline(vm);
			n++;
		}
		return vm->cpu.pc == stop_pc ? 0 : -1;
	}
}
