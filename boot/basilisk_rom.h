/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Recognise Basilisk II from the patch it puts into a 32-bit clean
 * Mac II-family ROM (version 0x067C): at offset 0xA296 in the 60 Hz
 * interrupt handler, two NOPs, an EMUL_OP (0x71xx) and "tst.l %d0".
 * (Basilisk II also patches the 68000 Mac Classic ROM, which this loader
 * does not run on, and refuses the 0x0178 ROMs of the Mac II and SE/30.)
 *
 * Shared between boot/stage2.c and test/mmu030_test.c.
 */
#ifndef BOOT_BASILISK_ROM_H
#define BOOT_BASILISK_ROM_H

#define BASILISK_ROM_IRQ_PATCH	0xA296

static bool basilisk_rom_at(const volatile u8 *rom)
{
	const volatile u8 *p = rom + BASILISK_ROM_IRQ_PATCH;
	u16 w0 = (u16)p[0] << 8 | p[1];
	u16 w1 = (u16)p[2] << 8 | p[3];
	u16 w2 = (u16)p[4] << 8 | p[5];
	u16 w3 = (u16)p[6] << 8 | p[7];

	return w0 == 0x4E71 && w1 == 0x4E71 &&
	       (w2 & 0xFF00) == 0x7100 && w3 == 0x4A80;
}

#endif
