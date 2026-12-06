/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The real screen.
 *
 * Everything is drawn into "screen", a surface in ordinary memory with one
 * byte per pixel. This file copies the parts of it that changed to the
 * frame buffer, turning each byte into what the frame buffer holds: one
 * bit per pixel on an SE/30 (grays become patterns of black and white),
 * two, four or eight with a palette, or sixteen and more with colors
 * spelled out. The pointer is added on the way, so it never touches
 * "screen" and costs nothing to move. The outlines that follow it while
 * something is dragged go straight onto the frame buffer.
 *
 * The frame buffer is Linux's (/dev/fb0), or plain memory laid out the same
 * way, which is what the tests use: screen_shot() then reads it back the
 * way a monitor would.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>
#include <linux/kd.h>

#include "server.h"

S8Surface screen;
int screen_depth;

static struct {
	uint8_t *pixels;	/* the frame buffer */
	int w, h, stride, bpp;
	int fd;			/* /dev/fb0, or -1 for memory */
	void *map;
	size_t map_len;
	int invert;		/* 1 bit per pixel, and a 1 is white */
	uint8_t eight[2][256];	/* 1 bit: the eight pixels a run of each color
				 * comes out as, on even rows and on odd */
	uint8_t lut[256];	/* 2, 4, 8 bits: the pixel for each color */
	uint8_t cmap[256][3];	/* ...and what each pixel looks like */
	int identity;		/* 8 bits and lut changes nothing */
	uint32_t wide[256];	/* 16 bits and up: the pixel for each color */
	int r_off, r_len, g_off, g_len, b_off, b_len;
	/* The console the frame buffer belongs to, and how it was. */
	int tty, tty_mode, tty_kb;
	uint16_t saved[3][256];
	int saved_len;
	char spec[64];
} fb = { .fd = -1, .tty = -1 };

static S8Region dirty;
static uint8_t *row_buf;	/* one row, for adding the pointer to */
static int force_mono;		/* black and white on a screen with more */

static const S8Cursor *cursor_shape;
static int cursor_x, cursor_y, cursor_hidden;
/* The outlines that are wanted, and those the frame buffer has now. */
static S8Rect outlines[S8_DRAG_RECTS + 8], drawn[S8_DRAG_RECTS + 8];
static int outline_count, drawn_count, outlines_changed;

/* Black pixels in a row of eight, for each level of gray: none, a quarter,
 * half, three quarters, all. Odd rows are shifted so the dots stagger. */
static const uint8_t patterns[2][5] = {
	{ 0x00, 0x88, 0xAA, 0x77, 0xFF },
	{ 0x00, 0x22, 0x55, 0xDD, 0xFF },
};

static int put_cmap(int count)
{
	uint16_t r[256], g[256], b[256];
	struct fb_cmap cmap = { 0, count, r, g, b, 0 };
	int i;

	if (fb.fd < 0)
		return 0;
	for (i = 0; i < count; i++) {
		r[i] = fb.cmap[i][0] * 0x101;
		g[i] = fb.cmap[i][1] * 0x101;
		b[i] = fb.cmap[i][2] * 0x101;
	}
	return ioctl(fb.fd, FBIOPUTCMAP, &cmap);
}

static uint32_t pack(int value, int off, int len)
{
	return len ? (uint32_t)(value >> (8 - (len > 8 ? 8 : len))) << off : 0;
}

