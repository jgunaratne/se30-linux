// SPDX-License-Identifier: GPL-2.0
/*
 * Stage 2 of the boot loader for 68030 Macintoshes of the SE/30 family
 * (and 68040 Quadras, which is what lets it be tested under QEMU).
 *
 * The first stage (boot1.S) loaded us to STAGE2_ADDR through the ROM and
 * jumped to s2_entry, on a stack of our own. From here we
 *
 *   1. read the compressed kernel image from the boot disk, still through
 *      the ROM;
 *   2. take the machine over: interrupts off, and the ROM is not used again;
 *   3. unpack the image to the kernel's link address;
 *   4. turn off the ROM's address translation and the caches;
 *   5. describe the machine to the kernel in a bootinfo record list placed
 *      right after the kernel, and jump to it.
 *
 * The loader leaves the hardware to the kernel, which sets the chips up
 * itself, with one exception (the sound chip, see stage2_main). Besides
 * being less to get wrong, that lets it run under emulators that provide the
 * ROM's services but none of the hardware.
 *
 * Supported machines are those whose ROM maps RAM onto itself starting at
 * address 0 (SE/30, IIx, IIcx; Quadra 800 class). The IIci and IIsi keep
 * part of their RAM 64 MB up and have the MMU close the gap; undoing that
 * is not done here, so they are recognised and turned away (mmu030.h).
 */
#include "layout.h"
#ifdef STAGE2_SPLASH
#include "splash.h"
#endif
#include "unpack.h"

#include <linux/types.h>
#include <linux/stddef.h>

/* ---- the kernel's 8x8 console font ---- */
#include <lib/fonts/font_8x8.c>

#include <asm/bootinfo.h>
#include <asm/bootinfo-mac.h>

void *memcpy(void *d, const void *s, size_t n)
{
	u8 *dp = d;
	const u8 *sp = s;

	/* A 68020 and up reads longs at any address; odd ones are just slower. */
	for (; n >= 4; n -= 4) {
		*(u32 *)dp = *(const u32 *)sp;
		dp += 4;
		sp += 4;
	}
	while (n--)
		*dp++ = *sp++;
	return d;
}

void *memset(void *d, int c, size_t n)
{
	u8 *dp = d;

	while (n--)
		*dp++ = c;
	return d;
}

static size_t str_len(const char *s)
{
	size_t n = 0;

	while (s[n])
		n++;
	return n;
}

/* ---- header: filled in by mkdisk.py and by the first stage ---- */
struct s2_header {
	char magic[16];
	u32 image_off;		/* mkdisk.py: the image's offset in the payload */
	u32 image_len;		/* ...its compressed length */
	u32 image_raw;		/* ...its unpacked length */
	u32 kernel_end;		/* ...the kernel's _end */
	u32 kernel_entry;	/* ...the kernel's entry point */
	u32 flags;		/* ...S2_FLAG_* */
	s16 drive;		/* boot1, floppy: startup drive number */
	s16 refnum;		/* ...and its driver */
	u32 rom_sp;		/* boot1: the ROM's stack pointer */
	u32 rom_pc;		/* ...where the ROM loaded boot1 */
	u16 boot_kind;		/* ...S2_BOOT_* */
	u16 scsi_id;		/* boot1, SCSI: the disk's ID */
	u32 disk_base;		/* boot1: where the payload starts on the disk */
	u32 failure;		/* stage 2: the message it stopped with */
	char cmdline[S2_CMDLINE_MAX];
};

_Static_assert(offsetof(struct s2_header, image_off) == S2_IMAGE_OFF, "layout");
_Static_assert(offsetof(struct s2_header, flags) == S2_FLAGS, "layout");
_Static_assert(offsetof(struct s2_header, drive) == S2_DRIVE, "layout");
_Static_assert(offsetof(struct s2_header, rom_pc) == S2_ROM_PC, "layout");
_Static_assert(offsetof(struct s2_header, boot_kind) == S2_BOOT_KIND, "layout");
_Static_assert(offsetof(struct s2_header, disk_base) == S2_DISK_BASE, "layout");
_Static_assert(offsetof(struct s2_header, failure) == S2_FAILURE, "layout");
_Static_assert(offsetof(struct s2_header, cmdline) == S2_CMDLINE, "layout");
_Static_assert(sizeof(struct s2_header) == S2_ENTRY, "layout");

__attribute__((section(".header"), used))
struct s2_header s2_header = { .magic = "SE30LinuxBoot" };

void stage2_main(void);

/* The image on disk has no bss: clear ours, then go to C. */
__asm__(".section .entry,\"ax\"\n"
	".globl s2_entry\n"
	"s2_entry:\n"
	"	lea	__bss_start,%a0\n"
	"	lea	_end,%a1\n"
	"1:	clr.l	(%a0)+\n"
	"	cmpa.l	%a1,%a0\n"
	"	bcs.s	1b\n"
	"	jmp	stage2_main\n"
	".text\n");

/* ---- Mac OS low-memory globals, set up by the ROM ---- */
#define LM8(a)		(*(volatile u8 *)(a))
#define LM16(a)		(*(volatile u16 *)(a))
#define LM32(a)		(*(volatile u32 *)(a))

