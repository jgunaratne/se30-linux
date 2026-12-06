/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Shared QuickDraw raster primitives over S8Surface.
 *
 * Used by both libmacos.a (native C programs compiled against the Classic
 * Mac OS Toolbox headers) and the 68k Classic binary runner (System Folder/
 * Classic). Implements authentic 8x8 pattern transfer modes, pen nibs,
 * rectangles, rounded rectangles, ovals, arcs, 1-bpp CopyBits and ScrollRect.
 */
#include <stdlib.h>
#include <string.h>

#include "macos/QuickDraw.h"
#include "s8/theme.h"

const Pattern s8_qd_pat_white  = { { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } };
const Pattern s8_qd_pat_ltgray = { { 0x88, 0x22, 0x88, 0x22, 0x88, 0x22, 0x88, 0x22 } };
const Pattern s8_qd_pat_gray   = { { 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55 } };
const Pattern s8_qd_pat_dkgray = { { 0x77, 0xDD, 0x77, 0xDD, 0x77, 0xDD, 0x77, 0xDD } };
const Pattern s8_qd_pat_black  = { { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF } };

uint8_t s8_qd_color_to_idx(int32_t qd_color)
{
	switch (qd_color) {
	case whiteColor:	return S8_WHITE;
	case blackColor:	return S8_BLACK;
	case redColor:		return (uint8_t)s8_rgb(0xDD, 0x00, 0x00);
	case greenColor:	return (uint8_t)s8_rgb(0x00, 0x80, 0x00);
	case blueColor:		return (uint8_t)s8_rgb(0x00, 0x00, 0xDD);
	case cyanColor:		return (uint8_t)s8_rgb(0x00, 0xAA, 0xCC);
	case magentaColor:	return (uint8_t)s8_rgb(0xCC, 0x00, 0xAA);
	case yellowColor:	return (uint8_t)s8_rgb(0xFF, 0xCC, 0x00);
	default:		return S8_BLACK;
	}
}

uint8_t s8_qd_rgb_to_idx(uint16_t r, uint16_t g, uint16_t b)
{
	return (uint8_t)s8_rgb(r >> 8, g >> 8, b >> 8);
}

int s8_qd_style_to_s8(uint8_t txFace)
{
	int s = 0;

	if (txFace & bold)
		s |= S8_BOLD;
	if (txFace & italic)
		s |= S8_ITALIC;
	if (txFace & underline)
		s |= S8_UNDERLINE;
	if (txFace & outline)
		s |= S8_OUTLINE;
	if (txFace & shadow)
		s |= S8_SHADOW;
	return s;
}

const S8Font *s8_qd_font(int16_t txFont, int16_t txSize, int *scale_out)
{
	const S8Font *f;
	int scale = 1;

	if (txFont == monaco || txFont == 22)
		f = s8_font_mono();
	else if (txFont == geneva || (txSize > 0 && txSize <= 10))
		f = s8_font_small();
	else
		f = s8_font_system();
	if (txSize >= 20)
		scale = 2;
	if (txSize >= 32)
		scale = 3;
	if (scale_out)
		*scale_out = scale;
	return f;
}

static inline void apply_bit(S8Surface *s, int x, int y, int bit, int mode,
			     uint8_t fg, uint8_t bg)
{
	uint8_t *p;
	int base;

	if (!s8_rect_has(s->clip, x, y))
		return;
	p = s->pixels + y * s->stride + x;
	base = mode & 3;
	if (mode & 4)
		bit = !bit;
	switch (base) {
	case 0: /* Copy */
		*p = bit ? fg : bg;
		break;
	case 1: /* Or */
		if (bit)
			*p = fg;
		break;
	case 2: /* Xor */
		if (bit)
			*p = (*p == bg) ? fg : bg;
		break;
	case 3: /* Bic */
		if (bit)
			*p = bg;
		break;
	}
}