void screen_palette(void)
{
	int i;

	for (i = 0; i < 256; i++) {
		int lum = s8_luminance(i);
		int level = lum >= 0xD0 ? 0 : lum >= 0xA0 ? 1 :
			    lum >= 0x60 ? 2 : lum >= 0x30 ? 3 : 4;

		fb.eight[0][i] = patterns[0][level];
		fb.eight[1][i] = patterns[1][level];
		fb.wide[i] = pack(s8_palette[i][0], fb.r_off, fb.r_len) |
			     pack(s8_palette[i][1], fb.g_off, fb.g_len) |
			     pack(s8_palette[i][2], fb.b_off, fb.b_len);
	}
	fb.identity = 0;
	switch (fb.bpp) {
	case 8:
		/* Our palette is the one a Mac's ROM leaves in an 8-bit
		 * screen: if it cannot be set, it is very likely there. */
		memcpy(fb.cmap, s8_palette, sizeof(fb.cmap));
		for (i = 0; i < 256; i++)
			fb.lut[i] = i;
		fb.identity = 1;
		if (put_cmap(256) < 0)
			LOG("screen: the palette cannot be set (%s); assuming "
			    "the standard one", strerror(errno));
		break;
	case 4:
		for (i = 0; i < 16; i++)
			memset(fb.cmap[i], 255 - 17 * i, 3);
		if (put_cmap(16) == 0) {
			for (i = 0; i < 256; i++)
				fb.lut[i] = (255 - s8_luminance(i) + 8) / 17;
			break;
		}
		/* The 16 colors a Mac starts with: white first, then
		 * three grays and black as the last four. */
		memset(fb.cmap[12], 0xC0, 3);
		memset(fb.cmap[13], 0x80, 3);
		memset(fb.cmap[14], 0x40, 3);
		for (i = 0; i < 256; i++) {
			int lum = s8_luminance(i);

			fb.lut[i] = lum >= 0xE0 ? 0 : lum >= 0xA0 ? 12 :
				    lum >= 0x60 ? 13 : lum >= 0x20 ? 14 : 15;
		}
		break;
	case 2:
		for (i = 0; i < 4; i++)
			memset(fb.cmap[i], 255 - 85 * i, 3);
		put_cmap(4);
		for (i = 0; i < 256; i++)
			fb.lut[i] = (255 - s8_luminance(i) + 42) / 85;
		break;
	}
}

/* Puts the console the frame buffer shows into graphics mode, which stops
 * the kernel from drawing text and a cursor over us, and stops keys from
 * also being typed into a shell behind the picture. */
static void console_take(void)
{
	static const char *const names[] = { "/dev/tty0", "/dev/tty1" };
	int mode, i;

	if (ioctl(0, KDGETMODE, &mode) == 0) {
		fb.tty = 0;
	} else {
		for (i = 0; i < 2 && fb.tty < 0; i++) {
			fb.tty = open(names[i], O_RDWR | O_CLOEXEC);
			if (fb.tty >= 0 && ioctl(fb.tty, KDGETMODE, &mode)) {
				close(fb.tty);
				fb.tty = -1;
			}
		}
	}
	if (fb.tty < 0) {
		LOG("screen: no console to put into graphics mode");
		return;
	}
	fb.tty_mode = mode;
	if (ioctl(fb.tty, KDGKBMODE, &fb.tty_kb))
		fb.tty_kb = K_UNICODE;
	ioctl(fb.tty, KDSETMODE, KD_GRAPHICS);
	ioctl(fb.tty, KDSKBMODE, K_OFF);
}

static void console_give_back(void)
{
	if (fb.tty < 0)
		return;
	ioctl(fb.tty, KDSKBMODE, fb.tty_kb);
	ioctl(fb.tty, KDSETMODE, KD_TEXT);
	if (fb.tty > 0)
		close(fb.tty);
	fb.tty = -1;
}