#define MemTop		LM32(0x108)	/* end of RAM as the ROM laid it out */
#define BufPtr		LM32(0x10C)
#define CPUFlag		LM8(0x12F)	/* 3 = 68030, 4 = 68040 */
#define MBState		LM8(0x172)	/* bit 7 is clear while the mouse button is down */
#define KeyMap(i)	LM32(0x174 + 4 * (i))	/* a bit per key held down, 128 of them */
#define VIA1Base	LM32(0x1D4)
#define SCCRd		LM32(0x1D8)
#define Time		LM32(0x20C)	/* seconds since 1904 */
#define SysZone		LM32(0x2A6)
#define ROMBase		LM32(0x2AE)
#define ScrnBase	LM32(0x824)
#define MainDevice	LM32(0x8A4)	/* handle to the main screen's GDevice */
#define HWCfgFlags	LM16(0xB22)
#define MMUType		LM8(0xCB1)
#define MMU32bit	LM8(0xCB2)	/* nonzero in 32-bit addressing mode */
#define BoxFlag		LM8(0xCB3)	/* machine: Gestalt ID minus 6 */
#define ASCBase		LM32(0xCC0)	/* Apple Sound Chip */

#define KEYMAP_CAPS_LOCK	0x00000002	/* in KeyMap(1): stays down */

#define ASC_MODE	0x801		/* sound chip register: 0 = off */

#define ROM_VERSION	(*(volatile u16 *)(ROMBase + 8))
#define ROM_MAC_II	0x0178		/* II, IIx, IIcx, SE/30 */

/* cpu030.S, cpu040.S, rom.S */
struct mmu030_regs;
void cpu030_read_mmu(struct mmu030_regs *regs);
void cpu030_mmu_off(void);
void cpu030_caches_off(void);
void cpu040_read_mmu(u32 regs[7]);
void cpu040_mmu_off(void);
void cpu040_caches_off(void);
u32 fpu_frame_size(void);
u32 get_sr(void);
void irq_off(void);
void start_kernel(u32 entry) __attribute__((noreturn));
int try_pmove(u32 *tc);
int try_fnop(void);
int try_read(const volatile u32 *addr, u32 *value);
int try_write(volatile u32 *addr, u32 value);
int scsi_read_blocks(u32 id, u32 block, u32 count, void *buf);
u32 swap_mmu_mode(u32 mode);

static bool mmu030_read(u32 addr, u32 *value)
{
	return try_read((const volatile u32 *)addr, value);
}

#include "mmu030.h"

/*
 * The ROM may be running the machine in 24-bit mode, where the top byte of
 * an address is ignored. Whatever is not within the first 16 MB that
 * leaves, a video card's frame buffer for one, can only be reached by
 * switching to 32-bit mode for the occasion, the way QuickDraw does. Once
 * we have taken the machine over we simply stay in 32-bit mode.
 */
static bool mode24;

static u32 enter32(void)
{
	return mode24 ? swap_mmu_mode(1) : 1;
}

static void leave32(u32 old_mode)
{
	if (mode24)
		swap_mmu_mode(old_mode);
}

/* ---- screen: a small text console on whatever the ROM drew on ---- */
static struct {
	u8 *base;		/* first pixel, as the CPU addresses it */
	u32 rowbytes;
	u32 width, height;	/* pixels */
	u32 depth;		/* bits per pixel; 0 if there is no screen */
	u32 cols, rows;		/* characters */
	u32 cx, cy;
} scr;

/* In 24-bit mode the Memory Manager keeps flags in a pointer's top byte. */
static u32 strip(u32 addr)
{
	return MMU32bit ? addr : addr & 0x00FFFFFF;
}

static bool ram_pointer(u32 p)
{
	return p && !(p & 1) && p < MemTop;
}

/* The smallest screen a Mac has had: enough for everything drawn here. */
#define SCREEN_MIN_WIDTH	512
#define SCREEN_MIN_HEIGHT	342

/*
 * Find the main screen in Color QuickDraw's device list: handle to GDevice,
 * whose gdPMap (offset 22) is a handle to the PixMap.
 */
