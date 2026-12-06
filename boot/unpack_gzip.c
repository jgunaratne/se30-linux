// SPDX-License-Identifier: GPL-2.0
/* The kernel's gzip decoder, for stage 2. See unpack.h. */
#include "layout.h"
#include "unpack.h"

#define STATIC static
#include <linux/stddef.h>

static unsigned long free_mem_ptr = HEAP_ADDR;
static unsigned long free_mem_end_ptr = HEAP_END;

#include <lib/decompress_inflate.c>

int unpack_gzip(u8 *in, u32 len, unpack_flush_fn flush, unpack_error_fn error)
{
	return __gunzip(in, len, NULL, flush, NULL, 0, NULL, error);
}