static int open_fbdev(const char *path)
{
	struct fb_var_screeninfo var;
	struct fb_fix_screeninfo fix;
	long page = sysconf(_SC_PAGESIZE);
	size_t offset;

	fb.fd = open(path, O_RDWR | O_CLOEXEC);
	if (fb.fd < 0) {
		LOG("screen: %s: %s", path, strerror(errno));
		return -1;
	}
	if (ioctl(fb.fd, FBIOGET_VSCREENINFO, &var) ||
	    ioctl(fb.fd, FBIOGET_FSCREENINFO, &fix)) {
		LOG("screen: %s: cannot be asked what it is like", path);
		return -1;
	}
	fb.w = var.xres;
	fb.h = var.yres;
	fb.bpp = var.bits_per_pixel;
	fb.stride = fix.line_length;
	/* With millions of colors a Mac's screen keeps four bytes for each
	 * pixel, the first of them unused, and its driver calls that 24
	 * bits. */
	if (fb.bpp == 24 && fb.stride >= fb.w * 4)
		fb.bpp = 32;
	fb.invert = fix.visual == FB_VISUAL_MONO10;
	fb.r_off = var.red.offset;
	fb.r_len = var.red.length;
	fb.g_off = var.green.offset;
	fb.g_len = var.green.length;
	fb.b_off = var.blue.offset;
	fb.b_len = var.blue.length;
	/* The mapping starts on a page; the picture may not (an SE/30's
	 * starts 64 bytes into one). */
	offset = fix.smem_start & (page - 1);
	fb.map_len = (size_t)fb.stride * fb.h + offset;
	fb.map = mmap(0, fb.map_len, PROT_READ | PROT_WRITE, MAP_SHARED,
		      fb.fd, 0);
	if (fb.map == MAP_FAILED) {
		LOG("screen: %s cannot be mapped: %s", path, strerror(errno));
		fb.map = 0;
		return -1;
	}
	fb.pixels = (uint8_t *)fb.map + offset;
	if (fb.bpp <= 8) {
		struct fb_cmap cmap = { 0, 1 << fb.bpp, fb.saved[0],
					fb.saved[1], fb.saved[2], 0 };

		if (fb.bpp > 1 && ioctl(fb.fd, FBIOGETCMAP, &cmap) == 0)
			fb.saved_len = cmap.len;
	}
	console_take();
	return 0;
}

/* Memory laid out as a Mac's frame buffer would be. */
static int open_memory(const char *geometry)
{
	int w = 640, h = 480, bpp = 8, stride = 0;

	sscanf(geometry, "%dx%dx%d:%d", &w, &h, &bpp, &stride);
	if (w < 64 || h < 64 || w > 4096 || h > 4096 ||
	    (bpp != 1 && bpp != 2 && bpp != 4 && bpp != 8 && bpp != 16 &&
	     bpp != 32)) {
		LOG("screen: cannot make a screen of %s", geometry);
		return -1;
	}
	fb.w = w;
	fb.h = h;
	fb.bpp = bpp;
	fb.stride = (w * bpp + 7) / 8;
	if (stride > fb.stride)
		fb.stride = stride;
	fb.pixels = calloc(fb.h, fb.stride);
	if (bpp == 16) {		/* 5 bits each, as on a Mac */
		fb.r_off = 10;
		fb.g_off = 5;
		fb.r_len = fb.g_len = fb.b_len = 5;
	} else {
		fb.r_off = 16;
		fb.g_off = 8;
		fb.r_len = fb.g_len = fb.b_len = 8;
	}
	return fb.pixels ? 0 : -1;
}

int screen_open(const char *spec)
{
	uint8_t *pixels;
	int status;

	snprintf(fb.spec, sizeof(fb.spec), "%s", spec);
	if (!strncmp(spec, "mem:", 4))
		status = open_memory(spec + 4);
	else if (!strncmp(spec, "fbdev:", 6))
		status = open_fbdev(spec + 6);
	else
		status = open_fbdev("/dev/fb0");
	if (status)
		return -1;
	screen_depth = fb.bpp;
	/* Rows are turned into pixels eight at a time: leave room to run
	 * a little past the end. */
	pixels = calloc(1, (size_t)fb.w * fb.h + 16);
	row_buf = malloc(fb.w + 16);
	if (!pixels || !row_buf)
		return -1;
	s8_surface_init(&screen, pixels, fb.w, fb.h, fb.w);
	s8_region_init(&dirty);
	screen_palette();
	cursor_x = fb.w / 2;
	cursor_y = fb.h / 2;
	return 0;
}

void screen_close(void)
{
	if (fb.fd >= 0) {
		/* Leave the text console the way it was found. */
		memset(fb.pixels, fb.bpp == 1 && !fb.invert ? 0xFF : 0,
		       (size_t)fb.stride * fb.h);
		if (fb.saved_len) {
			struct fb_cmap cmap = { 0, fb.saved_len, fb.saved[0],
						fb.saved[1], fb.saved[2], 0 };

			ioctl(fb.fd, FBIOPUTCMAP, &cmap);
		}
		console_give_back();
		munmap(fb.map, fb.map_len);
		close(fb.fd);
		fb.fd = -1;
	}
}