static void screen_init(void)
{
	u32 gdh = strip(MainDevice), gd, pmh, pm, base, depth;
	s16 top, left, bottom, right;

	if (!ram_pointer(gdh))
		return;
	gd = strip(*(u32 *)gdh);
	if (!ram_pointer(gd))
		return;
	pmh = strip(*(u32 *)(gd + 22));
	if (!ram_pointer(pmh))
		return;
	pm = strip(*(u32 *)pmh);
	if (!ram_pointer(pm))
		return;

	base = *(u32 *)pm;
	top = *(s16 *)(pm + 6);
	left = *(s16 *)(pm + 8);
	bottom = *(s16 *)(pm + 10);
	right = *(s16 *)(pm + 12);
	depth = *(u16 *)(pm + 32);
	if (depth == 15)
		depth = 16;
	if (!base || bottom <= top || right <= left)
		return;
	if (depth != 1 && depth != 2 && depth != 4 && depth != 8 &&
	    depth != 16 && depth != 32)
		return;

	/*
	 * In 24-bit mode a slot address written the 24-bit way, 0x00sxxxxx, is
	 * the first megabyte of that slot's space, 0xFs0xxxxx. Once translation
	 * is off only the real address works. In 32-bit mode that range is not
	 * NuBus slot space (under Basilisk II with 8 MB of RAM the frame buffer
	 * itself sits at 0x00910000).
	 */
	if (mode24 && !(base >> 24) &&
	    (base >> 20) >= 0x9 && (base >> 20) <= 0xE)
		base = 0xF0000000 | (base >> 20) << 24 | (base & 0xFFFFF);

	/*
	 * A Mac started without a video card still has a main device: a
	 * tiny stand-in pixmap in the ROM's heap, for QuickDraw to scribble
	 * on. That is not a screen, and it is memory the kernel is about to
	 * be unpacked over. A frame buffer is never in main memory on the
	 * machines this loader starts.
	 */
	if (base < MemTop)
		return;
	if (right - left < SCREEN_MIN_WIDTH || bottom - top < SCREEN_MIN_HEIGHT)
		return;

	scr.rowbytes = *(u16 *)(pm + 4) & 0x3FFF;
	scr.width = right - left;
	scr.height = bottom - top;
	scr.base = (u8 *)base;
	scr.cols = scr.width / 8;
	scr.rows = scr.height / 8;
	scr.depth = depth;
}

/*
 * Draw eight pixels starting at pixel (px, py), px a multiple of 8; a set
 * bit is ink. Indexed screens have black at the last palette entry and
 * white at the first, so ink is all ones; direct colour is the other way
 * round.
 */
static void draw8(u32 px, u32 py, u8 bits)
{
	u8 *p = scr.base + py * scr.rowbytes + px * scr.depth / 8;
	int i;

	switch (scr.depth) {
	case 1:
		*p = bits;
		break;
	case 2:
		for (i = 0; i < 2; i++, bits <<= 4)
			p[i] = (bits & 0x80 ? 0xC0 : 0) | (bits & 0x40 ? 0x30 : 0) |
			       (bits & 0x20 ? 0x0C : 0) | (bits & 0x10 ? 0x03 : 0);
		break;
	case 4:
		for (i = 0; i < 4; i++, bits <<= 2)
			p[i] = (bits & 0x80 ? 0xF0 : 0) | (bits & 0x40 ? 0x0F : 0);
		break;
	case 8:
		for (i = 0; i < 8; i++, bits <<= 1)
			p[i] = bits & 0x80 ? 0xFF : 0;
		break;
	case 16:
		for (i = 0; i < 8; i++, bits <<= 1)
			((u16 *)p)[i] = bits & 0x80 ? 0 : 0x7FFF;
		break;
	case 32:
		for (i = 0; i < 8; i++, bits <<= 1)
			((u32 *)p)[i] = bits & 0x80 ? 0 : 0x00FFFFFF;
		break;
	}
}

static void screen_clear(void)
{
	u32 x, y, mode = enter32();

	for (y = 0; y < scr.height; y++)
		for (x = 0; x + 8 <= scr.width; x += 8)
			draw8(x, y, 0);
	leave32(mode);
	scr.cx = scr.cy = 0;
}

static void putch(char c)
{
	const u8 *glyph = font_vga_8x8.data + (u8)c * 8;
	u32 line, mode;

	if (!scr.depth)
		return;
	if (c == '\n' || scr.cx >= scr.cols) {
		scr.cx = 0;
		scr.cy++;
		if (c == '\n')
			return;
	}
	if (scr.cy >= scr.rows)
		return;		/* off the bottom: nothing scrolls here */
	mode = enter32();
	for (line = 0; line < 8; line++)
		draw8(scr.cx * 8, scr.cy * 8 + line, glyph[line]);
	leave32(mode);
	scr.cx++;
}

static void print(const char *s)
{
	while (*s)
		putch(*s++);
}

static void print_hex(u32 v, int digits)
{
	while (digits--)
		putch("0123456789ABCDEF"[(v >> (digits * 4)) & 15]);
}

static void print_dec(u32 v)
{
	char buf[11];
	int i = sizeof(buf);

	buf[--i] = 0;
	do {
		buf[--i] = '0' + v % 10;
		v /= 10;
	} while (v);
	print(buf + i);
}

static void at(u32 col, u32 row)
{
	scr.cx = col;
	scr.cy = row;
}

/* Replace the status line. */
#define STATUS_ROW	4
#define BAR_ROW		6
#define DETAIL_ROW	9

#ifdef STAGE2_SPLASH
static bool splash_on;
static int splash_lo, splash_hi, splash_last = -1;

static struct splash_fb splash_screen(void)
{
	struct splash_fb fb = {
		.base = scr.base,
		.stride = scr.rowbytes,
		.w = (int)scr.width,
		.h = (int)scr.height,
		.bpp = (int)scr.depth,
	};

	return fb;
}

static void splash_begin(int pct, const char *msg)
{
	struct splash_fb fb = splash_screen();
	u32 mode = enter32();

	splash_draw(&fb, pct, msg);
	leave32(mode);
	splash_last = pct;
}

