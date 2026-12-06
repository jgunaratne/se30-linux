// SPDX-License-Identifier: GPL-2.0
/*
 * Linux on Basilisk II: vectors, the interrupt, and with it the timer.
 *
 * Basilisk II has one interrupt, level 1. Its ROM patches make that a call
 * of one opcode, and so does this handler. The opcode clears the interrupt
 * and does whatever raised it, all inside the emulator, and all of it only
 * once "Mac OS has started", for which it looks at B2_WARM_START:
 *
 *   - 60 times a second: counts the tick in B2_TICKS, collects the host's
 *     keyboard and mouse events, brings the window up to date, and has the
 *     CPU run a Mac OS trap from the stack (see basilisk_linea in entry.S);
 *   - for each key event: calls the handler named in the table that
 *     B2_ADB_BASE points to, which is basilisk_adb_key, and for mouse
 *     buttons the one after it;
 *   - for each packet that arrived: calls the handler the Ethernet driver
 *     named for its protocol, basilisk_ether_packet (ether.c).
 *
 * So the keyboard driver and the Ethernet driver's receiving half both run
 * from inside basilisk_interrupt() below, by way of the emulator.
 *
 * The count in B2_TICKS is what drives the kernel's timer. For the time
 * between ticks there is the host's clock, through an opcode of its own.
 */

#include <linux/bitops.h>
#include <linux/clocksource.h>
#include <linux/cpu.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/kernel.h>
#include <linux/timekeeping.h>
#include <linux/timex.h>

#include <asm/basilisk.h>
#include <asm/machdep.h>
#include <asm/traps.h>

/* 68000/entry.S */
asmlinkage void system_call(void);
asmlinkage irqreturn_t bad_interrupt(int, void *);
asmlinkage irqreturn_t inthandler1(void);
void process_int(int vec, struct pt_regs *fp);

/* The piece of Mac OS's ADB data that the emulator looks at. */
static u32 basilisk_adb_table[B2_ADB_TABLE_SIZE / sizeof(u32)];

/* 68000/entry.S hands the autovectors for levels 1-7 in as 65-71. */
void process_int(int vec, struct pt_regs *fp)
{
	do_IRQ(vec - 64, fp);
}

static irqreturn_t basilisk_interrupt(int irq, void *dev_id)
{
	u32 ticks = b2_lowmem(B2_TICKS);
	unsigned long flags;

	basilisk_irq_op();

	ticks = b2_lowmem(B2_TICKS) - ticks;
	if (ticks) {
		local_irq_save(flags);
		legacy_timer_tick(ticks);
		local_irq_restore(flags);
	}
	if (basilisk_quit)
		basilisk_power_off();
	return IRQ_HANDLED;
}

static u64 basilisk_clocksource_read(struct clocksource *cs)
{
	return basilisk_microseconds_op();
}

/*
 * Fast-changing entropy counter for try_to_generate_entropy() and IRQ mixing.
 * Basilisk II's microsecond clock alone ticks at 1 MHz, slower than an x86
 * host can poll it, so random.c's 8192-sample trial would otherwise bail out
 * (at HZ=60, MAX_SAMPLES_PER_BIT is 4) and leave getrandom() blocked for
 * minutes. Combining a call counter with the rotated host microsecond clock
 * lets the kernel's timer-jitter loop measure emulated iterations between
 * asynchronous host 60 Hz ticks and initialise the CRNG in ~4 seconds.
 */
static unsigned long basilisk_random_get_entropy(void)
{
	static unsigned long count;
	u32 us = basilisk_microseconds_op();

	return ++count ^ ror32(us, 16);
}

static struct clocksource basilisk_clocksource = {
	.name	= "basilisk",
	.rating	= 250,
	.read	= basilisk_clocksource_read,
	.mask	= CLOCKSOURCE_MASK(32),
	.flags	= CLOCK_SOURCE_IS_CONTINUOUS,
};

void __init basilisk_sched_init(void)
{
	basilisk_adb_table[B2_ADB_KEY_HANDLER / sizeof(u32)] =
		(u32)basilisk_adb_key;
	basilisk_adb_table[B2_ADB_MOUSE_HANDLER / sizeof(u32)] =
		(u32)basilisk_adb_mouse;
	b2_lowmem(B2_ADB_BASE) = (u32)basilisk_adb_table;
	b2_lowmem(B2_WARM_START) = B2_WARM_START_MAGIC;

	if (request_irq(BASILISK_IRQ, basilisk_interrupt, IRQF_TIMER,
			"Basilisk II", NULL))
		pr_err("Basilisk II: cannot get the interrupt\n");

	if (basilisk_opcodes_known) {
		clocksource_register_hz(&basilisk_clocksource, USEC_PER_SEC);
		mach_random_get_entropy = basilisk_random_get_entropy;
	}
}

void __init trap_init(void)
{
	int i;

	/* Leave none of the ROM's handlers in place. */
	for (i = 0; i < 256; i++)
		_ramvec[i] = (e_vector)bad_interrupt;

	basilisk_trap_init();
	_ramvec[VEC_INT1] = (e_vector)inthandler1;
	_ramvec[VEC_SYS] = system_call;
}

/* The emulator has nothing to mask the interrupt with but the CPU itself. */
static void basilisk_irq_noop(struct irq_data *d)
{
}

static struct irq_chip basilisk_irq_chip = {
	.name		= "Basilisk II",
	.irq_mask	= basilisk_irq_noop,
	.irq_unmask	= basilisk_irq_noop,
};

void __init init_IRQ(void)
{
	int i;

	for (i = 0; i < NR_IRQS; i++)
		irq_set_chip_and_handler(i, &basilisk_irq_chip,
					 handle_level_irq);
}
