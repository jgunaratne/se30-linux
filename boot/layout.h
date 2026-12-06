/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Disk and memory layout of the boot loader. Shared by boot1.S, stage2.c,
 * the linker script and mkdisk.py (which reads the #defines), so keep every
 * value a plain number.
 *
 * Memory while the loader runs, on a machine with at least 8 MB:
 *
 *   0x000000  Mac OS low memory and the ROM's system heap. Untouched until
 *             we take the machine over, then the kernel is unpacked here.
 *   0x001000  KERNEL_ADDR: the kernel's link address.
 *   0x410000  COMP_ADDR: the compressed image, read from the disk.
 *   0x600000  STAGE2_ADDR: stage 2 is loaded and linked here.
 *   0x620000  HEAP_ADDR: the decoder's state (xz: a 1 MiB dictionary).
 *   0x760000  STACK_TOP: our stack grows down from here.
 *   0x760000  BOOT1_ADDR: the first stage copies itself here.
 *
 * Everything the loader uses sits between 4 MB and 7.5 MB. The ROM puts its
 * own stack, and the boot blocks it loads, half way up the memory it works
 * with, wherever that is: at 4 MB on an 8 MB machine, and on any machine in
 * 24-bit mode, where the ROM works with 8 MB however much is fitted. So the
 * first stage moves itself and the stack into this window before it reads
 * anything else, and the window starts 64 KB clear of the 4 MB mark, where
 * the ROM's stack was seen to reach a few kilobytes past it.
 *
 * Above the window, the last half megabyte below 8 MB is left alone: some
 * ROMs keep their translation tables there.
 */
#ifndef BOOT_LAYOUT_H
#define BOOT_LAYOUT_H

#define KERNEL_ADDR	0x00001000
#define KERNEL_LIMIT	0x00400000	/* image + bss + bootinfo end below this */
#define COMP_ADDR	0x00410000
#define COMP_LIMIT	0x00600000
#define STAGE2_ADDR	0x00600000
#define STAGE2_MAX	0x00020000	/* stage 2 code, data and bss */
#define HEAP_ADDR	0x00620000
#define HEAP_END	0x00740000
#define STACK_TOP	0x00760000
#define BOOT1_ADDR	0x00760000
#define LAYOUT_TOP	0x00770000	/* MemTop must be at least this */

/*
 * The first stage, boot1.S, comes in two builds of BOOT1_SIZE bytes: boot
 * blocks for a floppy, and a stand-in for the disk driver that the ROM loads
 * from a SCSI disk. Either way the "payload" follows on the same device:
 * stage 2, then the compressed kernel image.
 */
#define SECTOR_SIZE	512
#define BOOT1_SIZE	1024

/* Floppy: boot blocks in sectors 0-1, the payload right after. */
#define B1_STAGE2_LEN	138		/* in the boot blocks: size of stage 2 */
#define STAGE2_OFFSET	1024
#define FLOPPY_SIZE	1474560		/* 1.44 MB high-density disk */

/* SCSI disk: partition map, the driver stand-in, then the payload. */
#define B1S_STAGE2_LEN	4		/* in the stand-in: size of stage 2 */
#define B1S_PAYLOAD_LBA	8		/* ...and the first block of the payload */
#define SCSI_MAP_BLOCKS	63		/* blocks 1-63 hold the partition map */
#define SCSI_DRIVER_LBA	64		/* the stand-in, BOOT1_SIZE bytes */
#define SCSI_PAYLOAD_LBA	66

/*
 * Header at the start of stage 2. mkdisk.py fills in the first part, the
 * first stage the second; the code starts at S2_ENTRY.
 */
#define S2_MAGIC	0		/* "SE30LinuxBoot", 16 bytes */
#define S2_IMAGE_OFF	16		/* compressed image: offset in the payload */
#define S2_IMAGE_LEN	20		/* its length in bytes */
#define S2_IMAGE_RAW	24		/* its length once unpacked */
#define S2_KERNEL_END	28		/* the kernel's _end: bootinfo goes here */
#define S2_KERNEL_ENTRY	32		/* the kernel's entry point */
#define S2_FLAGS	36		/* S2_FLAG_* */
#define S2_DRIVE	40		/* boot1, floppy: drive number (word) */
#define S2_REFNUM	42		/* boot1, floppy: driver refnum (word) */
#define S2_ROM_SP	44		/* boot1: the ROM's stack pointer */
#define S2_ROM_PC	48		/* boot1: where the ROM loaded it */
#define S2_BOOT_KIND	52		/* boot1: S2_BOOT_* (word) */
#define S2_SCSI_ID	54		/* boot1, SCSI: the disk's ID (word) */
#define S2_DISK_BASE	56		/* boot1: byte offset of the payload */
#define S2_FAILURE	60		/* stage 2: its last words, see below */
#define S2_CMDLINE	64		/* kernel command line, NUL terminated */
#define S2_CMDLINE_MAX	256
#define S2_ENTRY	320

#define S2_BOOT_FLOPPY	0		/* read with the ROM's disk driver */
#define S2_BOOT_SCSI	1		/* read with the ROM's SCSI Manager */

#define S2_FLAG_VERBOSE	1		/* show what the loader found out */
#define S2_FLAG_PAUSE	2		/* wait for a click before starting Linux */
#define S2_FLAG_PROBE	4		/* look for RAM the ROM did not report */
#define S2_FLAG_BASILISK	8	/* the kernel is the one for Basilisk II */
#define S2_FLAG_SPLASH	16		/* show "Welcome to Macintosh" splash */

/*
 * When stage 2 gives up it says why on the screen, and leaves the address
 * of that message in S2_FAILURE for a debugger (or an emulator's monitor)
 * to find on a machine with no screen.
 */

/* What the first stage passes to _SysError when it cannot go on. */
#define ERR_CPU		68		/* not a 68030 or 68040 */
#define ERR_RAM		8		/* less than 8 MB of RAM */
#define ERR_READ	36		/* could not read stage 2 (I/O error) */

#endif