static void splash_advance(int pct, const char *msg)
{
	struct splash_fb fb;
	u32 mode;

	if (!splash_on)
		return;
	if (!msg && pct <= splash_last)
		return;
	if (pct < splash_last)
		pct = splash_last;
	fb = splash_screen();
	mode = enter32();
	splash_progress(&fb, pct, msg);
	leave32(mode);
	splash_last = pct;
}

static void splash_stage(int lo, int hi, const char *msg)
{
	splash_lo = lo;
	splash_hi = hi;
	splash_advance(lo, msg);
}
#else
#define splash_on	false
static void splash_begin(int pct, const char *msg) { (void)pct; (void)msg; }
static void splash_advance(int pct, const char *msg) { (void)pct; (void)msg; }
static void splash_stage(int lo, int hi, const char *msg)
{
	(void)lo;
	(void)hi;
	(void)msg;
}
#endif

static void status(const char *s)
{
	u32 i;

	if (splash_on)
		return;
	at(2, STATUS_ROW);
	print(s);
	for (i = scr.cx; i < scr.cols; i++)
		putch(' ');
}

/* A progress bar across the screen, filled to done/total. */
static void bar(u32 done, u32 total)
{
	u32 cells, filled, i, line, mode;

	if (!scr.depth)
		return;
#ifdef STAGE2_SPLASH
	if (splash_on) {
		int pct;

		if (done >= total)
			pct = splash_hi;
		else
			pct = splash_lo + (int)((done >> 8) *
						(u32)(splash_hi - splash_lo) /
						((total >> 8) + 1));
		splash_advance(pct, NULL);
		return;
	}
#endif
	if (scr.cols < 12)
		return;
	cells = scr.cols - 4;
	/* In units of 256 bytes, so the product stays within 32 bits. */
	filled = (done >> 8) * cells / ((total >> 8) + 1);
	if (done >= total)
		filled = cells;
	mode = enter32();
	for (i = 0; i < cells; i++) {
		u8 edge = i == 0 ? 0x80 : i == cells - 1 ? 0x01 : 0;

		for (line = 0; line < 8; line++) {
			u8 bits = edge;

			if (line == 0 || line == 7)
				bits = 0xFF;
			else if (i < filled && line >= 2 && line <= 5)
				bits |= i == 0 ? 0x3F : i == cells - 1 ? 0xFC : 0xFF;
			draw8((2 + i) * 8, BAR_ROW * 8 + line, bits);
		}
	}
	leave32(mode);
}

static void __attribute__((noreturn)) fail(const char *what, s32 code)
{
	s2_header.failure = (u32)what;
#ifdef STAGE2_SPLASH
	if (splash_on) {
		splash_on = false;
		if (scr.depth)
			screen_clear();
	}
#endif
	at(2, STATUS_ROW);
	print("Cannot start Linux: ");
	print(what);
	if (code) {
		print(" (");
		if (code < 0) {
			putch('-');
			code = -code;
		}
		print_dec(code);
		putch(')');
	}
	print("    ");
	for (;;)
		;
}

/* ---- reading the boot disk through the ROM ---- */
struct ioparam {
	u32 qLink;
	u16 qType;
	u16 ioTrap;
	u32 ioCmdAddr;
	u32 ioCompletion;
	s16 ioResult;
	u32 ioNamePtr;
	s16 ioVRefNum;
	s16 ioRefNum;
	u8 ioVersNum;
	u8 ioPermssn;
	u32 ioMisc;
	u32 ioBuffer;
	u32 ioReqCount;
	u32 ioActCount;
	u16 ioPosMode;
	u32 ioPosOffset;
} __attribute__((packed, aligned(2)));

static s16 rom_read(struct ioparam *pb)
{
	register struct ioparam *a0 __asm__("a0") = pb;
	register s16 d0 __asm__("d0");

	__asm__ __volatile__(".short 0xA002"	/* _Read */
			     : "=r"(d0), "+r"(a0)
			     :
			     : "d1", "d2", "a1", "memory", "cc");
	return d0;
}

#define READ_CHUNK	(64 * SECTOR_SIZE)
#define READ_TRIES	4

/*
 * Read len bytes at offset off of the payload (both sector multiples) to
 * buf, the way the first stage was booted: with the disk driver the ROM
 * booted from, or with the SCSI Manager.
 */
static void disk_read(u8 *buf, u32 off, u32 len)
{
	static struct ioparam pb;
	u32 done = 0;

	off += s2_header.disk_base;
	while (done < len) {
		u32 n = len - done < READ_CHUNK ? len - done : READ_CHUNK;
		s32 err = 0;
		int tries;

		for (tries = 0; tries < READ_TRIES; tries++) {
			if (s2_header.boot_kind == S2_BOOT_SCSI) {
				err = scsi_read_blocks(s2_header.scsi_id,
						       (off + done) / SECTOR_SIZE,
						       n / SECTOR_SIZE,
						       buf + done);
			} else {
				memset(&pb, 0, sizeof(pb));
				pb.ioVRefNum = s2_header.drive;
				pb.ioRefNum = s2_header.refnum;
				pb.ioBuffer = (u32)buf + done;
				pb.ioReqCount = n;
				pb.ioPosMode = 1;	/* fsFromStart */
				pb.ioPosOffset = off + done;
				err = rom_read(&pb);
			}
			if (!err)
				break;
		}
		if (err)
			fail("disk read error", err);
		done += n;
		bar(done, len);
	}
}

