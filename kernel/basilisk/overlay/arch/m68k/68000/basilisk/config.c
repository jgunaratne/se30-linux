// SPDX-License-Identifier: GPL-2.0
/*
 * Linux on Basilisk II: machine set-up, the first console, clock and power.
 *
 * The kernel is started by the Macintosh boot loader of this project, from
 * a disk the Mac's ROM boots, with the bootinfo records the Macintosh port
 * of the kernel gets: after the kernel's last byte, they tell the size of
 * the RAM, where the screen is, and the command line.
 *
 * What Basilisk II lets a kernel do, other than run on its CPU:
 *
 *   Screen     A frame buffer, one bit per pixel when the Mac starts. It is
 *              plain memory; the emulator copies it to its window by itself.
 *   Interrupt  One, level 1, raised 60 times a second, when a key is
 *              pressed and when a packet arrives. It stays raised until
 *              the handler runs the emulator's interrupt opcode, which
 *              does the rest: see ints.c.
 *   Keyboard   Through that opcode, which calls a routine of ours: kbd.c.
 *   Ethernet   Likewise for what arrives; opcodes for the rest: ether.c.
 *   Clock      The emulator keeps Mac OS's seconds counter current, and
 *              has an opcode for the host's clock in microseconds.
 *   Power      An opcode quits the emulator.
 *
 * Mac OS itself is gone by the time the kernel runs: the loader has put the
 * kernel on top of it. Of its memory the emulator still uses the handful of
 * low addresses listed in asm/basilisk.h.
 */

#include <linux/console.h>
#include <linux/font.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/reboot.h>
#include <linux/rtc.h>
#include <linux/string.h>
#include <linux/time.h>

#include <asm/basilisk.h>
#include <asm/bootinfo.h>
#include <asm/bootinfo-mac.h>
#include <asm/machdep.h>
#include <asm/page.h>
#include <asm/sections.h>
#include <asm/setup.h>
#include <asm/traps.h>

/* Seconds from the Mac's epoch, 1904, to Unix's, 1970. */
#define MAC_EPOCH_OFFSET	2082844800UL

struct basilisk_screen basilisk_screen;
unsigned long basilisk_rombase;
static unsigned long basilisk_mac_model;

/* Set to have the interrupt handler quit the emulator. */
bool basilisk_quit;

/* Where a line A instruction in a program goes: see entry.S. */
unsigned long basilisk_user_linea;

/* (vector, handler) pairs, zero-terminated (mackerel_entry.S) */
extern const unsigned long mackerel_trap_table[];

/*
 * Whether the emulator numbers its opcodes the way this code has them. The
 * interrupt opcode can be checked, and is taken from the ROM anyway; the
 * others that are only used if it is as expected are used on trust.
 */
bool basilisk_opcodes_known;

static u32 basilisk_boot_time;

/*
 * The first console: text painted straight into the frame buffer, white on
 * black like the frame buffer console that takes over from it (fb.c), so
 * that whatever goes wrong before then can be read. It needs a screen with
 * one bit per pixel and the kernel's 8x16 font, whose characters are then a
 * byte wide.
 */
#define BCON_FONT_HEIGHT	16

static struct {
	u8 *base;
	const u8 *font;
	unsigned int rowbytes;
	unsigned int cols;
	unsigned int rows;
	unsigned int col;
	unsigned int row;
} bcon;

static void bcon_newline(void)
{
	unsigned int line = bcon.rowbytes * BCON_FONT_HEIGHT;

	bcon.col = 0;
	if (bcon.row + 1 < bcon.rows) {
		bcon.row++;
		return;
	}
	memmove(bcon.base, bcon.base + line, line * (bcon.rows - 1));
	memset(bcon.base + line * (bcon.rows - 1), 0xff, line);
}

static void bcon_putc(unsigned char c)
{
	const u8 *glyph = bcon.font + c * BCON_FONT_HEIGHT;
	u8 *dst;
	int y;

	if (c == '\n') {
		bcon_newline();
		return;
	}
	if (c == '\r') {
		bcon.col = 0;
		return;
	}
	if (bcon.col >= bcon.cols)
		bcon_newline();
	dst = bcon.base + bcon.row * BCON_FONT_HEIGHT * bcon.rowbytes + bcon.col;
	for (y = 0; y < BCON_FONT_HEIGHT; y++, dst += bcon.rowbytes)
		*dst = ~glyph[y];	/* a set bit is a black pixel */
	bcon.col++;
}

static void bcon_write(struct console *con, const char *s, unsigned int n)
{
	while (n--)
		bcon_putc(*s++);
}

