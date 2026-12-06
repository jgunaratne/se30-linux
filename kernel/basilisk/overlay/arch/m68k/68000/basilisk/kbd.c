// SPDX-License-Identifier: GPL-2.0
/*
 * Linux on Basilisk II: the keyboard.
 *
 * Basilisk II turns the host's key presses into the codes of an Apple
 * keyboard and, from its interrupt opcode, hands each one to what it takes
 * to be Mac OS's ADB handler for the keyboard. That is basilisk_adb_key in
 * entry.S, which calls basilisk_key_event() here: so this runs inside the
 * interrupt handler (ints.c), and passes the keys on as an input device.
 *
 * Two keys are special:
 *
 *   Caps Lock  Reported the way a Mac keyboard's latching key works: "down"
 *              when the lock goes on and "up" when it goes off. Linux keeps
 *              track of the lock itself and wants a key press each time.
 *   Power      There is no such key on the host: this is the close button
 *              of the emulator's window. It switches the machine off, which
 *              makes the emulator quit.
 */

#include <linux/init.h>
#include <linux/input.h>
#include <linux/kernel.h>
#include <linux/panic.h>
#include <linux/reboot.h>
#include <linux/workqueue.h>

#include <asm/basilisk.h>

#define B2_KEY_CAPS_LOCK	0x39
#define B2_KEY_POWER		0x7f
#define B2_KEY_RELEASED		0x80	/* added to the code of a key going up */

/* Apple keyboard codes to Linux key codes, as in drivers/macintosh/adbhid.c. */
static const u16 basilisk_keycodes[128] = {
	[0x00] = KEY_A,
	[0x01] = KEY_S,
	[0x02] = KEY_D,
	[0x03] = KEY_F,
	[0x04] = KEY_H,
	[0x05] = KEY_G,
	[0x06] = KEY_Z,
	[0x07] = KEY_X,
	[0x08] = KEY_C,
	[0x09] = KEY_V,
	[0x0a] = KEY_102ND,
	[0x0b] = KEY_B,
	[0x0c] = KEY_Q,
	[0x0d] = KEY_W,
	[0x0e] = KEY_E,
	[0x0f] = KEY_R,
	[0x10] = KEY_Y,
	[0x11] = KEY_T,
	[0x12] = KEY_1,
	[0x13] = KEY_2,
	[0x14] = KEY_3,
	[0x15] = KEY_4,
	[0x16] = KEY_6,
	[0x17] = KEY_5,
	[0x18] = KEY_EQUAL,
	[0x19] = KEY_9,
	[0x1a] = KEY_7,
	[0x1b] = KEY_MINUS,
	[0x1c] = KEY_8,
	[0x1d] = KEY_0,
	[0x1e] = KEY_RIGHTBRACE,
	[0x1f] = KEY_O,
	[0x20] = KEY_U,
	[0x21] = KEY_LEFTBRACE,
	[0x22] = KEY_I,
	[0x23] = KEY_P,
	[0x24] = KEY_ENTER,
	[0x25] = KEY_L,
	[0x26] = KEY_J,
	[0x27] = KEY_APOSTROPHE,
	[0x28] = KEY_K,
	[0x29] = KEY_SEMICOLON,
	[0x2a] = KEY_BACKSLASH,
	[0x2b] = KEY_COMMA,
	[0x2c] = KEY_SLASH,
	[0x2d] = KEY_N,
	[0x2e] = KEY_M,
	[0x2f] = KEY_DOT,
	[0x30] = KEY_TAB,
	[0x31] = KEY_SPACE,
	[0x32] = KEY_GRAVE,
	[0x33] = KEY_BACKSPACE,
	[0x34] = KEY_KPENTER,
	[0x35] = KEY_ESC,
	[0x36] = KEY_LEFTCTRL,
	[0x37] = KEY_LEFTMETA,
	[0x38] = KEY_LEFTSHIFT,
	[0x39] = KEY_CAPSLOCK,
	[0x3a] = KEY_LEFTALT,
	[0x3b] = KEY_LEFT,
	[0x3c] = KEY_RIGHT,
	[0x3d] = KEY_DOWN,
	[0x3e] = KEY_UP,
	[0x3f] = KEY_FN,
	[0x41] = KEY_KPDOT,
	[0x43] = KEY_KPASTERISK,
	[0x45] = KEY_KPPLUS,
	[0x47] = KEY_NUMLOCK,
	[0x4b] = KEY_KPSLASH,
	[0x4c] = KEY_KPENTER,
	[0x4e] = KEY_KPMINUS,
	[0x51] = KEY_KPEQUAL,
	[0x52] = KEY_KP0,
	[0x53] = KEY_KP1,
	[0x54] = KEY_KP2,
	[0x55] = KEY_KP3,
	[0x56] = KEY_KP4,
	[0x57] = KEY_KP5,
	[0x58] = KEY_KP6,
	[0x59] = KEY_KP7,
	[0x5b] = KEY_KP8,
	[0x5c] = KEY_KP9,
	[0x5d] = KEY_YEN,
	[0x5e] = KEY_RO,
	[0x5f] = KEY_KPCOMMA,
	[0x60] = KEY_F5,
	[0x61] = KEY_F6,
	[0x62] = KEY_F7,
	[0x63] = KEY_F3,
	[0x64] = KEY_F8,
	[0x65] = KEY_F9,
	[0x66] = KEY_HANJA,
	[0x67] = KEY_F11,
	[0x68] = KEY_HANGEUL,
	[0x69] = KEY_SYSRQ,
	[0x6b] = KEY_SCROLLLOCK,
	[0x6d] = KEY_F10,
	[0x6e] = KEY_COMPOSE,
	[0x6f] = KEY_F12,
	[0x71] = KEY_PAUSE,
	[0x72] = KEY_INSERT,
	[0x73] = KEY_HOME,
	[0x74] = KEY_PAGEUP,
	[0x75] = KEY_DELETE,
	[0x76] = KEY_F4,
	[0x77] = KEY_END,
	[0x78] = KEY_F2,
	[0x79] = KEY_PAGEDOWN,
	[0x7a] = KEY_F1,
	[0x7b] = KEY_RIGHTSHIFT,
	[0x7c] = KEY_RIGHTALT,
	[0x7d] = KEY_RIGHTCTRL,
	[0x7e] = KEY_RIGHTMETA,
	[0x7f] = KEY_POWER,
};