/* ---- unpacking ---- */
static u8 *unpack_to;
static u32 unpack_done;

static long unpack_flush(void *src, unsigned long size)
{
	if (unpack_done + size > s2_header.image_raw)
		return -1;	/* more data than the disk said: corrupt */
	memcpy(unpack_to + unpack_done, src, size);
	unpack_done += size;
	if (!(unpack_done & 0xFFFF) || unpack_done == s2_header.image_raw)
		bar(unpack_done, s2_header.image_raw);
	return size;
}

static void unpack_error(char *msg)
{
	fail(msg, 0);
}

/* Which decoder it takes shows in the image's first bytes. */
static int unpack(u8 *image, u32 len)
{
	if (image[0] == 0xFD && image[1] == '7' && image[2] == 'z')
		return unpack_xz(image, len, unpack_flush, unpack_error);
	if (image[0] == 0x1F && image[1] == 0x8B)
		return unpack_gzip(image, len, unpack_flush, unpack_error);
	fail("image is neither xz nor gzip", 0);
}

/* ---- what machine is this ---- */
static const char *model_name(u32 gestalt)
{
	switch (gestalt) {
	case MAC_MODEL_II:	return "Macintosh II";
	case MAC_MODEL_IIX:	return "Macintosh IIx";
	case MAC_MODEL_IICX:	return "Macintosh IIcx";
	case MAC_MODEL_SE30:	return "Macintosh SE/30";
	case MAC_MODEL_IICI:	return "Macintosh IIci";
	case MAC_MODEL_IIFX:	return "Macintosh IIfx";
	case MAC_MODEL_IISI:	return "Macintosh IIsi";
	case MAC_MODEL_Q800:	return "Quadra 800";
	default:		return "Macintosh";
	}
}

/*
 * Basilisk II emulates a 68030 without its MMU and none of a Mac's chips.
 * The kernel for real Macs has nothing to work with there; a disk for
 * Basilisk II carries a different kernel (S2_FLAG_BASILISK), which in turn
 * runs nowhere else. See basilisk_rom.h for how the patched ROM is spotted.
 */
#include "basilisk_rom.h"

static bool basilisk_rom(u32 rombase)
{
	return basilisk_rom_at((const volatile u8 *)rombase);
}

/*
 * The Macintosh IIfx keeps its serial chip behind an "IOP": a 6502 with a
 * program of its own, which the main CPU talks to in messages. Linux does
 * not speak to it. It needs the chip itself, which the IOP lets through
 * when its program sets "bypass" mode -- and leaves getting there to the
 * boot loader (arch/m68k/mac/iop.c says as much). Without it the kernel
 * stops dead at the first character it tries to print.
 *
 * So give the IOP a new program: one that turns bypass on and then does
 * nothing. Stop it, write the program and the 6502's vectors to the top of
 * its memory through the shared-memory window, and let it go again.
 */
#define IIFX_SCC_IOP		0x50F04000
#define IOP_RAM_ADDR_HI		0	/* registers, as byte offsets */
#define IOP_RAM_ADDR_LO		2
#define IOP_STATUS_CTRL		4
#define IOP_RAM_DATA		8
#define IOP_BYPASS		0x01	/* status: the chip is let through */
#define IOP_AUTOINC		0x02	/* the RAM address counts up by itself */
#define IOP_RUN			0x04	/* clear to hold the 6502 in reset */
#define IOP_PROGRAM_ADDR	0x7FF0

static void iop_scc_bypass(u32 base)
{
	static const u8 program[16] = {
		0xA9, 0x01,		/* 7FF0: lda #$01 */
		0x8D, 0x30, 0xF0,	/*       sta $F030   serial control: bypass */
		0x4C, 0xF5, 0x7F,	/* 7FF5: jmp $7FF5 */
		0x40, 0x00,		/* 7FF8: rti */
		0xF8, 0x7F,		/* 7FFA: NMI vector */
		0xF0, 0x7F,		/* 7FFC: reset vector */
		0xF8, 0x7F,		/* 7FFE: IRQ vector */
	};
	volatile u8 *iop = (volatile u8 *)base;
	u32 i;

	if (iop[IOP_STATUS_CTRL] & IOP_BYPASS)
		return;		/* set up that way already (Serial Switch) */
	iop[IOP_STATUS_CTRL] = IOP_AUTOINC;
	iop[IOP_RAM_ADDR_HI] = IOP_PROGRAM_ADDR >> 8;
	iop[IOP_RAM_ADDR_LO] = IOP_PROGRAM_ADDR & 0xFF;
	for (i = 0; i < sizeof(program); i++)
		iop[IOP_RAM_DATA] = program[i];
	iop[IOP_STATUS_CTRL] = IOP_RUN | IOP_AUTOINC;
}