void screen_close_keep(void)
{
	if (fb.tty > 0)
		close(fb.tty);
	fb.tty = -1;
	if (fb.fd >= 0) {
		munmap(fb.map, fb.map_len);
		close(fb.fd);
		fb.fd = -1;
	}
}

const char *screen_describe(void)
{
	static char text[96];

	snprintf(text, sizeof(text), "%dx%d, %d bit%s per pixel, %s", fb.w,
		 fb.h, fb.bpp, fb.bpp == 1 ? "" : "s",
		 fb.fd >= 0 ? "frame buffer" : "memory");
	return text;
}

/* ---- the pointer ---- */

static S8Rect cursor_rect(void)
{
	if (!cursor_shape || cursor_hidden)
		return s8_rect(0, 0, 0, 0);
	return s8_rect(cursor_x - cursor_shape->hot_x,
		       cursor_y - cursor_shape->hot_y, 16, 16);
}

void screen_cursor(const S8Cursor *shape)
{
	if (shape == cursor_shape)
		return;
	screen_dirty(cursor_rect());
	cursor_shape = shape;
	screen_dirty(cursor_rect());
}

void screen_cursor_at(int x, int y)
{
	if (x == cursor_x && y == cursor_y)
		return;
	screen_dirty(cursor_rect());
	cursor_x = x;
	cursor_y = y;
	screen_dirty(cursor_rect());
}

void screen_cursor_hide(int hidden)
{
	if (hidden == cursor_hidden)
		return;
	screen_dirty(cursor_rect());
	cursor_hidden = hidden;
	screen_dirty(cursor_rect());
}

/* Draws the pointer into row, which holds the pixels of row y from x0 to
 * x1. */
static void overlay(uint8_t *row, int y, int x0, int x1)
{
	S8Rect c = cursor_rect();
	int i, x;

	if (y >= c.y && y < c.y + c.h) {
		unsigned data = cursor_shape->data[y - c.y];
		unsigned mask = cursor_shape->mask[y - c.y];

		for (i = 0; i < 16; i++) {
			x = c.x + i;
			if (!(mask & (0x8000 >> i)) || x < x0 || x >= x1)
				continue;
			row[x - x0] = (data & (0x8000 >> i)) ? S8_BLACK
							     : S8_WHITE;
		}
	}
}

/* ---- outlines ---- */

/*
 * The rectangles that follow the pointer while something is dragged, and
 * that fly out when a window opens. They are not painted: the pixels
 * along each edge are turned into their opposites, straight on the frame
 * buffer, and turned back to take the outline away. It costs next to
 * nothing, which on an SE/30 is the point, and it is how a Mac always did
 * it.
 *
 * In black and white only every other pixel is turned. That shows on white
 * as black dots, on black as white ones, and on the gray of the desktop,
 * which is every other pixel black, as a line. With colors every pixel is
 * turned, and the line is whatever color is least like what was there.
 */

void screen_outlines(const S8Rect *rects, int count)
{
	int i;

	if (count > (int)(sizeof(outlines) / sizeof(outlines[0])))
		count = sizeof(outlines) / sizeof(outlines[0]);
	outline_count = 0;
	for (i = 0; i < count; i++)
		if (!s8_rect_empty(rects[i]))
			outlines[outline_count++] = rects[i];
	outlines_changed = 1;
}

/* The opposite of pixel x of the row at p. */
static void turn(uint8_t *p, int x)
{
	switch (fb.bpp) {
	case 1:
		p[x >> 3] ^= 0x80 >> (x & 7);
		break;
	case 2:
		p[x >> 2] ^= 0xC0 >> (2 * (x & 3));
		break;
	case 4:
		p[x >> 1] ^= 0xF0 >> (4 * (x & 1));
		break;
	case 8:
		/* In a Mac's palette that is white for black, and for
		 * every color one unlike it. */
		p[x] ^= 0xFF;
		break;
	case 16:
		p[2 * x] ^= 0x7F;
		p[2 * x + 1] ^= 0xFF;
		break;
	case 24:
		p[3 * x] ^= 0xFF;
		p[3 * x + 1] ^= 0xFF;
		p[3 * x + 2] ^= 0xFF;
		break;
	case 32:
		p[4 * x + 1] ^= 0xFF;
		p[4 * x + 2] ^= 0xFF;
		p[4 * x + 3] ^= 0xFF;
		break;
	}
}

