/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The two ways a boot disk packs the kernel image.
 *
 *   xz    smallest: the only one that gets the kernel onto a floppy. Slow
 *         to unpack, though: about a minute on a 40 MHz 68030, so several
 *         on an SE/30.
 *   gzip  a quarter larger, and several times faster. For SCSI disks,
 *         where the size does not matter.
 *
 * Both decoders are the kernel's own, each built in a file of its own
 * (unpack_xz.c, unpack_gzip.c) the way the kernel builds them into a
 * self-unpacking image: "pre-boot", with the sources included whole and
 * memory taken from a heap that is never given back.
 */
#ifndef BOOT_UNPACK_H
#define BOOT_UNPACK_H

#include <linux/types.h>

/* Takes each piece of output; returns its length, anything else to stop. */
typedef long (*unpack_flush_fn)(void *data, unsigned long len);
/* Takes the decoder's complaint when the input is bad. */
typedef void (*unpack_error_fn)(char *message);

/* Both return 0 once the whole image has been unpacked. */
int unpack_xz(u8 *in, u32 len, unpack_flush_fn flush, unpack_error_fn error);
int unpack_gzip(u8 *in, u32 len, unpack_flush_fn flush, unpack_error_fn error);

/* The decoders, like the compiler, expect these to exist: stage2.c. */
void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);

#endif