/*
 * RAM above what the ROM reported. Call with translation off.
 *
 * Only done on request (S2_FLAG_PROBE), as a way of finding out: the ROMs
 * this was tried on report all the RAM there is in MemTop. That includes
 * the SE/30's, even though its Memory Manager stops at 8 MB in 24-bit mode
 * (that limit shows in BufPtr, not in MemTop).
 *
 * Assuming RAM is decoded contiguously from 0, walk up a megabyte at a time
 * and test the last long of each: it is memory if it holds a value while
 * something else is driven onto the data bus, and the value did not also
 * appear lower down (which would make it a mirror of memory already
 * counted). The original contents are put back either way. Where there is
 * nothing, the access may also be refused outright (a bus error): try_read
 * and try_write turn that into an answer.
 */
#define PROBE_STEP	0x100000
#define PROBE_LIMIT	0x08000000	/* 128 MB: eight 16 MB SIMMs */

static volatile u32 bus_scrub;

static u32 probe_ram(u32 known)
{
	u32 a, b;

	for (a = known; a < PROBE_LIMIT; a += PROBE_STEP) {
		volatile u32 *p = (volatile u32 *)(a + PROBE_STEP - 4);
		u32 pattern = 0x5AFEC0DE ^ a, old, got;
		bool held, mirror = false;

		if (!try_read(p, &old) || !try_write(p, pattern))
			break;
		bus_scrub = ~pattern;
		held = try_read(p, &got) && got == pattern;
		for (b = 0; held && b < a && !mirror; b += PROBE_STEP)
			mirror = *(volatile u32 *)(b + PROBE_STEP - 4) == pattern;
		try_write(p, old);
		if (!held || mirror)
			break;
	}
	return a;
}

/*
 * The first address below top that the 68030's MMU does not map onto
 * itself, or top if there is none.
 *
 * Looked at in 32-bit mode: that is the map in force when we turn
 * translation off, and the only one in which every table can be read.
 */
static u32 first_moved(u32 top)
{
	struct mmu030_regs regs;
	u32 mode = enter32(), addr, phys, step;

	cpu030_read_mmu(&regs);
	step = 1u << ((regs.tc >> 20) & 15);
	if (step < 0x1000)
		step = 0x1000;
	for (addr = 0; addr < top; addr += step)
		if (!mmu030_translate(&regs, addr, &phys) || phys != addr)
			break;
	leave32(mode);
	return addr < top ? addr : top;
}

/*
 * The kernel maps a 68030's memory a quarter of a megabyte at a time, and
 * loses count if it is not given a whole number of those
 * (arch/m68k/mm/motorola.c, map_node).
 */
#define RAM_GRANULE	0x40000

/*
 * A Mac with no screen still has to tell the kernel about one. The kernel's
 * first code draws its progress on the Mac's screen without asking whether
 * there is any (arch/m68k/kernel/head.S, with CONFIG_EARLY_PRINTK): given
 * no screen it clears half a megabyte from address 0, itself included.
 *
 * So make one up that nobody sees: a compact Mac's worth of pixels at the
 * top of RAM, which the kernel is then not told it has. Returns what is
 * left of the RAM. (It is 22 KB of pixels; what is taken off is a whole
 * RAM_GRANULE.)
 */
static u32 headless_screen(u32 ram)
{
	ram -= RAM_GRANULE;
	scr.base = (u8 *)ram;
	scr.depth = 1;
	scr.width = SCREEN_MIN_WIDTH;
	scr.height = SCREEN_MIN_HEIGHT;
	scr.rowbytes = SCREEN_MIN_WIDTH / 8;
	return ram;
}

/* ---- bootinfo: tag, size, data records, ended by BI_LAST ---- */
static u8 *bi_next;

static void bi_add(u16 tag, const void *data, u32 len)
{
	u32 size = (4 + len + 3) & ~3;

	memset(bi_next, 0, size);
	((u16 *)bi_next)[0] = tag;
	((u16 *)bi_next)[1] = size;
	memcpy(bi_next + 4, data, len);
	bi_next += size;
}

static void bi_long(u16 tag, u32 value)
{
	bi_add(tag, &value, 4);
}

/* Seconds between the Mac epoch (1904) and the Unix epoch (1970). */
#define MAC_TO_UNIX_TIME	2082844800u

