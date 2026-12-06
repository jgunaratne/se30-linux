/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Linux /dev/fb0 wrapper around boot/splash.h for early start-up tools
 * (ontodisk and volumes).
 *
 * When the Mac boot loader already drew the "Welcome to Macintosh" screen,
 * this only advances the progress bar and status line. When QEMU loaded the
 * kernel directly without the boot loader, it loads the palette and draws
 * the full boot screen first.
 */
#ifndef S8_TOOLS_BOOTSPLASH_H
#define S8_TOOLS_BOOTSPLASH_H

#include <fcntl.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>

#include "s8/gfx.h"
#include "splash.h"

static void bootsplash_cmap(int fd, int bpp)
{
	uint16_t r[256], g[256], b[256];
	struct fb_cmap cmap = { 0, 0, r, g, b, 0 };
	int i, count;

	if (bpp == 8) {
		count = 256;
		for (i = 0; i < count; i++) {
			r[i] = (uint16_t)(s8_palette[i][0] * 0x101);
			g[i] = (uint16_t)(s8_palette[i][1] * 0x101);
			b[i] = (uint16_t)(s8_palette[i][2] * 0x101);
		}
	} else if (bpp == 4 || bpp == 2) {
		int step = bpp == 4 ? 17 : 85;

		count = 1 << bpp;
		for (i = 0; i < count; i++) {
			uint16_t v = (uint16_t)((255 - step * i) * 0x101);

			r[i] = g[i] = b[i] = v;
		}
	} else {
		return;
	}
	cmap.len = (unsigned int)count;
	ioctl(fd, FBIOPUTCMAP, &cmap);
}

static void bootsplash_update(int pct, const char *msg)
{
	struct fb_var_screeninfo var;
	struct fb_fix_screeninfo fix;
	struct splash_fb fb = { 0 };
	long page = sysconf(_SC_PAGESIZE);
	size_t offset, map_len;
	void *map;
	int fd;

	if (page <= 0)
		return;
	fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fd < 0)
		return;
	if (ioctl(fd, FBIOGET_VSCREENINFO, &var) ||
	    ioctl(fd, FBIOGET_FSCREENINFO, &fix)) {
		close(fd);
		return;
	}
	fb.w = (int)var.xres;
	fb.h = (int)var.yres;
	fb.bpp = (int)var.bits_per_pixel;
	fb.stride = fix.line_length;
	if (fb.bpp == 24 && fb.stride >= (unsigned int)fb.w * 4)
		fb.bpp = 32;
	fb.invert = fix.visual == FB_VISUAL_MONO10;
	fb.r_off = (int)var.red.offset;
	fb.r_len = (int)var.red.length;
	fb.g_off = (int)var.green.offset;
	fb.g_len = (int)var.green.length;
	fb.b_off = (int)var.blue.offset;
	fb.b_len = (int)var.blue.length;
	if (fb.w < SPLASH_MIN_W || fb.h < SPLASH_MIN_H ||
	    (fb.bpp != 1 && fb.bpp != 2 && fb.bpp != 4 && fb.bpp != 8 &&
	     fb.bpp != 16 && fb.bpp != 24 && fb.bpp != 32)) {
		close(fd);
		return;
	}
	offset = fix.smem_start & (unsigned long)(page - 1);
	map_len = (size_t)fb.stride * (size_t)fb.h + offset;
	map = mmap(0, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (map == MAP_FAILED) {
		close(fd);
		return;
	}
	fb.base = (unsigned char *)map + offset;
	if (splash_is_shown(&fb)) {
		splash_progress(&fb, pct, msg);
	} else {
		bootsplash_cmap(fd, fb.bpp);
		splash_draw(&fb, pct, msg);
	}
	munmap(map, map_len);
	close(fd);
}

#endif /* S8_TOOLS_BOOTSPLASH_H */