/* The pixels of row y from x0 up to x1 that an outline turns: in black and
 * white those where x + y is odd, so that edges that meet agree. */
static void turn_row(int y, int x0, int x1)
{
	uint8_t *p = fb.pixels + (size_t)y * fb.stride;
	int dotted = fb.bpp == 1 || force_mono;
	int x;

	if (y < 0 || y >= fb.h)
		return;
	if (x0 < 0)
		x0 = 0;
	if (x1 > fb.w)
		x1 = fb.w;
	if (!dotted) {
		for (x = x0; x < x1; x++)
			turn(p, x);
		return;
	}
	x = x0 + ((x0 ^ y ^ 1) & 1);
	if (fb.bpp == 1) {
		uint8_t dots = (y & 1) ? 0xAA : 0x55;

		/* Eight at a time where there are eight. */
		for (; x < x1 && (x & 7) > 1; x += 2)
			turn(p, x);
		for (; x + 8 <= x1; x += 8)
			p[x >> 3] ^= dots;
	}
	for (; x < x1; x += 2)
		turn(p, x);
}

/* The same of column x, from y0 up to y1. */
static void turn_column(int x, int y0, int y1)
{
	int dotted = fb.bpp == 1 || force_mono;
	uint8_t *p;
	int y;

	if (x < 0 || x >= fb.w)
		return;
	if (y0 < 0)
		y0 = 0;
	if (y1 > fb.h)
		y1 = fb.h;
	if (dotted)
		y0 += (x ^ y0 ^ 1) & 1;
	p = fb.pixels + (size_t)y0 * fb.stride;
	if (fb.bpp == 1) {
		/* One bit in every other row: no need to ask what kind of
		 * screen it is at each of them. */
		uint8_t bit = 0x80 >> (x & 7);

		for (p += x >> 3, y = y0; y < y1; y += 2, p += 2 * fb.stride)
			*p ^= bit;
		return;
	}
	for (y = y0; y < y1; y += dotted ? 2 : 1,
	     p += (dotted ? 2 : 1) * fb.stride)
		turn(p, x);
}

static void turn_outline(S8Rect o)
{
	int right = o.x + o.w - 1, bottom = o.y + o.h - 1;

	turn_row(o.y, o.x, right + 1);
	if (bottom > o.y)
		turn_row(bottom, o.x, right + 1);
	turn_column(o.x, o.y + 1, bottom);
	if (right > o.x)
		turn_column(right, o.y + 1, bottom);
}

/* ---- from "screen" to the frame buffer ---- */

/* Row y from x0 to x1, whose colors are at src. For fewer than 8 bits per
 * pixel x0 is a multiple of 8, and x1 may run up to 7 pixels past the end
 * of the row to make whole bytes. Pixels of more than a byte have their
 * bytes in a Mac's order, the first the most significant. */