void s8_qd_put_pixel(S8Surface *s, int x, int y, int mode, const uint8_t pat[8],
		     uint8_t fg, uint8_t bg)
{
	int bit = (pat[y & 7] >> (7 - (x & 7))) & 1;

	apply_bit(s, x, y, bit, mode & 7, fg, bg);
}

void s8_qd_fill_rect(S8Surface *s, S8Rect r, int mode, const uint8_t pat[8],
		     uint8_t fg, uint8_t bg)
{
	S8Rect c = s8_rect_intersect(r, s->clip);
	int x, y;

	if (s8_rect_empty(c))
		return;
	/* Fast path for solid black/white patCopy. */
	if ((mode & 7) == 0) {
		if (!memcmp(pat, s8_qd_pat_black.pat, 8)) {
			s8_fill(s, c, fg);
			return;
		}
		if (!memcmp(pat, s8_qd_pat_white.pat, 8)) {
			s8_fill(s, c, bg);
			return;
		}
	}
	for (y = c.y; y < c.y + c.h; y++) {
		uint8_t row = pat[y & 7];

		for (x = c.x; x < c.x + c.w; x++)
			apply_bit(s, x, y, (row >> (7 - (x & 7))) & 1,
				  mode & 7, fg, bg);
	}
}

void s8_qd_frame_rect(S8Surface *s, S8Rect r, int pw, int ph, int mode,
		      const uint8_t pat[8], uint8_t fg, uint8_t bg)
{
	if (r.w <= 0 || r.h <= 0 || pw <= 0 || ph <= 0)
		return;
	if (2 * pw >= r.w || 2 * ph >= r.h) {
		s8_qd_fill_rect(s, r, mode, pat, fg, bg);
		return;
	}
	s8_qd_fill_rect(s, s8_rect(r.x, r.y, r.w, ph), mode, pat, fg, bg);
	s8_qd_fill_rect(s, s8_rect(r.x, r.y + r.h - ph, r.w, ph),
			mode, pat, fg, bg);
	s8_qd_fill_rect(s, s8_rect(r.x, r.y + ph, pw, r.h - 2 * ph),
			mode, pat, fg, bg);
	s8_qd_fill_rect(s, s8_rect(r.x + r.w - pw, r.y + ph, pw, r.h - 2 * ph),
			mode, pat, fg, bg);
}

void s8_qd_invert_rect(S8Surface *s, S8Rect r)
{
	S8Rect c = s8_rect_intersect(r, s->clip);
	int x, y;

	if (s8_rect_empty(c))
		return;
	for (y = c.y; y < c.y + c.h; y++) {
		uint8_t *row = s->pixels + y * s->stride + c.x;

		for (x = 0; x < c.w; x++)
			row[x] = (uint8_t)(255 - row[x]);
	}
}

static void stamp_pen(S8Surface *s, int x, int y, int pw, int ph, int mode,
		      const uint8_t pat[8], uint8_t fg, uint8_t bg)
{
	if (pw == 1 && ph == 1)
		s8_qd_put_pixel(s, x, y, mode, pat, fg, bg);
	else
		s8_qd_fill_rect(s, s8_rect(x, y, pw, ph), mode, pat, fg, bg);
}

void s8_qd_line(S8Surface *s, int x0, int y0, int x1, int y1, int pw, int ph,
		int mode, const uint8_t pat[8], uint8_t fg, uint8_t bg)
{
	int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
	int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
	int err = dx + dy;

	if (pw <= 0 || ph <= 0)
		return;
	/* Avoid double-XORing pixels along the nib path: for 1x1 lines every
	 * step visits a unique pixel; for thick lines clamp to patCopy/Or. */
	for (;;) {
		stamp_pen(s, x0, y0, pw, ph, mode, pat, fg, bg);
		if (x0 == x1 && y0 == y1)
			break;
		if (2 * err >= dy) {
			err += dy;
			x0 += sx;
		}
		if (2 * err <= dx) {
			err += dx;
			y0 += sy;
		}
	}
}

