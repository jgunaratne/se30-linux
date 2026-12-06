/* SPDX-License-Identifier: GPL-2.0 */
/*
 * A 68030's address translation, followed in software: given the MMU's
 * registers, where does it put a logical address?
 *
 * The loader uses this to check, before it turns translation off, that the
 * ROM mapped RAM onto itself. That is true of the SE/30 and its relatives.
 * It is not true of every 68030 Mac: the IIci and IIsi keep part of their
 * RAM 64 MB up and let the MMU close the gap.
 *
 * Only what decides where a supervisor data access goes is modelled.
 * Limits, protection and the used/modified bits are not.
 *
 * The including file provides
 *
 *     static bool mmu030_read(u32 addr, u32 *value);
 *
 * which reads a long of table memory, returning false if it cannot. Tables
 * are at physical addresses; the loader can only read them where the MMU
 * shows them, so its answer holds if it comes out as "everything is mapped
 * onto itself", tables included, and is not to be trusted in detail if not.
 * test/mmu030_test.c runs the same code on tables made up for the purpose.
 */
#ifndef BOOT_MMU030_H
#define BOOT_MMU030_H

/* In the order cpu030_read_mmu() stores them. */
struct mmu030_regs {
	u32 tc;
	u32 crp[2];
	u32 srp[2];
	u32 tt0;
	u32 tt1;
};

#define MMU030_TC_ENABLE	0x80000000
#define MMU030_TC_SRE		0x02000000	/* supervisor uses SRP */
#define MMU030_TC_FCL		0x01000000	/* first lookup is by function code */
#define MMU030_TT_ENABLE	0x00008000
#define MMU030_TT_RWM		0x00000100	/* covers reads and writes alike */
#define MMU030_FC_SUPER_DATA	5

/* Descriptor types, the low two bits of every descriptor. */
#define MMU030_DT_INVALID	0
#define MMU030_DT_PAGE		1
#define MMU030_DT_SHORT		2	/* points to 4-byte descriptors */
#define MMU030_DT_LONG		3	/* points to 8-byte descriptors */

static u32 mmu030_low_bits(u32 value, u32 bits)
{
	return bits >= 32 ? value : value & ((1u << bits) - 1);
}

/* Does this transparent translation register pass the address through? */
static bool mmu030_transparent(u32 tt, u32 addr)
{
	u32 fc_base = (tt >> 4) & 7, fc_mask = tt & 7;

	if (!(tt & MMU030_TT_ENABLE) || !(tt & MMU030_TT_RWM))
		return false;
	if (((addr ^ tt) >> 24) & ~(tt >> 16) & 0xFF)
		return false;
	return !((MMU030_FC_SUPER_DATA ^ fc_base) & ~fc_mask & 7);
}

/*
 * Fetch one descriptor from a table of the given format. *type gets its
 * descriptor type, *value the long that holds its address field.
 */
static bool mmu030_fetch(u32 addr, u32 format, u32 *type, u32 *value)
{
	u32 first;

	if (!mmu030_read(addr, &first))
		return false;
	*type = first & 3;
	*value = first;
	if (format == MMU030_DT_LONG)
		return mmu030_read(addr + 4, value);
	return true;
}

/* Returns false if the address is not mapped (or the tables make no sense). */
static bool mmu030_translate(const struct mmu030_regs *regs, u32 addr,
			     u32 *phys)
{
	u32 tc = regs->tc;
	u32 page_bits = (tc >> 20) & 15;
	u32 widths[4] = { (tc >> 12) & 15, (tc >> 8) & 15, (tc >> 4) & 15,
			  tc & 15 };
	const u32 *root = (tc & MMU030_TC_SRE) ? regs->srp : regs->crp;
	u32 format = root[0] & 3;	/* of the table that `table` points to */
	u32 table = root[1] & ~0xFu;
	u32 left = 32 - ((tc >> 16) & 15);	/* address bits not looked up yet */
	int level;

	if (!(tc & MMU030_TC_ENABLE) || mmu030_transparent(regs->tt0, addr) ||
	    mmu030_transparent(regs->tt1, addr)) {
		*phys = addr;
		return true;
	}
	if (format == MMU030_DT_INVALID)
		return false;
	if (format == MMU030_DT_PAGE) {
		/* No tables at all: the root pointer holds an offset. */
		*phys = table + mmu030_low_bits(addr, left);
		return true;
	}

	/* Level -1 is the optional lookup by function code; 0-3 are A to D. */
	for (level = (tc & MMU030_TC_FCL) ? -1 : 0; level < 4; level++) {
		u32 index, type, value;
		bool last;

		if (level < 0) {
			index = MMU030_FC_SUPER_DATA;
			last = false;
		} else {
			u32 width = widths[level];

			if (!width || width > left)
				return false;
			left -= width;
			index = mmu030_low_bits(addr >> left, width);
			last = level == 3 || !widths[level + 1];
		}
		if (!mmu030_fetch(table + index * (format == MMU030_DT_LONG ? 8 : 4),
				  format, &type, &value))
			return false;
		if (type == MMU030_DT_INVALID)
			return false;
		if (type != MMU030_DT_PAGE && last) {
			/* Indirect: the last table points at the descriptor. */
			u32 indirect = type;

			if (!mmu030_fetch(value & ~3u, indirect, &type, &value) ||
			    type != MMU030_DT_PAGE)
				return false;
		}
		if (type == MMU030_DT_PAGE) {
			/*
			 * A page descriptor before the last level maps
			 * everything below it in one piece ("early
			 * termination"): the bits not looked up are added.
			 */
			if (left < page_bits)
				return false;
			*phys = (value & ~((1u << page_bits) - 1)) +
				mmu030_low_bits(addr, left);
			return true;
		}
		table = value & ~0xFu;
		format = type;
	}
	return false;
}

#endif