static void put_row(int y, int x0, int x1, const uint8_t *src)
{
	uint8_t *dst = fb.pixels + (size_t)y * fb.stride;
	int x;

	switch (fb.bpp) {
	case 8:
		if (fb.identity) {
			memcpy(dst + x0, src, x1 - x0);
		} else {
			for (x = x0; x < x1; x++)
				dst[x] = fb.lut[*src++];
		}
		break;
	case 1: {
		/*
		 * An SE/30's screen, so the case that has to be quick on a
		 * slow machine. Most pixels sit among seven of their own
		 * color, and those go eight at a time.
		 */
		const uint8_t *eight = fb.eight[y & 1];
		uint8_t flip = fb.invert ? 0xFF : 0;

		dst += x0 >> 3;
		for (x = x0; x < x1; x += 8, src += 8) {
			uint32_t a, b;

			memcpy(&a, src, 4);
			memcpy(&b, src + 4, 4);
			if (a == b && a == (a << 8 | a >> 24)) {
				*dst++ = eight[src[0]] ^ flip;
				continue;
			}
			/* Pure black (0xFF) / white (0x00) run (e.g. Classic
			 * 1-bpp apps): pack 8 pixels without eight[] lookups. */
			if (!(((a ^ (a >> 1)) | (b ^ (b >> 1))) &
			      0x7F7F7F7Fu)) {
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
				uint32_t m = (a & 0x80402010u) |
					     (b & 0x08040201u);
#else
				uint32_t m = (a & 0x10204080u) |
					     (b & 0x01020408u);
#endif
				m |= m >> 16;
				m |= m >> 8;
				*dst++ = (uint8_t)m ^ flip;
				continue;
			}
			*dst++ = ((eight[src[0]] & 0x80) |
				  (eight[src[1]] & 0x40) |
				  (eight[src[2]] & 0x20) |
				  (eight[src[3]] & 0x10) |
				  (eight[src[4]] & 0x08) |
				  (eight[src[5]] & 0x04) |
				  (eight[src[6]] & 0x02) |
				  (eight[src[7]] & 0x01)) ^ flip;
		}
		break;
	}
	case 2:
		for (x = x0; x < x1; x += 4, src += 4)
			dst[x >> 2] = fb.lut[src[0]] << 6 | fb.lut[src[1]] << 4 |
				      fb.lut[src[2]] << 2 | fb.lut[src[3]];
		break;
	case 4:
		for (x = x0; x < x1; x += 2, src += 2)
			dst[x >> 1] = fb.lut[src[0]] << 4 | fb.lut[src[1]];
		break;
	case 16:
		for (x = x0; x < x1; x++) {
			uint32_t v = fb.wide[*src++];

			dst[2 * x] = v >> 8;
			dst[2 * x + 1] = v;
		}
		break;
	case 24:
		for (x = x0; x < x1; x++) {
			uint32_t v = fb.wide[*src++];

			dst[3 * x] = v >> 16;
			dst[3 * x + 1] = v >> 8;
			dst[3 * x + 2] = v;
		}
		break;
	case 32:
		for (x = x0; x < x1; x++) {
			uint32_t v = fb.wide[*src++];

			dst[4 * x] = v >> 24;
			dst[4 * x + 1] = v >> 16;
			dst[4 * x + 2] = v >> 8;
			dst[4 * x + 3] = v;
		}
		break;
	}
}

static void present(S8Rect r)
{
	S8Rect c = cursor_rect();
	int x0 = r.x, x1 = r.x + r.w, y, i;
	int pointer_here;

	if (fb.bpp < 8) {
		x0 &= ~7;
		x1 = (x1 + 7) & ~7;
	}
	pointer_here = x0 < c.x + c.w && x1 > c.x;
	for (y = r.y; y < r.y + r.h; y++) {
		const uint8_t *src = screen.pixels + (size_t)y * screen.stride
				     + x0;
		int over = pointer_here && y >= c.y && y < c.y + c.h;

		if (over || force_mono) {
			int w = x1 <= fb.w ? x1 - x0 : fb.w - x0;

			memcpy(row_buf, src, w);
			memset(row_buf + w, 0, x1 - x0 - w);
			if (over)
				overlay(row_buf, y, x0, x0 + w);
			src = row_buf;
		}
		if (force_mono) {
			/* Grays to the patterns a 1-bit screen would show. */
			const uint8_t *eight = fb.eight[y & 1];

			for (i = 0; i < x1 - x0; i++)
				row_buf[i] = (eight[row_buf[i]] &
					      (0x80 >> ((x0 + i) & 7))) ?
					     S8_BLACK : S8_WHITE;
		}
		put_row(y, x0, x1, src);
	}
}

void screen_mono(int on)
{
	on = on && fb.bpp > 1;
	if (on == force_mono)
		return;
	force_mono = on;
	screen_dirty(s8_surface_bounds(&screen));
}

void screen_dirty(S8Rect r)
{
	s8_region_add(&dirty, s8_rect_intersect(r, s8_surface_bounds(&screen)));
}