static struct console basilisk_early_console = {
	.name	= "b2early",
	.write	= bcon_write,
	.flags	= CON_PRINTBUFFER,
	.index	= -1,
};

static void __init basilisk_early_console_start(void)
{
	const struct basilisk_screen *scr = &basilisk_screen;

	if (!IS_ENABLED(CONFIG_FONT_8x16) || !scr->base || scr->depth != 1)
		return;
#ifdef CONFIG_FONT_8x16
	bcon.font = font_vga_8x16.data;
#endif
	bcon.base = (u8 *)scr->base;
	bcon.rowbytes = scr->rowbytes;
	bcon.cols = scr->width / 8;
	bcon.rows = scr->height / BCON_FONT_HEIGHT;
	memset(bcon.base, 0xff, scr->rowbytes * scr->height);
	register_console(&basilisk_early_console);
}

/* The frame buffer console is about to draw on the same screen. */
void basilisk_early_console_stop(void)
{
	if (bcon.base)
		unregister_console(&basilisk_early_console);
}

/* It did not, after all. */
void basilisk_early_console_resume(void)
{
	if (bcon.base)
		register_console(&basilisk_early_console);
}

/*
 * The boot loader's records. Without them (something else started the
 * kernel) there is no screen, and the RAM is what the kernel was configured
 * for.
 */
static void __init basilisk_parse_bootinfo(char *command, int len)
{
	const struct bi_record *bi = (const struct bi_record *)_end;
	unsigned long ram = 0;

	if (be16_to_cpu(bi->tag) != BI_MACHTYPE ||
	    be32_to_cpu(bi->data[0]) != MACH_MAC)
		return;

	while (be16_to_cpu(bi->tag) != BI_LAST && be16_to_cpu(bi->size)) {
		u32 value = be32_to_cpu(bi->data[0]);

		switch (be16_to_cpu(bi->tag)) {
		case BI_MEMCHUNK:	/* address (0), then size */
			if (!value && !ram)
				ram = be32_to_cpu(bi->data[1]);
			break;
		case BI_COMMAND_LINE:
			strscpy(command, (const char *)bi->data, len);
			break;
		case BI_MAC_MODEL:
			basilisk_mac_model = value;
			break;
		case BI_MAC_VADDR:
			basilisk_screen.base = value;
			break;
		case BI_MAC_VDEPTH:
			basilisk_screen.depth = value;
			break;
		case BI_MAC_VROW:
			basilisk_screen.rowbytes = value;
			break;
		case BI_MAC_VDIM:
			basilisk_screen.width = value & 0xffff;
			basilisk_screen.height = value >> 16;
			break;
		case BI_MAC_ROMBASE:
			basilisk_rombase = value;
			break;
		}
		bi = (const void *)bi + be16_to_cpu(bi->size);
	}

	if (ram > (unsigned long)_end) {
		_ramend = ram & PAGE_MASK;
		memory_end = _ramend;
	}
}

/*
 * The interrupt opcode is taken from the ROM, where Basilisk II patched it
 * into the 60 Hz handler: two NOPs, a 0x71xx opcode, and "tst.l %d0". If it
 * is not the one this code knows, the opcodes for idling and for the host's
 * clock are not likely to be either: the kernel then does without those two.
 */
static void __init basilisk_find_opcodes(void)
{
	if (basilisk_rombase) {
		const u16 *op = (const u16 *)(basilisk_rombase + B2_ROM_IRQ_PATCH);

		if (op[0] == 0x4e71 && op[1] == 0x4e71 &&
		    (op[2] & 0xff00) == 0x7100 && op[3] == 0x4a80)
			basilisk_irq_opcode = op[2];
	}
	basilisk_opcodes_known = basilisk_irq_opcode == B2_OP_IRQ;
}

/*
 * Memory for the emulator, which asks Mac OS for some when it needs to keep
 * something where the CPU can see it (see basilisk_linea in entry.S). It
 * asks twice, for its Ethernet code's data (76 bytes) and for a buffer to
 * receive packets in (1516), and gives nothing back.
 */
static u8 basilisk_mac_heap[4096] __aligned(4);
static unsigned int basilisk_mac_heap_used;

asmlinkage unsigned long basilisk_newptr(unsigned long size)
{
	unsigned long block;

	size = ALIGN(size, 4);
	if (size > sizeof(basilisk_mac_heap) - basilisk_mac_heap_used)
		return 0;
	block = (unsigned long)basilisk_mac_heap + basilisk_mac_heap_used;
	basilisk_mac_heap_used += size;
	return block;
}