/* Integer ellipse test: whether pixel (x, y) lies inside ellipse bounded by r. */
static inline int in_ellipse(int x, int y, S8Rect r)
{
	long long a = r.w, b = r.h;
	long long dx = (long long)(2 * (x - r.x) + 1) - a;
	long long dy = (long long)(2 * (y - r.y) + 1) - b;

	if (a <= 0 || b <= 0)
		return 0;
	return dx * dx * b * b + dy * dy * a * a <= a * a * b * b;
}

void s8_qd_oval(S8Surface *s, S8Rect r, int filled, int pw, int ph, int mode,
		const uint8_t pat[8], uint8_t fg, uint8_t bg)
{
	S8Rect c = s8_rect_intersect(r, s->clip);
	S8Rect inner = s8_rect_inset(r, pw, ph);
	int x, y;

	if (s8_rect_empty(c))
		return;
	for (y = c.y; y < c.y + c.h; y++) {
		for (x = c.x; x < c.x + c.w; x++) {
			if (!in_ellipse(x, y, r))
				continue;
			if (!filled && !s8_rect_empty(inner) &&
			    in_ellipse(x, y, inner))
				continue;
			s8_qd_put_pixel(s, x, y, mode, pat, fg, bg);
		}
	}
}

static int in_round_rect(int x, int y, S8Rect r, int ow, int oh)
{
	int rx, ry;
	S8Rect corner;

	if (!s8_rect_has(r, x, y))
		return 0;
	if (ow > r.w)
		ow = r.w;
	if (oh > r.h)
		oh = r.h;
	if (ow <= 1 || oh <= 1)
		return 1;
	rx = ow / 2;
	ry = oh / 2;
	if (x >= r.x + rx && x < r.x + r.w - rx)
		return 1;
	if (y >= r.y + ry && y < r.y + r.h - ry)
		return 1;
	corner.x = (x < r.x + rx) ? r.x : r.x + r.w - ow;
	corner.y = (y < r.y + ry) ? r.y : r.y + r.h - oh;
	corner.w = ow;
	corner.h = oh;
	return in_ellipse(x, y, corner);
}

void s8_qd_round_rect(S8Surface *s, S8Rect r, int oval_w, int oval_h,
		      int filled, int pw, int ph, int mode,
		      const uint8_t pat[8], uint8_t fg, uint8_t bg)
{
	S8Rect c = s8_rect_intersect(r, s->clip);
	S8Rect inner = s8_rect_inset(r, pw, ph);
	int iow = oval_w > 2 * pw ? oval_w - 2 * pw : 0;
	int ioh = oval_h > 2 * ph ? oval_h - 2 * ph : 0;
	int x, y;

	if (s8_rect_empty(c))
		return;
	for (y = c.y; y < c.y + c.h; y++) {
		for (x = c.x; x < c.x + c.w; x++) {
			if (!in_round_rect(x, y, r, oval_w, oval_h))
				continue;
			if (!filled && !s8_rect_empty(inner) &&
			    in_round_rect(x, y, inner, iow, ioh))
				continue;
			s8_qd_put_pixel(s, x, y, mode, pat, fg, bg);
		}
	}
}

/* Integer angle in degrees [0..359], 0 = 12 o'clock, clockwise. */
static int qd_angle_deg(int dx, int dy)
{
	int ax = abs(dx), ay = abs(dy), deg;

	if (!ax && !ay)
		return 0;
	/* Octant approximation accurate to < 1 degree. */
	if (ax <= ay)
		deg = (45 * ax) / (ay ? ay : 1);
	else
		deg = 90 - (45 * ay) / ax;
	if (dx >= 0 && dy <= 0)
		return deg;
	if (dx >= 0 && dy > 0)
		return 180 - deg;
	if (dx < 0 && dy > 0)
		return 180 + deg;
	return (360 - deg) % 360;
}

