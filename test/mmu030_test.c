// SPDX-License-Identifier: GPL-2.0
/*
 * Unit test for boot/mmu030.h, the loader's model of the 68030's address
 * translation. Runs on the build machine:
 *
 *     test/unit.sh
 *
 * Each case builds translation tables in a small block of pretend memory,
 * by the rules of the MC68030 User's Manual (section 9), and checks where
 * the model says an address goes.
 *
 * Given the ROM of the SE/30 (which the IIx and IIcx share) as an argument,
 * it also walks that ROM's own tables, which are part of the ROM: the 24-bit
 * map the machine starts in, and the 32-bit map the loader switches to and
 * then turns off.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t u8;

/* Pretend memory for the tables: TABLE_SIZE bytes at TABLE_BASE. */
#define TABLE_BASE	0x00100000u
#define TABLE_SIZE	0x8000u

static u32 table_mem[TABLE_SIZE / 4];

/* A Mac ROM, where a Mac II has it. */
#define ROM_BASE	0x40800000u
#define ROM_SIZE	0x40000u	/* 256 KB */

static u8 rom[ROM_SIZE];
static bool have_rom;

static bool mmu030_read(u32 addr, u32 *value)
{
	if (addr & 3)
		return false;
	if (addr >= TABLE_BASE && addr < TABLE_BASE + TABLE_SIZE) {
		*value = table_mem[(addr - TABLE_BASE) / 4];
		return true;
	}
	if (have_rom && addr >= ROM_BASE && addr < ROM_BASE + ROM_SIZE) {
		const u8 *p = rom + (addr - ROM_BASE);

		*value = (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
		return true;
	}
	return false;
}

#include "../boot/mmu030.h"
#include "../boot/basilisk_rom.h"

static void put(u32 addr, u32 value)
{
	table_mem[(addr - TABLE_BASE) / 4] = value;
}

static int failures;

static void expect(const char *what, const struct mmu030_regs *regs, u32 addr,
		   bool mapped, u32 want)
{
	u32 got = 0xDEADBEEF;
	bool ok = mmu030_translate(regs, addr, &got);

	if (ok == mapped && (!mapped || got == want))
		return;
	failures++;
	if (ok)
		printf("FAIL %s: %08X -> %08X", what, addr, got);
	else
		printf("FAIL %s: %08X -> not mapped", what, addr);
	if (mapped)
		printf(", expected %08X\n", want);
	else
		printf(", expected not mapped\n");
}

/* TC with translation on: page size 2^ps, initial shift, index widths. */
static u32 tc(u32 ps, u32 is, u32 a, u32 b, u32 c, u32 d)
{
	return MMU030_TC_ENABLE | ps << 20 | is << 16 | a << 12 | b << 8 |
	       c << 4 | d;
}

#define T0	TABLE_BASE		/* tables used by the cases below */
#define T1	(TABLE_BASE + 0x1000)
#define T2	(TABLE_BASE + 0x2000)
#define T3	(TABLE_BASE + 0x3000)

static void fresh(struct mmu030_regs *regs)
{
	memset(table_mem, 0, sizeof(table_mem));
	memset(regs, 0, sizeof(*regs));
}

/*
 * The ROM of the SE/30, IIx and IIcx, checksum 97221136.
 *
 * The 24-bit settings are what MAME shows the 68030 running with under this
 * ROM. The 32-bit settings are the entry after them in the ROM's own list
 * of settings (at offset 0x3B7A: two for a 68020 with a 68851, two for a
 * 68030), taken to be what the ROM's _SwapMMUMode loads.
 */
#define SE30_ROM_CHECKSUM	0x97221136
#define SE30_TC_24BIT		0x80F84500
#define SE30_TABLE_24BIT	0x40800050
#define SE30_TC_32BIT		0x80F04D00
#define SE30_TABLE_32BIT	0x4083F5A0
#define SE30_CRP_FLAGS		0x7FFF0002

static bool load_rom(const char *path)
{
	FILE *f = fopen(path, "rb");
	size_t got;
	u32 sum;

	if (!f)
		return false;
	got = fread(rom, 1, ROM_SIZE, f);
	fclose(f);
	sum = (u32)rom[0] << 24 | rom[1] << 16 | rom[2] << 8 | rom[3];
	return got == ROM_SIZE && sum == SE30_ROM_CHECKSUM;
}

static void se30_rom_cases(void)
{
	struct mmu030_regs r;
	u32 addr;

	/*
	 * 24-bit mode: RAM in the first 8 MB, then the ROM, six slots and
	 * the I/O space, each squeezed into a megabyte; the top byte of an
	 * address counts for nothing.
	 */
	memset(&r, 0, sizeof(r));
	r.tc = SE30_TC_24BIT;
	r.crp[0] = SE30_CRP_FLAGS;
	r.crp[1] = SE30_TABLE_24BIT;
	for (addr = 0; addr < 0x00800000; addr += 0x8000)
		expect("SE/30 ROM, 24-bit, RAM", &r, addr + 0x1234, true,
		       addr + 0x1234);
	expect("SE/30 ROM, 24-bit, top byte", &r, 0xAB123456, true, 0x00123456);
	expect("SE/30 ROM, 24-bit, ROM", &r, 0x00812345, true, 0x40812345);
	expect("SE/30 ROM, 24-bit, slot 9", &r, 0x00912345, true, 0xF9012345);
	expect("SE/30 ROM, 24-bit, slot E", &r, 0x00E12345, true, 0xFE012345);
	expect("SE/30 ROM, 24-bit, I/O", &r, 0x00F02000, true, 0x50F02000);

	/*
	 * 32-bit mode: everything is where it says. This is the check the
	 * loader makes before it turns translation off, over the most RAM
	 * these machines take (128 MB), and then some of what lies beyond:
	 * the ROM, the I/O space and the SE/30's screen.
	 */
	r.tc = SE30_TC_32BIT;
	r.crp[1] = SE30_TABLE_32BIT;
	for (addr = 0; addr < 0x08000000; addr += 0x8000)
		expect("SE/30 ROM, 32-bit, RAM", &r, addr, true, addr);
	expect("SE/30 ROM, 32-bit, ROM", &r, 0x40800050, true, 0x40800050);
	expect("SE/30 ROM, 32-bit, I/O", &r, 0x50F02000, true, 0x50F02000);
	expect("SE/30 ROM, 32-bit, screen", &r, 0xFEE08040, true, 0xFEE08040);
}

static void basilisk_rom_cases(int extra_argc, char **extra_argv)
{
	static u8 fake[0x10000];
	int i;

	memset(fake, 0, sizeof(fake));
	if (basilisk_rom_at(fake)) {
		failures++;
		printf("FAIL basilisk_rom: blank ROM matched\n");
	}

	/* Old wrong offset (Mac Classic 0x2BE8) must not match. */
	fake[0x2BE4] = 0x4E; fake[0x2BE5] = 0x71;
	fake[0x2BE6] = 0x4E; fake[0x2BE7] = 0x71;
	fake[0x2BE8] = 0x71; fake[0x2BE9] = 0x29;
	fake[0x2BEA] = 0x4A; fake[0x2BEB] = 0x80;
	if (basilisk_rom_at(fake)) {
		failures++;
		printf("FAIL basilisk_rom: Classic offset 0x2BE8 matched\n");
	}

	/* Real Basilisk II 32-bit ROM patch at 0xA296 must match. */
	fake[BASILISK_ROM_IRQ_PATCH + 0] = 0x4E;
	fake[BASILISK_ROM_IRQ_PATCH + 1] = 0x71;
	fake[BASILISK_ROM_IRQ_PATCH + 2] = 0x4E;
	fake[BASILISK_ROM_IRQ_PATCH + 3] = 0x71;
	fake[BASILISK_ROM_IRQ_PATCH + 4] = 0x71;
	fake[BASILISK_ROM_IRQ_PATCH + 5] = 0x29;
	fake[BASILISK_ROM_IRQ_PATCH + 6] = 0x4A;
	fake[BASILISK_ROM_IRQ_PATCH + 7] = 0x80;
	if (!basilisk_rom_at(fake)) {
		failures++;
		printf("FAIL basilisk_rom: patched 32-bit ROM did not match\n");
	}

	if (have_rom && basilisk_rom_at(rom)) {
		failures++;
		printf("FAIL basilisk_rom: real SE/30 ROM matched\n");
	}

	for (i = 0; i < extra_argc; i++) {
		FILE *f = fopen(extra_argv[i], "rb");
		size_t got;

		if (!f)
			continue;
		got = fread(fake, 1, sizeof(fake), f);
		fclose(f);
		if (got >= BASILISK_ROM_IRQ_PATCH + 8 && basilisk_rom_at(fake)) {
			failures++;
			printf("FAIL basilisk_rom: unpatched %s matched\n",
			       extra_argv[i]);
		}
	}
}

int main(int argc, char **argv)
{
	struct mmu030_regs r;

	/* Translation off: everything is where it says. */
	fresh(&r);
	expect("off", &r, 0x12345678, true, 0x12345678);

	/* Three levels of 4-byte descriptors, 4 KB pages (7+7+6+12 bits). */
	fresh(&r);
	r.tc = tc(12, 0, 7, 7, 6, 0);
	r.crp[0] = 0x7FFF0000 | MMU030_DT_SHORT;
	r.crp[1] = T0;
	put(T0 + 0 * 4, T1 | MMU030_DT_SHORT);		/* 0x00000000-0x01FFFFFF */
	put(T1 + 0 * 4, T2 | MMU030_DT_SHORT);		/* 0x00000000-0x0003FFFF */
	put(T2 + 0x12 * 4, 0x00345000 | MMU030_DT_PAGE);
	put(T2 + 0x13 * 4, 0x00013000 | MMU030_DT_PAGE);
	expect("3 levels", &r, 0x00012ABC, true, 0x00345ABC);
	expect("3 levels, identity", &r, 0x00013FFC, true, 0x00013FFC);
	expect("3 levels, invalid page", &r, 0x00014000, false, 0);
	expect("3 levels, invalid table", &r, 0x02000000, false, 0);

	/* A page descriptor at the first level maps 32 MB in one piece. */
	put(T0 + 1 * 4, 0x40000000 | MMU030_DT_PAGE);	/* 0x02000000-0x03FFFFFF */
	put(T0 + 2 * 4, 0x04000000 | MMU030_DT_PAGE);	/* identity */
	expect("early termination", &r, 0x02345678, true, 0x40345678);
	expect("early termination, identity", &r, 0x05FFFFFC, true, 0x05FFFFFC);
	/* ...and one at the second level maps 256 KB. */
	put(T1 + 3 * 4, 0x00800000 | MMU030_DT_PAGE);	/* 0x000C0000-0x000FFFFF */
	expect("early termination, level B", &r, 0x000D2345, true, 0x00812345);

	/* The last level may point at the page descriptor instead. */
	put(T2 + 0x20 * 4, (T3 + 0x10) | MMU030_DT_SHORT);
	put(T3 + 0x10, 0x00777000 | MMU030_DT_PAGE);
	put(T2 + 0x21 * 4, (T3 + 0x20) | MMU030_DT_LONG);
	put(T3 + 0x20, MMU030_DT_PAGE);
	put(T3 + 0x24, 0x00888000);
	put(T2 + 0x22 * 4, (T3 + 0x30) | MMU030_DT_SHORT);	/* to nothing */
	expect("indirect, short", &r, 0x00020123, true, 0x00777123);
	expect("indirect, long", &r, 0x00021FFF, true, 0x00888FFF);
	expect("indirect, invalid", &r, 0x00022000, false, 0);

	/*
	 * 24-bit style: the top byte is ignored (initial shift 8), one level
	 * of 8-byte descriptors, 32 KB pages (8 + 9 + 15 bits).
	 */
	fresh(&r);
	r.tc = tc(15, 8, 9, 0, 0, 0);
	r.crp[0] = 0x7FFF0000 | MMU030_DT_LONG;
	r.crp[1] = T0;
	put(T0 + 0x24 * 8, MMU030_DT_PAGE);
	put(T0 + 0x24 * 8 + 4, 0x00120000);		/* identity */
	put(T0 + 0x1F0 * 8, MMU030_DT_PAGE);
	put(T0 + 0x1F0 * 8 + 4, 0x50F80000);		/* 0xF80000: I/O */
	expect("24-bit, identity", &r, 0x00123456, true, 0x00123456);
	expect("24-bit, top byte ignored", &r, 0xAB123456, true, 0x00123456);
	expect("24-bit, moved", &r, 0x00F84321, true, 0x50F84321);
	expect("24-bit, invalid", &r, 0x00130000, false, 0);

	/* Tables the loader cannot read are no evidence of anything. */
	r.crp[1] = 0x00400000;
	expect("unreadable tables", &r, 0x00123456, false, 0);

	/* The supervisor may have a root pointer of its own. */
	fresh(&r);
	r.tc = tc(15, 0, 8, 9, 0, 0) | MMU030_TC_SRE;
	r.crp[0] = MMU030_DT_SHORT;
	r.crp[1] = T0;				/* empty: nothing mapped */
	r.srp[0] = MMU030_DT_SHORT;
	r.srp[1] = T1;
	put(T1 + 0 * 4, T2 | MMU030_DT_SHORT);
	put(T2 + 3 * 4, 0x00018000 | MMU030_DT_PAGE);
	expect("supervisor root", &r, 0x00018004, true, 0x00018004);

	/* The first lookup may be by function code (5: supervisor data). */
	fresh(&r);
	r.tc = tc(15, 0, 8, 9, 0, 0) | MMU030_TC_FCL;
	r.crp[0] = MMU030_DT_SHORT;
	r.crp[1] = T0;
	put(T0 + 5 * 4, T1 | MMU030_DT_SHORT);
	put(T0 + 6 * 4, T3 | MMU030_DT_SHORT);	/* supervisor program: empty */
	put(T1 + 0 * 4, T2 | MMU030_DT_SHORT);
	put(T2 + 2 * 4, 0x00990000 | MMU030_DT_PAGE);
	expect("function code lookup", &r, 0x00010010, true, 0x00990010);

	/* No tables at all: the root pointer holds an offset. */
	fresh(&r);
	r.tc = tc(12, 0, 10, 10, 0, 0);
	r.crp[0] = MMU030_DT_PAGE;
	r.crp[1] = 0x00000000;
	expect("root page descriptor", &r, 0x00ABCDEF, true, 0x00ABCDEF);
	r.crp[1] = 0x04000000;
	expect("root page descriptor, offset", &r, 0x00ABCDEF, true, 0x04ABCDEF);

	/*
	 * Transparent translation: TT0 passes 0x00xxxxxx-0x03xxxxxx through
	 * for every function code and for reads and writes alike, whatever
	 * the tables say; TT1 is for reads only and so decides nothing.
	 */
	fresh(&r);
	r.tc = tc(12, 0, 10, 10, 0, 0);
	r.crp[0] = MMU030_DT_SHORT;
	r.crp[1] = T0;				/* empty: nothing mapped */
	r.tt0 = 0x00038107;
	r.tt1 = 0x40008207;
	expect("transparent", &r, 0x02345678, true, 0x02345678);
	expect("transparent, outside", &r, 0x04000000, false, 0);
	expect("transparent, reads only", &r, 0x40001000, false, 0);
	r.tt0 = 0x00038150;			/* supervisor data only */
	expect("transparent, by function code", &r, 0x00001000, true, 0x00001000);
	r.tt0 = 0x00038110;			/* user data only */
	expect("transparent, other function code", &r, 0x00001000, false, 0);

	if (argc > 1) {
		have_rom = load_rom(argv[1]);
		if (have_rom)
			se30_rom_cases();
		else
			printf("mmu030: %s is not the SE/30's ROM\n", argv[1]);
	}
	basilisk_rom_cases(argc > 2 ? argc - 2 : 0, argc > 2 ? argv + 2 : NULL);

	if (failures) {
		printf("%d check(s) failed\n", failures);
		return 1;
	}
	printf("unit: all checks passed (mmu030%s, basilisk_rom)\n",
	       have_rom ? " + SE/30 ROM tables" :
	       "; SE/30 ROM tables not tried");
	return 0;
}