static void show_environment(u32 cpu, bool pmmu, u32 moved, u32 memtop)
{
	at(2, DETAIL_ROW);
	print("ROM ");
	print_hex(ROM_VERSION, 4);
	print(" at ");
	print_hex(ROMBase, 8);
	print("  box ");
	print_dec(BoxFlag);
	print("  CPU ");
	print_dec(cpu);
	print("  MMU ");
	print_dec(MMUType);
	print(MMU32bit ? " 32-bit" : " 24-bit");
	print("  HW ");
	print_hex(HWCfgFlags, 4);

	at(2, DETAIL_ROW + 1);
	print("MemTop ");
	print_hex(MemTop, 8);
	print("  BufPtr ");
	print_hex(BufPtr, 8);
	print("  SysZone ");
	print_hex(SysZone, 8);

	at(2, DETAIL_ROW + 2);
	print("ROM stack ");
	print_hex(s2_header.rom_sp, 8);
	print("  first stage at ");
	print_hex(s2_header.rom_pc, 8);
	print("  SR ");
	print_hex(get_sr(), 4);

	at(2, DETAIL_ROW + 3);
	print("Screen ");
	print_hex((u32)scr.base, 8);
	putch(' ');
	print_dec(scr.width);
	putch('x');
	print_dec(scr.height);
	putch('x');
	print_dec(scr.depth);
	print(" row ");
	print_dec(scr.rowbytes);
	print("  ScrnBase ");
	print_hex(ScrnBase, 8);

	at(2, DETAIL_ROW + 4);
	print("SCC ");
	print_hex(SCCRd, 8);
	print("  VIA1 ");
	print_hex(VIA1Base, 8);
	if (s2_header.boot_kind == S2_BOOT_SCSI) {
		print("  SCSI ID ");
		print_dec(s2_header.scsi_id);
	} else {
		print("  drive ");
		print_dec(s2_header.drive);
		print(" driver -");
		print_dec(-s2_header.refnum);
	}

	at(2, DETAIL_ROW + 5);
	if (cpu == 4) {
		u32 regs[7];

		cpu040_read_mmu(regs);
		print("TC ");
		print_hex(regs[0], 4);
		print(" URP ");
		print_hex(regs[1], 8);
		print(" SRP ");
		print_hex(regs[2], 8);
		print(" ITT0 ");
		print_hex(regs[3], 8);
		print(" DTT0 ");
		print_hex(regs[5], 8);
	} else if (pmmu) {
		struct mmu030_regs regs;

		cpu030_read_mmu(&regs);
		print("TC ");
		print_hex(regs.tc, 8);
		print(" CRP ");
		print_hex(regs.crp[0], 8);
		putch(' ');
		print_hex(regs.crp[1], 8);
		print(" TT0 ");
		print_hex(regs.tt0, 8);
		print(" TT1 ");
		print_hex(regs.tt1, 8);

		at(2, DETAIL_ROW + 6);
		if (moved < memtop) {
			print("RAM at ");
			print_hex(moved, 8);
			print(" is not mapped onto itself");
		} else {
			print("RAM is mapped onto itself");
		}
	} else {
		print("No address translation to turn off");
	}
}

/*
 * Wait for the mouse button or a key, so that the screen can be read. The
 * ROM's interrupt handlers keep these globals up to date, which is why this
 * has to happen before we take the machine over.
 */
static void wait_for_user(void)
{
	status("Paused: click the mouse or press a key to go on");
	while ((MBState & 0x80) && !KeyMap(0) &&
	       !(KeyMap(1) & ~KEYMAP_CAPS_LOCK) && !KeyMap(2) && !KeyMap(3))
		;
}