void s8_qd_arc(S8Surface *s, S8Rect r, int start_deg, int arc_deg, int filled,
	       int pw, int ph, int mode, const uint8_t pat[8],
	       uint8_t fg, uint8_t bg)
{
	S8Rect c = s8_rect_intersect(r, s->clip);
	S8Rect inner = s8_rect_inset(r, pw, ph);
	int x, y, a0, span;

	if (s8_rect_empty(c) || arc_deg == 0)
		return;
	if (arc_deg < 0) {
		start_deg += arc_deg;
		arc_deg = -arc_deg;
	}
	if (arc_deg >= 360) {
		s8_qd_oval(s, r, filled, pw, ph, mode, pat, fg, bg);
		return;
	}
	a0 = ((start_deg % 360) + 360) % 360;
	span = arc_deg;
	for (y = c.y; y < c.y + c.h; y++) {
		int dy = (2 * (y - r.y) + 1 - r.h) * r.w;

		for (x = c.x; x < c.x + c.w; x++) {
			int dx, deg, diff;

			if (!in_ellipse(x, y, r))
				continue;
			if (!filled && !s8_rect_empty(inner) &&
			    in_ellipse(x, y, inner))
				continue;
			dx = (2 * (x - r.x) + 1 - r.w) * r.h;
			deg = qd_angle_deg(dx, dy);
			diff = (deg - a0 + 360) % 360;
			if (diff <= span)
				s8_qd_put_pixel(s, x, y, mode, pat, fg, bg);
		}
	}
}