static struct input_dev *basilisk_kbd;

static void basilisk_power_key(struct work_struct *work)
{
	kernel_power_off();
}
static DECLARE_WORK(basilisk_power_work, basilisk_power_key);

asmlinkage void basilisk_key_event(const u8 *data)
{
	unsigned int code = data[1] & ~B2_KEY_RELEASED;
	bool down = !(data[1] & B2_KEY_RELEASED);
	unsigned int key = basilisk_keycodes[code];

	if (code == B2_KEY_POWER) {
		if (!down)
			return;
		/*
		 * Switching off properly takes a running system. Before
		 * that, and after a halt or a panic, just quit: leave it to
		 * the interrupt handler, which is not inside the emulator
		 * as we are.
		 */
		if (system_state == SYSTEM_RUNNING && !panic_in_progress())
			schedule_work(&basilisk_power_work);
		else
			basilisk_quit = true;
		return;
	}

	if (!basilisk_kbd || !key)
		return;

	if (code == B2_KEY_CAPS_LOCK) {
		input_report_key(basilisk_kbd, key, 1);
		input_sync(basilisk_kbd);
		down = false;
	}
	input_report_key(basilisk_kbd, key, down);
	input_sync(basilisk_kbd);
}

static int __init basilisk_kbd_init(void)
{
	struct input_dev *kbd;
	int i, err;

	kbd = input_allocate_device();
	if (!kbd)
		return -ENOMEM;

	kbd->name = "Basilisk II keyboard";
	kbd->phys = "basilisk/input0";
	kbd->id.bustype = BUS_ADB;
	__set_bit(EV_KEY, kbd->evbit);
	__set_bit(EV_REP, kbd->evbit);
	for (i = 0; i < ARRAY_SIZE(basilisk_keycodes); i++)
		if (basilisk_keycodes[i])
			__set_bit(basilisk_keycodes[i], kbd->keybit);

	err = input_register_device(kbd);
	if (err) {
		input_free_device(kbd);
		return err;
	}
	basilisk_kbd = kbd;
	return 0;
}
device_initcall(basilisk_kbd_init);