void stage2_main(void)
{
	struct s2_header *h = &s2_header;
	u32 comp_len = (h->image_len + SECTOR_SIZE - 1) & ~(SECTOR_SIZE - 1);
	u32 fpu = 0, ram, tc = 0;
	struct mem_info mem;

	/*
	 * Everything we need from the ROM's globals, read while they are
	 * certainly still there.
	 */
	u32 cpu = CPUFlag;
	u32 model = BoxFlag + 6;
	u32 memtop = MemTop;
	u32 sccbase = SCCRd;
	u32 rombase = ROMBase;
	u32 ascbase = ASCBase;
	u32 boottime = Time - MAC_TO_UNIX_TIME;
	bool rom24 = ROM_VERSION == ROM_MAC_II;
	bool basilisk = basilisk_rom(rombase);
	bool pmmu = cpu == 3 && try_pmove(&tc) && (tc & MMU030_TC_ENABLE);
	u32 moved;

	mode24 = !MMU32bit;
	screen_init();
#ifdef STAGE2_SPLASH
	splash_on = (h->flags & S2_FLAG_SPLASH) &&
		    !(h->flags & (S2_FLAG_VERBOSE | S2_FLAG_PAUSE)) &&
		    scr.depth;
	if (splash_on) {
		splash_lo = 0;
		splash_hi = 25;
		splash_begin(0, "Reading startup disk\xE2\x80\xA6");
	} else
#endif
	{
		if (scr.depth)
			screen_clear();
		at(2, 1);
		print("se30-linux for the ");
		print(model_name(model));
		if (basilisk)
			print(" in Basilisk II");
		at(2, 2);
		print(cpu == 4 ? "68040, " : "68030, ");
		print_dec(memtop >> 20);
		print(" MB seen by the ROM");
	}

	moved = pmmu ? first_moved(memtop) : memtop;
	if (h->flags & S2_FLAG_VERBOSE)
		show_environment(cpu, pmmu, moved, memtop);

	if (cpu != 3 && cpu != 4)
		fail("needs a 68030 or 68040", cpu);
	if (memtop < LAYOUT_TOP)
		fail("needs 8 MB of RAM", 0);
	/* The kernel on this disk, and the kind of machine it is for. */
	if (h->flags & S2_FLAG_BASILISK) {
		if (!basilisk)
			fail("this disk is for the Basilisk II emulator", 0);
	} else if (basilisk) {
		fail("Basilisk II needs the linux-basilisk disk", 0);
	} else if (cpu == 3 && !try_pmove(&tc)) {
		fail("this 68030 has no MMU, which Linux needs", 0);
	}
	if (h->kernel_end + 0x10000 > KERNEL_LIMIT ||
	    COMP_ADDR + comp_len > COMP_LIMIT)
		fail("image too big for the loader", 0);
	/*
	 * We are about to turn address translation off and carry on at the
	 * same addresses, and to tell the kernel that RAM starts at 0. Both
	 * are wrong on a Mac whose ROM moved RAM about (IIci, IIsi): stop
	 * rather than crash.
	 *
	 * The ROM of the SE/30, IIx and IIcx is known not to: its 32-bit
	 * map puts every address where it says (test/mmu030_test.c checks
	 * the walk against that ROM's own tables). There the verdict is
	 * shown but not acted on, so that a mistake in the table walk
	 * cannot keep the very machines this is for from starting.
	 */
	if (moved < memtop && !rom24)
		fail("this Mac's memory layout is not supported", model);

	status("Reading the disk");
	disk_read((u8 *)COMP_ADDR, h->image_off, comp_len);

	if (h->flags & S2_FLAG_PAUSE)
		wait_for_user();

	/*
	 * No more Mac OS from here on: its low memory is about to be
	 * overwritten by the kernel. Addresses mean what they say from now.
	 */
	irq_off();
	if (mode24) {
		swap_mmu_mode(1);
		mode24 = false;
	}

	/*
	 * Turn the sound chip off. The ROM leaves it running after the
	 * startup chime, asking for more samples by interrupt. Linux has no
	 * driver for it, and on the Quadras, where it has an interrupt level
	 * to itself under the scheme Linux selects, the kernel would be
	 * flooded with interrupts nobody handles. (Only where the ROM says
	 * the chip is at a real I/O address.)
	 */
	if ((ascbase & 0xFFF00000) == 0x50F00000)
		*(volatile u8 *)(ascbase + ASC_MODE) = 0;
	if (model == MAC_MODEL_IIFX)
		iop_scc_bypass(IIFX_SCC_IOP);

	status("Unpacking");
	if (splash_on)
		splash_stage(25, 45, "Unpacking system\xE2\x80\xA6");
	else
		bar(0, 1);
	unpack_to = (u8 *)KERNEL_ADDR;
	if (unpack((u8 *)COMP_ADDR, h->image_len) ||
	    unpack_done != h->image_raw)
		fail("image did not unpack", 0);
	memset((u8 *)KERNEL_ADDR + h->image_raw, 0,
	       h->kernel_end - KERNEL_ADDR - h->image_raw);

	status("Starting Linux");
	if (splash_on)
		splash_advance(48, "Starting System 8\xE2\x80\xA6");

	/* FPU: fnop traps without one; a 6888x is told apart by its frame. */
	if (try_fnop()) {
		if (cpu == 4)
			fpu = FPU_68040;
		else
			fpu = fpu_frame_size() == 0x38 ? FPU_68882 : FPU_68881;
	}

	/*
	 * Translation and caches off. An emulated CPU may have no MMU at
	 * all, in which case pmove traps and there is nothing to turn off.
	 */
	if (cpu == 4) {
		cpu040_caches_off();
		cpu040_mmu_off();
	} else {
		cpu030_caches_off();
		if (try_pmove(&tc))
			cpu030_mmu_off();
	}

	ram = memtop;
	if (h->flags & S2_FLAG_PROBE)
		ram = probe_ram(memtop & ~(PROBE_STEP - 1));
	if (ram < memtop)
		ram = memtop;
	ram &= ~(RAM_GRANULE - 1);
	if (!scr.depth)
		ram = headless_screen(ram);

	bi_next = (u8 *)h->kernel_end;
	bi_long(BI_MACHTYPE, MACH_MAC);
	bi_long(BI_CPUTYPE, cpu == 4 ? CPU_68040 : CPU_68030);
	bi_long(BI_MMUTYPE, cpu == 4 ? MMU_68040 : MMU_68030);
	bi_long(BI_FPUTYPE, fpu);
	mem.addr = 0;
	mem.size = ram;
	bi_add(BI_MEMCHUNK, &mem, sizeof(mem));
	bi_long(BI_MAC_MODEL, model);
	bi_long(BI_MAC_CPUID, cpu == 4 ? CPUB_68040 : CPUB_68030);
	bi_long(BI_MAC_MEMSIZE, ram >> 20);
	bi_long(BI_MAC_VADDR, (u32)scr.base);
	bi_long(BI_MAC_VLOGICAL, (u32)scr.base);
	bi_long(BI_MAC_VDEPTH, scr.depth);
	bi_long(BI_MAC_VROW, scr.rowbytes);
	bi_long(BI_MAC_VDIM, scr.height << 16 | scr.width);
	bi_long(BI_MAC_SCCBASE, sccbase);
	bi_long(BI_MAC_ROMBASE, rombase);
	bi_long(BI_MAC_BTIME, boottime);
	bi_long(BI_MAC_GMTBIAS, 0);
	bi_add(BI_COMMAND_LINE, h->cmdline, str_len(h->cmdline) + 1);
	bi_add(BI_LAST, NULL, 0);

	start_kernel(h->kernel_entry);
}