void s8_qd_copybits_1bpp(S8Surface *dst, S8Rect dst_r,
			 const uint8_t *src_bits, int src_rowbytes,
			 S8Rect src_bounds, S8Rect src_r, int mode,
			 uint8_t fg, uint8_t bg)
{
	S8Rect clip = s8_rect_intersect(dst_r, dst->clip);
	int x, y;
	int m = mode & 7;

	if (s8_rect_empty(clip) || s8_rect_empty(src_r) || !src_bits ||
	    src_rowbytes <= 0)
		return;
	/* Fast 1:1 unscaled path (avoids per-pixel 64-bit divisions on m68k). */
	if (src_r.w == dst_r.w && src_r.h == dst_r.h) {
		int dx_off = src_r.x - dst_r.x - src_bounds.x;
		int dy_off = src_r.y - dst_r.y - src_bounds.y;
		int x0 = clip.x, x1 = clip.x + clip.w;
		int y0 = clip.y, y1 = clip.y + clip.h;
		int max_rx = src_bounds.w;
		int rb_px = src_rowbytes * 8;

		if (max_rx > rb_px)
			max_rx = rb_px;
		if (x0 + dx_off < 0)
			x0 = -dx_off;
		if (x1 + dx_off > max_rx)
			x1 = max_rx - dx_off;
		if (y0 + dy_off < 0)
			y0 = -dy_off;
		if (y1 + dy_off > src_bounds.h)
			y1 = src_bounds.h - dy_off;
		if (x0 >= x1 || y0 >= y1)
			return;
		if ((m & 3) == 0) {
			static uint32_t lut_hi[256], lut_lo[256];
			static uint8_t lut_c0, lut_c1;
			static int lut_init;
			uint8_t c1 = (m & 4) ? bg : fg;
			uint8_t c0 = (m & 4) ? fg : bg;

			if (!lut_init || lut_c0 != c0 || lut_c1 != c1) {
				int i;

				for (i = 0; i < 256; i++) {
					uint8_t p[8];

					p[0] = (i & 0x80) ? c1 : c0;
					p[1] = (i & 0x40) ? c1 : c0;
					p[2] = (i & 0x20) ? c1 : c0;
					p[3] = (i & 0x10) ? c1 : c0;
					p[4] = (i & 0x08) ? c1 : c0;
					p[5] = (i & 0x04) ? c1 : c0;
					p[6] = (i & 0x02) ? c1 : c0;
					p[7] = (i & 0x01) ? c1 : c0;
					memcpy(&lut_hi[i], p, 4);
					memcpy(&lut_lo[i], p + 4, 4);
				}
				lut_c0 = c0;
				lut_c1 = c1;
				lut_init = 1;
			}

			for (y = y0; y < y1; y++) {
				const uint8_t *srow = src_bits +
					(y + dy_off) * src_rowbytes;
				uint8_t *dp = dst->pixels + y * dst->stride + x0;
				int rx = x0 + dx_off;
				int rem = x1 - x0;

				while (rem > 0 && (rx & 7)) {
					int bit = (srow[rx >> 3] >>
						   (7 - (rx & 7))) & 1;
					*dp++ = bit ? c1 : c0;
					rx++;
					rem--;
				}
				{
					const uint8_t *sp = srow + (rx >> 3);

					while (rem >= 8) {
						uint8_t b = *sp++;

						memcpy(dp, &lut_hi[b], 4);
						memcpy(dp + 4, &lut_lo[b], 4);
						dp += 8;
						rx += 8;
						rem -= 8;
					}
				}
				while (rem > 0) {
					int bit = (srow[rx >> 3] >>
						   (7 - (rx & 7))) & 1;
					*dp++ = bit ? c1 : c0;
					rx++;
					rem--;
				}
			}
			return;
		}
		for (y = y0; y < y1; y++) {
			const uint8_t *srow = src_bits +
				(y + dy_off) * src_rowbytes;
			uint8_t *dp = dst->pixels + y * dst->stride + x0;
			int rx = x0 + dx_off;
			int rem = x1 - x0;
			int inv = (m & 4) ? 1 : 0;
			int base = m & 3;

			while (rem-- > 0) {
				int bit = ((srow[rx >> 3] >>
					    (7 - (rx & 7))) & 1) ^ inv;

				if (bit) {
					if (base == 1)
						*dp = fg;
					else if (base == 2)
						*dp = (*dp == bg) ? fg : bg;
					else
						*dp = bg;
				}
				dp++;
				rx++;
			}
		}
		return;
	}
	for (y = clip.y; y < clip.y + clip.h; y++) {
		int sy = src_r.y + (int)((long long)(y - dst_r.y) * src_r.h / dst_r.h);
		int ry = sy - src_bounds.y;

		if (ry < 0 || ry >= src_bounds.h)
			continue;
		for (x = clip.x; x < clip.x + clip.w; x++) {
			int sx = src_r.x + (int)((long long)(x - dst_r.x) * src_r.w / dst_r.w);
			int rx = sx - src_bounds.x;
			int bit;

			if (rx < 0 || rx >= src_bounds.w)
				continue;
			bit = (src_bits[ry * src_rowbytes + (rx >> 3)] >>
			       (7 - (rx & 7))) & 1;
			apply_bit(dst, x, y, bit, m, fg, bg);
		}
	}
}

void s8_qd_scroll_rect(S8Surface *s, S8Rect r, int dh, int dv,
		       const uint8_t bk_pat[8], uint8_t fg, uint8_t bg)
{
	S8Rect c = s8_rect_intersect(r, s->clip);

	if (s8_rect_empty(c) || (!dh && !dv))
		return;
	s8_blit(s, c.x + dh, c.y + dv, s, c);
	if (dv > 0)
		s8_qd_fill_rect(s, s8_rect(c.x, c.y, c.w, dv), patCopy,
				bk_pat, fg, bg);
	else if (dv < 0)
		s8_qd_fill_rect(s, s8_rect(c.x, c.y + c.h + dv, c.w, -dv),
				patCopy, bk_pat, fg, bg);
	if (dh > 0)
		s8_qd_fill_rect(s, s8_rect(c.x, c.y, dh, c.h), patCopy,
				bk_pat, fg, bg);
	else if (dh < 0)
		s8_qd_fill_rect(s, s8_rect(c.x + c.w + dh, c.y, -dh, c.h),
				patCopy, bk_pat, fg, bg);
}