void screen_flush(void)
{
	int i;

	if (!dirty.count && !outlines_changed)
		return;
	/* The outlines come off before anything under them changes, and
	 * go back on, where they are wanted now, when it has. */
	for (i = 0; i < drawn_count; i++)
		turn_outline(drawn[i]);
	for (i = 0; i < dirty.count; i++)
		present(dirty.rects[i]);
	s8_region_clear(&dirty);
	for (i = 0; i < outline_count; i++) {
		turn_outline(outlines[i]);
		drawn[i] = outlines[i];
	}
	drawn_count = outline_count;
	outlines_changed = 0;
}

/* ---- reading the frame buffer back ---- */

static int unpack(uint32_t v, int off, int len)
{
	int value;

	if (!len)
		return 0;
	value = (v >> off) & ((1u << len) - 1);
	return len >= 8 ? value >> (len - 8) : value * 255 / ((1 << len) - 1);
}

/* The color a monitor would show for pixel x of a row of the frame
 * buffer. */
static void pixel_rgb(const uint8_t *src, int x, uint8_t rgb[3])
{
	uint32_t v = 0;
	int index;

	switch (fb.bpp) {
	case 1:
		index = (src[x >> 3] >> (7 - (x & 7))) & 1;
		memset(rgb, (index ^ fb.invert) ? 0 : 255, 3);
		break;
	case 2:
		index = (src[x >> 2] >> (6 - 2 * (x & 3))) & 3;
		memcpy(rgb, fb.cmap[index], 3);
		break;
	case 4:
		index = (src[x >> 1] >> (4 - 4 * (x & 1))) & 15;
		memcpy(rgb, fb.cmap[index], 3);
		break;
	case 8:
		memcpy(rgb, fb.cmap[src[x]], 3);
		break;
	default:
		for (index = 0; index < fb.bpp / 8; index++)
			v = v << 8 | src[x * (fb.bpp / 8) + index];
		rgb[0] = unpack(v, fb.r_off, fb.r_len);
		rgb[1] = unpack(v, fb.g_off, fb.g_len);
		rgb[2] = unpack(v, fb.b_off, fb.b_len);
		break;
	}
}

int screen_shot(const char *path)
{
	FILE *f = fopen(path, "wb");
	int x, y;

	if (!f)
		return -1;
	fprintf(f, "P6\n%d %d\n255\n", fb.w, fb.h);
	for (y = 0; y < fb.h; y++) {
		const uint8_t *src = fb.pixels + (size_t)y * fb.stride;

		for (x = 0; x < fb.w; x++) {
			uint8_t rgb[3];

			pixel_rgb(src, x, rgb);
			fwrite(rgb, 1, 3, f);
		}
	}
	return fclose(f);
}

/* How many pixels of the real screen are of each color: the commonest
 * few, and how many colors there are in all. */
int screen_census(char *out, int room)
{
	enum { TRACKED = 64, SHOWN = 8 };
	static struct {
		uint32_t rgb;
		long count;
	} seen[TRACKED];
	int nseen = 0, more = 0, used = 0, x, y, i, j;

	for (y = 0; y < fb.h; y++) {
		const uint8_t *src = fb.pixels + (size_t)y * fb.stride;

		for (x = 0; x < fb.w; x++) {
			uint8_t rgb[3];
			uint32_t v;

			pixel_rgb(src, x, rgb);
			v = rgb[0] << 16 | rgb[1] << 8 | rgb[2];
			for (i = 0; i < nseen && seen[i].rgb != v; i++)
				;
			if (i == nseen) {
				if (nseen == TRACKED) {
					more = 1;
					continue;
				}
				seen[nseen].rgb = v;
				seen[nseen++].count = 0;
			}
			seen[i].count++;
		}
	}
	used += snprintf(out + used, room - used, "colors %d%s\n", nseen,
			 more ? " or more" : "");
	for (j = 0; j < SHOWN && j < nseen; j++) {
		int best = j;

		for (i = j + 1; i < nseen; i++)
			if (seen[i].count > seen[best].count)
				best = i;
		if (best != j) {
			uint32_t rgb = seen[j].rgb;
			long count = seen[j].count;

			seen[j] = seen[best];
			seen[best].rgb = rgb;
			seen[best].count = count;
		}
		used += snprintf(out + used, room - used, "color %06x %ld\n",
				 (unsigned)seen[j].rgb, seen[j].count);
	}
	return used;
}