/* Exception vectors: the Mackerel boards' stubs, then where we differ. */
void __init basilisk_trap_init(void)
{
	const unsigned long *p;

	for (p = mackerel_trap_table; *p; p += 2)
		_ramvec[p[0]] = (e_vector)p[1];
	basilisk_user_linea = (unsigned long)_ramvec[VEC_LINE10];
	for (p = basilisk_trap_table; *p; p += 2)
		_ramvec[p[0]] = (e_vector)p[1];

	/* The emulator's low memory that shares an address with a vector. */
	b2_lowmem(B2_EVENT_QUEUE) = 0;
	b2_lowmem(B2_TICKS) = 0;
	b2_lowmem(B2_TIME) = basilisk_boot_time;
}

void basilisk_idle(void)
{
	if (basilisk_opcodes_known) {
		local_irq_enable();
		basilisk_idle_op();
	} else {
		__asm__("stop #0x2000" : : : "cc");
	}
}

/*
 * The clock is the host's: Basilisk II writes the time, as Mac OS counts
 * it, to B2_TIME once a second. It is local time, which is what a Mac's
 * clock keeps.
 */
static int basilisk_hwclk(int set, struct rtc_time *t)
{
	struct tm tm;

	if (set)
		return -EOPNOTSUPP;

	time64_to_tm((time64_t)b2_lowmem(B2_TIME) - MAC_EPOCH_OFFSET, 0, &tm);
	t->tm_sec = tm.tm_sec;
	t->tm_min = tm.tm_min;
	t->tm_hour = tm.tm_hour;
	t->tm_mday = tm.tm_mday;
	t->tm_mon = tm.tm_mon;
	t->tm_year = tm.tm_year;
	t->tm_wday = tm.tm_wday;
	t->tm_yday = tm.tm_yday;
	return 0;
}

void basilisk_power_off(void)
{
	local_irq_disable();
	basilisk_shutdown_op();
}

/*
 * Halted, the window should stay as it is until it is closed. Both the
 * window's contents and its close button are seen to by the interrupt
 * handler, so that carries on.
 */
static void basilisk_halt(void)
{
	local_irq_enable();
	for (;;)
		basilisk_idle();
}

/* A reset is what the emulator's CPU does when it is switched on. */
static void basilisk_reset(void)
{
	local_irq_disable();
	if (!basilisk_rombase)
		basilisk_shutdown_op();
	/* Mac OS has not started: keep the emulator from calling us. */
	b2_lowmem(B2_WARM_START) = 0;
	b2_lowmem(B2_ADB_BASE) = 0;
	basilisk_restart(basilisk_rombase + B2_ROM_RESET_ENTRY);
}

static const char * __init basilisk_model_name(unsigned long model)
{
	switch (model) {
	case MAC_MODEL_II:	return "Macintosh II";
	case MAC_MODEL_IIX:	return "Macintosh IIx";
	case MAC_MODEL_IICX:	return "Macintosh IIcx";
	case MAC_MODEL_SE30:	return "Macintosh SE/30";
	case MAC_MODEL_IICI:	return "Macintosh IIci";
	case MAC_MODEL_IIFX:	return "Macintosh IIfx";
	case MAC_MODEL_IISI:	return "Macintosh IIsi";
	case MAC_MODEL_Q700:	return "Quadra 700";
	case MAC_MODEL_Q800:	return "Quadra 800";
	case MAC_MODEL_Q900:	return "Quadra 900";
	case MAC_MODEL_Q950:	return "Quadra 950";
	default:		return "Macintosh";
	}
}

void __init config_BSP(char *command, int len)
{
	basilisk_clear_vbr();
	basilisk_boot_time = b2_lowmem(B2_TIME);
	basilisk_parse_bootinfo(command, len);
	basilisk_find_opcodes();
	basilisk_reset_op();

	/* Early, so that a fault during start-up is reported. */
	basilisk_trap_init();
	basilisk_early_console_start();

	pr_info("Basilisk II (%s): %lu MB of RAM, ROM at %#lx, screen %ux%u at %#lx\n",
		basilisk_model_name(basilisk_mac_model), memory_end >> 20,
		basilisk_rombase, basilisk_screen.width,
		basilisk_screen.height, basilisk_screen.base);
	if (!basilisk_opcodes_known)
		pr_warn("Basilisk II: unknown opcode %#x for interrupts in the ROM\n",
			basilisk_irq_opcode);

	mach_sched_init = basilisk_sched_init;
	mach_hwclk = basilisk_hwclk;
	mach_reset = basilisk_reset;
	mach_halt = basilisk_halt;
	register_platform_power_off(basilisk_power_off);
}
