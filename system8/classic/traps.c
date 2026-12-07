/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Classic 68k Mac OS Line-A (0xA000..0xAFFF) OS & Toolbox Trap Dispatcher.
 *
 * Bridges unmodified 68k Mac OS applications directly onto System 8 windows,
 * menus, controls, dialogs, clipboard, and QuickDraw surfaces.
 */
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "classic.h"

/* ---- Helpers ---- */

static void noop_draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	(void)w;
	(void)s;
	(void)dirty;
}

static void push_ev(MacVM *vm, const MacEvent *ev)
{
	int next = (vm->ev_tail + 1) % MAC_EVQ_SIZE;

	if (next == vm->ev_head)
		return;
	vm->evq[vm->ev_tail] = *ev;
	vm->ev_tail = next;
}

static MacWin *win_by_addr(MacVM *vm, uint32_t addr)
{
	int i;

	addr = vm_norm_addr(vm, addr);
	for (i = 0; i < MAC_MAX_WINDOWS; i++)
		if (vm->wins[i].used && vm->wins[i].guest_addr == addr)
			return &vm->wins[i];
	return 0;
}

static MacWin *win_by_s8(MacVM *vm, S8Window *sw)
{
	int i;

	for (i = 0; i < MAC_MAX_WINDOWS; i++)
		if (vm->wins[i].used && vm->wins[i].s8 == sw)
			return &vm->wins[i];
	return 0;
}

static MacWin *cur_win(MacVM *vm)
{
	return vm->cur_port ? win_by_addr(vm, vm->cur_port) : 0;
}

static S8Surface *cur_surface(MacVM *vm, MacWin **mw_out)
{
	MacWin *mw = cur_win(vm);

	if (mw) {
		mw->shadow_valid = 0;
		mw->mirror_clean = 0;
	}
	if (mw_out)
		*mw_out = mw;
	return (mw && mw->s8) ? &mw->s8->surface : 0;
}

/* A long word that may sit at any even (or odd) address. */
typedef uint32_t __attribute__((may_alias, aligned(1))) u32_any;

static int rows_equal(const uint8_t *a, const uint8_t *b, int n)
{
	const u32_any *wa = (const u32_any *)a, *wb = (const u32_any *)b;
	int i, words = n >> 2;

	/* The loop a frame's unchanged rows go through, 16 times a row on
	 * an SE/30's screen: kept to a load, a compare and a branch. */
	for (i = 0; i < words; i++)
		if (wa[i] != wb[i])
			return 0;
	for (i = words << 2; i < n; i++)
		if (a[i] != b[i])
			return 0;
	return 1;
}

/* At most this many rectangles come out of copybits_dirty_diff, and it
 * looks at no more than CB_SEARCH_RECTS on the way (merging them two at a
 * time costs the square of their number). */
#define CB_MAX_RECTS	12
#define CB_SEARCH_RECTS	24

/* Merges the two of rects[0..n) whose union adds least area, n > 1. */
static void cb_merge_closest(S8Rect *rects, int n)
{
	long best = -1;
	int bi = 0, bj = 1, i, j;

	for (i = 0; i < n; i++)
		for (j = i + 1; j < n; j++) {
			S8Rect u = s8_rect_union(rects[i], rects[j]);
			long extra = (long)u.w * u.h -
				     (long)rects[i].w * rects[i].h -
				     (long)rects[j].w * rects[j].h;

			if (best < 0 || extra < best) {
				best = extra;
				bi = i;
				bj = j;
			}
		}
	rects[bi] = s8_rect_union(rects[bi], rects[bj]);
	rects[bj] = rects[n - 1];
}

/*
 * Diff a 1-bpp srcCopy offscreen->window blit against the window's shadow
 * copy of the last 1-bpp frame, and bring the shadow up to date.
 *
 * A game redraws its whole window each frame, and between frames only its
 * sprites change: a figure here, a bat over there. What changed is found
 * a tile at a time (32 pixels by 8 rows, compared a long word at a time),
 * and handed back as up to CB_MAX_RECTS rectangles in window coordinates
 * (out[], *nout) that cover it. Only those are then turned into 8-bit
 * pixels here and put on the screen by the window server, which on an
 * SE/30 is most of what a frame costs: one rectangle around two sprites on
 * opposite sides of the screen would have it all redrawn.
 *
 * Returns 0 if nothing changed (skip the blit), 1 with out[] filled (the
 * whole of *dr8 on the first frame), or -1 if this blit is not eligible
 * for shadow tracking.
 */
static int copybits_dirty_diff(MacWin *mw, S8Surface *s,
			       const uint8_t *src_bits, int src_rb,
			       S8Rect src_bounds, const S8Rect *sr8,
			       const S8Rect *dr8, S8Rect *out, int *nout)
{
	int rx0 = sr8->x - src_bounds.x;
	int ry0 = sr8->y - src_bounds.y;
	int bx_off, copy_rb, y;
	size_t need;

	if (sr8->w < 64 || sr8->h < 64 || sr8->w != dr8->w || sr8->h != dr8->h)
		return -1;
	if (rx0 < 0 || ry0 < 0 || (rx0 & 7) || (sr8->w & 7))
		return -1;
	bx_off = rx0 >> 3;
	copy_rb = sr8->w >> 3;
	if (bx_off + copy_rb > src_rb || ry0 + sr8->h > src_bounds.h)
		return -1;
	if (dr8->x < s->clip.x || dr8->y < s->clip.y ||
	    dr8->x + dr8->w > s->clip.x + s->clip.w ||
	    dr8->y + dr8->h > s->clip.y + s->clip.h)
		return -1;

	need = (size_t)copy_rb * (size_t)sr8->h;
	if (!mw->shadow_valid || mw->shadow_dx != dr8->x ||
	    mw->shadow_dy != dr8->y || mw->shadow_w != sr8->w ||
	    mw->shadow_h != sr8->h || mw->shadow_rb != copy_rb ||
	    mw->shadow_fg != mw->fg_idx || mw->shadow_bg != mw->bg_idx) {
		size_t cur = mw->copybits_shadow
			? (size_t)mw->shadow_rb * (size_t)mw->shadow_h : 0;

		if (!mw->copybits_shadow || cur != need) {
			uint8_t *nb = realloc(mw->copybits_shadow, need);

			if (!nb) {
				mw->shadow_valid = 0;
				return -1;
			}
			mw->copybits_shadow = nb;
		}
		for (y = 0; y < sr8->h; y++)
			memcpy(mw->copybits_shadow + (size_t)y * (size_t)copy_rb,
			       src_bits + (size_t)(ry0 + y) * (size_t)src_rb +
				       (size_t)bx_off,
			       (size_t)copy_rb);
		mw->shadow_dx = dr8->x;
		mw->shadow_dy = dr8->y;
		mw->shadow_w = sr8->w;
		mw->shadow_h = sr8->h;
		mw->shadow_rb = copy_rb;
		mw->shadow_fg = mw->fg_idx;
		mw->shadow_bg = mw->bg_idx;
		mw->shadow_valid = 1;
		out[0] = *dr8;
		*nout = 1;
		return 1;
	}

	{
		/* Columns of colb bytes, at most 32 of them, so that a band
		 * of rows has its changed columns in one long word. */
		int colb = 4, ncol, nband = (sr8->h + 7) >> 3, b;
		uint32_t bandmask[nband];
		int16_t band_y0[nband], band_y1[nband];
		S8Rect found[CB_SEARCH_RECTS];
		int nfound = 0, overflow = 0, i;
		uint32_t any = 0;

		while ((copy_rb + colb - 1) / colb > 32)
			colb <<= 1;
		ncol = (copy_rb + colb - 1) / colb;
		for (b = 0; b < nband; b++) {
			bandmask[b] = 0;
			band_y0[b] = 8;
			band_y1[b] = -1;
		}
		for (y = 0; y < sr8->h; y++) {
			const uint8_t *srow = src_bits +
				(size_t)(ry0 + y) * (size_t)src_rb +
				(size_t)bx_off;
			uint8_t *shrow = mw->copybits_shadow +
				(size_t)y * (size_t)copy_rb;
			uint32_t m = 0;
			int c, o;

			if (rows_equal(srow, shrow, copy_rb))
				continue;
			if (colb == 4) {
				/* A long word a column: compared, and copied
				 * over if changed, in place. */
				for (c = 0, o = 0; o + 4 <= copy_rb;
				     c++, o += 4) {
					uint32_t a, b2;

					memcpy(&a, srow + o, 4);
					memcpy(&b2, shrow + o, 4);
					if (a != b2) {
						m |= 1u << c;
						memcpy(shrow + o, &a, 4);
					}
				}
				for (; o < copy_rb; o++)
					if (srow[o] != shrow[o]) {
						m |= 1u << c;
						shrow[o] = srow[o];
					}
			} else {
				for (c = 0, o = 0; c < ncol; c++, o += colb) {
					int len = copy_rb - o < colb
						? copy_rb - o : colb;

					if (rows_equal(srow + o, shrow + o, len))
						continue;
					m |= 1u << c;
					memcpy(shrow + o, srow + o, (size_t)len);
				}
			}
			if (!m)
				continue;
			b = y >> 3;
			bandmask[b] |= m;
			if (band_y0[b] > (y & 7))
				band_y0[b] = (int16_t)(y & 7);
			band_y1[b] = (int16_t)(y & 7);
			any |= m;
		}
		if (!any)
			return 0;

		/*
		 * Runs of changed columns in each band of rows; a run that
		 * has the same columns as one in the band above carries
		 * that rectangle on down. A rectangle's top and bottom go no
		 * further than the first and last changed rows of its bands.
		 */
	again:
		{
			int open[32], nopen = 0;	/* indexes into found[] */
			int ostart[32], oend[32];

			for (b = 0; b < nband && !overflow; b++) {
				uint32_t m = bandmask[b];
				int nnew = 0, nstart[32], nend[32], nidx[32];
				int c = 0;

				while (m >> c) {
					int c1;

					while (!((m >> c) & 1u))
						c++;
					c1 = c;
					while (c1 + 1 < 32 && ((m >> (c1 + 1)) & 1u))
						c1++;
					nstart[nnew] = c;
					nend[nnew] = c1;
					nidx[nnew] = -1;
					for (i = 0; i < nopen; i++)
						if (ostart[i] == c && oend[i] == c1)
							nidx[nnew] = open[i];
					if (nidx[nnew] < 0) {
						int x0 = c * colb * 8;
						int x1 = (c1 + 1) * colb;

						if (x1 > copy_rb)
							x1 = copy_rb;
						if (nfound == CB_SEARCH_RECTS) {
							overflow = 1;
							break;
						}
						nidx[nnew] = nfound;
						found[nfound++] = s8_rect(
							x0, b * 8 + band_y0[b],
							x1 * 8 - x0, 0);
					}
					found[nidx[nnew]].h =
						b * 8 + band_y1[b] + 1 -
						found[nidx[nnew]].y;
					nnew++;
					c = c1 + 1;
					if (c >= 32)
						break;
				}
				for (i = 0; i < nnew; i++) {
					open[i] = nidx[i];
					ostart[i] = nstart[i];
					oend[i] = nend[i];
				}
				nopen = nnew;
			}
		}
		if (overflow && colb < copy_rb) {
			/* Changes all over: try again with columns twice as
			 * wide, so that neighbouring changes run together. */
			for (b = 0; b < nband; b++) {
				uint32_t m = bandmask[b], w = 0;

				for (i = 0; i < 16; i++)
					if (m & (3u << (2 * i)))
						w |= 1u << i;
				bandmask[b] = w;
			}
			colb <<= 1;
			ncol = (ncol + 1) >> 1;
			overflow = 0;
			nfound = 0;
			any = 0;
			for (b = 0; b < nband; b++)
				any |= bandmask[b];
			goto again;
		}
		if (overflow) {
			/* Changes all over: one rectangle round them. */
			int top = -1, bot = -1, c0 = 32, c1 = -1, x1;

			for (b = 0; b < nband; b++) {
				if (!bandmask[b])
					continue;
				if (top < 0)
					top = b * 8 + band_y0[b];
				bot = b * 8 + band_y1[b];
			}
			for (i = 0; i < 32; i++)
				if ((any >> i) & 1u) {
					if (c0 > i)
						c0 = i;
					c1 = i;
				}
			x1 = (c1 + 1) * colb;
			if (x1 > copy_rb)
				x1 = copy_rb;
			found[0] = s8_rect(c0 * colb * 8, top,
					   x1 * 8 - c0 * colb * 8,
					   bot + 1 - top);
			nfound = 1;
		}
		while (nfound > CB_MAX_RECTS)
			cb_merge_closest(found, nfound--);
		for (i = 0; i < nfound; i++)
			out[i] = s8_rect_offset(found[i], dr8->x, dr8->y);
		*nout = nfound;
		return 1;
	}
}

static void apply_clip(MacVM *vm, MacWin *mw, S8Surface *s);

/* ---- Offscreen 1-bpp QuickDraw BitMap helpers ---- */

typedef struct {
	uint32_t base;
	int rb;
	int bt, bl, bb, br;
	S8Rect clip;
} OffBM;

static S8Rect port_clip_rect(const MacVM *vm, uint32_t port, S8Rect bounds)
{
	uint32_t crgn = port ? vm_rd32(vm, port + GP_CLIPRGN) : 0;

	if (crgn) {
		uint32_t rp = vm_handle_deref(vm, crgn);

		if (rp) {
			int16_t t, l, b, r;

			vm_rd_rect(vm, rp + 2, &t, &l, &b, &r);
			bounds = s8_rect_intersect(bounds,
						   s8_rect(l, t, r - l, b - t));
		}
	}
	return bounds;
}

static int read_guest_bm(const MacVM *vm, uint32_t bm_addr, OffBM *out)
{
	uint32_t base;
	int rb;
	int16_t t, l, b, r;

	if (!bm_addr)
		return 0;
	base = vm_norm_addr(vm, vm_rd32(vm, bm_addr));
	rb = (int)(vm_rd16(vm, bm_addr + 4) & 0x3FFFu);
	vm_rd_rect(vm, bm_addr + 6, &t, &l, &b, &r);
	if (!base || rb <= 0 || b <= t || r <= l)
		return 0;
	if (base + (uint32_t)(b - t) * (uint32_t)rb > vm->ram_size)
		return 0;
	out->base = base;
	out->rb = rb;
	out->bt = t;
	out->bl = l;
	out->bb = b;
	out->br = r;
	out->clip = s8_rect(l, t, r - l, b - t);
	return 1;
}

static int cur_offscreen_bm(const MacVM *vm, OffBM *out)
{
	if (!vm->cur_port)
		return 0;
	if (!read_guest_bm(vm, vm->cur_port + GP_PORTBITS, out))
		return 0;
	out->clip = port_clip_rect(vm, vm->cur_port, out->clip);
	return 1;
}

static inline void bm1_apply_bit(MacVM *vm, const OffBM *bm, int x, int y,
				 int bit, int mode)
{
	uint8_t *byte;
	uint8_t mask;
	int rx, ry, base;

	if (!s8_rect_has(bm->clip, x, y))
		return;
	rx = x - bm->bl;
	ry = y - bm->bt;
	if (rx < 0 || rx >= bm->br - bm->bl || ry < 0 || ry >= bm->bb - bm->bt)
		return;
	if ((rx >> 3) >= bm->rb)
		return;
	byte = vm->ram + bm->base + ry * bm->rb + (rx >> 3);
	mask = (uint8_t)(1u << (7 - (rx & 7)));
	base = mode & 3;
	if (mode & 4)
		bit = !bit;
	switch (base) {
	case 0: /* Copy */
		if (bit) *byte |= mask;
		else *byte &= (uint8_t)~mask;
		break;
	case 1: /* Or */
		if (bit) *byte |= mask;
		break;
	case 2: /* Xor */
		if (bit) *byte ^= mask;
		break;
	case 3: /* Bic */
		if (bit) *byte &= (uint8_t)~mask;
		break;
	}
}

static void bm1_fill_rect(MacVM *vm, const OffBM *bm, S8Rect r, int mode,
			  const uint8_t pat[8])
{
	/* Eight pixels at a time, as bm1_apply_bit would do them one by one:
	 * a game that erases its whole offscreen picture each frame (172
	 * thousand pixels) would otherwise spend a second over it on an
	 * SE/30. */
	S8Rect c = s8_rect_intersect(r, bm->clip);
	int maxw = bm->rb * 8 < bm->br - bm->bl ? bm->rb * 8 : bm->br - bm->bl;
	int sh = bm->bl & 7, base = mode & 3, y;

	c = s8_rect_intersect(c, s8_rect(bm->bl, bm->bt, maxw, bm->bb - bm->bt));
	if (s8_rect_empty(c))
		return;
	for (y = c.y; y < c.y + c.h; y++) {
		uint8_t p = pat[y & 7];
		uint8_t *row = vm->ram + bm->base +
			       (size_t)(y - bm->bt) * (size_t)bm->rb;
		int rx0 = c.x - bm->bl, rx1 = c.x + c.w - bm->bl - 1;
		int b0 = rx0 >> 3, b1 = rx1 >> 3, b;
		uint8_t m0 = (uint8_t)(0xFFu >> (rx0 & 7));
		uint8_t m1 = (uint8_t)(0xFFu << (7 - (rx1 & 7)));

		/* The pattern lines up with the port's coordinates, which
		 * need not start on a byte of the bitmap. */
		if (sh)
			p = (uint8_t)(p << sh | p >> (8 - sh));
		if (mode & 4)
			p = (uint8_t)~p;
		for (b = b0; b <= b1; b++) {
			uint8_t m = 0xFF, *d = row + b;

			if (b == b0)
				m &= m0;
			if (b == b1)
				m &= m1;
			switch (base) {
			case 0: /* Copy */
				*d = (uint8_t)((*d & ~m) | (p & m));
				break;
			case 1: /* Or */
				*d |= (uint8_t)(p & m);
				break;
			case 2: /* Xor */
				*d ^= (uint8_t)(p & m);
				break;
			case 3: /* Bic */
				*d &= (uint8_t)~(p & m);
				break;
			}
		}
	}
}

static void bm1_frame_rect(MacVM *vm, const OffBM *bm, S8Rect r, int pw, int ph,
			   int mode, const uint8_t pat[8])
{
	if (r.w <= 0 || r.h <= 0 || pw <= 0 || ph <= 0)
		return;
	if (2 * pw >= r.w || 2 * ph >= r.h) {
		bm1_fill_rect(vm, bm, r, mode, pat);
		return;
	}
	bm1_fill_rect(vm, bm, s8_rect(r.x, r.y, r.w, ph), mode, pat);
	bm1_fill_rect(vm, bm, s8_rect(r.x, r.y + r.h - ph, r.w, ph), mode, pat);
	bm1_fill_rect(vm, bm, s8_rect(r.x, r.y + ph, pw, r.h - 2 * ph), mode, pat);
	bm1_fill_rect(vm, bm, s8_rect(r.x + r.w - pw, r.y + ph, pw, r.h - 2 * ph),
		      mode, pat);
}

static void bm1_line(MacVM *vm, const OffBM *bm, int x0, int y0, int x1, int y1,
		     int pw, int ph, int mode, const uint8_t pat[8])
{
	int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
	int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
	int err = dx + dy;

	if (pw <= 0 || ph <= 0)
		return;
	for (;;) {
		if (pw == 1 && ph == 1) {
			int bit = (pat[y0 & 7] >> (7 - (x0 & 7))) & 1;

			bm1_apply_bit(vm, bm, x0, y0, bit, mode & 7);
		} else {
			bm1_fill_rect(vm, bm, s8_rect(x0, y0, pw, ph), mode, pat);
		}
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

static void bm1_copybits(MacVM *vm, const OffBM *dst, S8Rect dst_r,
			 const uint8_t *src_bits, int src_rb,
			 S8Rect src_bounds, S8Rect src_r, int mode)
{
	S8Rect clip = s8_rect_intersect(dst_r, dst->clip);
	int x, y;
	int m = mode & 7;

	if (s8_rect_empty(clip) || s8_rect_empty(src_r) || !src_bits ||
	    src_rb <= 0)
		return;
	/* Fast 1:1 unscaled path (no per-pixel 64-bit divisions on m68k). */
	if (src_r.w == dst_r.w && src_r.h == dst_r.h) {
		int sdx = src_r.x - dst_r.x - src_bounds.x;
		int sdy = src_r.y - dst_r.y - src_bounds.y;
		int x0 = clip.x, x1 = clip.x + clip.w;
		int y0 = clip.y, y1 = clip.y + clip.h;
		int smax_x = src_bounds.w;
		int dmax_x = dst->br - dst->bl;
		int inv = (m & 4) ? 1 : 0;
		int base = m & 3;

		if (smax_x > src_rb * 8)
			smax_x = src_rb * 8;
		if (dmax_x > dst->rb * 8)
			dmax_x = dst->rb * 8;
		if (x0 < dst->bl)
			x0 = dst->bl;
		if (x1 > dst->bl + dmax_x)
			x1 = dst->bl + dmax_x;
		if (x0 + sdx < 0)
			x0 = -sdx;
		if (x1 + sdx > smax_x)
			x1 = smax_x - sdx;
		if (y0 < dst->bt)
			y0 = dst->bt;
		if (y1 > dst->bb)
			y1 = dst->bb;
		if (y0 + sdy < 0)
			y0 = -sdy;
		if (y1 + sdy > src_bounds.h)
			y1 = src_bounds.h - sdy;
		if (x0 >= x1 || y0 >= y1)
			return;
		for (y = y0; y < y1; y++) {
			const uint8_t *srow = src_bits + (y + sdy) * src_rb;
			uint8_t *drow = vm->ram + dst->base +
					(y - dst->bt) * dst->rb;
			int srx = x0 + sdx;
			int drx = x0 - dst->bl;
			int rem = x1 - x0;

			if ((srx & 7) == (drx & 7)) {
				while (rem > 0 && (drx & 7)) {
					int bit = ((srow[srx >> 3] >>
						    (7 - (srx & 7))) & 1) ^ inv;
					uint8_t mask = (uint8_t)(1u << (7 - (drx & 7)));
					uint8_t *db = drow + (drx >> 3);

					if (base == 0) {
						if (bit) *db |= mask;
						else *db &= (uint8_t)~mask;
					} else if (bit) {
						if (base == 1) *db |= mask;
						else if (base == 2) *db ^= mask;
						else *db &= (uint8_t)~mask;
					}
					srx++;
					drx++;
					rem--;
				}
				{
					const uint8_t *sp = srow + (srx >> 3);
					uint8_t *dp = drow + (drx >> 3);
					int nbytes = rem >> 3;

					if (nbytes > 0) {
						int i;

						if (base == 0 && !inv) {
							memcpy(dp, sp, (size_t)nbytes);
						} else if (base == 0) {
							for (i = 0; i < nbytes; i++)
								dp[i] = (uint8_t)~sp[i];
						} else if (base == 1) {
							for (i = 0; i < nbytes; i++)
								dp[i] |= inv ? (uint8_t)~sp[i] : sp[i];
						} else if (base == 2) {
							for (i = 0; i < nbytes; i++)
								dp[i] ^= inv ? (uint8_t)~sp[i] : sp[i];
						} else {
							for (i = 0; i < nbytes; i++)
								dp[i] &= (uint8_t)~(inv ? (uint8_t)~sp[i] : sp[i]);
						}
						srx += nbytes * 8;
						drx += nbytes * 8;
						rem -= nbytes * 8;
					}
				}
			}
			while (rem-- > 0) {
				int bit = ((srow[srx >> 3] >>
					    (7 - (srx & 7))) & 1) ^ inv;
				uint8_t mask = (uint8_t)(1u << (7 - (drx & 7)));
				uint8_t *db = drow + (drx >> 3);

				if (base == 0) {
					if (bit) *db |= mask;
					else *db &= (uint8_t)~mask;
				} else if (bit) {
					if (base == 1) *db |= mask;
					else if (base == 2) *db ^= mask;
					else *db &= (uint8_t)~mask;
				}
				srx++;
				drx++;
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

			if (rx < 0 || rx >= src_bounds.w || (rx >> 3) >= src_rb)
				continue;
			bit = (src_bits[ry * src_rb + (rx >> 3)] >>
			       (7 - (rx & 7))) & 1;
			bm1_apply_bit(vm, dst, x, y, bit, m);
		}
	}
}

static int bm1_draw_text(MacVM *vm, const OffBM *bm, int x, int baseline,
			 const S8Font *f, const char *txt, int len, int style,
			 int scale, int mode)
{
	int i, h = f->ascent + f->descent;
	int y0 = baseline - f->ascent * scale;

	for (i = 0; i < len; i++) {
		unsigned char ch = (unsigned char)txt[i];
		uint16_t gi;
		const S8Glyph *g;
		int row, col, sy, sx;

		if (ch == ' ' || ch == 0xCA) {
			x += f->space * scale;
			continue;
		}
		if (ch < 0x20 || ch >= 0x80)
			ch = '?';
		gi = f->ascii[ch - 0x20];
		if (gi == 0xFFFF || gi >= f->nglyphs) {
			x += f->space * scale;
			continue;
		}
		g = &f->glyphs[gi];
		for (row = 0; row < h; row++) {
			uint16_t bits = f->rows[g->offset + row];

			for (col = 0; col < g->width; col++) {
				if (!(bits & (0x8000u >> col)))
					continue;
				for (sy = 0; sy < scale; sy++) {
					for (sx = 0; sx < scale; sx++) {
						int px = x + col * scale + sx;
						int py = y0 + row * scale + sy;

						bm1_apply_bit(vm, bm, px, py, 1,
							      mode & 7);
						if (style & S8_BOLD)
							bm1_apply_bit(vm, bm,
								      px + 1, py,
								      1, mode & 7);
					}
				}
			}
		}
		x += (g->advance + (style & S8_BOLD ? 1 : 0)) * scale;
	}
	return x;
}

static void blit_1bpp_to_port(MacVM *vm, const uint8_t *src_bits, int src_rb,
			      S8Rect src_bounds, S8Rect src_r, S8Rect dst_r,
			      int mode, S8Rect extra_clip, int use_extra_clip)
{
	OffBM obm;
	MacWin *mw = 0;
	S8Surface *s;

	if (cur_offscreen_bm(vm, &obm)) {
		if (use_extra_clip)
			obm.clip = s8_rect_intersect(obm.clip, extra_clip);
		bm1_copybits(vm, &obm, dst_r, src_bits, src_rb, src_bounds,
			     src_r, mode);
		return;
	}
	s = cur_surface(vm, &mw);
	if (s && mw) {
		S8Rect clip;

		apply_clip(vm, mw, s);
		if (use_extra_clip) {
			clip = s8_rect_intersect(s->clip, extra_clip);
			s8_clip(s, clip);
		}
		s8_qd_copybits_1bpp(s, dst_r, src_bits, src_rb, src_bounds,
				    src_r, mode, mw->fg_idx, mw->bg_idx);
		s8_unclip(s);
		s8_invalidate(mw->s8, dst_r);
	}
}

/* ---- PICT Version 1 Renderer (_DrawPicture) ---- */

static void pict_map_rect(S8Rect pf, S8Rect dr, int16_t t, int16_t l,
			  int16_t b, int16_t r, S8Rect *out)
{
	int pw = pf.w ? pf.w : 1, ph = pf.h ? pf.h : 1;
	int x0 = dr.x + (int)((long long)(l - pf.x) * dr.w / pw);
	int y0 = dr.y + (int)((long long)(t - pf.y) * dr.h / ph);
	int x1 = dr.x + (int)((long long)(r - pf.x) * dr.w / pw);
	int y1 = dr.y + (int)((long long)(b - pf.y) * dr.h / ph);

	*out = s8_rect(x0, y0, x1 - x0, y1 - y0);
}

static void pict_map_pt(S8Rect pf, S8Rect dr, int px, int py, int *ox, int *oy)
{
	int pw = pf.w ? pf.w : 1, ph = pf.h ? pf.h : 1;

	*ox = dr.x + (int)((long long)(px - pf.x) * dr.w / pw);
	*oy = dr.y + (int)((long long)(py - pf.y) * dr.h / ph);
}

static void unpack_packbits_row(const uint8_t *src, size_t src_len,
				uint8_t *dst, size_t dst_len)
{
	size_t sp = 0, dp = 0;

	while (sp < src_len && dp < dst_len) {
		int8_t n = (int8_t)src[sp++];

		if (n >= 0) {
			size_t cnt = (size_t)n + 1;

			if (sp + cnt > src_len)
				cnt = src_len - sp;
			if (dp + cnt > dst_len)
				cnt = dst_len - dp;
			memcpy(dst + dp, src + sp, cnt);
			sp += cnt;
			dp += cnt;
		} else if (n != -128) {
			size_t cnt = (size_t)(1 - (int)n);
			uint8_t v = sp < src_len ? src[sp++] : 0;

			if (dp + cnt > dst_len)
				cnt = dst_len - dp;
			memset(dst + dp, v, cnt);
			dp += cnt;
		}
	}
}

static void draw_pict_data(MacVM *vm, const uint8_t *d, size_t len, S8Rect dr)
{
	int16_t ft, fl, fb, fr;
	S8Rect pf, pclip, last_r = { 0 };
	int use_pclip = 0;
	int16_t tx_font = systemFont, tx_size = 12, tx_mode = srcOr;
	uint8_t tx_face = 0;
	int16_t pn_w = 1, pn_h = 1, pn_mode = patCopy;
	int16_t pn_x = 0, pn_y = 0, tx_x = 0, tx_y = 0;
	int16_t ov_w = 0, ov_h = 0;
	uint8_t pn_pat[8], bk_pat[8], fill_pat[8];
	size_t p = 10;

	if (!d || len < 12 || s8_rect_empty(dr))
		return;
	ft = (int16_t)s8_be16(d + 2);
	fl = (int16_t)s8_be16(d + 4);
	fb = (int16_t)s8_be16(d + 6);
	fr = (int16_t)s8_be16(d + 8);
	pf = s8_rect(fl, ft, fr - fl, fb - ft);
	if (s8_rect_empty(pf))
		return;
	memcpy(pn_pat, s8_qd_pat_black.pat, 8);
	memcpy(bk_pat, s8_qd_pat_white.pat, 8);
	memcpy(fill_pat, s8_qd_pat_black.pat, 8);
	pclip = dr;

	while (p < len) {
		uint8_t op = d[p++];

		if (op == 0xFF)
			break;
		switch (op) {
		case 0x00: /* NOP */
			break;
		case 0x01: /* ClipRgn */
			if (p + 2 > len) return;
			{
				uint16_t rsz = s8_be16(d + p);

				if (rsz < 10 || p + rsz > len) return;
				pict_map_rect(pf, dr,
					      (int16_t)s8_be16(d + p + 2),
					      (int16_t)s8_be16(d + p + 4),
					      (int16_t)s8_be16(d + p + 6),
					      (int16_t)s8_be16(d + p + 8),
					      &pclip);
				use_pclip = 1;
				p += rsz;
			}
			break;
		case 0x02: if (p + 8 > len) return; memcpy(bk_pat, d + p, 8); p += 8; break;
		case 0x03: if (p + 2 > len) return; tx_font = (int16_t)s8_be16(d + p); p += 2; break;
		case 0x04: if (p + 1 > len) return; tx_face = d[p++]; break;
		case 0x05: if (p + 2 > len) return; tx_mode = (int16_t)s8_be16(d + p); p += 2; break;
		case 0x06: if (p + 4 > len) return; p += 4; break; /* SpExtra */
		case 0x07:
			if (p + 4 > len) return;
			pn_h = (int16_t)s8_be16(d + p);
			pn_w = (int16_t)s8_be16(d + p + 2);
			p += 4;
			break;
		case 0x08: if (p + 2 > len) return; pn_mode = (int16_t)s8_be16(d + p); p += 2; break;
		case 0x09: if (p + 8 > len) return; memcpy(pn_pat, d + p, 8); p += 8; break;
		case 0x0A: if (p + 8 > len) return; memcpy(fill_pat, d + p, 8); p += 8; break;
		case 0x0B:
			if (p + 4 > len) return;
			ov_h = (int16_t)s8_be16(d + p);
			ov_w = (int16_t)s8_be16(d + p + 2);
			p += 4;
			break;
		case 0x0C: /* Origin */
			if (p + 4 > len) return;
			pf.x += (int16_t)s8_be16(d + p);
			pf.y += (int16_t)s8_be16(d + p + 2);
			p += 4;
			break;
		case 0x0D: if (p + 2 > len) return; tx_size = (int16_t)s8_be16(d + p); p += 2; break;
		case 0x0E:
		case 0x0F: if (p + 4 > len) return; p += 4; break;
		case 0x10: if (p + 8 > len) return; p += 8; break; /* TxRatio */
		case 0x11: if (p + 1 > len) return; p += 1; break; /* picVersion */
		case 0x20: /* Line */
		case 0x21: /* LineFrom */
		case 0x22: /* ShortLine */
		case 0x23: /* ShortLineFrom */ {
			int16_t nx, ny;
			int x0, y0, x1, y1;
			OffBM obm;
			MacWin *mw = 0;
			S8Surface *s;

			if (op == 0x20) {
				if (p + 8 > len) return;
				pn_y = (int16_t)s8_be16(d + p);
				pn_x = (int16_t)s8_be16(d + p + 2);
				ny = (int16_t)s8_be16(d + p + 4);
				nx = (int16_t)s8_be16(d + p + 6);
				p += 8;
			} else if (op == 0x21) {
				if (p + 4 > len) return;
				ny = (int16_t)s8_be16(d + p);
				nx = (int16_t)s8_be16(d + p + 2);
				p += 4;
			} else if (op == 0x22) {
				if (p + 6 > len) return;
				pn_y = (int16_t)s8_be16(d + p);
				pn_x = (int16_t)s8_be16(d + p + 2);
				nx = (int16_t)(pn_x + (int8_t)d[p + 4]);
				ny = (int16_t)(pn_y + (int8_t)d[p + 5]);
				p += 6;
			} else {
				if (p + 2 > len) return;
				nx = (int16_t)(pn_x + (int8_t)d[p]);
				ny = (int16_t)(pn_y + (int8_t)d[p + 1]);
				p += 2;
			}
			pict_map_pt(pf, dr, pn_x, pn_y, &x0, &y0);
			pict_map_pt(pf, dr, nx, ny, &x1, &y1);
			pn_x = nx;
			pn_y = ny;
			if (cur_offscreen_bm(vm, &obm)) {
				if (use_pclip)
					obm.clip = s8_rect_intersect(obm.clip, pclip);
				bm1_line(vm, &obm, x0, y0, x1, y1, pn_w, pn_h,
					 pn_mode, pn_pat);
			} else if ((s = cur_surface(vm, &mw)) && mw) {
				apply_clip(vm, mw, s);
				if (use_pclip)
					s8_clip(s, s8_rect_intersect(s->clip, pclip));
				s8_qd_line(s, x0, y0, x1, y1, pn_w, pn_h,
					   pn_mode, pn_pat, mw->fg_idx, mw->bg_idx);
				s8_unclip(s);
				s8_invalidate(mw->s8, dr);
			}
			break;
		}
		case 0x28: /* LongText */
		case 0x29: /* DHText */
		case 0x2A: /* DVText */
		case 0x2B: /* DHDVText */ {
			uint8_t cnt;
			int ox, oy, scale = 1, style;
			const S8Font *f;
			OffBM obm;
			MacWin *mw = 0;
			S8Surface *s;

			if (op == 0x28) {
				if (p + 5 > len) return;
				tx_y = (int16_t)s8_be16(d + p);
				tx_x = (int16_t)s8_be16(d + p + 2);
				cnt = d[p + 4];
				p += 5;
			} else if (op == 0x29) {
				if (p + 2 > len) return;
				tx_x = (int16_t)(tx_x + d[p]);
				cnt = d[p + 1];
				p += 2;
			} else if (op == 0x2A) {
				if (p + 2 > len) return;
				tx_y = (int16_t)(tx_y + d[p]);
				cnt = d[p + 1];
				p += 2;
			} else {
				if (p + 3 > len) return;
				tx_x = (int16_t)(tx_x + d[p]);
				tx_y = (int16_t)(tx_y + d[p + 1]);
				cnt = d[p + 2];
				p += 3;
			}
			if (p + cnt > len) return;
			pict_map_pt(pf, dr, tx_x, tx_y, &ox, &oy);
			f = s8_qd_font(tx_font, tx_size, &scale);
			style = s8_qd_style_to_s8(tx_face);
			if (cur_offscreen_bm(vm, &obm)) {
				if (use_pclip)
					obm.clip = s8_rect_intersect(obm.clip, pclip);
				bm1_draw_text(vm, &obm, ox, oy, f,
					      (const char *)(d + p), cnt, style,
					      scale, tx_mode);
			} else if ((s = cur_surface(vm, &mw)) && mw) {
				apply_clip(vm, mw, s);
				if (use_pclip)
					s8_clip(s, s8_rect_intersect(s->clip, pclip));
				s8_text_scaled(s, ox, oy, f, (const char *)(d + p),
					       cnt, mw->fg_idx, style, scale);
				s8_unclip(s);
				s8_invalidate(mw->s8, dr);
			}
			p += cnt;
			break;
		}
		case 0x30: case 0x31: case 0x32: case 0x33: case 0x34:
		case 0x38: case 0x39: case 0x3A: case 0x3B: case 0x3C:
		case 0x40: case 0x41: case 0x42: case 0x43: case 0x44:
		case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C:
		case 0x50: case 0x51: case 0x52: case 0x53: case 0x54:
		case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: {
			int verb = op & 7;
			int family = op >> 4;
			OffBM obm;
			MacWin *mw = 0;
			S8Surface *s;

			if (!(op & 8)) {
				if (p + 8 > len) return;
				pict_map_rect(pf, dr,
					      (int16_t)s8_be16(d + p),
					      (int16_t)s8_be16(d + p + 2),
					      (int16_t)s8_be16(d + p + 4),
					      (int16_t)s8_be16(d + p + 6),
					      &last_r);
				p += 8;
			}
			if (cur_offscreen_bm(vm, &obm)) {
				if (use_pclip)
					obm.clip = s8_rect_intersect(obm.clip, pclip);
				if (verb == 0)
					bm1_frame_rect(vm, &obm, last_r, pn_w, pn_h,
						       pn_mode, pn_pat);
				else if (verb == 1)
					bm1_fill_rect(vm, &obm, last_r, pn_mode, pn_pat);
				else if (verb == 2)
					bm1_fill_rect(vm, &obm, last_r, patCopy, bk_pat);
				else if (verb == 3)
					bm1_fill_rect(vm, &obm, last_r, patXor,
						      s8_qd_pat_black.pat);
				else if (verb == 4)
					bm1_fill_rect(vm, &obm, last_r, patCopy, fill_pat);
			} else if ((s = cur_surface(vm, &mw)) && mw) {
				const uint8_t *pat = verb == 2 ? bk_pat :
						     verb == 4 ? fill_pat : pn_pat;
				int mode = (verb == 2 || verb == 4) ? patCopy :
					   verb == 3 ? patXor : pn_mode;

				apply_clip(vm, mw, s);
				if (use_pclip)
					s8_clip(s, s8_rect_intersect(s->clip, pclip));
				if (family == 3) {
					if (verb == 0)
						s8_qd_frame_rect(s, last_r, pn_w, pn_h,
								 mode, pat, mw->fg_idx, mw->bg_idx);
					else if (verb == 3)
						s8_qd_invert_rect(s, last_r);
					else
						s8_qd_fill_rect(s, last_r, mode, pat,
								mw->fg_idx, mw->bg_idx);
				} else if (family == 4) {
					s8_qd_round_rect(s, last_r, ov_w, ov_h,
							 verb != 0, pn_w, pn_h, mode,
							 verb == 3 ? s8_qd_pat_black.pat : pat,
							 mw->fg_idx, mw->bg_idx);
				} else {
					s8_qd_oval(s, last_r, verb != 0, pn_w, pn_h,
						   mode, verb == 3 ? s8_qd_pat_black.pat : pat,
						   mw->fg_idx, mw->bg_idx);
				}
				s8_unclip(s);
				s8_invalidate(mw->s8, last_r);
			}
			break;
		}
		case 0x60: case 0x61: case 0x62: case 0x63: case 0x64:
		case 0x68: case 0x69: case 0x6A: case 0x6B: case 0x6C: {
			int16_t start_a, arc_a;
			MacWin *mw = 0;
			S8Surface *s;

			if (!(op & 8)) {
				if (p + 8 > len) return;
				pict_map_rect(pf, dr,
					      (int16_t)s8_be16(d + p),
					      (int16_t)s8_be16(d + p + 2),
					      (int16_t)s8_be16(d + p + 4),
					      (int16_t)s8_be16(d + p + 6),
					      &last_r);
				p += 8;
			}
			if (p + 4 > len) return;
			start_a = (int16_t)s8_be16(d + p);
			arc_a = (int16_t)s8_be16(d + p + 2);
			p += 4;
			if ((s = cur_surface(vm, &mw)) && mw) {
				apply_clip(vm, mw, s);
				if (use_pclip)
					s8_clip(s, s8_rect_intersect(s->clip, pclip));
				s8_qd_arc(s, last_r, start_a, arc_a,
					  (op & 7) != 0, pn_w, pn_h, pn_mode,
					  pn_pat, mw->fg_idx, mw->bg_idx);
				s8_unclip(s);
				s8_invalidate(mw->s8, last_r);
			}
			break;
		}
		case 0x70: case 0x71: case 0x72: case 0x73: case 0x74:
		case 0x80: case 0x81: case 0x82: case 0x83: case 0x84:
			if (p + 2 > len) return;
			{
				uint16_t sz = s8_be16(d + p);

				if (sz < 2 || p + sz > len) return;
				p += sz;
			}
			break;
		case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C:
		case 0x88: case 0x89: case 0x8A: case 0x8B: case 0x8C:
			break;
		case 0x90: case 0x91: case 0x98: case 0x99: {
			int packed = (op == 0x98 || op == 0x99);
			int has_rgn = (op == 0x91 || op == 0x99);
			uint16_t rb;
			int16_t bt, bl, bb, br, st, sl, sb, sr, dt, dl, db, dr_r, mode;
			int rows;
			S8Rect dst_mapped, mask_r = dr;
			uint8_t *bits;

			if (p + 28 > len) return;
			rb = s8_be16(d + p) & 0x3FFFu;
			bt = (int16_t)s8_be16(d + p + 2);
			bl = (int16_t)s8_be16(d + p + 4);
			bb = (int16_t)s8_be16(d + p + 6);
			br = (int16_t)s8_be16(d + p + 8);
			st = (int16_t)s8_be16(d + p + 10);
			sl = (int16_t)s8_be16(d + p + 12);
			sb = (int16_t)s8_be16(d + p + 14);
			sr = (int16_t)s8_be16(d + p + 16);
			dt = (int16_t)s8_be16(d + p + 18);
			dl = (int16_t)s8_be16(d + p + 20);
			db = (int16_t)s8_be16(d + p + 22);
			dr_r = (int16_t)s8_be16(d + p + 24);
			mode = (int16_t)s8_be16(d + p + 26);
			p += 28;
			if (has_rgn) {
				uint16_t rsz;

				if (p + 2 > len) return;
				rsz = s8_be16(d + p);
				if (rsz < 10 || p + rsz > len) return;
				pict_map_rect(pf, dr,
					      (int16_t)s8_be16(d + p + 2),
					      (int16_t)s8_be16(d + p + 4),
					      (int16_t)s8_be16(d + p + 6),
					      (int16_t)s8_be16(d + p + 8),
					      &mask_r);
				p += rsz;
			}
			rows = bb - bt;
			if (rows <= 0 || rb == 0 || (size_t)rows * rb > 2u * 1024u * 1024u)
				return;
			bits = calloc((size_t)rows, rb);
			if (!bits)
				return;
			if (!packed) {
				size_t need = (size_t)rows * rb;

				if (p + need > len) {
					free(bits);
					return;
				}
				memcpy(bits, d + p, need);
				p += need;
			} else {
				int y;

				for (y = 0; y < rows; y++) {
					size_t bc;

					if (rb > 250) {
						if (p + 2 > len) { free(bits); return; }
						bc = s8_be16(d + p);
						p += 2;
					} else {
						if (p + 1 > len) { free(bits); return; }
						bc = d[p++];
					}
					if (p + bc > len) { free(bits); return; }
					unpack_packbits_row(d + p, bc,
							    bits + (size_t)y * rb, rb);
					p += bc;
				}
			}
			pict_map_rect(pf, dr, dt, dl, db, dr_r, &dst_mapped);
			{
				S8Rect ec = use_pclip ? pclip : dr;
				int use_ec = use_pclip || has_rgn;

				if (has_rgn)
					ec = s8_rect_intersect(ec, mask_r);
				blit_1bpp_to_port(vm, bits, rb,
						  s8_rect(bl, bt, br - bl, bb - bt),
						  s8_rect(sl, st, sr - sl, sb - st),
						  dst_mapped, mode, ec, use_ec);
			}
			free(bits);
			break;
		}
		case 0xA0: /* ShortComment */
			if (p + 2 > len) return;
			p += 2;
			break;
		case 0xA1: /* LongComment */
			if (p + 4 > len) return;
			{
				uint16_t csz = s8_be16(d + p + 2);

				if (p + 4 + csz > len) return;
				p += 4 + csz;
			}
			break;
		default:
			return;
		}
	}
}

static void apply_clip(MacVM *vm, MacWin *mw, S8Surface *s)
{
	S8Rect clip = s8_surface_bounds(s);
	uint32_t crgn = vm_rd32(vm, mw->guest_addr + GP_CLIPRGN);

	if (crgn) {
		uint32_t rp = vm_handle_deref(vm, crgn);

		if (rp) {
			int16_t t, l, b, r;

			vm_rd_rect(vm, rp + 2, &t, &l, &b, &r);
			clip = s8_rect_intersect(clip, s8_rect(l, t, r - l, b - t));
		}
	}
	s8_clip(s, clip);
}

static uint32_t new_guest_rgn(MacVM *vm, int16_t t, int16_t l, int16_t b,
			      int16_t r)
{
	uint32_t h = vm_alloc_handle(vm, 10, 1);
	uint32_t p = vm_handle_deref(vm, h);

	if (p) {
		vm_wr16(vm, p, 10);
		vm_wr_rect(vm, p + 2, t, l, b, r);
	}
	return h;
}

static void init_guest_port(MacVM *vm, uint32_t p, int16_t w, int16_t h)
{
	uint32_t vis = new_guest_rgn(vm, 0, 0, h, w);
	uint32_t clp = new_guest_rgn(vm, -32000, -32000, 32000, 32000);

	vm_wr_rect(vm, p + GP_PORTRECT, 0, 0, h, w);
	vm_wr32(vm, p + GP_VISRGN, vis);
	vm_wr32(vm, p + GP_CLIPRGN, clp);
	vm_write_bytes(vm, p + GP_BKPAT, s8_qd_pat_white.pat, 8);
	vm_write_bytes(vm, p + GP_FILLPAT, s8_qd_pat_black.pat, 8);
	vm_wr16(vm, p + GP_PNLOC, 0);
	vm_wr16(vm, p + GP_PNLOC + 2, 0);
	vm_wr16(vm, p + GP_PNSIZE, 1);
	vm_wr16(vm, p + GP_PNSIZE + 2, 1);
	vm_wr16(vm, p + GP_PNMODE, patCopy);
	vm_write_bytes(vm, p + GP_PNPAT, s8_qd_pat_black.pat, 8);
	vm_wr16(vm, p + GP_PNVIS, 0);
	vm_wr16(vm, p + GP_TXFONT, systemFont);
	vm_wr8(vm, p + GP_TXFACE, 0);
	vm_wr16(vm, p + GP_TXMODE, srcOr);
	vm_wr16(vm, p + GP_TXSIZE, 12);
	vm_wr32(vm, p + GP_FGCOLOR, blackColor);
	vm_wr32(vm, p + GP_BKCOLOR, whiteColor);
}

static void set_cur_port(MacVM *vm, uint32_t port)
{
	vm->cur_port = vm_norm_addr(vm, port);
	if (vm->qd_theport_addr)
		vm_wr32(vm, vm->qd_theport_addr, vm->cur_port);
}

static void proc_to_s8(int16_t proc_id, int go_away, int *kind, int *flags)
{
	*kind = S8_WIN_DOCUMENT;
	*flags = go_away ? S8_WF_CLOSE : 0;
	switch (proc_id) {
	case 1: /* dBoxProc */
	case 2: /* plainDBox */
	case 3: /* altDBoxProc */
		*kind = S8_WIN_PLAIN;
		*flags = 0;
		break;
	case 4: /* noGrowDocProc */
		*flags |= S8_WF_COLLAPSE;
		break;
	case 5: /* movableDBoxProc */
		*kind = S8_WIN_DIALOG;
		*flags = 0;
		break;
	case 8: /* zoomDocProc */
		*flags |= S8_WF_GROW | S8_WF_ZOOM | S8_WF_COLLAPSE;
		break;
	case 12: /* zoomNoGrow */
		*flags |= S8_WF_ZOOM | S8_WF_COLLAPSE;
		break;
	default:
		*flags |= S8_WF_GROW | S8_WF_COLLAPSE;
		break;
	}
}

static void set_win_portbits_bounds(MacVM *vm, uint32_t addr, int16_t wx,
				    int16_t wy)
{
	int sw = vm->headless ? 640 : s8_screen_w();
	int sh = vm->headless ? 480 : s8_screen_h();

	vm_wr32(vm, addr + GP_PORTBITS, 0);
	vm_wr16(vm, addr + GP_PORTBITS + 4, (uint16_t)(sw / 8));
	vm_wr_rect(vm, addr + GP_PORTBITS + 6,
		   (int16_t)(-wy), (int16_t)(-wx),
		   (int16_t)(sh - wy), (int16_t)(sw - wx));
}

static uint32_t create_window(MacVM *vm, uint32_t storage, int16_t top,
			      int16_t left, int16_t bottom, int16_t right,
			      const char *title, int visible, int16_t proc_id,
			      int go_away, uint32_t refcon)
{
	int i, slot = -1, kind, flags;
	int ww = right - left, wh = bottom - top;
	uint32_t addr;
	MacWin *mw;

	for (i = 0; i < MAC_MAX_WINDOWS; i++) {
		if (!vm->wins[i].used) {
			slot = i;
			break;
		}
	}
	if (slot < 0)
		return 0;
	if (ww < 16)
		ww = 16;
	if (wh < 16)
		wh = 16;
	addr = storage ? vm_norm_addr(vm, storage) : vm_alloc_ptr(vm, WR_SIZE, 1);
	if (!addr)
		return 0;
	mw = &vm->wins[slot];
	memset(mw, 0, sizeof(*mw));
	mw->used = 1;
	mw->guest_addr = addr;
	mw->owns_guest = !storage;
	mw->proc_id = proc_id;
	mw->visible = visible;
	mw->go_away = go_away;
	mw->needs_update = 1;
	mw->fg_idx = S8_BLACK;
	mw->bg_idx = S8_WHITE;
	snprintf(mw->title, sizeof(mw->title), "%s", title ? title : "");

	init_guest_port(vm, addr, (int16_t)ww, (int16_t)wh);
	set_win_portbits_bounds(vm, addr, left, top);
	vm_wr16(vm, addr + WR_WINKIND, 8);
	vm_wr8(vm, addr + WR_VISIBLE, visible ? 1 : 0);
	vm_wr8(vm, addr + WR_HILITED, 1);
	vm_wr8(vm, addr + WR_GOAWAY, go_away ? 1 : 0);
	vm_wr32(vm, addr + WR_UPDATERGN, new_guest_rgn(vm, 0, 0, (int16_t)wh, (int16_t)ww));
	vm_wr32(vm, addr + WR_REFCON, refcon);
	vm_wr32(vm, addr + WR_NEXTWINDOW, vm->front_win);

	if (!vm->headless) {
		proc_to_s8(proc_id, go_away, &kind, &flags);
		mw->s8 = s8_window_new(kind, flags, left, top, ww, wh, mw->title);
		if (mw->s8) {
			mw->s8->draw = noop_draw;
			s8_fill(&mw->s8->surface, s8_rect(0, 0, ww, wh), S8_WHITE);
			s8_invalidate_all(mw->s8);
			if (visible)
				s8_window_show(mw->s8, 1);
		}
	}
	vm->front_win = addr;
	set_cur_port(vm, addr);
	return addr;
}

static void destroy_window(MacVM *vm, uint32_t addr, int free_storage)
{
	MacWin *mw = win_by_addr(vm, addr);
	int i;

	if (!mw)
		return;
	/* Remove controls owned by this window. */
	for (i = 0; i < MAC_MAX_CONTROLS; i++)
		if (vm->ctrls[i].used && vm->ctrls[i].win_addr == mw->guest_addr)
			vm->ctrls[i].used = 0;
	if (mw->s8) {
		s8_window_free(mw->s8);
		mw->s8 = 0;
	}
	free(mw->copybits_shadow);
	mw->copybits_shadow = 0;
	mw->shadow_valid = 0;
	/* Also detach any DialogRecord linked to this window. */
	for (i = 0; i < MAC_MAX_DIALOGS; i++) {
		if (vm->dialogs[i].used &&
		    vm->dialogs[i].win_addr == mw->guest_addr) {
			int k;

			for (k = 0; k < vm->dialogs[i].item_count; k++) {
				uint8_t base = vm->dialogs[i].items[k].kind & 0x7Fu;
				uint32_t h = vm->dialogs[i].items[k].handle;

				if ((base == 8 || base == 16) && h)
					vm_free_handle(vm, h);
			}
			free(vm->dialogs[i].items);
			vm->dialogs[i].items = 0;
			vm->dialogs[i].item_count = 0;
			vm->dialogs[i].used = 0;
		}
	}
	if (free_storage && mw->owns_guest)
		vm_free_ptr(vm, mw->guest_addr);
	mw->used = 0;
	if (vm->front_win == mw->guest_addr) {
		vm->front_win = 0;
		for (i = 0; i < MAC_MAX_WINDOWS; i++)
			if (vm->wins[i].used && vm->wins[i].visible) {
				vm->front_win = vm->wins[i].guest_addr;
				break;
			}
	}
	if (vm->cur_port == mw->guest_addr)
		set_cur_port(vm, vm->front_win);
}

void vm_close_all_windows(MacVM *vm)
{
	int i;

	for (i = 0; i < MAC_MAX_WINDOWS; i++)
		if (vm->wins[i].used)
			destroy_window(vm, vm->wins[i].guest_addr, 0);
}

/* ---- Menu Helpers ---- */

static MacMenu *menu_by_handle(MacVM *vm, uint32_t h)
{
	int i;

	h = vm_norm_addr(vm, h);
	for (i = 0; i < MAC_MAX_MENUS; i++)
		if (vm->menus[i].used && vm->menus[i].handle == h)
			return &vm->menus[i];
	return 0;
}

static MacMenu *menu_by_id(MacVM *vm, int16_t id)
{
	int i;

	for (i = 0; i < MAC_MAX_MENUS; i++)
		if (vm->menus[i].used && vm->menus[i].id == id)
			return &vm->menus[i];
	return 0;
}

static uint32_t alloc_menu(MacVM *vm, int16_t id, const char *title)
{
	int i;

	for (i = 0; i < MAC_MAX_MENUS; i++) {
		if (!vm->menus[i].used) {
			MacMenuItem *items = calloc(64, sizeof(*items));
			uint32_t h;

			if (!items)
				return 0;
			h = vm_alloc_handle(vm, 64, 1);
			if (!h) {
				free(items);
				return 0;
			}
			free(vm->menus[i].items);
			memset(&vm->menus[i], 0, sizeof(vm->menus[i]));
			vm->menus[i].used = 1;
			vm->menus[i].handle = h;
			vm->menus[i].id = id;
			vm->menus[i].items = items;
			snprintf(vm->menus[i].title, sizeof(vm->menus[i].title),
				 "%s", title ? title : "");
			vm_wr16(vm, vm_handle_deref(vm, h), (uint16_t)id);
			return h;
		}
	}
	return 0;
}

static void append_menu_str(MacMenu *m, const char *str)
{
	char buf[256], *p, *tok;

	if (!m || !str)
		return;
	snprintf(buf, sizeof(buf), "%s", str);
	p = buf;
	while ((tok = strsep(&p, ";")) && m->count < 64) {
		MacMenuItem *it;
		char *q, *dst;

		if (!*tok)
			continue;
		it = &m->items[m->count++];
		memset(it, 0, sizeof(*it));
		dst = it->text;
		for (q = tok; *q && dst < it->text + sizeof(it->text) - 1; q++) {
			if (*q == '(' && q == tok) {
				it->disabled = 1;
			} else if (*q == '/' && q[1]) {
				it->shortcut = (unsigned char)q[1];
				q++;
			} else if (*q == '!' && q[1]) {
				it->mark = (unsigned char)q[1];
				q++;
			} else if (*q == '<' && q[1]) {
				q++;
			} else {
				*dst++ = *q;
			}
		}
		*dst = 0;
	}
}

static uint32_t load_menu_res(MacVM *vm, int16_t res_id)
{
	uint32_t rh = vm_get_resource(vm, s8_fourcc('M', 'E', 'N', 'U'),
				      res_id, 0);
	uint32_t rp, end, mh;
	int32_t sz;
	int16_t mid;
	char title[64];
	uint8_t tlen;
	MacMenu *m;

	if (!rh)
		return 0;
	rp = vm_handle_deref(vm, rh);
	sz = vm_handle_size(vm, rh);
	if (!rp || sz < 15) {
		vm_release_resource(vm, rh);
		return 0;
	}
	end = rp + (uint32_t)sz;
	mid = (int16_t)vm_rd16(vm, rp);
	rp += 14;
	tlen = vm_rd8(vm, rp++);
	if (rp + tlen > end) {
		vm_release_resource(vm, rh);
		return 0;
	}
	if (tlen >= sizeof(title))
		tlen = sizeof(title) - 1;
	vm_read_bytes(vm, rp, title, tlen);
	title[tlen] = 0;
	rp += vm_rd8(vm, rp - 1);

	mh = alloc_menu(vm, mid, title);
	m = menu_by_handle(vm, mh);
	while (m && rp < end) {
		uint8_t ilen = vm_rd8(vm, rp++);
		MacMenuItem *it;

		if (!ilen || rp + ilen + 4u > end || m->count >= 64)
			break;
		it = &m->items[m->count++];
		memset(it, 0, sizeof(*it));
		{
			uint8_t copy = ilen < sizeof(it->text) - 1
				       ? ilen : (uint8_t)(sizeof(it->text) - 1);
			vm_read_bytes(vm, rp, it->text, copy);
			it->text[copy] = 0;
		}
		rp += ilen;
		rp++;			/* icon */
		it->shortcut = vm_rd8(vm, rp++);
		it->mark = vm_rd8(vm, rp++);
		rp++;			/* style */
	}
	vm_release_resource(vm, rh);
	return mh;
}

static void insert_menu_bar(MacVM *vm, uint32_t mh, int16_t before_id)
{
	int idx = -1, i;

	for (i = 0; i < MAC_MAX_MENUS; i++)
		if (vm->menus[i].used && vm->menus[i].handle == vm_norm_addr(vm, mh))
			idx = i;
	if (idx < 0 || vm->mbar_count >= MAC_MAX_MENUS)
		return;
	for (i = 0; i < vm->mbar_count; i++)
		if (vm->mbar[i] == idx)
			return;
	if (before_id > 0) {
		for (i = 0; i < vm->mbar_count; i++) {
			if (vm->menus[vm->mbar[i]].id == before_id) {
				memmove(&vm->mbar[i + 1], &vm->mbar[i],
					(size_t)(vm->mbar_count - i) * sizeof(int));
				vm->mbar[i] = idx;
				vm->mbar_count++;
				return;
			}
		}
	}
	vm->mbar[vm->mbar_count++] = idx;
}

static void sync_s8_menus(MacVM *vm)
{
	static S8Menu sm[MAC_MAX_MENUS];
	static S8Item si[MAC_MAX_MENUS][64];
	int i, j, out = 0;

	if (vm->headless)
		return;
	for (i = 0; i < vm->mbar_count && out < MAC_MAX_MENUS; i++) {
		MacMenu *m = &vm->menus[vm->mbar[i]];

		if ((unsigned char)m->title[0] == 0x14)
			continue;	/* Apple menu: System 8 owns the Apple menu */
		sm[out].id = m->id;
		sm[out].title = m->title;
		sm[out].items = si[out];
		sm[out].count = m->count;
		for (j = 0; j < m->count; j++) {
			MacMenuItem *r = &m->items[j];

			if (r->text[0] == '-' && !r->text[1]) {
				si[out][j].id = 0;
				si[out][j].text = "";
				si[out][j].shortcut = 0;
				si[out][j].flags = S8_MI_SEPARATOR;
			} else {
				si[out][j].id = j + 1;
				si[out][j].text = r->text;
				si[out][j].shortcut = r->shortcut;
				si[out][j].flags =
					(r->disabled ? S8_MI_DISABLED : 0) |
					(r->mark ? S8_MI_CHECKED : 0);
			}
		}
		out++;
	}
	s8_menus(sm, out);
}

/* ---- Control Helpers ---- */

static MacCtrl *ctrl_by_handle(MacVM *vm, uint32_t h)
{
	int i;

	h = vm_norm_addr(vm, h);
	for (i = 0; i < MAC_MAX_CONTROLS; i++)
		if (vm->ctrls[i].used && vm->ctrls[i].handle == h)
			return &vm->ctrls[i];
	return 0;
}

static void sanitize_mac_text(const char *src, char *dst, size_t room,
			      int single_line)
{
	size_t i = 0;

	if (!room)
		return;
	while (src && *src && i < room - 1) {
		unsigned char c = (unsigned char)*src++;

		if (c == 0xCA)
			c = ' ';
		else if (single_line && (c == '\r' || c == '\n'))
			c = ' ';
		dst[i++] = (char)c;
	}
	dst[i] = 0;
}

static void draw_one_ctrl(MacVM *vm, MacCtrl *c)
{
	MacWin *mw;
	S8Rect r;
	int state;
	char label[64];

	if (!c || !c->used || !c->visible || vm->headless)
		return;
	mw = win_by_addr(vm, c->win_addr);
	if (!mw || !mw->s8)
		return;
	mw->shadow_valid = 0;
	mw->mirror_clean = 0;
	sanitize_mac_text(c->title, label, sizeof(label), 1);
	r = s8_rect(c->left, c->top, c->right - c->left, c->bottom - c->top);
	state = (c->hilite == 255 ? S8_DISABLED : 0) |
		(c->hilite && c->hilite != 255 ? S8_PRESSED : 0) |
		(c->value ? S8_CHECKED : 0);
	if (c->proc_id == 1)
		s8_draw_checkbox(&mw->s8->surface, s8_theme(), r, label, state);
	else if (c->proc_id == 2)
		s8_draw_radio(&mw->s8->surface, s8_theme(), r, label, state);
	else
		s8_draw_button(&mw->s8->surface, s8_theme(), r, label, state);
	s8_invalidate(mw->s8, r);
}

/* ---- System 8 -> Mac Event Pump ---- */

static uint16_t s8_mods_to_mac(int mods)
{
	uint16_t m = 0;

	if (mods & S8_MOD_CMD)		m |= 0x0100;
	if (mods & S8_MOD_SHIFT)	m |= 0x0200;
	if (mods & S8_MOD_CAPS)		m |= 0x0400;
	if (mods & S8_MOD_OPTION)	m |= 0x0800;
	if (mods & S8_MOD_CTRL)		m |= 0x1000;
	return m;
}

static void write_guest_event(MacVM *vm, uint32_t addr, const MacEvent *e);
static void expand_params(const MacVM *vm, const char *in, char *out,
			  size_t room);

/* S8_CLASSIC_STATS=1: every five seconds, say on stderr how well the 60 Hz
 * clock and the sound that hangs off it are being kept up with. */
static struct {
	int on;				/* 0 unknown, 1 on, -1 off */
	uint32_t t0_ms, last_ms;
	uint32_t ticks, vbls, dropped, frames, late[5];
	uint32_t max_gap_ms, vbl_us, traps, blits, blit_us, pumps, pump_us;
	uint32_t vbl_steps, emit_us, masked, blit_px, blit_full;
} cstat;

static uint32_t cstat_us(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)ts.tv_sec * 1000000u + (uint32_t)(ts.tv_nsec / 1000);
}

static int cstat_on(void)
{
	if (__builtin_expect(cstat.on == 0, 0)) {
		const char *e = getenv("S8_CLASSIC_STATS");

		cstat.on = (e && *e == '1') ? 1 : -1;
		cstat.t0_ms = cstat.last_ms = cstat_us() / 1000u;
	}
	return cstat.on > 0;
}

static void cstat_report(void)
{
	uint32_t now = cstat_us() / 1000u;
	uint32_t gap = now - cstat.last_ms;

	cstat.last_ms = now;
	if (gap > cstat.max_gap_ms)
		cstat.max_gap_ms = gap;
	if (now - cstat.t0_ms < 5000u)
		return;
	fprintf(stderr,
		"classic-stats: %u ms: ticks=%u vbls=%u dropped=%u pcm=%u "
		"late1=%u late2=%u late3=%u late4=%u max_gap=%u ms "
		"vbl=%u ms traps=%u blits=%u blit=%u ms pumps=%u pump=%u ms "
		"interp=%u sigill=%u sigsegv=%u sigalrm=%u ret=%u vbl_steps=%u emit=%u ms masked=%u blit_px=%u of %u\n",
		now - cstat.t0_ms, cstat.ticks, cstat.vbls, cstat.dropped,
		cstat.frames, cstat.late[1], cstat.late[2], cstat.late[3],
		cstat.late[4], cstat.max_gap_ms, cstat.vbl_us / 1000u,
		cstat.traps, cstat.blits, cstat.blit_us / 1000u, cstat.pumps,
		cstat.pump_us / 1000u, cpu68k_stat[CPU68K_STAT_STEPS],
		cpu68k_stat[CPU68K_STAT_ILL], cpu68k_stat[CPU68K_STAT_SEGV],
		cpu68k_stat[CPU68K_STAT_ALRM], cpu68k_stat[CPU68K_STAT_RET],
		cstat.vbl_steps,
		cstat.emit_us / 1000u, cstat.masked, cstat.blit_px,
		cstat.blit_full);
	memset(cpu68k_stat, 0, sizeof(cpu68k_stat));
	{
		int i;

		for (i = 0; i < CPU68K_NFAULT; i++) {
			uint32_t pc = cpu68k_fault_pc[i];

			if (!cpu68k_fault_n[i])
				continue;
			fprintf(stderr, "classic-fault: pc=%06x op=%08x "
				"a=%08x n=%u\n", pc, cpu68k_fault_op[i],
				cpu68k_fault_a[i], cpu68k_fault_n[i]);
			cpu68k_fault_n[i] = 0;
		}
	}
	memset(&cstat.ticks, 0,
	       sizeof(cstat) - offsetof(__typeof__(cstat), ticks));
	cstat.t0_ms = now;
}

int has_active_vbl(const MacVM *vm)
{
	int i;

	for (i = 0; i < MAC_MAX_VBLS; i++) {
		uint32_t ta = vm->vbls[i].task_addr;

		if (vm->vbls[i].used && ta && vm_rd16(vm, ta + 10) != 0)
			return 1;
	}
	return 0;
}

void vm_pump_events(MacVM *vm, int timeout_ms)
{
	S8Event ev;
	MacEvent me;
	uint32_t now;
	int n = 0;
	int paused_timer = 0;

	uint32_t st0;

	if (vm->headless)
		return;
	st0 = cstat.on > 0 ? cstat_us() : 0;
	s8_update();
	if (vm->native_m68k && timeout_ms >= 25 && !has_active_vbl(vm)) {
		cpu68k_native_set_timer(0);
		paused_timer = 1;
	}
	now = timeout_ms > 0 ? vm_ticks_refresh(vm) : vm_ticks_fast(vm);
	while (n < 32 && !vm->cpu.halted && s8_next_event(&ev, timeout_ms)) {
		if (timeout_ms > 0)
			now = vm_ticks_refresh(vm);
		timeout_ms = 0;
		n++;
		memset(&me, 0, sizeof(me));
		me.when = now;
		me.h = vm->mouse_gx;
		me.v = vm->mouse_gy;
		vm->cur_mods = s8_mods_to_mac(ev.mods);
		me.modifiers = vm->cur_mods;

		switch (ev.type) {
		case S8_EV_MOUSE_DOWN:
			vm->mouse_down = 1;
			vm->mouse_gx = (int16_t)ev.gx;
			vm->mouse_gy = (int16_t)ev.gy;
			me.what = 1;	/* mouseDown */
			me.h = vm->mouse_gx;
			me.v = vm->mouse_gy;
			push_ev(vm, &me);
			break;
		case S8_EV_MOUSE_UP:
			vm->mouse_down = 0;
			vm->mouse_gx = (int16_t)ev.gx;
			vm->mouse_gy = (int16_t)ev.gy;
			me.what = 2;	/* mouseUp */
			me.h = vm->mouse_gx;
			me.v = vm->mouse_gy;
			push_ev(vm, &me);
			break;
		case S8_EV_MOUSE_MOVE:
			vm->mouse_gx = (int16_t)ev.gx;
			vm->mouse_gy = (int16_t)ev.gy;
			break;
		case S8_EV_KEY: {
			unsigned ch = ev.ch;

			if (!ch) {
				if (ev.key == S8_KEY_RETURN || ev.key == S8_KEY_ENTER)
					ch = '\r';
				else if (ev.key == S8_KEY_BACKSPACE)
					ch = 8;
				else if (ev.key == S8_KEY_TAB)
					ch = '\t';
				else if (ev.key == S8_KEY_ESCAPE)
					ch = 27;
				else if (ev.key == S8_KEY_LEFT)
					ch = 28;
				else if (ev.key == S8_KEY_RIGHT)
					ch = 29;
				else if (ev.key == S8_KEY_UP)
					ch = 30;
				else if (ev.key == S8_KEY_DOWN)
					ch = 31;
			}
			me.what = ev.repeat ? 5 : 3;	/* autoKey / keyDown */
			me.message = ch & 0xFFu;
			push_ev(vm, &me);
			/* System 8 delivers key presses without key-release events;
			 * schedule a matching keyUp 6 ticks (~100ms) later so classic
			 * games using GetOSEvent(keyUpMask) release the held action. */
			vm->pending_keyup_msg = me.message;
			vm->pending_keyup_tick = now + 6u;
			break;
		}
		case S8_EV_MENU:
			vm->pending_menu = ((uint32_t)ev.menu << 16) | (ev.item & 0xFFFFu);
			vm->pending_part = 1;		/* inMenuBar */
			vm->pending_win = 0;
			me.what = 1;
			me.h = 40;
			me.v = 10;
			push_ev(vm, &me);
			break;
		case S8_EV_CLOSE: {
			MacWin *mw = win_by_s8(vm, ev.window);

			if (mw) {
				vm->pending_part = 6;	/* inGoAway */
				vm->pending_win = mw->guest_addr;
				me.what = 1;
				push_ev(vm, &me);
			}
			break;
		}
		case S8_EV_SIZED: {
			MacWin *mw = win_by_s8(vm, ev.window);

			if (mw && mw->s8) {
				vm_wr_rect(vm, mw->guest_addr + GP_PORTRECT, 0, 0,
					   (int16_t)mw->s8->h, (int16_t)mw->s8->w);
				s8_fill(&mw->s8->surface,
					s8_rect(0, 0, mw->s8->w, mw->s8->h), S8_WHITE);
				mw->shadow_valid = 0;
				mw->mirror_clean = 0;
				mw->needs_update = 1;
			}
			break;
		}
		case S8_EV_ACTIVE:
		case S8_EV_IDLE: {
			MacWin *mw = win_by_s8(vm, ev.window);

			if (mw) {
				if (ev.type == S8_EV_ACTIVE)
					vm->front_win = mw->guest_addr;
				me.what = 8;		/* activateEvt */
				me.message = mw->guest_addr;
				if (ev.type == S8_EV_ACTIVE)
					me.modifiers |= 1;
				push_ev(vm, &me);
			}
			break;
		}
		case S8_EV_LOOK: {
			int i;

			for (i = 0; i < MAC_MAX_WINDOWS; i++)
				if (vm->wins[i].used && vm->wins[i].visible) {
					vm->wins[i].shadow_valid = 0;
					vm->wins[i].mirror_clean = 0;
					vm->wins[i].needs_update = 1;
				}
			break;
		}
		case S8_EV_CLASSIC:
			vm->sys_ver = s8_classic()->sys_ver;
			if (!s8_classic()->enabled) {
				vm->cpu.halted = 1;
				vm->cpu.exit_code = 0;
			}
			break;
		case S8_EV_SOUND: {
			const S8SoundCfg *sc = s8_sound();

			vm->sound_vol = sc->muted ? 0 : sc->volume;
			vm_wr8(vm, LM_SDVOLUME, vm->sound_vol);
			break;
		}
		case S8_EV_APP:
			if (ev.what == S8_AE_QUIT) {
				vm->cpu.halted = 1;
				vm->cpu.exit_code = 0;
			}
			break;
		}
	}
	if (paused_timer)
		cpu68k_native_set_timer(1);
	if (timeout_ms > 0)
		now = vm_ticks_refresh(vm);
	if (vm->pending_keyup_tick && now >= vm->pending_keyup_tick) {
		MacEvent ku;

		memset(&ku, 0, sizeof(ku));
		ku.what = 4;	/* keyUp */
		ku.message = vm->pending_keyup_msg;
		ku.when = now;
		ku.h = vm->mouse_gx;
		ku.v = vm->mouse_gy;
		ku.modifiers = vm->cur_mods;
		vm->pending_keyup_tick = 0;
		push_ev(vm, &ku);
	}
	vm->last_pump_tick = now;
	vm_sync_lowmem_at(vm, now);
	if (cstat.on > 0) {
		cstat.pumps++;
		cstat.pump_us += cstat_us() - st0;
	}
}

/* ---- VBL Task Queue (_VInstall / _VRemove) ---- */

/*
 * PCM bound for the sound engine waits here until it is MAC_PCM_BATCH
 * VBLs' worth. Each write to its pipe wakes the sound engine, and on an
 * SE/30 that costs some two milliseconds whatever the size: sixty a second
 * was an eighth of the machine. Two at a time is 33 ms of sound, within
 * the 50 ms the engine keeps in hand (ASC_RING_CUSHION in server/sound.c).
 */
#define MAC_PCM_BATCH	2
static uint8_t pcm_batch[370 * MAC_PCM_BATCH];
static int pcm_batched;

static void vm_flush_pcm(MacVM *vm)
{
	uint32_t t0;

	if (!pcm_batched)
		return;
	t0 = cstat.on > 0 ? cstat_us() : 0;
	if (!vm->headless)
		s8_sound_pcm(pcm_batch, pcm_batched);
	pcm_batched = 0;
	if (cstat.on > 0)
		cstat.emit_us += cstat_us() - t0;
}

static void vm_emit_pcm(MacVM *vm, const uint8_t *pcm, int count)
{
	if (!pcm || count <= 0)
		return;
	cstat.frames++;
	vm->sound_frames_sent++;
	if (vm->sound_cb) {
		vm->sound_cb(pcm, count, vm->sound_cb_user);
		return;
	}
	if (vm->headless)
		return;
	if (pcm_batched + count > (int)sizeof(pcm_batch))
		vm_flush_pcm(vm);
	if (count > (int)sizeof(pcm_batch)) {
		s8_sound_pcm(pcm, count);
		return;
	}
	memcpy(pcm_batch + pcm_batched, pcm, (size_t)count);
	pcm_batched += count;
	if (pcm_batched >= (int)sizeof(pcm_batch))
		vm_flush_pcm(vm);
}

static void vm_run_one_vbl(MacVM *vm)
{
	uint8_t sound_snap[MAC_SOUNDBUF_BYTES];
	uint32_t sent_before = vm->sound_frames_sent;
	int ran_native = 0;
	int i;

	vm_wr32(vm, LM_TICKS, vm->last_vbl_tick);
	vm->sound_wr_seen = 0;
	vm->sound_wr_first = 0xFFFF;
	vm->in_vbl = 1;
	for (i = 0; i < MAC_MAX_VBLS && !vm->cpu.halted; i++) {
		MacVBL *v = &vm->vbls[i];
		uint32_t ta = v->task_addr;
		uint16_t cnt;
		uint32_t fn;

		if (!v->used || !ta)
			continue;
		cnt = vm_rd16(vm, ta + 10);
		if (cnt == 0)
			continue;
		cnt--;
		vm_wr16(vm, ta + 10, cnt);
		if (cnt != 0)
			continue;
		fn = vm_norm_addr(vm, vm_rd32(vm, ta + 6));
		if (fn && fn < vm->ram_size) {
			Cpu68k saved = vm->cpu;
			int do_probe = 0;

			if (v->sound_fn != fn) {
				v->sound_fn = fn;
				v->sound_off = 0;
				v->sound_state = 0;
			}
			if (vm->native_m68k) {
				if (v->sound_state == 1) {
					do_probe = 1;
				} else {
					memcpy(sound_snap,
					       vm->ram + MAC_SOUNDBUF,
					       MAC_SOUNDBUF_BYTES);
					ran_native = 1;
				}
			}
			vm->cpu.a[0] = ta;
			vm_push32(vm, MAC_CALLBACK_RET);
			vm->cpu.pc = fn;
			if (do_probe) {
				/* Run one invocation under the interpreter to
				 * latch the exact chronological start offset
				 * written in SoundBase for wrapped unwrapping. */
				int prev_seen = vm->sound_wr_seen;

				vm->native_m68k = 0;
				vm_run_until(vm, MAC_CALLBACK_RET, 50000);
				vm->native_m68k = 1;
				if (!prev_seen && vm->sound_wr_seen) {
					v->sound_off = vm->sound_wr_first;
					v->sound_state = 2;
				} else {
					v->sound_state = 0;
				}
			} else {
				vm_run_until(vm, MAC_CALLBACK_RET, 50000);
				if (vm->native_m68k && !vm->sound_wr_seen &&
				    !rows_equal(vm->ram + MAC_SOUNDBUF, sound_snap,
						MAC_SOUNDBUF_BYTES)) {
					int k;

					for (k = 0; k < (int)MAC_SOUNDBUF_BYTES;
					     k += 2) {
						if (vm->ram[MAC_SOUNDBUF +
							    (uint32_t)k] !=
						    sound_snap[k]) {
							vm->sound_wr_seen = 1;
							if (v->sound_state == 2) {
								vm->sound_wr_first =
									v->sound_off;
							} else {
								v->sound_state = 1;
								vm->sound_wr_first =
									(uint16_t)(k & ~3);
							}
							break;
						}
					}
				}
			}
			if (!vm->cpu.halted)
				vm->cpu = saved;
		}
	}
	vm->in_vbl = 0;

	/* Classic 128K/Plus/SE RealSound & direct SoundBase VBL audio:
	 * 370 unsigned 8-bit PCM samples per 60.15 Hz VBL tick (= 22257 Hz)
	 * written to the even bytes of MAC_SOUNDBUF. */
	if (vm->sound_wr_seen) {
		uint8_t pcm[370];
		uint32_t start = vm->sound_wr_first < MAC_SOUNDBUF_BYTES
					 ? vm->sound_wr_first
					 : 0;
		int loud = 0;

		const uint8_t *buf = vm->ram + MAC_SOUNDBUF;
		uint32_t off = start & ~1u;
		/* The even bytes from off to the end, then from the start. */
		int n1 = (int)((MAC_SOUNDBUF_BYTES - off) / 2u);
		const uint8_t *p = buf + off;

		if (n1 > 370)
			n1 = 370;
		for (i = 0; i < 370; i++, p += 2) {
			uint8_t s;

			if (i == n1)
				p = buf;
			s = *p;
			pcm[i] = s;
			/* Anything but 0x7F, 0x80 or 0x81 is sound. */
			loud |= (uint8_t)(s - 0x7Fu) > 2u;
		}
		if (loud) {
			vm->sound_tail_frames = MAC_SOUND_TAIL_FRAMES;
			vm_emit_pcm(vm, pcm, 370);
		} else if (vm->sound_tail_frames > 0) {
			vm->sound_tail_frames--;
			vm_emit_pcm(vm, pcm, 370);
		}
	} else if (ran_native && vm->sound_tail_frames > 0) {
		uint8_t silent[370];

		memset(silent, 0x80, sizeof(silent));
		vm->sound_tail_frames--;
		vm_emit_pcm(vm, silent, 370);
	}
	/* Nothing more is coming: what is waiting goes now. */
	if (vm->sound_frames_sent == sent_before)
		vm_flush_pcm(vm);
}

static void vm_run_vbls_at(MacVM *vm, uint32_t now)
{
	int32_t delta;
	int step;

	if (vm->in_vbl || vm->cpu.halted)
		return;
	delta = (int32_t)(now - vm->last_vbl_tick);
	if (delta <= 0)
		return;
	/* A program that has raised the interrupt mask in SR (as a Mac's do
	 * around changes to what their VBL tasks also use: a queue of
	 * sounds, a list of animation frames) gets no vertical retrace
	 * interrupt until it lowers it, as on a Macintosh. The tasks run
	 * when it does, a few ticks late at most; one that keeps the mask
	 * up for two seconds has them run regardless. */
	if ((vm->cpu.sr & 0x0700u) && delta < 120) {
		cstat.masked++;
		return;
	}
	/* Catch up across multi-tick wakes (e.g. 10 ms jiffy quantization on
	 * CONFIG_HZ=100 or momentary SCSI/paint pauses) without runaway burst. */
	if (cstat_on()) {
		cstat.ticks += (uint32_t)delta;
		cstat.late[delta > 4 ? 4 : delta]++;
		if (delta > MAC_VBL_CATCHUP)
			cstat.dropped += (uint32_t)delta - MAC_VBL_CATCHUP;
	}
	if (delta > MAC_VBL_CATCHUP) {
		vm->last_vbl_tick = now - MAC_VBL_CATCHUP;
		delta = MAC_VBL_CATCHUP;
	}
	vm->last_vbl_us = vm_clock_us();
	for (step = 0; step < delta && !vm->cpu.halted; step++) {
		uint32_t t0 = cstat.on > 0 ? cstat_us() : 0;
		uint32_t s0 = vm->step_count;

		vm->last_vbl_tick++;
		vm_run_one_vbl(vm);
		if (cstat.on > 0) {
			cstat.vbls++;
			cstat.vbl_steps += vm->step_count - s0;
			cstat.vbl_us += cstat_us() - t0;
		}
	}
	if (cstat.on > 0)
		cstat_report();
}

void vm_run_vbls(MacVM *vm)
{
	vm_run_vbls_at(vm, vm_ticks_fast(vm));
}

/* ---- Synthetic 1-bit Main GDevice (_GetMainDevice) ---- */

static uint32_t get_main_gdev(MacVM *vm)
{
	int sw = vm->headless ? 640 : s8_screen_w();
	int sh = vm->headless ? 480 : s8_screen_h();
	uint32_t pm_h, pm, gd_h, gd;

	if (vm->main_gdev)
		return vm->main_gdev;
	pm_h = vm_alloc_handle(vm, 50, 1);
	gd_h = vm_alloc_handle(vm, 62, 1);
	if (!pm_h || !gd_h)
		return 0;
	pm = vm_handle_deref(vm, pm_h);
	gd = vm_handle_deref(vm, gd_h);
	/* PixMap: baseAddr(0)=0, rowBytes(4)=0x8000|(sw/8), bounds(6),
	 * pixelType(30)=0, pixelSize(32)=1 (2-color B&W!), cmpCount(34)=1,
	 * cmpSize(36)=1. */
	vm_wr32(vm, pm + 0, 0);
	vm_wr16(vm, pm + 4, (uint16_t)(0x8000u | (uint16_t)(sw / 8)));
	vm_wr_rect(vm, pm + 6, 0, 0, (int16_t)sh, (int16_t)sw);
	vm_wr16(vm, pm + 30, 0);
	vm_wr16(vm, pm + 32, 1);
	vm_wr16(vm, pm + 34, 1);
	vm_wr16(vm, pm + 36, 1);
	/* GDevice: gdFlags(12)=0x8800 (mainScreen|screenActive),
	 * gdPMap(22)=pm_h, gdRect(34)=(0,0,sh,sw). */
	vm_wr16(vm, gd + 12, 0x8800u);
	vm_wr32(vm, gd + 22, pm_h);
	vm_wr_rect(vm, gd + 34, 0, 0, (int16_t)sh, (int16_t)sw);
	vm->main_gdev = gd_h;
	return gd_h;
}

/* ---- Full Dialog Manager (_GetNewDialog, _DrawDialog, _ModalDialog) ---- */

static MacDialog *dlg_by_addr(MacVM *vm, uint32_t addr)
{
	int i;

	addr = vm_norm_addr(vm, addr);
	for (i = 0; i < MAC_MAX_DIALOGS; i++)
		if (vm->dialogs[i].used && vm->dialogs[i].win_addr == addr)
			return &vm->dialogs[i];
	return 0;
}

static MacDlgItem *dlg_item_by_handle(MacVM *vm, uint32_t h,
				      MacDialog **dlg_out)
{
	int i, k;

	h = vm_norm_addr(vm, h);
	for (i = 0; i < MAC_MAX_DIALOGS; i++) {
		if (!vm->dialogs[i].used)
			continue;
		for (k = 0; k < vm->dialogs[i].item_count; k++) {
			if (vm->dialogs[i].items[k].handle == h) {
				if (dlg_out)
					*dlg_out = &vm->dialogs[i];
				return &vm->dialogs[i].items[k];
			}
		}
	}
	return 0;
}

static void draw_dlg_text_box(S8Surface *s, S8Rect r, const S8Font *f,
			      const char *text, int color)
{
	char copy[256], *p = copy, *line;
	int y = r.y + f->ascent;
	int lh = s8_font_height(f) + 2;

	sanitize_mac_text(text, copy, sizeof(copy), 0);
	s8_clip(s, r);
	while ((line = strsep(&p, "\r\n"))) {
		if (y - f->ascent >= r.y + r.h)
			break;
		s8_text_scaled(s, r.x + 2, y, f, line, (int)strlen(line),
			       color, 0, 1);
		y += lh;
	}
	s8_unclip(s);
}

static void draw_one_dlg_item(MacVM *vm, MacDialog *dlg, int idx)
{
	MacDlgItem *it;
	MacWin *mw;
	S8Surface *s;
	S8Rect r;
	uint8_t base;

	if (!dlg || idx < 0 || idx >= dlg->item_count || vm->headless)
		return;
	it = &dlg->items[idx];
	if (it->hidden)
		return;
	mw = win_by_addr(vm, dlg->win_addr);
	if (!mw || !mw->s8)
		return;
	mw->shadow_valid = 0;
	mw->mirror_clean = 0;
	s = &mw->s8->surface;
	r = s8_rect(it->left, it->top, it->right - it->left,
		    it->bottom - it->top);
	base = it->kind & 0x7Fu;

	if (base == 4 || base == 5 || base == 6) {
		draw_one_ctrl(vm, ctrl_by_handle(vm, it->handle));
	} else if (base == 8) {		/* statText */
		char expanded[256];

		expand_params(vm, it->text, expanded, sizeof(expanded));
		if (expanded[0]) {
			draw_dlg_text_box(s, r, s8_font_small(), expanded, S8_BLACK);
			s8_invalidate(mw->s8, r);
		}
	} else if (base == 16) {	/* editText */
		s8_fill(s, r, S8_WHITE);
		s8_frame(s, r, S8_BLACK);
		draw_dlg_text_box(s, s8_rect_inset(r, 2, 1), s8_font_small(),
				  it->text, S8_BLACK);
		if (dlg->edit_item == idx + 1)
			s8_frame(s, s8_rect_inset(r, 1, 1), S8_BLACK);
		s8_invalidate(mw->s8, r);
	} else if (base == 32) {	/* iconItem */
		uint32_t ih = vm_get_resource(vm, s8_fourcc('I', 'C', 'O', 'N'),
					      it->res_id, 0);
		if (ih) {
			uint32_t ip = vm_handle_deref(vm, ih);
			int32_t sz = vm_handle_size(vm, ih);

			if (ip && sz >= 128) {
				s8_qd_copybits_1bpp(s, r, vm->ram + ip, 4,
						    s8_rect(0, 0, 32, 32),
						    s8_rect(0, 0, 32, 32),
						    srcCopy, S8_BLACK, S8_WHITE);
				s8_invalidate(mw->s8, r);
			}
		}
	} else if (base == 64) {	/* picItem */
		uint32_t ph = vm_get_resource(vm, s8_fourcc('P', 'I', 'C', 'T'),
					      it->res_id, 0);
		if (ph) {
			uint32_t pp = vm_handle_deref(vm, ph);
			int32_t sz = vm_handle_size(vm, ph);

			if (pp && sz >= 12) {
				uint32_t saved = vm->cur_port;

				vm->cur_port = dlg->win_addr;
				draw_pict_data(vm, vm->ram + pp, (size_t)sz, r);
				vm->cur_port = saved;
			}
		}
	} else if (base == 0 && it->handle) {	/* userItem proc */
		uint32_t proc = vm_norm_addr(vm, it->handle);

		if (proc && proc < vm->ram_size) {
			uint32_t saved_pc = vm->cpu.pc;
			uint32_t saved_port = vm->cur_port;

			set_cur_port(vm, dlg->win_addr);
			vm_push32(vm, dlg->win_addr);
			vm_push16(vm, (uint16_t)(idx + 1));
			vm_push32(vm, MAC_CALLBACK_RET);
			vm->cpu.pc = proc;
			vm_run_until(vm, MAC_CALLBACK_RET, 200000);
			vm->cpu.pc = saved_pc;
			set_cur_port(vm, saved_port);
		}
	}
}

static void draw_dialog(MacVM *vm, MacDialog *dlg)
{
	MacWin *mw;
	int i;

	if (!dlg || !dlg->used || vm->headless)
		return;
	mw = win_by_addr(vm, dlg->win_addr);
	if (!mw || !mw->s8)
		return;
	/* Draw pictures/backgrounds first so buttons & text sit on top. */
	for (i = 0; i < dlg->item_count; i++) {
		uint8_t base = dlg->items[i].kind & 0x7Fu;

		if (base == 64 || base == 32)
			draw_one_dlg_item(vm, dlg, i);
	}
	for (i = 0; i < dlg->item_count; i++) {
		uint8_t base = dlg->items[i].kind & 0x7Fu;

		if (base != 64 && base != 32)
			draw_one_dlg_item(vm, dlg, i);
	}
	mw->needs_update = 0;
	s8_update();
}

static uint32_t create_dialog_from_res(MacVM *vm, int16_t dlg_id,
				       uint32_t storage, uint32_t behind)
{
	uint32_t rh, rp, dh, dp, waddr, stor;
	int32_t sz, dsz;
	int16_t t, l, b, r, proc, ditl_id;
	int vis, go_away, slot = -1, i;
	uint32_t refcon;
	char title[S8_TITLE_MAX] = "";
	MacDialog *dlg;

	(void)behind;
	for (i = 0; i < MAC_MAX_DIALOGS; i++) {
		if (!vm->dialogs[i].used) {
			slot = i;
			break;
		}
	}
	if (slot < 0)
		return 0;
	rh = vm_get_resource(vm, s8_fourcc('D', 'L', 'O', 'G'), dlg_id, 0);
	if (!rh)
		return 0;
	rp = vm_handle_deref(vm, rh);
	sz = vm_handle_size(vm, rh);
	if (!rp || sz < 20) {
		vm_release_resource(vm, rh);
		return 0;
	}
	vm_rd_rect(vm, rp, &t, &l, &b, &r);
	proc = (int16_t)vm_rd16(vm, rp + 8);
	vis = vm_rd8(vm, rp + 10) != 0 || vm_rd8(vm, rp + 11) != 0;
	go_away = vm_rd8(vm, rp + 12) != 0 || vm_rd8(vm, rp + 13) != 0;
	refcon = vm_rd32(vm, rp + 14);
	ditl_id = (int16_t)vm_rd16(vm, rp + 18);
	if (sz > 20)
		vm_read_pstr(vm, rp + 20, title, sizeof(title));
	vm_release_resource(vm, rh);

	stor = storage ? vm_norm_addr(vm, storage) : vm_alloc_ptr(vm, DR_SIZE, 1);
	if (!stor)
		return 0;
	waddr = create_window(vm, stor, t, l, b, r, title, vis, proc,
			      go_away, refcon);
	if (!waddr) {
		if (!storage)
			vm_free_ptr(vm, stor);
		return 0;
	}
	{
		MacWin *mw = win_by_addr(vm, waddr);

		if (mw && !storage)
			mw->owns_guest = 1;
	}
	vm_wr16(vm, waddr + WR_WINKIND, 2);	/* dialogKind */
	vm_wr16(vm, waddr + DR_ADEFITEM, 1);

	dlg = &vm->dialogs[slot];
	free(dlg->items);
	memset(dlg, 0, sizeof(*dlg));
	dlg->items = calloc(MAC_MAX_DLG_ITEMS, sizeof(*dlg->items));
	if (!dlg->items) {
		destroy_window(vm, waddr, !storage);
		return 0;
	}
	dlg->used = 1;
	dlg->win_addr = waddr;

	dh = vm_get_resource(vm, s8_fourcc('D', 'I', 'T', 'L'), ditl_id, 0);
	if (dh) {
		dp = vm_handle_deref(vm, dh);
		dsz = vm_handle_size(vm, dh);
		vm_wr32(vm, waddr + DR_ITEMS, dh);
		if (dp && dsz >= 2) {
			uint16_t cnt_m1 = vm_rd16(vm, dp);
			uint32_t p = dp + 2, end = dp + (uint32_t)dsz;

			for (i = 0; i <= cnt_m1 && i < MAC_MAX_DLG_ITEMS &&
			     p + 14 <= end; i++) {
				MacDlgItem *it = &dlg->items[dlg->item_count++];
				uint8_t dlen;
				uint8_t base;

				memset(it, 0, sizeof(*it));
				vm_rd_rect(vm, p + 4, &it->top, &it->left,
					   &it->bottom, &it->right);
				it->kind = vm_rd8(vm, p + 12);
				dlen = vm_rd8(vm, p + 13);
				if (p + 14 + dlen > end)
					break;
				base = it->kind & 0x7Fu;
				if (base == 32 || base == 64) {
					if (dlen >= 2)
						it->res_id = (int16_t)vm_rd16(vm, p + 14);
				} else if (dlen) {
					uint8_t cp = dlen < sizeof(it->text) - 1
						     ? dlen : (uint8_t)(sizeof(it->text) - 1);
					vm_read_bytes(vm, p + 14, it->text, cp);
					it->text[cp] = 0;
				}
				if (base == 4 || base == 5 || base == 6) {
					int ci;

					for (ci = 0; ci < MAC_MAX_CONTROLS; ci++) {
						if (!vm->ctrls[ci].used) {
							MacCtrl *c = &vm->ctrls[ci];
							uint32_t ch = vm_alloc_handle(vm, 40, 1);

							if (!ch)
								break;
							memset(c, 0, sizeof(*c));
							c->used = 1;
							c->handle = ch;
							c->win_addr = waddr;
							c->top = it->top;
							c->left = it->left;
							c->bottom = it->bottom;
							c->right = it->right;
							c->proc_id = (int16_t)(base - 4);
							c->visible = 1;
							c->max = (base == 4) ? 1 : 1;
							{
								size_t tl = strlen(it->text);

								if (tl >= sizeof(c->title))
									tl = sizeof(c->title) - 1;
								memcpy(c->title, it->text, tl);
								c->title[tl] = 0;
							}
							it->handle = ch;
							break;
						}
					}
				} else if (base == 8 || base == 16) {
					size_t tl = strlen(it->text);
					uint32_t th = vm_alloc_handle(vm, (uint32_t)tl, 0);

					if (th && tl)
						vm_write_bytes(vm, vm_handle_deref(vm, th),
							       it->text, (uint32_t)tl);
					it->handle = th;
					if (base == 16 && !dlg->edit_item)
						dlg->edit_item = dlg->item_count;
				}
				p += 14u + dlen + (dlen & 1u);
			}
		}
	}
	if (vis)
		draw_dialog(vm, dlg);
	return waddr;
}

static void run_modal_dialog(MacVM *vm, uint32_t filter_proc, uint32_t hit_ptr)
{
	MacDialog *dlg = dlg_by_addr(vm, vm->front_win);
	MacWin *mw;

	if (!dlg) {
		int i;

		for (i = MAC_MAX_DIALOGS - 1; i >= 0; i--) {
			if (vm->dialogs[i].used) {
				dlg = &vm->dialogs[i];
				break;
			}
		}
	}
	if (!dlg || vm->headless) {
		if (hit_ptr)
			vm_wr16(vm, hit_ptr, 1);
		return;
	}
	mw = win_by_addr(vm, dlg->win_addr);
	if (mw && mw->needs_update)
		draw_dialog(vm, dlg);

	for (;;) {
		MacEvent ev;
		int has_ev = 0;

		if (vm->cpu.halted) {
			if (hit_ptr)
				vm_wr16(vm, hit_ptr, 2);
			return;
		}
		vm_run_vbls(vm);
		if (mw && mw->needs_update)
			draw_dialog(vm, dlg);
		if (vm->ev_head != vm->ev_tail) {
			ev = vm->evq[vm->ev_head];
			vm->ev_head = (vm->ev_head + 1) % MAC_EVQ_SIZE;
			has_ev = 1;
		} else {
			vm_pump_events(vm, (filter_proc || has_active_vbl(vm))
						   ? 5 : 16);
			if (vm->ev_head != vm->ev_tail) {
				ev = vm->evq[vm->ev_head];
				vm->ev_head = (vm->ev_head + 1) % MAC_EVQ_SIZE;
				has_ev = 1;
			} else {
				memset(&ev, 0, sizeof(ev));
				ev.what = 0;	/* nullEvent */
				ev.when = vm_ticks();
				ev.h = vm->mouse_gx;
				ev.v = vm->mouse_gy;
				ev.modifiers = vm->cur_mods;
			}
		}
		if (filter_proc) {
			uint32_t fp = vm_norm_addr(vm, filter_proc);

			if (fp && fp < vm->ram_size) {
				uint32_t ev_addr = MAC_SCRATCH_BASE + 64u;
				uint32_t saved_pc = vm->cpu.pc;
				uint16_t ret_w;

				write_guest_event(vm, ev_addr, &ev);
				vm_push16(vm, 0);		/* Boolean ret */
				vm_push32(vm, dlg->win_addr);
				vm_push32(vm, ev_addr);
				vm_push32(vm, hit_ptr);
				vm_push32(vm, MAC_CALLBACK_RET);
				vm->cpu.pc = fp;
				vm_run_until(vm, MAC_CALLBACK_RET, 200000);
				ret_w = vm_pop16(vm);
				vm->cpu.pc = saved_pc;
				if (vm->cpu.halted)
					return;
				if ((ret_w >> 8) != 0)
					return;
				/* Re-read event in case filterProc modified it. */
				ev.what = vm_rd16(vm, ev_addr);
				ev.message = vm_rd32(vm, ev_addr + 2);
			}
		}
		if (!has_ev)
			continue;
		if (ev.what == 1 && mw && mw->s8) {	/* mouseDown */
			int lx = ev.h - mw->s8->x;
			int ly = ev.v - mw->s8->y;
			int i;

			for (i = 0; i < dlg->item_count; i++) {
				MacDlgItem *it = &dlg->items[i];
				uint8_t base = it->kind & 0x7Fu;
				int t = it->top, l = it->left;
				int b = it->bottom, r = it->right;

				if (it->hidden || (it->kind & 0x80u))
					continue;
				if (base == 4 || base == 5 || base == 6) {
					MacCtrl *c = ctrl_by_handle(vm, it->handle);

					if (c) {
						if (!c->visible || c->hilite == 255)
							continue;
						t = c->top; l = c->left;
						b = c->bottom; r = c->right;
					}
				}
				if (lx >= l && lx < r && ly >= t && ly < b) {
					if (base == 16) {
						int old = dlg->edit_item;

						dlg->edit_item = i + 1;
						if (old > 0)
							draw_one_dlg_item(vm, dlg, old - 1);
						draw_one_dlg_item(vm, dlg, i);
					}
					if (hit_ptr)
						vm_wr16(vm, hit_ptr, (uint16_t)(i + 1));
					return;
				}
			}
		} else if (ev.what == 3 || ev.what == 5) {	/* keyDown / autoKey */
			unsigned ch = ev.message & 0xFFu;

			if (ch == '\r' || ch == 3) {
				if (hit_ptr)
					vm_wr16(vm, hit_ptr, 1);
				return;
			}
			if (ch == 27 || ((ev.modifiers & 0x0100u) && ch == '.')) {
				if (hit_ptr)
					vm_wr16(vm, hit_ptr, 2);
				return;
			}
			if (dlg->edit_item >= 1 && dlg->edit_item <= dlg->item_count) {
				MacDlgItem *it = &dlg->items[dlg->edit_item - 1];
				size_t len = strlen(it->text);

				if (ch == 8 && len > 0) {
					it->text[len - 1] = 0;
				} else if (ch >= 32 && ch < 127 &&
					   len + 1 < sizeof(it->text)) {
					it->text[len] = (char)ch;
					it->text[len + 1] = 0;
				} else if (ch == '\t') {
					int k;

					for (k = 0; k < dlg->item_count; k++) {
						int ni = (dlg->edit_item + k) % dlg->item_count;

						if ((dlg->items[ni].kind & 0x7Fu) == 16) {
							int old = dlg->edit_item;

							dlg->edit_item = ni + 1;
							draw_one_dlg_item(vm, dlg, old - 1);
							draw_one_dlg_item(vm, dlg, ni);
							break;
						}
					}
					continue;
				}
				if (it->handle) {
					size_t nl = strlen(it->text);

					if (!vm_set_handle_size(vm, it->handle, (uint32_t)nl) && nl)
						vm_write_bytes(vm, vm_handle_deref(vm, it->handle),
							       it->text, (uint32_t)nl);
				}
				draw_one_dlg_item(vm, dlg, dlg->edit_item - 1);
				s8_update();
			}
		}
	}
}

static void write_guest_event(MacVM *vm, uint32_t addr, const MacEvent *e)
{
	vm_wr16(vm, addr, e->what);
	vm_wr32(vm, addr + 2, e->message);
	vm_wr32(vm, addr + 6, e->when);
	vm_wr16(vm, addr + 10, (uint16_t)e->v);
	vm_wr16(vm, addr + 12, (uint16_t)e->h);
	vm_wr16(vm, addr + 14, e->modifiers);
}

static void ret_bool(MacVM *vm, int v)
{
	/* Classic 68k Pascal Boolean return lives in the HIGH byte of the word. */
	vm_wr16(vm, vm->cpu.a[7], v ? 0x0100u : 0x0000u);
}

static void ret16(MacVM *vm, uint16_t v) { vm_wr16(vm, vm->cpu.a[7], v); }
static void ret32(MacVM *vm, uint32_t v) { vm_wr32(vm, vm->cpu.a[7], v); }

/* ---- Alert / DITL Helper ---- */

static void expand_params(const MacVM *vm, const char *in, char *out,
			  size_t room)
{
	size_t n = 0;

	while (*in && n < room - 1) {
		if (in[0] == '^' && in[1] >= '0' && in[1] <= '3') {
			const char *sub = vm->param_text[in[1] - '0'];

			while (*sub && n < room - 1)
				out[n++] = *sub++;
			in += 2;
		} else {
			out[n++] = *in++;
		}
	}
	out[n] = 0;
}

static int16_t run_guest_alert(MacVM *vm, const char *icon, int16_t alert_id)
{
	char msg[256] = "", btn1[48] = "OK", btn2[48] = "", btn3[48] = "";
	uint32_t ah = vm_get_resource(vm, s8_fourcc('A', 'L', 'R', 'T'),
				      alert_id, 0);
	int16_t ditl_id = alert_id;

	if (ah) {
		uint32_t ap = vm_handle_deref(vm, ah);

		if (ap && vm_handle_size(vm, ah) >= 10)
			ditl_id = (int16_t)vm_rd16(vm, ap + 8);
		vm_release_resource(vm, ah);
	}
	{
		uint32_t dh = vm_get_resource(vm, s8_fourcc('D', 'I', 'T', 'L'),
					      ditl_id, 0);
		if (dh) {
			uint32_t dp = vm_handle_deref(vm, dh);
			int32_t sz = vm_handle_size(vm, dh);

			if (dp && sz >= 2) {
				uint16_t cnt_m1 = vm_rd16(vm, dp);
				uint32_t p = dp + 2, end = dp + (uint32_t)sz;
				int i, bnum = 0;

				for (i = 0; i <= cnt_m1 && p + 14 <= end; i++) {
					uint8_t kind = vm_rd8(vm, p + 12) & 0x7Fu;
					uint8_t dlen = vm_rd8(vm, p + 13);
					char text[160] = "";

					if (p + 14 + dlen > end)
						break;
					if (dlen) {
						uint8_t c = dlen < sizeof(text) - 1
							    ? dlen : (uint8_t)(sizeof(text) - 1);
						vm_read_bytes(vm, p + 14, text, c);
						text[c] = 0;
					}
					if (kind == 4) {	/* button */
						bnum++;
						if (bnum == 1) snprintf(btn1, sizeof(btn1), "%s", text);
						else if (bnum == 2) snprintf(btn2, sizeof(btn2), "%s", text);
						else if (bnum == 3) snprintf(btn3, sizeof(btn3), "%s", text);
					} else if (kind == 8 && !msg[0]) { /* statText */
						expand_params(vm, text, msg, sizeof(msg));
					}
					p += 14u + dlen + (dlen & 1u);
				}
			}
			vm_release_resource(vm, dh);
		}
	}
	if (!msg[0])
		expand_params(vm, "^0 ^1", msg, sizeof(msg));
	if (vm->headless)
		return 1;
	return (int16_t)s8_alert(icon, msg, btn1, btn2[0] ? btn2 : 0,
				 btn3[0] ? btn3 : 0);
}

/* ---- OS Traps (0xA000..0xA7FF, register-based) ---- */

static void exec_os_trap(MacVM *vm, uint16_t op)
{
	Cpu68k *c = &vm->cpu;
	uint8_t num = (uint8_t)(op & 0xFFu);

	switch (num) {
	case 0x1C: /* _FreeMem */
		c->d[0] = vm_free_mem(vm);
		return;
	case 0x1E: /* _NewPtr (+0x200 = Clear) */ {
		uint32_t addr = vm_alloc_ptr(vm, c->d[0], !!(op & 0x0200u));

		c->a[0] = addr;
		c->d[0] = (uint32_t)(int32_t)vm->mem_err;
		return;
	}
	case 0x1F: /* _DisposPtr */
		vm_free_ptr(vm, c->a[0]);
		c->d[0] = (uint32_t)(int32_t)vm->mem_err;
		return;
	case 0x20: /* _SetPtrSize */
		vm_set_ptr_size(vm, c->a[0], c->d[0]);
		c->d[0] = (uint32_t)(int32_t)vm->mem_err;
		return;
	case 0x21: /* _GetPtrSize */
		c->d[0] = (uint32_t)vm_ptr_size(vm, c->a[0]);
		return;
	case 0x22: /* _NewHandle (+0x200 = Clear) */ {
		uint32_t h = vm_alloc_handle(vm, c->d[0], !!(op & 0x0200u));

		c->a[0] = h;
		c->d[0] = (uint32_t)(int32_t)vm->mem_err;
		return;
	}
	case 0x23: /* _DisposHandle */
		vm_free_handle(vm, c->a[0]);
		c->d[0] = (uint32_t)(int32_t)vm->mem_err;
		return;
	case 0x24: /* _SetHandleSize */
		vm_set_handle_size(vm, c->a[0], c->d[0]);
		c->d[0] = (uint32_t)(int32_t)vm->mem_err;
		return;
	case 0x25: /* _GetHandleSize */
		c->d[0] = (uint32_t)vm_handle_size(vm, c->a[0]);
		return;
	case 0x28: /* _RecoverHandle */ {
		uint32_t p = vm_norm_addr(vm, c->a[0]);
		int i;

		c->a[0] = 0;
		for (i = 0; i < vm->block_cap; i++) {
			if (vm->blocks[i].used && vm->blocks[i].mp_idx >= 0 &&
			    vm->blocks[i].addr == p) {
				c->a[0] = MAC_MP_BASE +
					  (uint32_t)vm->blocks[i].mp_idx * 4u;
				break;
			}
		}
		return;
	}
	case 0x29: /* _HLock */
	case 0x2A: /* _HUnlock */
	case 0x49: /* _HPurge */
	case 0x4A: /* _HNoPurge */ {
		MacBlock *b = vm_find_handle_block(vm, c->a[0]);

		if (b) {
			if (num == 0x29) b->state |= 0x80;
			else if (num == 0x2A) b->state &= ~0x80;
			else if (num == 0x49) b->state |= 0x40;
			else b->state &= ~0x40;
			vm->mem_err = noErr;
		} else {
			vm->mem_err = nilHandleErr;
		}
		c->d[0] = (uint32_t)(int32_t)vm->mem_err;
		return;
	}
	case 0x69: /* _HGetState */ {
		MacBlock *b = vm_find_handle_block(vm, c->a[0]);

		c->d[0] = b ? b->state : 0;
		vm->mem_err = b ? noErr : nilHandleErr;
		return;
	}
	case 0x6A: /* _HSetState */ {
		MacBlock *b = vm_find_handle_block(vm, c->a[0]);

		if (b)
			b->state = (uint8_t)c->d[0];
		vm->mem_err = b ? noErr : nilHandleErr;
		c->d[0] = (uint32_t)(int32_t)vm->mem_err;
		return;
	}
	case 0x27: /* _ReallocHandle */
		vm_realloc_handle(vm, c->a[0], c->d[0]);
		c->d[0] = (uint32_t)(int32_t)vm->mem_err;
		return;
	case 0x2B: /* _EmptyHandle */
		vm_empty_handle(vm, c->a[0]);
		c->d[0] = (uint32_t)(int32_t)vm->mem_err;
		return;
	case 0x36: /* _MoreMasters */
	case 0x3F: /* _InitUtil */
	case 0x40: /* _ResrvMem */
	case 0x64: /* _MoveHHi */
		vm->mem_err = noErr;
		c->d[0] = 0;
		return;
	case 0x30: /* _OSEventAvail: D0.W=mask, A0=evPtr -> D0.W=0(found)/-1(none) */
	case 0x31: /* _GetOSEvent: D0.W=mask, A0=evPtr -> D0.W=0(found)/-1(none) */ {
		uint16_t mask = (uint16_t)(c->d[0] & 0xFFFFu);
		uint32_t ev_p = c->a[0];
		uint32_t now = vm_ticks_fast(vm);
		int idx, found = -1;
		MacEvent me;

		if (now != vm->last_vbl_tick)
			vm_run_vbls_at(vm, now);
		if (now != vm->last_pump_tick ||
		    (!vm->native_m68k &&
		     (uint32_t)(vm->step_count - vm->last_osev_step) >= 512u))
			vm_pump_events(vm, 0);
		for (idx = vm->ev_head; idx != vm->ev_tail;
		     idx = (idx + 1) % MAC_EVQ_SIZE) {
			if (mask & (1u << vm->evq[idx].what)) {
				found = idx;
				break;
			}
		}
		if (found < 0 && !vm->headless) {
			int rapid = vm->native_m68k
				? (now == vm->last_osev_step)
				: ((uint32_t)(vm->step_count -
					      vm->last_osev_step) < 512u);

			if (rapid) {
				if (++vm->osev_spins >= 8) {
					vm->osev_spins = 0;
					vm_pump_events(vm, 5);
					for (idx = vm->ev_head;
					     idx != vm->ev_tail;
					     idx = (idx + 1) % MAC_EVQ_SIZE) {
						if (mask &
						    (1u << vm->evq[idx].what)) {
							found = idx;
							break;
						}
					}
				}
			} else {
				vm->osev_spins = 0;
			}
		} else {
			vm->osev_spins = 0;
		}
		vm->last_osev_step = vm->native_m68k ? now : vm->step_count;
		if (found >= 0) {
			me = vm->evq[found];
			if (num == 0x31) {
				int cur = found;

				while (cur != vm->ev_head) {
					int prev = (cur - 1 + MAC_EVQ_SIZE) % MAC_EVQ_SIZE;

					vm->evq[cur] = vm->evq[prev];
					cur = prev;
				}
				vm->ev_head = (vm->ev_head + 1) % MAC_EVQ_SIZE;
			}
			write_guest_event(vm, ev_p, &me);
			c->d[0] = 0;
			return;
		}
		memset(&me, 0, sizeof(me));
		me.when = now;
		me.h = vm->mouse_gx;
		me.v = vm->mouse_gy;
		me.modifiers = vm->cur_mods;
		write_guest_event(vm, ev_p, &me);
		c->d[0] = 0xFFFFFFFFu;
		return;
	}
	case 0x33: /* _VInstall: A0=VBLTask* -> D0=err */ {
		uint32_t ta = vm_norm_addr(vm, c->a[0]);
		int i;

		for (i = 0; i < MAC_MAX_VBLS; i++) {
			if (vm->vbls[i].used && vm->vbls[i].task_addr == ta) {
				c->d[0] = 0;
				return;
			}
		}
		for (i = 0; i < MAC_MAX_VBLS; i++) {
			if (!vm->vbls[i].used) {
				memset(&vm->vbls[i], 0, sizeof(vm->vbls[i]));
				vm->vbls[i].used = 1;
				vm->vbls[i].task_addr = ta;
				c->d[0] = 0;
				return;
			}
		}
		c->d[0] = (uint32_t)(int32_t)-1;
		return;
	}
	case 0x34: /* _VRemove: A0=VBLTask* -> D0=err */ {
		uint32_t ta = vm_norm_addr(vm, c->a[0]);
		int i;

		for (i = 0; i < MAC_MAX_VBLS; i++) {
			if (vm->vbls[i].used && vm->vbls[i].task_addr == ta) {
				vm->vbls[i].used = 0;
				vm->vbls[i].task_addr = 0;
				break;
			}
		}
		c->d[0] = 0;
		return;
	}
	case 0x66: /* _NewEmptyHandle */
		c->a[0] = vm_alloc_handle(vm, 0, 1);
		c->d[0] = (uint32_t)(int32_t)vm->mem_err;
		return;
	case 0x2C: /* _InitApplZone */
	case 0x2D: /* _SetApplLimit */
	case 0x63: /* _MaxApplZone */
		c->d[0] = 0;
		return;
	case 0x4C: /* _CompactMem */
		c->d[0] = vm_compact_mem(vm, c->d[0]);
		return;
	case 0x4D: /* _PurgeMem */
		vm_purge_mem(vm, c->d[0]);
		c->d[0] = 0;
		return;
	case 0x61: /* _MaxBlock */
		c->d[0] = vm_max_block(vm);
		return;
	case 0x1A: /* _GetZone */
		c->a[0] = MAC_HEAP_BASE;
		c->d[0] = 0;
		return;
	case 0x1B: /* _SetZone */
		c->d[0] = 0;
		return;
	case 0x2E: /* _BlockMove / _BlockMoveData */ {
		uint32_t src = vm_norm_addr(vm, c->a[0]);
		uint32_t dst = vm_norm_addr(vm, c->a[1]);
		uint32_t len = c->d[0];

		if (len && src + len <= vm->ram_size && dst + len <= vm->ram_size) {
			memmove(vm->ram + dst, vm->ram + src, len);
			vm_cache_flush(vm, dst, len);
		}
		c->d[0] = 0;
		return;
	}
	case 0x32: /* _FlushEvents */
		vm->ev_head = vm->ev_tail = 0;
		c->d[0] = 0;
		return;
	case 0x39: /* _ReadDateTime */ {
		uint32_t secs = (uint32_t)((uint64_t)time(0) + 2082844800ULL);

		vm_wr32(vm, c->a[0], secs);
		c->d[0] = 0;
		return;
	}
	case 0x3B: /* _Delay */
		if (!vm->headless && c->a[0] && c->a[0] < 600) {
			uint32_t end = vm_ticks() + c->a[0];

			while (!vm->cpu.halted && (int32_t)(end - vm_ticks()) > 0) {
				vm_run_vbls(vm);
				vm_pump_events(vm, 5);
			}
		}
		c->d[0] = vm_ticks();
		return;
	case 0x3C: /* _CmpString */
	case 0x50: /* _RelString */ {
		uint16_t l1 = (uint16_t)(c->d[0] >> 16);
		uint16_t l2 = (uint16_t)(c->d[0] & 0xFFFFu);
		int sens = !!(op & 0x0400u);
		int i, minl = l1 < l2 ? l1 : l2, diff = 0;

		for (i = 0; i < minl && !diff; i++) {
			int a = vm_rd8(vm, c->a[0] + (uint32_t)i);
			int b = vm_rd8(vm, c->a[1] + (uint32_t)i);

			if (!sens) {
				a = tolower(a);
				b = tolower(b);
			}
			if (a != b)
				diff = a < b ? -1 : 1;
		}
		if (!diff && l1 != l2)
			diff = l1 < l2 ? -1 : 1;
		c->d[0] = (num == 0x3C) ? (diff ? 1u : 0u) : (uint32_t)diff;
		return;
	}
	case 0x54: /* _UprString */ {
		uint32_t i;

		for (i = 0; i < (c->d[0] & 0xFFFFu); i++) {
			uint8_t ch = vm_rd8(vm, c->a[0] + i);

			vm_wr8(vm, c->a[0] + i, (uint8_t)toupper(ch));
		}
		return;
	}
	case 0x55: /* _StripAddress */
		c->d[0] = vm_norm_addr(vm, c->d[0]);
		return;
	case 0x5D: /* _SwapMMUMode */
		c->d[0] = 1;	/* 32-bit mode */
		return;
	case 0x46: /* _GetTrapAddress / _NGetTrapAddress */ {
		uint32_t idx = c->d[0] & 0x3FFu;

		if (vm->trap_table[idx])
			c->a[0] = vm->trap_table[idx];
		else if ((idx & 0xFFu) == 0x9Fu)	/* _Unimplemented */
			c->a[0] = MAC_UNIMPL_TRAP;
		else
			c->a[0] = MAC_TRAP_STUB;
		return;
	}
	case 0x47: /* _SetTrapAddress / _NSetTrapAddress */
		vm->trap_table[c->d[0] & 0x3FFu] = c->a[0];
		return;
	case 0x90: /* _SysEnvirons */ {
		uint32_t w = c->a[0];

		vm_wr16(vm, w + 0, 2);			/* environsVersion */
		vm_wr16(vm, w + 2, 9);			/* envSE30 */
		vm_wr16(vm, w + 4, vm->sys_ver);	/* systemVersion */
		vm_wr16(vm, w + 6, 4);			/* env68030 */
		vm_wr8(vm, w + 8, 1);			/* hasFPU */
		vm_wr8(vm, w + 9, 1);			/* hasColorQD */
		vm_wr16(vm, w + 10, 4);			/* keyBoardType */
		vm_wr16(vm, w + 12, 0);			/* atDrvrVersNum */
		vm_wr16(vm, w + 14, 1);			/* sysVRefNum */
		c->d[0] = 0;
		return;
	}
	case 0xAD: /* _Gestalt */ {
		uint32_t sel = c->d[0];

		if (sel == s8_fourcc('s', 'y', 's', 'v')) {
			c->a[0] = vm->sys_ver;
			c->d[0] = 0;
		} else if (sel == s8_fourcc('p', 'r', 'o', 'c')) {
			c->a[0] = 4;			/* 68030 */
			c->d[0] = 0;
		} else if (sel == s8_fourcc('q', 'd', 'r', 'w')) {
			c->a[0] = 0x0230;		/* 32-bit QuickDraw */
			c->d[0] = 0;
		} else if (sel == s8_fourcc('r', 'a', 'm', ' ')) {
			c->a[0] = vm->ram_size;
			c->d[0] = 0;
		} else if (sel == s8_fourcc('a', 'p', 'p', 'r')) {
			c->a[0] = 1;			/* Appearance Manager */
			c->d[0] = 0;
		} else if (sel == s8_fourcc('m', 'a', 'c', 'h')) {
			c->a[0] = 9;			/* SE/30 */
			c->d[0] = 0;
		} else {
			c->a[0] = 0;
			c->d[0] = (uint32_t)(int32_t)gestaltUndefSelectorErr;
		}
		return;
	}
	/* File Manager ParamBlock traps (ioResult at +16, ioNamePtr at +18,
	 * ioRefNum at +24, ioBuffer at +32, ioReqCount at +36, ioActCount at +40,
	 * ioPosMode at +44, ioPosOffset at +46). */
	case 0x00: /* _Open */ {
		uint32_t pb = c->a[0];
		char path[256], resolved[S8_PATH_MAX];
		const char *use_path;
		int fd, i;

		vm_read_pstr(vm, vm_rd32(vm, pb + 18), path, sizeof(path));
		use_path = !vm_resolve_path(vm, path, resolved, sizeof(resolved))
			   ? resolved : path;
		fd = open(use_path, O_RDWR | O_CLOEXEC);
		if (fd < 0)
			fd = open(use_path, O_RDONLY | O_CLOEXEC);
		if (fd < 0) {
			vm_wr16(vm, pb + 16, (uint16_t)fnfErr);
			c->d[0] = (uint32_t)(int32_t)fnfErr;
			return;
		}
		for (i = 1; i < MAC_MAX_FILES; i++) {
			if (!vm->open_fds[i]) {
				vm->open_fds[i] = fd + 1;
				vm_wr16(vm, pb + 24, (uint16_t)i);
				vm_wr16(vm, pb + 16, 0);
				c->d[0] = 0;
				return;
			}
		}
		close(fd);
		vm_wr16(vm, pb + 16, (uint16_t)ioErr);
		c->d[0] = (uint32_t)(int32_t)ioErr;
		return;
	}
	case 0x01: /* _Close */ {
		uint32_t pb = c->a[0];
		int16_t ref = (int16_t)vm_rd16(vm, pb + 24);

		if (ref >= 1 && ref < MAC_MAX_FILES && vm->open_fds[ref]) {
			close(vm->open_fds[ref] - 1);
			vm->open_fds[ref] = 0;
		}
		vm_wr16(vm, pb + 16, 0);
		c->d[0] = 0;
		return;
	}
	case 0x02: /* _Read */ {
		uint32_t pb = c->a[0];
		int16_t ref = (int16_t)vm_rd16(vm, pb + 24);
		uint32_t buf = vm_norm_addr(vm, vm_rd32(vm, pb + 32));
		uint32_t req = vm_rd32(vm, pb + 36);
		ssize_t n;

		if (ref < 1 || ref >= MAC_MAX_FILES || !vm->open_fds[ref] ||
		    buf + req > vm->ram_size) {
			c->d[0] = (uint32_t)(int32_t)rfNumErr;
			return;
		}
		n = read(vm->open_fds[ref] - 1, vm->ram + buf, req);
		vm_wr32(vm, pb + 40, n > 0 ? (uint32_t)n : 0);
		{
			int16_t err = n < 0 ? ioErr : ((uint32_t)n < req ? eofErr : 0);

			vm_wr16(vm, pb + 16, (uint16_t)err);
			c->d[0] = (uint32_t)(int32_t)err;
		}
		return;
	}
	case 0x03: /* _Write */ {
		uint32_t pb = c->a[0];
		int16_t ref = (int16_t)vm_rd16(vm, pb + 24);
		uint32_t buf = vm_norm_addr(vm, vm_rd32(vm, pb + 32));
		uint32_t req = vm_rd32(vm, pb + 36);
		ssize_t n;

		/* Classic .Sound driver (refNum -4): Free-Form Synthesizer. */
		if (ref == -4 && buf + req <= vm->ram_size) {
			if (req > 6 && vm_rd16(vm, buf) == 0 &&
			    (vm_rd8(vm, LM_SDVOLUME) & 7) != 0) {
				uint32_t step = vm_rd32(vm, buf + 2);
				uint32_t nsrc = req - 6;
				const uint8_t *src = vm->ram + buf + 6;
				uint8_t out[S8_SOUND_PCM_MAX];
				uint64_t acc = 0;
				int out_n = 0;

				if (step == 0)
					step = 0x00010000u;
				while ((acc >> 16) < nsrc) {
					out[out_n++] = src[acc >> 16];
					if (out_n == S8_SOUND_PCM_MAX) {
						vm_emit_pcm(vm, out, out_n);
						out_n = 0;
					}
					acc += step;
				}
				if (out_n > 0)
					vm_emit_pcm(vm, out, out_n);
			}
			vm_wr32(vm, pb + 40, req);
			vm_wr16(vm, pb + 16, 0);
			c->d[0] = 0;
			return;
		}
		if (ref < 1 || ref >= MAC_MAX_FILES || !vm->open_fds[ref] ||
		    buf + req > vm->ram_size) {
			c->d[0] = (uint32_t)(int32_t)rfNumErr;
			return;
		}
		n = write(vm->open_fds[ref] - 1, vm->ram + buf, req);
		vm_wr32(vm, pb + 40, n > 0 ? (uint32_t)n : 0);
		vm_wr16(vm, pb + 16, n < 0 ? (uint16_t)ioErr : 0);
		c->d[0] = n < 0 ? (uint32_t)(int32_t)ioErr : 0;
		return;
	}
	case 0x04: /* _Control (Sound vol / Disk eject) */
	case 0x0E: /* _SetFInfo */
	case 0x17: /* _Eject */ {
		uint32_t pb = c->a[0];

		if (pb) {
			if (num == 0x04) {
				int16_t ref = (int16_t)vm_rd16(vm, pb + 24);
				int16_t cs = (int16_t)vm_rd16(vm, pb + 26);

				if (ref == -4 && cs == 2) {
					uint8_t vol = (uint8_t)(
						vm_rd16(vm, pb + 28) & 7);

					vm->sound_vol = vol;
					vm_wr8(vm, LM_SDVOLUME, vol);
				}
			}
			vm_wr16(vm, pb + 16, 0);
		}
		c->d[0] = 0;
		return;
	}
	case 0x07: /* _GetVolInfo / _HGetVInfo */ {
		uint32_t pb = c->a[0];
		int16_t vidx = (int16_t)vm_rd16(vm, pb + 28);
		uint32_t np = vm_rd32(vm, pb + 18);

		if (vidx > 1) {
			vm_wr16(vm, pb + 16, (uint16_t)-35);	/* nsvErr */
			c->d[0] = (uint32_t)(int32_t)-35;
			return;
		}
		if (np)
			vm_write_pstr(vm, np, "Macintosh HD");
		vm_wr16(vm, pb + 22, (uint16_t)-1);		/* ioVRefNum */
		vm_wr16(vm, pb + 34, 20480);			/* ioVFrBlk */
		vm_wr32(vm, pb + 42, 512);			/* ioVAlBlkSiz */
		vm_wr16(vm, pb + 16, 0);
		c->d[0] = 0;
		return;
	}
	case 0x60: /* _HFSDispatch */ {
		uint32_t pb = c->a[0];

		if (pb) {
			vm_wr16(vm, pb + 22, (uint16_t)-1);
			vm_wr16(vm, pb + 52, (uint16_t)-1);
			vm_wr16(vm, pb + 16, 0);
		}
		c->d[0] = 0;
		return;
	}
	case 0x08: /* _Create */ {
		uint32_t pb = c->a[0];
		char path[256], resolved[S8_PATH_MAX];
		int fd;

		vm_read_pstr(vm, vm_rd32(vm, pb + 18), path, sizeof(path));
		vm_resolve_path(vm, path, resolved, sizeof(resolved));
		fd = open(resolved[0] ? resolved : path,
			  O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644);
		if (fd < 0) {
			vm_wr16(vm, pb + 16, (uint16_t)dupFNErr);
			c->d[0] = (uint32_t)(int32_t)dupFNErr;
			return;
		}
		close(fd);
		vm_wr16(vm, pb + 16, 0);
		c->d[0] = 0;
		return;
	}
	case 0x09: /* _Delete */ {
		uint32_t pb = c->a[0];
		char path[256], resolved[S8_PATH_MAX];

		vm_read_pstr(vm, vm_rd32(vm, pb + 18), path, sizeof(path));
		vm_resolve_path(vm, path, resolved, sizeof(resolved));
		c->d[0] = unlink(resolved[0] ? resolved : path)
			  ? (uint32_t)(int32_t)fnfErr : 0;
		vm_wr16(vm, pb + 16, (uint16_t)c->d[0]);
		return;
	}
	case 0x11: /* _GetEOF */ {
		uint32_t pb = c->a[0];
		int16_t ref = (int16_t)vm_rd16(vm, pb + 24);
		off_t cur, end;

		if (ref < 1 || ref >= MAC_MAX_FILES || !vm->open_fds[ref]) {
			c->d[0] = (uint32_t)(int32_t)rfNumErr;
			return;
		}
		cur = lseek(vm->open_fds[ref] - 1, 0, SEEK_CUR);
		end = lseek(vm->open_fds[ref] - 1, 0, SEEK_END);
		lseek(vm->open_fds[ref] - 1, cur, SEEK_SET);
		vm_wr32(vm, pb + 28, (uint32_t)end);
		vm_wr16(vm, pb + 16, 0);
		c->d[0] = 0;
		return;
	}
	case 0x12: /* _SetEOF */ {
		uint32_t pb = c->a[0];
		int16_t ref = (int16_t)vm_rd16(vm, pb + 24);
		uint32_t len = vm_rd32(vm, pb + 28);

		if (ref < 1 || ref >= MAC_MAX_FILES || !vm->open_fds[ref]) {
			c->d[0] = (uint32_t)(int32_t)rfNumErr;
			return;
		}
		c->d[0] = ftruncate(vm->open_fds[ref] - 1, len)
			  ? (uint32_t)(int32_t)ioErr : 0;
		vm_wr16(vm, pb + 16, (uint16_t)c->d[0]);
		return;
	}
	case 0x13: /* _FlushVol */
	case 0x14: /* _GetVol */
	case 0x15: /* _SetVol */
		c->d[0] = 0;
		return;
	default:
		c->d[0] = 0;
		return;
	}
}

/* ---- Toolbox Traps (0xA800..0xAFFF, Pascal stack-based) ---- */

static void draw_qd_shape(MacVM *vm, uint16_t trap)
{
	MacWin *mw = 0;
	S8Surface *s = cur_surface(vm, &mw);
	uint32_t r_addr = 0, pat_addr = 0;
	int16_t ow = 0, oh = 0, start_a = 0, arc_a = 0;
	int16_t t, l, b, r;
	uint8_t pat[8];
	int pw, ph, mode, pvis;
	S8Rect sr;

	/* Pop arguments right-to-left according to exact shape trap. */
	switch (trap) {
	case 0xA8A5: /* FillRect(r, pat) */
	case 0xA8BB: /* FillOval(r, pat) */
		pat_addr = vm_pop32(vm);
		r_addr = vm_pop32(vm);
		break;
	case 0xA8B0: /* FrameRoundRect(r, ow, oh) */
	case 0xA8B1: /* PaintRoundRect */
	case 0xA8B2: /* EraseRoundRect */
	case 0xA8B3: /* InvertRoundRect */
		oh = (int16_t)vm_pop16(vm);
		ow = (int16_t)vm_pop16(vm);
		r_addr = vm_pop32(vm);
		break;
	case 0xA8B4: /* FillRoundRect(r, ow, oh, pat) */
		pat_addr = vm_pop32(vm);
		oh = (int16_t)vm_pop16(vm);
		ow = (int16_t)vm_pop16(vm);
		r_addr = vm_pop32(vm);
		break;
	case 0xA8BE: /* FrameArc(r, start, arc) */
	case 0xA8BF: /* PaintArc */
	case 0xA8C0: /* EraseArc */
	case 0xA8C1: /* InvertArc */
		arc_a = (int16_t)vm_pop16(vm);
		start_a = (int16_t)vm_pop16(vm);
		r_addr = vm_pop32(vm);
		break;
	case 0xA8C2: /* FillArc(r, start, arc, pat) */
		pat_addr = vm_pop32(vm);
		arc_a = (int16_t)vm_pop16(vm);
		start_a = (int16_t)vm_pop16(vm);
		r_addr = vm_pop32(vm);
		break;
	default:
		r_addr = vm_pop32(vm);
		break;
	}
	if (!vm->cur_port || !r_addr)
		return;
	pvis = (int16_t)vm_rd16(vm, vm->cur_port + GP_PNVIS);
	vm_rd_rect(vm, r_addr, &t, &l, &b, &r);
	sr = s8_rect(l, t, r - l, b - t);
	ph = (int16_t)vm_rd16(vm, vm->cur_port + GP_PNSIZE);
	pw = (int16_t)vm_rd16(vm, vm->cur_port + GP_PNSIZE + 2);
	mode = (int16_t)vm_rd16(vm, vm->cur_port + GP_PNMODE);
	if (pat_addr)
		vm_read_bytes(vm, pat_addr, pat, 8);
	else
		vm_read_bytes(vm, vm->cur_port + GP_PNPAT, pat, 8);

	{
		OffBM obm;

		if (cur_offscreen_bm(vm, &obm)) {
			switch (trap) {
			case 0xA8A1:
			case 0xA8B0:
			case 0xA8B7:
				if (pvis >= 0) bm1_frame_rect(vm, &obm, sr, pw, ph, mode, pat);
				break;
			case 0xA8A2:
			case 0xA8B1:
			case 0xA8B8:
				if (pvis >= 0) bm1_fill_rect(vm, &obm, sr, mode, pat);
				break;
			case 0xA8A3:
			case 0xA8B2:
			case 0xA8B9:
				vm_read_bytes(vm, vm->cur_port + GP_BKPAT, pat, 8);
				bm1_fill_rect(vm, &obm, sr, patCopy, pat);
				break;
			case 0xA8A4:
			case 0xA8B3:
			case 0xA8BA:
				bm1_fill_rect(vm, &obm, sr, patXor, s8_qd_pat_black.pat);
				break;
			case 0xA8A5:
			case 0xA8B4:
			case 0xA8BB:
				bm1_fill_rect(vm, &obm, sr, patCopy, pat);
				break;
			default:
				break;
			}
			return;
		}
	}
	if (!s || !mw)
		return;

	apply_clip(vm, mw, s);
	switch (trap) {
	case 0xA8A1: if (pvis >= 0) s8_qd_frame_rect(s, sr, pw, ph, mode, pat, mw->fg_idx, mw->bg_idx); break;
	case 0xA8A2: if (pvis >= 0) s8_qd_fill_rect(s, sr, mode, pat, mw->fg_idx, mw->bg_idx); break;
	case 0xA8A3:
		vm_read_bytes(vm, mw->guest_addr + GP_BKPAT, pat, 8);
		s8_qd_fill_rect(s, sr, patCopy, pat, mw->fg_idx, mw->bg_idx);
		break;
	case 0xA8A4: s8_qd_invert_rect(s, sr); break;
	case 0xA8A5: s8_qd_fill_rect(s, sr, patCopy, pat, mw->fg_idx, mw->bg_idx); break;
	case 0xA8B0: if (pvis >= 0) s8_qd_round_rect(s, sr, ow, oh, 0, pw, ph, mode, pat, mw->fg_idx, mw->bg_idx); break;
	case 0xA8B1: if (pvis >= 0) s8_qd_round_rect(s, sr, ow, oh, 1, pw, ph, mode, pat, mw->fg_idx, mw->bg_idx); break;
	case 0xA8B2:
		vm_read_bytes(vm, mw->guest_addr + GP_BKPAT, pat, 8);
		s8_qd_round_rect(s, sr, ow, oh, 1, 1, 1, patCopy, pat, mw->fg_idx, mw->bg_idx);
		break;
	case 0xA8B3: s8_qd_round_rect(s, sr, ow, oh, 1, 1, 1, patXor, s8_qd_pat_black.pat, mw->fg_idx, mw->bg_idx); break;
	case 0xA8B4: s8_qd_round_rect(s, sr, ow, oh, 1, 1, 1, patCopy, pat, mw->fg_idx, mw->bg_idx); break;
	case 0xA8B7: if (pvis >= 0) s8_qd_oval(s, sr, 0, pw, ph, mode, pat, mw->fg_idx, mw->bg_idx); break;
	case 0xA8B8: if (pvis >= 0) s8_qd_oval(s, sr, 1, pw, ph, mode, pat, mw->fg_idx, mw->bg_idx); break;
	case 0xA8B9:
		vm_read_bytes(vm, mw->guest_addr + GP_BKPAT, pat, 8);
		s8_qd_oval(s, sr, 1, 1, 1, patCopy, pat, mw->fg_idx, mw->bg_idx);
		break;
	case 0xA8BA: s8_qd_oval(s, sr, 1, 1, 1, patXor, s8_qd_pat_black.pat, mw->fg_idx, mw->bg_idx); break;
	case 0xA8BB: s8_qd_oval(s, sr, 1, 1, 1, patCopy, pat, mw->fg_idx, mw->bg_idx); break;
	case 0xA8BE: if (pvis >= 0) s8_qd_arc(s, sr, start_a, arc_a, 0, pw, ph, mode, pat, mw->fg_idx, mw->bg_idx); break;
	case 0xA8BF: if (pvis >= 0) s8_qd_arc(s, sr, start_a, arc_a, 1, 1, 1, mode, pat, mw->fg_idx, mw->bg_idx); break;
	case 0xA8C0:
		vm_read_bytes(vm, mw->guest_addr + GP_BKPAT, pat, 8);
		s8_qd_arc(s, sr, start_a, arc_a, 1, 1, 1, patCopy, pat, mw->fg_idx, mw->bg_idx);
		break;
	case 0xA8C1: s8_qd_arc(s, sr, start_a, arc_a, 1, 1, 1, patXor, s8_qd_pat_black.pat, mw->fg_idx, mw->bg_idx); break;
	case 0xA8C2: s8_qd_arc(s, sr, start_a, arc_a, 1, 1, 1, patCopy, pat, mw->fg_idx, mw->bg_idx); break;
	}
	s8_unclip(s);
	s8_invalidate(mw->s8, sr);
}

static void draw_qd_text(MacVM *vm, const char *txt, int len)
{
	MacWin *mw = 0;
	S8Surface *s = cur_surface(vm, &mw);
	int16_t ph, pv, font_id, sz;
	uint8_t face;
	int scale = 1, style, end_x;
	const S8Font *f;

	if (!vm->cur_port || len <= 0)
		return;
	pv = (int16_t)vm_rd16(vm, vm->cur_port + GP_PNLOC);
	ph = (int16_t)vm_rd16(vm, vm->cur_port + GP_PNLOC + 2);
	font_id = (int16_t)vm_rd16(vm, vm->cur_port + GP_TXFONT);
	face = vm_rd8(vm, vm->cur_port + GP_TXFACE);
	sz = (int16_t)vm_rd16(vm, vm->cur_port + GP_TXSIZE);
	f = s8_qd_font(font_id, sz, &scale);
	style = s8_qd_style_to_s8(face);
	{
		OffBM obm;

		if ((int16_t)vm_rd16(vm, vm->cur_port + GP_PNVIS) >= 0 &&
		    cur_offscreen_bm(vm, &obm)) {
			int tmode = (int16_t)vm_rd16(vm, vm->cur_port + GP_TXMODE);

			end_x = bm1_draw_text(vm, &obm, ph, pv, f, txt, len,
					      style, scale, tmode);
			vm_wr16(vm, vm->cur_port + GP_PNLOC + 2, (uint16_t)end_x);
			return;
		}
	}
	if (!s || !mw || (int16_t)vm_rd16(vm, vm->cur_port + GP_PNVIS) < 0) {
		int w = s8_text_scaled_width(f, txt, len, style, scale);

		vm_wr16(vm, vm->cur_port + GP_PNLOC + 2, (uint16_t)(ph + w));
		return;
	}
	apply_clip(vm, mw, s);
	end_x = s8_text_scaled(s, ph, pv, f, txt, len, mw->fg_idx, style, scale);
	s8_unclip(s);
	s8_invalidate(mw->s8, s8_rect(ph, pv - f->ascent * scale - 1,
				      end_x - ph + 2,
				      s8_font_height(f) * scale + 2));
	vm_wr16(vm, vm->cur_port + GP_PNLOC + 2, (uint16_t)end_x);
}

void mac_trap(MacVM *vm, uint16_t op)
{
	uint16_t trap;
	int autopop = 0;

	cstat.traps++;
	{
		uint32_t now = vm_ticks_fast(vm);

		if (__builtin_expect(now != vm->last_sync_tick, 0)) {
			vm->last_sync_tick = now;
			vm_sync_lowmem_at(vm, now);
		}
	}

	/* OS Traps: bit 11 == 0 (0xA000..0xA7FF). */
	if (!(op & 0x0800u)) {
		exec_os_trap(vm, op);
		vm_wr16(vm, LM_MEMERR, (uint16_t)vm->mem_err);
		return;
	}

	/* Toolbox Traps: bit 11 == 1 (0xA800..0xAFFF). Bit 10 is auto-pop. */
	if (op & 0x0400u) {
		autopop = 1;
		trap = op & 0xFBFFu;
	} else {
		trap = op;
	}

	switch (trap) {
	/* ---- Segment Loader & Process ---- */
	case 0xA9F0: /* _LoadSeg(segID.W) */ {
		int16_t seg_id = (int16_t)vm_pop16(vm);

		if (!vm_load_seg(vm, seg_id)) {
			snprintf(vm->cpu.fault, sizeof(vm->cpu.fault),
				 "CODE segment %d not found", seg_id);
			vm->cpu.halted = 1;
			vm->cpu.exit_code = 1;
			return;
		}
		/* Rewind to the patched JMP.L inside the Jump Table entry. */
		vm->cpu.pc -= 6u;
		return;
	}
	case 0xA9F1: /* _UnloadSeg(routineAddr.L) */
		(void)vm_pop32(vm);
		break;
	case 0xA9F2: /* _Launch: A0 -> { StringPtr name; int16 config; } */ {
		uint32_t pb = vm->cpu.a[0];
		uint32_t np = pb ? vm_rd32(vm, pb) : 0;
		char name[256];

		vm_read_pstr(vm, np, name, sizeof(name));
		if (!name[0] || vm_launch(vm, name)) {
			snprintf(vm->cpu.fault, sizeof(vm->cpu.fault),
				 "Launch failed for '%s'", name);
			vm->cpu.halted = 1;
			vm->cpu.exit_code = 1;
		}
		return;
	}
	case 0xA9F4: /* _ExitToShell */
		vm->cpu.halted = 1;
		vm->cpu.exit_code = 0;
		return;

	/* ---- QuickDraw Init & Ports ---- */
	case 0xA86E: /* _InitGraf(globalPtr.L) */ {
		uint32_t gptr = vm_norm_addr(vm, vm_pop32(vm));
		int sw = vm->headless ? 640 : s8_screen_w();
		int sh = vm->headless ? 480 : s8_screen_h();

		vm->qd_theport_addr = gptr;
		vm_wr32(vm, gptr + QD_THEPORT, 0);
		vm_write_bytes(vm, gptr + QD_WHITE, s8_qd_pat_white.pat, 8);
		vm_write_bytes(vm, gptr + QD_BLACK, s8_qd_pat_black.pat, 8);
		vm_write_bytes(vm, gptr + QD_GRAY, s8_qd_pat_gray.pat, 8);
		vm_write_bytes(vm, gptr + QD_LTGRAY, s8_qd_pat_ltgray.pat, 8);
		vm_write_bytes(vm, gptr + QD_DKGRAY, s8_qd_pat_dkgray.pat, 8);
		vm_wr32(vm, gptr + QD_RANDSEED, 1);
		vm_wr32(vm, gptr + QD_SCREENBITS, 0);
		vm_wr16(vm, gptr + QD_SCREENBITS + 4, (uint16_t)(sw / 8));
		vm_wr_rect(vm, gptr + QD_SCREENBITS + 6, 0, 0,
			   (int16_t)sh, (int16_t)sw);
		break;
	}
	case 0xA8FE: /* _InitFonts */
	case 0xA912: /* _InitWindows */
	case 0xA930: /* _InitMenus */
	case 0xA9CC: /* _TEInit */
	case 0xA836: /* _MoreMasters */
	case 0xA9B4: /* _SystemTask */
		break;
	case 0xA97B: /* _InitDialogs(resumeProc.L) */
		(void)vm_pop32(vm);
		break;
	case 0xA850: /* _InitCursor */
		if (!vm->headless)
			s8_cursor(S8_CURSOR_ARROW);
		break;
	case 0xA851: /* _SetCursor(crsr.L) */
		(void)vm_pop32(vm);
		break;
	case 0xA852: /* _HideCursor */
	case 0xA853: /* _ShowCursor */
	case 0xA856: /* _ObscureCursor */
		break;
	case 0xA855: /* _ShieldCursor(shieldRect.L, offsetPt.L) */
		(void)vm_pop32(vm);
		(void)vm_pop32(vm);
		break;
	case 0xA86F: /* _OpenPort(p.L) */
	case 0xA86D: /* _InitPort(p.L) */ {
		uint32_t p = vm_pop32(vm);

		init_guest_port(vm, p, 320, 200);
		set_cur_port(vm, p);
		break;
	}
	case 0xA87D: /* _ClosePort(p.L) */
		(void)vm_pop32(vm);
		break;
	case 0xA873: /* _SetPort(p.L) */
		set_cur_port(vm, vm_pop32(vm));
		break;
	case 0xA874: /* _GetPort(pPtr.L) */
		vm_wr32(vm, vm_pop32(vm), vm->cur_port);
		break;
	case 0xA875: /* _SetPortBits(bm.L) */ {
		uint32_t bm = vm_pop32(vm);
		uint8_t raw[14];

		if (vm->cur_port && bm) {
			vm_read_bytes(vm, bm, raw, 14);
			vm_write_bytes(vm, vm->cur_port + GP_PORTBITS, raw, 14);
		}
		break;
	}
	case 0xA876: /* _PortSize(w.W, h.W) */ {
		int16_t h = (int16_t)vm_pop16(vm);
		int16_t w = (int16_t)vm_pop16(vm);

		if (vm->cur_port) {
			int16_t t, l, b, r;

			vm_rd_rect(vm, vm->cur_port + GP_PORTRECT, &t, &l, &b, &r);
			vm_wr_rect(vm, vm->cur_port + GP_PORTRECT, t, l,
				   (int16_t)(t + h), (int16_t)(l + w));
		}
		break;
	}
	case 0xA877: /* _MovePortTo(h.W, v.W) */
	case 0xA878: /* _SetOrigin(h.W, v.W) */
		(void)vm_pop16(vm);
		(void)vm_pop16(vm);
		break;
	case 0xA87B: /* _ClipRect(r.L) */ {
		uint32_t ra = vm_pop32(vm);

		if (vm->cur_port && ra) {
			uint32_t crgn = vm_rd32(vm, vm->cur_port + GP_CLIPRGN);
			uint32_t rp = vm_handle_deref(vm, crgn);
			int16_t t, l, b, r;

			vm_rd_rect(vm, ra, &t, &l, &b, &r);
			if (rp)
				vm_wr_rect(vm, rp + 2, t, l, b, r);
		}
		break;
	}
	case 0xA87A: /* _GetClip(rgn.L) */ {
		uint32_t dst = vm_pop32(vm);

		if (vm->cur_port && dst) {
			uint32_t src = vm_rd32(vm, vm->cur_port + GP_CLIPRGN);
			uint32_t sp = vm_handle_deref(vm, src);
			uint32_t dp = vm_handle_deref(vm, dst);

			if (sp && dp)
				vm_write_bytes(vm, dp + 2, vm->ram + sp + 2, 8);
		}
		break;
	}
	case 0xA879: /* _SetClip(rgn.L) */ {
		uint32_t src = vm_pop32(vm);

		if (vm->cur_port && src) {
			uint32_t dst = vm_rd32(vm, vm->cur_port + GP_CLIPRGN);
			uint32_t sp = vm_handle_deref(vm, src);
			uint32_t dp = vm_handle_deref(vm, dst);

			if (sp && dp)
				vm_write_bytes(vm, dp + 2, vm->ram + sp + 2, 8);
		}
		break;
	}

	/* ---- QuickDraw Pen & Lines ---- */
	case 0xA89E: /* _PenNormal */
		if (vm->cur_port) {
			vm_wr16(vm, vm->cur_port + GP_PNSIZE, 1);
			vm_wr16(vm, vm->cur_port + GP_PNSIZE + 2, 1);
			vm_wr16(vm, vm->cur_port + GP_PNMODE, patCopy);
			vm_write_bytes(vm, vm->cur_port + GP_PNPAT,
				       s8_qd_pat_black.pat, 8);
		}
		break;
	case 0xA89B: /* _PenSize(w.W, h.W) */ {
		int16_t h = (int16_t)vm_pop16(vm);
		int16_t w = (int16_t)vm_pop16(vm);

		if (vm->cur_port) {
			vm_wr16(vm, vm->cur_port + GP_PNSIZE, (uint16_t)h);
			vm_wr16(vm, vm->cur_port + GP_PNSIZE + 2, (uint16_t)w);
		}
		break;
	}
	case 0xA89C: /* _PenMode(mode.W) */ {
		uint16_t m = vm_pop16(vm);

		if (vm->cur_port)
			vm_wr16(vm, vm->cur_port + GP_PNMODE, m);
		break;
	}
	case 0xA89D: /* _PenPat(pat.L) */ {
		uint32_t pa = vm_pop32(vm);
		uint8_t pat[8];

		if (vm->cur_port && pa) {
			vm_read_bytes(vm, pa, pat, 8);
			vm_write_bytes(vm, vm->cur_port + GP_PNPAT, pat, 8);
		}
		break;
	}
	case 0xA87C: /* _BackPat(pat.L) */ {
		uint32_t pa = vm_pop32(vm);
		uint8_t pat[8];

		if (vm->cur_port && pa) {
			vm_read_bytes(vm, pa, pat, 8);
			vm_write_bytes(vm, vm->cur_port + GP_BKPAT, pat, 8);
		}
		break;
	}
	case 0xA89A: /* _GetPen(ptPtr.L) */ {
		uint32_t pa = vm_pop32(vm);

		if (vm->cur_port && pa) {
			vm_wr16(vm, pa, vm_rd16(vm, vm->cur_port + GP_PNLOC));
			vm_wr16(vm, pa + 2, vm_rd16(vm, vm->cur_port + GP_PNLOC + 2));
		}
		break;
	}
	case 0xA898: /* _GetPenState(st.L) */ {
		uint32_t sa = vm_pop32(vm);

		if (vm->cur_port && sa) {
			uint8_t buf[18];

			vm_read_bytes(vm, vm->cur_port + GP_PNLOC, buf, 18);
			vm_write_bytes(vm, sa, buf, 18);
		}
		break;
	}
	case 0xA899: /* _SetPenState(st.L) */ {
		uint32_t sa = vm_pop32(vm);

		if (vm->cur_port && sa) {
			uint8_t buf[18];

			vm_read_bytes(vm, sa, buf, 18);
			vm_write_bytes(vm, vm->cur_port + GP_PNLOC, buf, 18);
		}
		break;
	}
	case 0xA896: /* _HidePen */
		if (vm->cur_port)
			vm_wr16(vm, vm->cur_port + GP_PNVIS,
				(uint16_t)(vm_rd16(vm, vm->cur_port + GP_PNVIS) - 1));
		break;
	case 0xA897: /* _ShowPen */
		if (vm->cur_port)
			vm_wr16(vm, vm->cur_port + GP_PNVIS,
				(uint16_t)(vm_rd16(vm, vm->cur_port + GP_PNVIS) + 1));
		break;
	case 0xA893: /* _MoveTo(h.W, v.W) */ {
		int16_t v = (int16_t)vm_pop16(vm);
		int16_t h = (int16_t)vm_pop16(vm);

		if (vm->cur_port) {
			vm_wr16(vm, vm->cur_port + GP_PNLOC, (uint16_t)v);
			vm_wr16(vm, vm->cur_port + GP_PNLOC + 2, (uint16_t)h);
		}
		break;
	}
	case 0xA894: /* _Move(dh.W, dv.W) */ {
		int16_t dv = (int16_t)vm_pop16(vm);
		int16_t dh = (int16_t)vm_pop16(vm);

		if (vm->cur_port) {
			int16_t v = (int16_t)vm_rd16(vm, vm->cur_port + GP_PNLOC) + dv;
			int16_t h = (int16_t)vm_rd16(vm, vm->cur_port + GP_PNLOC + 2) + dh;

			vm_wr16(vm, vm->cur_port + GP_PNLOC, (uint16_t)v);
			vm_wr16(vm, vm->cur_port + GP_PNLOC + 2, (uint16_t)h);
		}
		break;
	}
	case 0xA891: /* _LineTo(h.W, v.W) */
	case 0xA892: /* _Line(dh.W, dv.W) */ {
		int16_t v = (int16_t)vm_pop16(vm);
		int16_t h = (int16_t)vm_pop16(vm);
		MacWin *mw = 0;
		S8Surface *s = cur_surface(vm, &mw);

		if (vm->cur_port) {
			int16_t y0 = (int16_t)vm_rd16(vm, vm->cur_port + GP_PNLOC);
			int16_t x0 = (int16_t)vm_rd16(vm, vm->cur_port + GP_PNLOC + 2);
			int16_t x1 = (trap == 0xA892) ? (int16_t)(x0 + h) : h;
			int16_t y1 = (trap == 0xA892) ? (int16_t)(y0 + v) : v;

			vm_wr16(vm, vm->cur_port + GP_PNLOC, (uint16_t)y1);
			vm_wr16(vm, vm->cur_port + GP_PNLOC + 2, (uint16_t)x1);
			if ((int16_t)vm_rd16(vm, vm->cur_port + GP_PNVIS) >= 0) {
				uint8_t pat[8];
				int ph = (int16_t)vm_rd16(vm, vm->cur_port + GP_PNSIZE);
				int pw = (int16_t)vm_rd16(vm, vm->cur_port + GP_PNSIZE + 2);
				int mode = (int16_t)vm_rd16(vm, vm->cur_port + GP_PNMODE);
				OffBM obm;

				vm_read_bytes(vm, vm->cur_port + GP_PNPAT, pat, 8);
				if (cur_offscreen_bm(vm, &obm)) {
					bm1_line(vm, &obm, x0, y0, x1, y1,
						 pw, ph, mode, pat);
				} else if (s && mw) {
					int minx = x0 < x1 ? x0 : x1;
					int miny = y0 < y1 ? y0 : y1;
					int maxx = (x0 > x1 ? x0 : x1) + pw;
					int maxy = (y0 > y1 ? y0 : y1) + ph;

					apply_clip(vm, mw, s);
					s8_qd_line(s, x0, y0, x1, y1, pw, ph,
						   mode, pat, mw->fg_idx, mw->bg_idx);
					s8_unclip(s);
					s8_invalidate(mw->s8, s8_rect(minx, miny,
								      maxx - minx,
								      maxy - miny));
				}
			}
		}
		break;
	}

	/* ---- QuickDraw Rects & Shapes ---- */
	case 0xA8A7: /* _SetRect(r.L, l.W, t.W, r.W, b.W) */ {
		int16_t b = (int16_t)vm_pop16(vm);
		int16_t r = (int16_t)vm_pop16(vm);
		int16_t t = (int16_t)vm_pop16(vm);
		int16_t l = (int16_t)vm_pop16(vm);
		uint32_t ra = vm_pop32(vm);

		vm_wr_rect(vm, ra, t, l, b, r);
		break;
	}
	case 0xA8A8: /* _OffsetRect(r.L, dh.W, dv.W) */ {
		int16_t dv = (int16_t)vm_pop16(vm);
		int16_t dh = (int16_t)vm_pop16(vm);
		uint32_t ra = vm_pop32(vm);
		int16_t t, l, b, r;

		vm_rd_rect(vm, ra, &t, &l, &b, &r);
		vm_wr_rect(vm, ra, (int16_t)(t + dv), (int16_t)(l + dh),
			   (int16_t)(b + dv), (int16_t)(r + dh));
		break;
	}
	case 0xA8A9: /* _InsetRect(r.L, dh.W, dv.W) */ {
		int16_t dv = (int16_t)vm_pop16(vm);
		int16_t dh = (int16_t)vm_pop16(vm);
		uint32_t ra = vm_pop32(vm);
		int16_t t, l, b, r;

		vm_rd_rect(vm, ra, &t, &l, &b, &r);
		vm_wr_rect(vm, ra, (int16_t)(t + dv), (int16_t)(l + dh),
			   (int16_t)(b - dv), (int16_t)(r - dh));
		break;
	}
	case 0xA8AA: /* _SectRect(s1.L, s2.L, dst.L) -> Bool */ {
		uint32_t dst = vm_pop32(vm);
		uint32_t s2 = vm_pop32(vm);
		uint32_t s1 = vm_pop32(vm);
		int16_t t1, l1, b1, r1, t2, l2, b2, r2, t, l, b, r;

		vm_rd_rect(vm, s1, &t1, &l1, &b1, &r1);
		vm_rd_rect(vm, s2, &t2, &l2, &b2, &r2);
		t = t1 > t2 ? t1 : t2; l = l1 > l2 ? l1 : l2;
		b = b1 < b2 ? b1 : b2; r = r1 < r2 ? r1 : r2;
		if (l >= r || t >= b) {
			vm_wr_rect(vm, dst, 0, 0, 0, 0);
			ret_bool(vm, 0);
		} else {
			vm_wr_rect(vm, dst, t, l, b, r);
			ret_bool(vm, 1);
		}
		break;
	}
	case 0xA8AB: /* _UnionRect(s1.L, s2.L, dst.L) */ {
		uint32_t dst = vm_pop32(vm);
		uint32_t s2 = vm_pop32(vm);
		uint32_t s1 = vm_pop32(vm);
		int16_t t1, l1, b1, r1, t2, l2, b2, r2;

		vm_rd_rect(vm, s1, &t1, &l1, &b1, &r1);
		vm_rd_rect(vm, s2, &t2, &l2, &b2, &r2);
		vm_wr_rect(vm, dst, t1 < t2 ? t1 : t2, l1 < l2 ? l1 : l2,
			   b1 > b2 ? b1 : b2, r1 > r2 ? r1 : r2);
		break;
	}
	case 0xA8AD: /* _PtInRect(pt.L, r.L) -> Bool */ {
		uint32_t ra = vm_pop32(vm);
		uint32_t pt = vm_pop32(vm);
		int16_t pv = (int16_t)(pt >> 16), ph = (int16_t)(pt & 0xFFFFu);
		int16_t t, l, b, r;

		vm_rd_rect(vm, ra, &t, &l, &b, &r);
		ret_bool(vm, ph >= l && ph < r && pv >= t && pv < b);
		break;
	}
	case 0xA8A6: /* _EqualRect(r1.L, r2.L) -> Bool */ {
		uint32_t r2 = vm_pop32(vm);
		uint32_t r1 = vm_pop32(vm);

		ret_bool(vm, vm_rd32(vm, r1) == vm_rd32(vm, r2) &&
			     vm_rd32(vm, r1 + 4) == vm_rd32(vm, r2 + 4));
		break;
	}
	case 0xA8AE: /* _EmptyRect(r.L) -> Bool */ {
		uint32_t ra = vm_pop32(vm);
		int16_t t, l, b, r;

		vm_rd_rect(vm, ra, &t, &l, &b, &r);
		ret_bool(vm, r <= l || b <= t);
		break;
	}
	case 0xA8A1: case 0xA8A2: case 0xA8A3: case 0xA8A4: case 0xA8A5:
	case 0xA8B0: case 0xA8B1: case 0xA8B2: case 0xA8B3: case 0xA8B4:
	case 0xA8B7: case 0xA8B8: case 0xA8B9: case 0xA8BA: case 0xA8BB:
	case 0xA8BE: case 0xA8BF: case 0xA8C0: case 0xA8C1: case 0xA8C2:
		draw_qd_shape(vm, trap);
		break;

	/* ---- Regions ---- */
	case 0xA8D8: /* _NewRgn() -> RgnHandle */
		ret32(vm, new_guest_rgn(vm, 0, 0, 0, 0));
		break;
	case 0xA8D9: /* _DisposeRgn(rgn.L) */
		vm_free_handle(vm, vm_pop32(vm));
		break;
	case 0xA8DD: /* _SetEmptyRgn(rgn.L) */ {
		uint32_t p = vm_handle_deref(vm, vm_pop32(vm));

		if (p)
			vm_wr_rect(vm, p + 2, 0, 0, 0, 0);
		break;
	}
	case 0xA8DF: /* _RectRgn(rgn.L, r.L) */ {
		uint32_t ra = vm_pop32(vm);
		uint32_t p = vm_handle_deref(vm, vm_pop32(vm));
		int16_t t, l, b, r;

		if (p && ra) {
			vm_rd_rect(vm, ra, &t, &l, &b, &r);
			vm_wr_rect(vm, p + 2, t, l, b, r);
		}
		break;
	}
	case 0xA8DE: /* _SetRecRgn(rgn.L, l.W, t.W, r.W, b.W) */ {
		int16_t b = (int16_t)vm_pop16(vm);
		int16_t r = (int16_t)vm_pop16(vm);
		int16_t t = (int16_t)vm_pop16(vm);
		int16_t l = (int16_t)vm_pop16(vm);
		uint32_t p = vm_handle_deref(vm, vm_pop32(vm));

		if (p)
			vm_wr_rect(vm, p + 2, t, l, b, r);
		break;
	}
	case 0xA8DC: /* _CopyRgn(src.L, dst.L) */ {
		uint32_t dp = vm_handle_deref(vm, vm_pop32(vm));
		uint32_t sp = vm_handle_deref(vm, vm_pop32(vm));

		if (sp && dp)
			vm_write_bytes(vm, dp + 2, vm->ram + sp + 2, 8);
		break;
	}
	case 0xA8E0: /* _OffsetRgn(rgn.L, dh.W, dv.W) */ {
		int16_t dv = (int16_t)vm_pop16(vm);
		int16_t dh = (int16_t)vm_pop16(vm);
		uint32_t p = vm_handle_deref(vm, vm_pop32(vm));

		if (p) {
			int16_t t, l, b, r;

			vm_rd_rect(vm, p + 2, &t, &l, &b, &r);
			vm_wr_rect(vm, p + 2, (int16_t)(t + dv),
				   (int16_t)(l + dh), (int16_t)(b + dv),
				   (int16_t)(r + dh));
		}
		break;
	}
	case 0xA8E1: /* _InsetRgn(rgn.L, dh.W, dv.W) */ {
		int16_t dv = (int16_t)vm_pop16(vm);
		int16_t dh = (int16_t)vm_pop16(vm);
		uint32_t p = vm_handle_deref(vm, vm_pop32(vm));

		if (p) {
			int16_t t, l, b, r;

			vm_rd_rect(vm, p + 2, &t, &l, &b, &r);
			vm_wr_rect(vm, p + 2, (int16_t)(t + dv),
				   (int16_t)(l + dh), (int16_t)(b - dv),
				   (int16_t)(r - dh));
		}
		break;
	}
	case 0xA8E8: /* _PtInRgn(pt.L, rgn.L) -> Bool */ {
		uint32_t p = vm_handle_deref(vm, vm_pop32(vm));
		uint32_t pt = vm_pop32(vm);
		int16_t pv = (int16_t)(pt >> 16), ph = (int16_t)(pt & 0xFFFFu);
		int16_t t, l, b, r;

		if (!p) {
			ret_bool(vm, 0);
		} else {
			vm_rd_rect(vm, p + 2, &t, &l, &b, &r);
			ret_bool(vm, ph >= l && ph < r && pv >= t && pv < b);
		}
		break;
	}
	case 0xA8E2: /* _EmptyRgn(rgn.L) -> Bool */ {
		uint32_t p = vm_handle_deref(vm, vm_pop32(vm));
		int16_t t, l, b, r;

		if (!p) {
			ret_bool(vm, 1);
		} else {
			vm_rd_rect(vm, p + 2, &t, &l, &b, &r);
			ret_bool(vm, r <= l || b <= t);
		}
		break;
	}

	/* ---- QuickDraw Text & Color ---- */
	case 0xA887: /* _TextFont(f.W) */ {
		uint16_t f = vm_pop16(vm);

		if (vm->cur_port)
			vm_wr16(vm, vm->cur_port + GP_TXFONT, f);
		break;
	}
	case 0xA888: /* _TextFace(face.W) */ {
		uint16_t f = vm_pop16(vm);

		if (vm->cur_port)
			vm_wr8(vm, vm->cur_port + GP_TXFACE, (uint8_t)(f & 0xFFu));
		break;
	}
	case 0xA889: /* _TextMode(m.W) */ {
		uint16_t m = vm_pop16(vm);

		if (vm->cur_port)
			vm_wr16(vm, vm->cur_port + GP_TXMODE, m);
		break;
	}
	case 0xA88A: /* _TextSize(sz.W) */ {
		uint16_t s = vm_pop16(vm);

		if (vm->cur_port)
			vm_wr16(vm, vm->cur_port + GP_TXSIZE, s);
		break;
	}
	case 0xA883: /* _DrawChar(ch.W) */ {
		char ch = (char)(vm_pop16(vm) & 0xFFu);

		draw_qd_text(vm, &ch, 1);
		break;
	}
	case 0xA884: /* _DrawString(pstr.L) */ {
		char s[256];

		vm_read_pstr(vm, vm_pop32(vm), s, sizeof(s));
		draw_qd_text(vm, s, (int)strlen(s));
		break;
	}
	case 0xA885: /* _DrawText(buf.L, first.W, count.W) */ {
		int16_t cnt = (int16_t)vm_pop16(vm);
		int16_t first = (int16_t)vm_pop16(vm);
		uint32_t buf = vm_pop32(vm);
		char tmp[256];

		if (cnt > 0 && buf) {
			int c = cnt < (int)sizeof(tmp) ? cnt : (int)sizeof(tmp);

			vm_read_bytes(vm, buf + (uint32_t)first, tmp, (uint32_t)c);
			draw_qd_text(vm, tmp, c);
		}
		break;
	}
	case 0xA88C: /* _StringWidth(pstr.L) -> int16 */ {
		char s[256];
		int scale = 1;
		const S8Font *f = s8_qd_font(
			vm->cur_port ? (int16_t)vm_rd16(vm, vm->cur_port + GP_TXFONT) : 0,
			vm->cur_port ? (int16_t)vm_rd16(vm, vm->cur_port + GP_TXSIZE) : 12,
			&scale);

		vm_read_pstr(vm, vm_pop32(vm), s, sizeof(s));
		ret16(vm, (uint16_t)s8_text_scaled_width(
			f, s, (int)strlen(s),
			vm->cur_port ? s8_qd_style_to_s8(vm_rd8(vm, vm->cur_port + GP_TXFACE)) : 0,
			scale));
		break;
	}
	case 0xA88D: /* _CharWidth(ch.W) -> int16 */ {
		char ch = (char)(vm_pop16(vm) & 0xFFu);
		int scale = 1;
		const S8Font *f = s8_qd_font(
			vm->cur_port ? (int16_t)vm_rd16(vm, vm->cur_port + GP_TXFONT) : 0,
			vm->cur_port ? (int16_t)vm_rd16(vm, vm->cur_port + GP_TXSIZE) : 12,
			&scale);

		ret16(vm, (uint16_t)s8_text_scaled_width(f, &ch, 1, 0, scale));
		break;
	}
	case 0xA886: /* _TextWidth(buf.L, first.W, cnt.W) -> int16 */ {
		int16_t cnt = (int16_t)vm_pop16(vm);
		int16_t first = (int16_t)vm_pop16(vm);
		uint32_t buf = vm_pop32(vm);
		char tmp[256];
		int scale = 1;
		const S8Font *f = s8_qd_font(
			vm->cur_port ? (int16_t)vm_rd16(vm, vm->cur_port + GP_TXFONT) : 0,
			vm->cur_port ? (int16_t)vm_rd16(vm, vm->cur_port + GP_TXSIZE) : 12,
			&scale);

		if (cnt > 0 && buf) {
			int c = cnt < (int)sizeof(tmp) ? cnt : (int)sizeof(tmp);

			vm_read_bytes(vm, buf + (uint32_t)first, tmp, (uint32_t)c);
			ret16(vm, (uint16_t)s8_text_scaled_width(f, tmp, c, 0, scale));
		} else {
			ret16(vm, 0);
		}
		break;
	}
	case 0xA88B: /* _GetFontInfo(infoPtr.L) */ {
		uint32_t p = vm_pop32(vm);
		int scale = 1;
		const S8Font *f = s8_qd_font(
			vm->cur_port ? (int16_t)vm_rd16(vm, vm->cur_port + GP_TXFONT) : 0,
			vm->cur_port ? (int16_t)vm_rd16(vm, vm->cur_port + GP_TXSIZE) : 12,
			&scale);

		if (p) {
			vm_wr16(vm, p, (uint16_t)(f->ascent * scale));
			vm_wr16(vm, p + 2, (uint16_t)(f->descent * scale));
			vm_wr16(vm, p + 4, (uint16_t)(12 * scale));
			vm_wr16(vm, p + 6, (uint16_t)(2 * scale));
		}
		break;
	}
	case 0xA862: /* _ForeColor(c.L) */ {
		int32_t col = (int32_t)vm_pop32(vm);
		MacWin *mw = cur_win(vm);

		if (vm->cur_port)
			vm_wr32(vm, vm->cur_port + GP_FGCOLOR, (uint32_t)col);
		if (mw)
			mw->fg_idx = s8_qd_color_to_idx(col);
		break;
	}
	case 0xA863: /* _BackColor(c.L) */ {
		int32_t col = (int32_t)vm_pop32(vm);
		MacWin *mw = cur_win(vm);

		if (vm->cur_port)
			vm_wr32(vm, vm->cur_port + GP_BKCOLOR, (uint32_t)col);
		if (mw)
			mw->bg_idx = s8_qd_color_to_idx(col);
		break;
	}
	case 0xAA14: /* _RGBForeColor(rgb.L) */ {
		uint32_t p = vm_pop32(vm);
		MacWin *mw = cur_win(vm);

		if (mw && p)
			mw->fg_idx = s8_qd_rgb_to_idx(vm_rd16(vm, p),
						      vm_rd16(vm, p + 2),
						      vm_rd16(vm, p + 4));
		break;
	}
	case 0xAA15: /* _RGBBackColor(rgb.L) */ {
		uint32_t p = vm_pop32(vm);
		MacWin *mw = cur_win(vm);

		if (mw && p)
			mw->bg_idx = s8_qd_rgb_to_idx(vm_rd16(vm, p),
						      vm_rd16(vm, p + 2),
						      vm_rd16(vm, p + 4));
		break;
	}
	case 0xA8EC: /* _CopyBits(srcB, dstB, srcR, dstR, mode.W, maskRgn) */ {
		uint32_t mask = vm_pop32(vm);
		int16_t mode = (int16_t)vm_pop16(vm);
		uint32_t dst_r = vm_pop32(vm);
		uint32_t src_r = vm_pop32(vm);
		uint32_t dst_b = vm_pop32(vm);
		uint32_t src_b = vm_pop32(vm);
		OffBM sbm, dbm;
		int has_src, has_dst;
		int16_t st, sl, sb, sr, dt, dl, db, dr;
		S8Rect sr8, dr8, mask_rect = { 0 };
		int use_mask = 0;

		if (!src_b || !dst_b || !src_r || !dst_r)
			break;
		vm_rd_rect(vm, src_r, &st, &sl, &sb, &sr);
		vm_rd_rect(vm, dst_r, &dt, &dl, &db, &dr);
		sr8 = s8_rect(sl, st, sr - sl, sb - st);
		dr8 = s8_rect(dl, dt, dr - dl, db - dt);
		if (mask) {
			uint32_t mp = vm_handle_deref(vm, mask);

			if (mp) {
				int16_t mt, ml, mb, mr;

				vm_rd_rect(vm, mp + 2, &mt, &ml, &mb, &mr);
				mask_rect = s8_rect(ml, mt, mr - ml, mb - mt);
				use_mask = 1;
			}
		}
		has_src = read_guest_bm(vm, src_b, &sbm);
		has_dst = read_guest_bm(vm, dst_b, &dbm);
		cstat.blits++;

		if (has_src && has_dst) {
			/* Offscreen 1-bpp -> Offscreen 1-bpp. */
			if (vm->cur_port)
				dbm.clip = port_clip_rect(vm, vm->cur_port, dbm.clip);
			if (use_mask)
				dbm.clip = s8_rect_intersect(dbm.clip, mask_rect);
			bm1_copybits(vm, &dbm, dr8, vm->ram + sbm.base, sbm.rb,
				     s8_rect(sbm.bl, sbm.bt, sbm.br - sbm.bl,
					     sbm.bb - sbm.bt),
				     sr8, mode);
		} else if (has_src) {
			/* Offscreen 1-bpp -> Window S8Surface. */
			MacWin *mw = win_by_addr(vm, dst_b >= GP_PORTBITS
						     ? dst_b - GP_PORTBITS : 0);
			MacWin *fmw = win_by_addr(vm, vm->front_win);
			S8Surface *s;

			if (!mw)
				mw = cur_win(vm);
			s = (mw && mw->s8) ? &mw->s8->surface : 0;
			if (s && mw) {
				S8Rect src_bounds = s8_rect(sbm.bl, sbm.bt,
							    sbm.br - sbm.bl,
							    sbm.bb - sbm.bt);
				int has_front_mirror =
					(fmw && fmw != mw && fmw->visible &&
					 fmw->s8);
				int diff_rc = -1;
				S8Rect parts[CB_MAX_RECTS];
				int nparts = 1, pi;

				parts[0] = dr8;
				cstat.blit_full += (uint32_t)(dr8.w * dr8.h);
				apply_clip(vm, mw, s);
				if (use_mask)
					s8_clip(s, s8_rect_intersect(s->clip,
								     mask_rect));
				if (!use_mask && (mode & 7) == srcCopy) {
					int mdx = has_front_mirror
						? (mw->s8->x - fmw->s8->x) : 0;
					int mdy = has_front_mirror
						? (mw->s8->y - fmw->s8->y) : 0;
					uint32_t maddr = has_front_mirror
						? fmw->guest_addr : 0;

					if (has_front_mirror &&
					    (!fmw->mirror_clean ||
					     mw->shadow_mirror != maddr ||
					     mw->shadow_mdx != mdx ||
					     mw->shadow_mdy != mdy))
						mw->shadow_valid = 0;
					diff_rc = copybits_dirty_diff(
						mw, s, vm->ram + sbm.base,
						sbm.rb, src_bounds, &sr8, &dr8,
						parts, &nparts);
					if (diff_rc == 0) {
						uint32_t t = vm_ticks_fast(vm);

						s8_unclip(s);
						if (t != vm->last_blit_tick) {
							vm->last_blit_tick = t;
							s8_update();
						}
						break;
					}
					if (diff_rc > 0) {
						mw->shadow_mirror = maddr;
						mw->shadow_mdx = mdx;
						mw->shadow_mdy = mdy;
					} else {
						nparts = 1;
						parts[0] = dr8;
					}
				}
				if (diff_rc < 0)
					mw->shadow_valid = 0;
				mw->mirror_clean = 0;
				/* Each changed part (or the whole of dr8) goes
				 * from the same place in the source. */
				for (pi = 0; pi < nparts; pi++) {
					S8Rect pd = parts[pi];
					S8Rect ps = s8_rect(sr8.x + pd.x - dr8.x,
							    sr8.y + pd.y - dr8.y,
							    pd.w, pd.h);

					if (diff_rc < 0)
						ps = sr8;
					cstat.blit_px += (uint32_t)(pd.w * pd.h);
					s8_qd_copybits_1bpp(s, pd, vm->ram + sbm.base,
							    sbm.rb, src_bounds,
							    ps, mode, mw->fg_idx,
							    mw->bg_idx);
					s8_invalidate(mw->s8, pd);
				}
				s8_unclip(s);
				/* On Classic Mac all windows share one screen;
				 * if a front dialog sits over mw, mirror the
				 * blit into its surface at matching screen coords. */
				if (has_front_mirror) {
					int dx = mw->s8->x - fmw->s8->x;
					int dy = mw->s8->y - fmw->s8->y;
					S8Surface *fs = &fmw->s8->surface;

					fmw->shadow_valid = 0;
					fmw->mirror_clean = (diff_rc > 0);
					apply_clip(vm, fmw, fs);
					if (use_mask)
						s8_clip(fs, s8_rect_intersect(
							fs->clip,
							s8_rect_offset(mask_rect, dx, dy)));
					for (pi = 0; pi < nparts; pi++) {
						S8Rect pd = parts[pi];
						S8Rect fdr = s8_rect_offset(pd, dx, dy);
						S8Rect ps = diff_rc < 0 ? sr8 :
							s8_rect(sr8.x + pd.x - dr8.x,
								sr8.y + pd.y - dr8.y,
								pd.w, pd.h);

						s8_qd_copybits_1bpp(fs, fdr,
								    vm->ram + sbm.base,
								    sbm.rb, src_bounds,
								    ps, mode,
								    fmw->fg_idx, fmw->bg_idx);
						s8_invalidate(fmw->s8, fdr);
					}
					s8_unclip(fs);
				}
				{
					uint32_t t = vm_ticks_fast(vm);

					if (t != vm->last_blit_tick) {
						vm->last_blit_tick = t;
						s8_update();
					}
				}
			}
		} else if (has_dst) {
			/* Window S8Surface -> Offscreen 1-bpp. */
			MacWin *smw = win_by_addr(vm, src_b >= GP_PORTBITS
						      ? src_b - GP_PORTBITS : 0);
			MacWin *fmw = win_by_addr(vm, vm->front_win);
			S8Surface *ss, *fs;
			int dx = 0, dy = 0;

			if (!smw)
				smw = cur_win(vm);
			ss = (smw && smw->s8) ? &smw->s8->surface : 0;
			fs = (fmw && fmw != smw && fmw->visible && fmw->s8 &&
			      smw && smw->s8) ? &fmw->s8->surface : 0;
			if (fs) {
				dx = smw->s8->x - fmw->s8->x;
				dy = smw->s8->y - fmw->s8->y;
			}
			if (ss && !s8_rect_empty(dr8) && !s8_rect_empty(sr8)) {
				S8Rect clip = s8_rect_intersect(dr8, dbm.clip);
				int unscaled = (sr8.w == dr8.w && sr8.h == dr8.h);
				int ox = sr8.x - dr8.x, oy = sr8.y - dr8.y;
				int x, y;

				if (use_mask)
					clip = s8_rect_intersect(clip, mask_rect);
				for (y = clip.y; y < clip.y + clip.h; y++) {
					int sy = unscaled ? (y + oy)
						 : sr8.y + (int)((long long)(y - dr8.y) * sr8.h / dr8.h);

					if (sy < 0 || sy >= ss->h)
						continue;
					for (x = clip.x; x < clip.x + clip.w; x++) {
						int sx = unscaled ? (x + ox)
							 : sr8.x + (int)((long long)(x - dr8.x) * sr8.w / dr8.w);
						uint8_t pix;
						int bit;

						if (sx < 0 || sx >= ss->w)
							continue;
						if (fs && sx + dx >= 0 && sx + dx < fs->w &&
						    sy + dy >= 0 && sy + dy < fs->h)
							pix = fs->pixels[(sy + dy) * fs->stride + (sx + dx)];
						else
							pix = ss->pixels[sy * ss->stride + sx];
						bit = ((int)s8_palette[pix][0] +
						       (int)s8_palette[pix][1] +
						       (int)s8_palette[pix][2]) < 384;
						bm1_apply_bit(vm, &dbm, x, y, bit, mode & 7);
					}
				}
			}
		}
		break;
	}
	case 0xA8F6: /* _DrawPicture(picHdl.L, dstRect.L) */ {
		uint32_t dr_p = vm_pop32(vm);
		uint32_t ph = vm_pop32(vm);
		uint32_t pp = vm_handle_deref(vm, ph);
		int32_t sz = vm_handle_size(vm, ph);

		if (pp && sz >= 12 && dr_p) {
			int16_t t, l, b, r;

			vm_rd_rect(vm, dr_p, &t, &l, &b, &r);
			draw_pict_data(vm, vm->ram + pp, (size_t)sz,
				       s8_rect(l, t, r - l, b - t));
		}
		break;
	}
	case 0xAA2A: /* _GetMainDevice() -> GDHandle */
		ret32(vm, get_main_gdev(vm));
		break;
	case 0xA8EF: /* _ScrollRect(r.L, dh.W, dv.W, updRgn.L) */ {
		uint32_t ur = vm_pop32(vm);
		int16_t dv = (int16_t)vm_pop16(vm);
		int16_t dh = (int16_t)vm_pop16(vm);
		uint32_t ra = vm_pop32(vm);
		MacWin *mw = 0;
		S8Surface *s = cur_surface(vm, &mw);

		if (s && mw && ra) {
			int16_t t, l, b, r;
			uint8_t pat[8];
			S8Rect sr;

			vm_rd_rect(vm, ra, &t, &l, &b, &r);
			sr = s8_rect(l, t, r - l, b - t);
			vm_read_bytes(vm, mw->guest_addr + GP_BKPAT, pat, 8);
			apply_clip(vm, mw, s);
			s8_qd_scroll_rect(s, sr, dh, dv, pat, mw->fg_idx, mw->bg_idx);
			s8_unclip(s);
			s8_invalidate(mw->s8, sr);
			if (ur && vm_handle_deref(vm, ur))
				vm_wr_rect(vm, vm_handle_deref(vm, ur) + 2, t, l, b, r);
		}
		break;
	}
	case 0xA870: /* _LocalToGlobal(ptPtr.L) */ {
		uint32_t pa = vm_pop32(vm);
		MacWin *mw = cur_win(vm);

		if (pa && mw && mw->s8) {
			int16_t v = (int16_t)vm_rd16(vm, pa) + (int16_t)mw->s8->y;
			int16_t h = (int16_t)vm_rd16(vm, pa + 2) + (int16_t)mw->s8->x;

			vm_wr16(vm, pa, (uint16_t)v);
			vm_wr16(vm, pa + 2, (uint16_t)h);
		}
		break;
	}
	case 0xA871: /* _GlobalToLocal(ptPtr.L) */ {
		uint32_t pa = vm_pop32(vm);
		MacWin *mw = cur_win(vm);

		if (pa && mw && mw->s8) {
			int16_t v = (int16_t)vm_rd16(vm, pa) - (int16_t)mw->s8->y;
			int16_t h = (int16_t)vm_rd16(vm, pa + 2) - (int16_t)mw->s8->x;

			vm_wr16(vm, pa, (uint16_t)v);
			vm_wr16(vm, pa + 2, (uint16_t)h);
		}
		break;
	}
	case 0xA861: /* _Random() -> int16 */
		vm->rand_seed = vm->rand_seed * 16807u + 1u;
		ret16(vm, (uint16_t)((vm->rand_seed >> 16) & 0xFFFFu));
		break;

	/* ---- Window Manager ---- */
	case 0xA913: /* _NewWindow */
	case 0xAA45: /* _NewCWindow */ {
		uint32_t refcon = vm_pop32(vm);
		int go_away = vm_pop16(vm) != 0;
		uint32_t behind = vm_pop32(vm);
		int16_t proc = (int16_t)vm_pop16(vm);
		int vis = vm_pop16(vm) != 0;
		uint32_t title_p = vm_pop32(vm);
		uint32_t bounds_p = vm_pop32(vm);
		uint32_t storage = vm_pop32(vm);
		int16_t t, l, b, r;
		char title[S8_TITLE_MAX];

		(void)behind;
		vm_rd_rect(vm, bounds_p, &t, &l, &b, &r);
		vm_read_pstr(vm, title_p, title, sizeof(title));
		ret32(vm, create_window(vm, storage, t, l, b, r, title, vis,
					proc, go_away, refcon));
		break;
	}
	case 0xA9BD: /* _GetNewWindow(id.W, storage.L, behind.L) -> WindowPtr */
	case 0xAA46: /* _GetNewCWindow */ {
		uint32_t behind = vm_pop32(vm);
		uint32_t storage = vm_pop32(vm);
		int16_t wid = (int16_t)vm_pop16(vm);
		uint32_t rh = vm_get_resource(vm, s8_fourcc('W', 'I', 'N', 'D'),
					      wid, 0);
		uint32_t w = 0;

		(void)behind;
		if (rh) {
			uint32_t rp = vm_handle_deref(vm, rh);
			int32_t sz = vm_handle_size(vm, rh);

			if (rp && sz >= 19) {
				int16_t t, l, b, r, proc;
				int vis, go_away;
				uint32_t ref;
				char title[S8_TITLE_MAX];

				vm_rd_rect(vm, rp, &t, &l, &b, &r);
				proc = (int16_t)vm_rd16(vm, rp + 8);
				vis = vm_rd16(vm, rp + 10) != 0;
				go_away = vm_rd16(vm, rp + 12) != 0;
				ref = vm_rd32(vm, rp + 14);
				vm_read_pstr(vm, rp + 18, title, sizeof(title));
				w = create_window(vm, storage, t, l, b, r, title,
						  vis, proc, go_away, ref);
			}
			vm_release_resource(vm, rh);
		}
		ret32(vm, w);
		break;
	}
	case 0xA914: /* _DisposWindow(w.L) */
		destroy_window(vm, vm_pop32(vm), 1);
		break;
	case 0xA92D: /* _CloseWindow(w.L) */
		destroy_window(vm, vm_pop32(vm), 0);
		break;
	case 0xA915: /* _ShowWindow(w.L) */ {
		MacWin *mw = win_by_addr(vm, vm_pop32(vm));

		if (mw) {
			mw->visible = 1;
			vm_wr8(vm, mw->guest_addr + WR_VISIBLE, 1);
			if (mw->s8)
				s8_window_show(mw->s8, 1);
		}
		break;
	}
	case 0xA916: /* _HideWindow(w.L) */ {
		MacWin *mw = win_by_addr(vm, vm_pop32(vm));

		if (mw) {
			mw->visible = 0;
			vm_wr8(vm, mw->guest_addr + WR_VISIBLE, 0);
			if (mw->s8)
				s8_window_show(mw->s8, 0);
		}
		break;
	}
	case 0xA91F: /* _SelectWindow(w.L) */
	case 0xA920: /* _BringToFront(w.L) */ {
		MacWin *mw = win_by_addr(vm, vm_pop32(vm));

		if (mw) {
			vm->front_win = mw->guest_addr;
			if (mw->s8)
				s8_window_front(mw->s8);
		}
		break;
	}
	case 0xA921: /* _SendBehind(w.L, behind.L) */
		(void)vm_pop32(vm);
		(void)vm_pop32(vm);
		break;
	case 0xA924: /* _FrontWindow() -> WindowPtr */
		ret32(vm, vm->front_win);
		break;
	case 0xA91A: /* _SetWTitle(w.L, title.L) */ {
		uint32_t tp = vm_pop32(vm);
		MacWin *mw = win_by_addr(vm, vm_pop32(vm));

		if (mw) {
			vm_read_pstr(vm, tp, mw->title, sizeof(mw->title));
			if (mw->s8)
				s8_window_title(mw->s8, mw->title);
		}
		break;
	}
	case 0xA919: /* _GetWTitle(w.L, title.L) */ {
		uint32_t tp = vm_pop32(vm);
		MacWin *mw = win_by_addr(vm, vm_pop32(vm));

		vm_write_pstr(vm, tp, mw ? mw->title : "");
		break;
	}
	case 0xA91B: /* _MoveWindow(w.L, h.W, v.W, front.B) */ {
		int front = vm_pop16(vm) != 0;
		int16_t v = (int16_t)vm_pop16(vm);
		int16_t h = (int16_t)vm_pop16(vm);
		MacWin *mw = win_by_addr(vm, vm_pop32(vm));

		if (mw) {
			set_win_portbits_bounds(vm, mw->guest_addr, h, v);
			if (mw->s8) {
				s8_window_move(mw->s8, h, v);
				if (front) {
					vm->front_win = mw->guest_addr;
					s8_window_front(mw->s8);
				}
			}
		}
		break;
	}
	case 0xA91D: /* _SizeWindow(w.L, w.W, h.W, fUpdate.B) */ {
		int upd = vm_pop16(vm) != 0;
		int16_t h = (int16_t)vm_pop16(vm);
		int16_t w = (int16_t)vm_pop16(vm);
		MacWin *mw = win_by_addr(vm, vm_pop32(vm));

		if (mw) {
			vm_wr_rect(vm, mw->guest_addr + GP_PORTRECT, 0, 0, h, w);
			if (mw->s8) {
				s8_window_resize(mw->s8, w, h);
				s8_fill(&mw->s8->surface, s8_rect(0, 0, w, h), S8_WHITE);
			}
			if (upd)
				mw->needs_update = 1;
		}
		break;
	}
	case 0xA922: /* _BeginUpdate(w.L) */ {
		MacWin *mw = win_by_addr(vm, vm_pop32(vm));

		if (mw)
			mw->needs_update = 0;
		break;
	}
	case 0xA923: /* _EndUpdate(w.L) */ {
		MacWin *mw = win_by_addr(vm, vm_pop32(vm));

		if (mw && mw->s8) {
			s8_invalidate_all(mw->s8);
			s8_update();
		}
		break;
	}
	case 0xA928: /* _InvalRect(r.L) */
	case 0xA927: /* _InvalRgn(rgn.L) */ {
		MacWin *mw = cur_win(vm);

		(void)vm_pop32(vm);
		if (mw)
			mw->needs_update = 1;
		break;
	}
	case 0xA92A: /* _ValidRect(r.L) */
	case 0xA929: /* _ValidRgn(rgn.L) */
		(void)vm_pop32(vm);
		break;
	case 0xA92C: /* _FindWindow(pt.L, whichWinPtr.L) -> int16 */ {
		uint32_t out_p = vm_pop32(vm);
		uint32_t pt = vm_pop32(vm);
		int16_t pv = (int16_t)(pt >> 16), ph = (int16_t)(pt & 0xFFFFu);
		int i;

		if (out_p)
			vm_wr32(vm, out_p, 0);
		if (vm->pending_part) {
			int part = vm->pending_part;

			if (out_p)
				vm_wr32(vm, out_p, vm->pending_win);
			vm->pending_part = 0;
			ret16(vm, (uint16_t)part);
			break;
		}
		if (pv < S8_MENUBAR_H) {
			ret16(vm, 1);		/* inMenuBar */
			break;
		}
		for (i = 0; i < MAC_MAX_WINDOWS; i++) {
			MacWin *mw = &vm->wins[i];

			if (!mw->used || !mw->visible || !mw->s8)
				continue;
			if (ph >= mw->s8->x && ph < mw->s8->x + mw->s8->w &&
			    pv >= mw->s8->y && pv < mw->s8->y + mw->s8->h) {
				if (out_p)
					vm_wr32(vm, out_p, mw->guest_addr);
				ret16(vm, 3);	/* inContent */
				goto find_done;
			}
		}
		ret16(vm, 0);			/* inDesk */
	find_done:
		break;
	}
	case 0xA925: /* _DragWindow(w.L, pt.L, bounds.L) */
		(void)vm_pop32(vm);
		(void)vm_pop32(vm);
		(void)vm_pop32(vm);
		break;
	case 0xA92B: /* _GrowWindow(w.L, pt.L, bBox.L) -> int32 */
		(void)vm_pop32(vm);
		(void)vm_pop32(vm);
		(void)vm_pop32(vm);
		ret32(vm, 0);
		break;
	case 0xA91E: /* _TrackGoAway(w.L, pt.L) -> Bool */
		(void)vm_pop32(vm);
		(void)vm_pop32(vm);
		ret_bool(vm, 1);
		break;
	case 0xA83B: /* _TrackBox(w.L, pt.L, part.W) -> Bool */
		(void)vm_pop16(vm);
		(void)vm_pop32(vm);
		(void)vm_pop32(vm);
		ret_bool(vm, 1);
		break;
	case 0xA83A: /* _ZoomWindow(w.L, part.W, front.B) */
		(void)vm_pop16(vm);
		(void)vm_pop16(vm);
		(void)vm_pop32(vm);
		break;
	case 0xA918: /* _SetWRefCon(w.L, data.L) */ {
		uint32_t d = vm_pop32(vm);
		uint32_t w = vm_pop32(vm);

		if (w)
			vm_wr32(vm, w + WR_REFCON, d);
		break;
	}
	case 0xA917: /* _GetWRefCon(w.L) -> int32 */ {
		uint32_t w = vm_pop32(vm);

		ret32(vm, w ? vm_rd32(vm, w + WR_REFCON) : 0);
		break;
	}
	case 0xA904: /* _DrawGrowIcon(w.L) */
		(void)vm_pop32(vm);
		break;
	case 0xA91C: /* _HiliteWindow(w.L, fHilite.B) */
		(void)vm_pop16(vm);
		(void)vm_pop32(vm);
		break;

	/* ---- Event Manager ---- */
	case 0xA860: /* _WaitNextEvent(mask.W, ev.L, sleep.L, rgn.L) -> Bool */
	case 0xA970: /* _GetNextEvent(mask.W, ev.L) -> Bool */ {
		uint32_t sleep = 2, ev_p;
		uint16_t mask;
		MacEvent me;
		int i;

		if (trap == 0xA860) {
			(void)vm_pop32(vm);	/* mouseRgn */
			sleep = vm_pop32(vm);
		}
		ev_p = vm_pop32(vm);
		mask = vm_pop16(vm);
		memset(&me, 0, sizeof(me));
		me.when = vm_ticks_fast(vm);
		me.h = vm->mouse_gx;
		me.v = vm->mouse_gy;
		me.modifiers = vm->cur_mods;

		if (vm->ev_head != vm->ev_tail) {
			me = vm->evq[vm->ev_head];
			vm->ev_head = (vm->ev_head + 1) % MAC_EVQ_SIZE;
			write_guest_event(vm, ev_p, &me);
			ret_bool(vm, (mask & (1u << me.what)) != 0);
			break;
		}
		if (mask & (1u << 6)) {		/* updateMask */
			for (i = 0; i < MAC_MAX_WINDOWS; i++) {
				if (vm->wins[i].used && vm->wins[i].visible &&
				    vm->wins[i].needs_update) {
					me.what = 6;	/* updateEvt */
					me.message = vm->wins[i].guest_addr;
					write_guest_event(vm, ev_p, &me);
					ret_bool(vm, 1);
					goto wne_done;
				}
			}
		}
		vm_run_vbls_at(vm, me.when);
		{
			int wait_ms = sleep > 60 ? 500 : (int)(sleep * 16);

			if (wait_ms > 5 && has_active_vbl(vm))
				wait_ms = 5;
			vm_pump_events(vm, wait_ms);
		}
		if (vm->ev_head != vm->ev_tail) {
			me = vm->evq[vm->ev_head];
			vm->ev_head = (vm->ev_head + 1) % MAC_EVQ_SIZE;
			write_guest_event(vm, ev_p, &me);
			ret_bool(vm, (mask & (1u << me.what)) != 0);
			break;
		}
		write_guest_event(vm, ev_p, &me);
		ret_bool(vm, 0);
	wne_done:
		break;
	}
	case 0xA971: /* _EventAvail(mask.W, ev.L) -> Bool */ {
		uint32_t ev_p = vm_pop32(vm);
		uint16_t mask = vm_pop16(vm);
		MacEvent me = { 0 };

		if (vm->ev_head != vm->ev_tail) {
			me = vm->evq[vm->ev_head];
			write_guest_event(vm, ev_p, &me);
			ret_bool(vm, (mask & (1u << me.what)) != 0);
		} else {
			write_guest_event(vm, ev_p, &me);
			ret_bool(vm, 0);
		}
		break;
	}
	case 0xA972: /* _GetMouse(ptPtr.L) */ {
		uint32_t pa = vm_pop32(vm);
		MacWin *mw = cur_win(vm);
		int16_t lx = vm->mouse_gx, ly = vm->mouse_gy;

		if (mw && mw->s8) {
			lx = (int16_t)(lx - mw->s8->x);
			ly = (int16_t)(ly - mw->s8->y);
		}
		vm_wr16(vm, pa, (uint16_t)ly);
		vm_wr16(vm, pa + 2, (uint16_t)lx);
		break;
	}
	case 0xA974: /* _Button() -> Bool */
		ret_bool(vm, vm->mouse_down);
		break;
	case 0xA973: /* _StillDown() -> Bool */
	case 0xA977: /* _WaitMouseUp() -> Bool */
		vm_pump_events(vm, 16);
		ret_bool(vm, vm->mouse_down);
		break;
	case 0xA975: /* _TickCount() -> uint32 */ {
		uint32_t now = vm_ticks_fast(vm);

		if (now != vm->last_vbl_tick) {
			vm_run_vbls_at(vm, now);
			if (!vm->headless)
				vm_pump_events(vm, 0);
		}
		ret32(vm, now);
		break;
	}
	case 0xA976: /* _GetKeys(keyMap.L) */ {
		uint32_t kp = vm_pop32(vm);

		vm_write_bytes(vm, kp, vm->key_map, 16);
		break;
	}
	case 0xA9C8: /* _SysBeep(dur.W) */
		(void)vm_pop16(vm);
		if (!vm->headless)
			s8_beep();
		break;
	case 0xA9B3: /* _SystemClick(ev.L, w.L) */
		(void)vm_pop32(vm);
		(void)vm_pop32(vm);
		break;

	/* ---- Menu Manager ---- */
	case 0xA931: /* _NewMenu(id.W, title.L) -> MenuHandle */ {
		uint32_t tp = vm_pop32(vm);
		int16_t mid = (int16_t)vm_pop16(vm);
		char title[64];

		vm_read_pstr(vm, tp, title, sizeof(title));
		ret32(vm, alloc_menu(vm, mid, title));
		break;
	}
	case 0xA9BF: /* _GetMenu(resID.W) -> MenuHandle */
		ret32(vm, load_menu_res(vm, (int16_t)vm_pop16(vm)));
		break;
	case 0xA932: /* _DisposeMenu(mh.L) */ {
		MacMenu *m = menu_by_handle(vm, vm_pop32(vm));

		if (m) {
			vm_free_handle(vm, m->handle);
			free(m->items);
			m->items = 0;
			m->count = 0;
			m->used = 0;
		}
		break;
	}
	case 0xA933: /* _AppendMenu(mh.L, str.L) */ {
		uint32_t sp = vm_pop32(vm);
		MacMenu *m = menu_by_handle(vm, vm_pop32(vm));
		char s[256];

		vm_read_pstr(vm, sp, s, sizeof(s));
		append_menu_str(m, s);
		break;
	}
	case 0xA826: /* _InsMenuItem(mh.L, str.L, after.W) */ {
		(void)vm_pop16(vm);
		uint32_t sp = vm_pop32(vm);
		MacMenu *m = menu_by_handle(vm, vm_pop32(vm));
		char s[256];

		vm_read_pstr(vm, sp, s, sizeof(s));
		append_menu_str(m, s);
		break;
	}
	case 0xA952: /* _DelMenuItem(mh.L, item.W) */ {
		int16_t item = (int16_t)vm_pop16(vm);
		MacMenu *m = menu_by_handle(vm, vm_pop32(vm));

		if (m && item >= 1 && item <= m->count) {
			memmove(&m->items[item - 1], &m->items[item],
				(size_t)(m->count - item) * sizeof(MacMenuItem));
			m->count--;
		}
		break;
	}
	case 0xA935: /* _InsertMenu(mh.L, beforeID.W) */ {
		int16_t bid = (int16_t)vm_pop16(vm);
		uint32_t mh = vm_pop32(vm);

		insert_menu_bar(vm, mh, bid);
		break;
	}
	case 0xA936: /* _DeleteMenu(id.W) */ {
		int16_t mid = (int16_t)vm_pop16(vm);
		int i;

		for (i = 0; i < vm->mbar_count; i++) {
			if (vm->menus[vm->mbar[i]].id == mid) {
				memmove(&vm->mbar[i], &vm->mbar[i + 1],
					(size_t)(vm->mbar_count - i - 1) * sizeof(int));
				vm->mbar_count--;
				break;
			}
		}
		break;
	}
	case 0xA934: /* _ClearMenuBar */
		vm->mbar_count = 0;
		break;
	case 0xA9C0: /* _GetNewMBar(id.W) -> Handle */ {
		int16_t id = (int16_t)vm_pop16(vm);
		uint32_t rh = vm_get_resource(vm, s8_fourcc('M', 'B', 'A', 'R'),
					      id, 0);
		if (rh) {
			uint32_t rp = vm_handle_deref(vm, rh);
			int32_t sz = vm_handle_size(vm, rh);

			if (rp && sz >= 2) {
				int16_t cnt = (int16_t)vm_rd16(vm, rp), i;

				vm->mbar_count = 0;
				for (i = 0; i < cnt && 2 + (i + 1) * 2 <= sz; i++) {
					uint32_t mh = load_menu_res(
						vm, (int16_t)vm_rd16(vm, rp + 2 + (uint32_t)i * 2));
					if (mh)
						insert_menu_bar(vm, mh, 0);
				}
			}
		}
		ret32(vm, rh);
		break;
	}
	case 0xA93C: /* _SetMenuBar(h.L) */
		(void)vm_pop32(vm);
		break;
	case 0xA93B: /* _GetMenuBar() -> Handle */
		ret32(vm, vm_alloc_handle(vm, 4, 1));
		break;
	case 0xA937: /* _DrawMenuBar */
		sync_s8_menus(vm);
		break;
	case 0xA93D: /* _MenuSelect(pt.L) -> int32 */ {
		uint32_t pick = vm->pending_menu;

		(void)vm_pop32(vm);
		vm->pending_menu = 0;
		ret32(vm, pick);
		break;
	}
	case 0xA93E: /* _MenuKey(ch.W) -> int32 */ {
		int up = toupper(vm_pop16(vm) & 0xFF);
		uint32_t res = 0;
		int i, j;

		for (i = 0; i < vm->mbar_count && !res; i++) {
			MacMenu *m = &vm->menus[vm->mbar[i]];

			for (j = 0; j < m->count; j++) {
				if (!m->items[j].disabled &&
				    toupper(m->items[j].shortcut) == up) {
					res = ((uint32_t)(uint16_t)m->id << 16) |
					      (uint32_t)(j + 1);
					break;
				}
			}
		}
		ret32(vm, res);
		break;
	}
	case 0xA938: /* _HiliteMenu(id.W) */
		(void)vm_pop16(vm);
		break;
	case 0xA939: /* _EnableItem(mh.L, item.W) */
	case 0xA93A: /* _DisableItem(mh.L, item.W) */ {
		int16_t item = (int16_t)vm_pop16(vm);
		MacMenu *m = menu_by_handle(vm, vm_pop32(vm));

		if (m && item >= 1 && item <= m->count) {
			m->items[item - 1].disabled = (trap == 0xA93A);
			sync_s8_menus(vm);
		}
		break;
	}
	case 0xA945: /* _CheckItem(mh.L, item.W, checked.B) */ {
		int chk = vm_pop16(vm) != 0;
		int16_t item = (int16_t)vm_pop16(vm);
		MacMenu *m = menu_by_handle(vm, vm_pop32(vm));

		if (m && item >= 1 && item <= m->count) {
			m->items[item - 1].mark = chk ? 0x12 : 0;
			sync_s8_menus(vm);
		}
		break;
	}
	case 0xA944: /* _SetItemMark(mh.L, item.W, mark.W) */ {
		uint16_t mk = vm_pop16(vm);
		int16_t item = (int16_t)vm_pop16(vm);
		MacMenu *m = menu_by_handle(vm, vm_pop32(vm));

		if (m && item >= 1 && item <= m->count) {
			m->items[item - 1].mark = mk;
			sync_s8_menus(vm);
		}
		break;
	}
	case 0xA947: /* _SetItem(mh.L, item.W, str.L) */ {
		uint32_t sp = vm_pop32(vm);
		int16_t item = (int16_t)vm_pop16(vm);
		MacMenu *m = menu_by_handle(vm, vm_pop32(vm));

		if (m && item >= 1 && item <= m->count) {
			vm_read_pstr(vm, sp, m->items[item - 1].text,
				     sizeof(m->items[item - 1].text));
			sync_s8_menus(vm);
		}
		break;
	}
	case 0xA946: /* _GetItem(mh.L, item.W, str.L) */ {
		uint32_t sp = vm_pop32(vm);
		int16_t item = (int16_t)vm_pop16(vm);
		MacMenu *m = menu_by_handle(vm, vm_pop32(vm));

		vm_write_pstr(vm, sp, (m && item >= 1 && item <= m->count)
				      ? m->items[item - 1].text : "");
		break;
	}
	case 0xA950: /* _CountMItems(mh.L) -> int16 */ {
		MacMenu *m = menu_by_handle(vm, vm_pop32(vm));

		ret16(vm, m ? (uint16_t)m->count : 0);
		break;
	}
	case 0xA949: /* _GetMHandle(id.W) -> MenuHandle */ {
		MacMenu *m = menu_by_id(vm, (int16_t)vm_pop16(vm));

		ret32(vm, m ? m->handle : 0);
		break;
	}
	case 0xA94D: /* _AddResMenu(mh.L, type.L) */
		(void)vm_pop32(vm);
		(void)vm_pop32(vm);
		break;
	case 0xA951: /* _InsertResMenu(mh.L, type.L, after.W) */
		(void)vm_pop16(vm);
		(void)vm_pop32(vm);
		(void)vm_pop32(vm);
		break;
	case 0xA9B6: /* _OpenDeskAcc(name.L) -> int16 */
		(void)vm_pop32(vm);
		ret16(vm, 0);
		break;

	/* ---- Control Manager ---- */
	case 0xA954: /* _NewControl(w, bounds, title, vis, val, min, max, proc, ref) */ {
		uint32_t ref = vm_pop32(vm);
		int16_t proc = (int16_t)vm_pop16(vm);
		int16_t max = (int16_t)vm_pop16(vm);
		int16_t min = (int16_t)vm_pop16(vm);
		int16_t val = (int16_t)vm_pop16(vm);
		int vis = vm_pop16(vm) != 0;
		uint32_t tp = vm_pop32(vm);
		uint32_t bp = vm_pop32(vm);
		uint32_t wp = vm_norm_addr(vm, vm_pop32(vm));
		uint32_t ch = 0;
		int i;

		for (i = 0; i < MAC_MAX_CONTROLS; i++) {
			if (!vm->ctrls[i].used) {
				MacCtrl *ctrl = &vm->ctrls[i];

				ch = vm_alloc_handle(vm, 40, 1);
				if (!ch)
					break;
				memset(ctrl, 0, sizeof(*ctrl));
				ctrl->used = 1;
				ctrl->handle = ch;
				ctrl->win_addr = wp;
				vm_rd_rect(vm, bp, &ctrl->top, &ctrl->left,
					   &ctrl->bottom, &ctrl->right);
				ctrl->value = val;
				ctrl->min = min;
				ctrl->max = max;
				ctrl->proc_id = proc;
				ctrl->visible = vis;
				ctrl->refcon = ref;
				vm_read_pstr(vm, tp, ctrl->title, sizeof(ctrl->title));
				if (vis)
					draw_one_ctrl(vm, ctrl);
				break;
			}
		}
		ret32(vm, ch);
		break;
	}
	case 0xA955: /* _DisposeControl(ch.L) */ {
		MacCtrl *ctrl = ctrl_by_handle(vm, vm_pop32(vm));

		if (ctrl) {
			vm_free_handle(vm, ctrl->handle);
			ctrl->used = 0;
		}
		break;
	}
	case 0xA956: /* _KillControls(w.L) */ {
		uint32_t w = vm_norm_addr(vm, vm_pop32(vm));
		int i;

		for (i = 0; i < MAC_MAX_CONTROLS; i++) {
			if (vm->ctrls[i].used && vm->ctrls[i].win_addr == w) {
				vm_free_handle(vm, vm->ctrls[i].handle);
				vm->ctrls[i].used = 0;
			}
		}
		break;
	}
	case 0xA957: /* _ShowControl(ch.L) */ {
		MacCtrl *ctrl = ctrl_by_handle(vm, vm_pop32(vm));

		if (ctrl) {
			ctrl->visible = 1;
			draw_one_ctrl(vm, ctrl);
		}
		break;
	}
	case 0xA958: /* _HideControl(ch.L) */ {
		MacCtrl *ctrl = ctrl_by_handle(vm, vm_pop32(vm));

		if (ctrl)
			ctrl->visible = 0;
		break;
	}
	case 0xA959: /* _MoveControl(ch.L, h.W, v.W) */ {
		int16_t v = (int16_t)vm_pop16(vm);
		int16_t h = (int16_t)vm_pop16(vm);
		MacCtrl *ctrl = ctrl_by_handle(vm, vm_pop32(vm));

		if (ctrl) {
			int16_t w = (int16_t)(ctrl->right - ctrl->left);
			int16_t ht = (int16_t)(ctrl->bottom - ctrl->top);

			ctrl->left = h;
			ctrl->top = v;
			ctrl->right = (int16_t)(h + w);
			ctrl->bottom = (int16_t)(v + ht);
			draw_one_ctrl(vm, ctrl);
		}
		break;
	}
	case 0xA969: /* _DrawControls(w.L) */ {
		uint32_t w = vm_norm_addr(vm, vm_pop32(vm));
		int i;

		for (i = 0; i < MAC_MAX_CONTROLS; i++)
			if (vm->ctrls[i].used && vm->ctrls[i].win_addr == w)
				draw_one_ctrl(vm, &vm->ctrls[i]);
		break;
	}
	case 0xA96D: /* _Draw1Control(ch.L) */
		draw_one_ctrl(vm, ctrl_by_handle(vm, vm_pop32(vm)));
		break;
	case 0xA96C: /* _FindControl(pt.L, w.L, chPtr.L) -> int16 */ {
		uint32_t out = vm_pop32(vm);
		uint32_t w = vm_norm_addr(vm, vm_pop32(vm));
		uint32_t pt = vm_pop32(vm);
		int16_t pv = (int16_t)(pt >> 16), ph = (int16_t)(pt & 0xFFFFu);
		int i;

		if (out)
			vm_wr32(vm, out, 0);
		for (i = 0; i < MAC_MAX_CONTROLS; i++) {
			MacCtrl *ctrl = &vm->ctrls[i];

			if (!ctrl->used || !ctrl->visible || ctrl->hilite == 255 ||
			    ctrl->win_addr != w)
				continue;
			if (ph >= ctrl->left && ph < ctrl->right &&
			    pv >= ctrl->top && pv < ctrl->bottom) {
				if (out)
					vm_wr32(vm, out, ctrl->handle);
				ret16(vm, ctrl->proc_id == 0 ? 10 : 11);
				goto fctl_done;
			}
		}
		ret16(vm, 0);
	fctl_done:
		break;
	}
	case 0xA968: /* _TrackControl(ch.L, pt.L, action.L) -> int16 */ {
		(void)vm_pop32(vm);
		uint32_t pt = vm_pop32(vm);
		MacCtrl *ctrl = ctrl_by_handle(vm, vm_pop32(vm));
		int16_t pv = (int16_t)(pt >> 16), ph = (int16_t)(pt & 0xFFFFu);

		if (ctrl && ctrl->hilite != 255 &&
		    ph >= ctrl->left && ph < ctrl->right &&
		    pv >= ctrl->top && pv < ctrl->bottom)
			ret16(vm, ctrl->proc_id == 0 ? 10 : 11);
		else
			ret16(vm, 0);
		break;
	}
	case 0xA95D: /* _HiliteControl(ch.L, h.W) */ {
		int16_t h = (int16_t)vm_pop16(vm);
		MacCtrl *ctrl = ctrl_by_handle(vm, vm_pop32(vm));

		if (ctrl) {
			ctrl->hilite = h;
			draw_one_ctrl(vm, ctrl);
		}
		break;
	}
	case 0xA963: /* _SetCtlValue(ch.L, val.W) */ {
		int16_t v = (int16_t)vm_pop16(vm);
		MacCtrl *ctrl = ctrl_by_handle(vm, vm_pop32(vm));

		if (ctrl) {
			ctrl->value = v;
			draw_one_ctrl(vm, ctrl);
		}
		break;
	}
	case 0xA960: /* _GetCtlValue(ch.L) -> int16 */ {
		MacCtrl *ctrl = ctrl_by_handle(vm, vm_pop32(vm));

		ret16(vm, ctrl ? (uint16_t)ctrl->value : 0);
		break;
	}
	case 0xA95F: /* _SetCTitle(ch.L, title.L) */ {
		uint32_t tp = vm_pop32(vm);
		MacCtrl *ctrl = ctrl_by_handle(vm, vm_pop32(vm));

		if (ctrl) {
			vm_read_pstr(vm, tp, ctrl->title, sizeof(ctrl->title));
			draw_one_ctrl(vm, ctrl);
		}
		break;
	}
	case 0xA95E: /* _GetCTitle(ch.L, title.L) */ {
		uint32_t tp = vm_pop32(vm);
		MacCtrl *ctrl = ctrl_by_handle(vm, vm_pop32(vm));

		vm_write_pstr(vm, tp, ctrl ? ctrl->title : "");
		break;
	}
	case 0xA95B: /* _SetCRefCon(ch.L, data.L) */ {
		uint32_t d = vm_pop32(vm);
		MacCtrl *ctrl = ctrl_by_handle(vm, vm_pop32(vm));

		if (ctrl)
			ctrl->refcon = d;
		break;
	}
	case 0xA95A: /* _GetCRefCon(ch.L) -> int32 */ {
		MacCtrl *ctrl = ctrl_by_handle(vm, vm_pop32(vm));

		ret32(vm, ctrl ? ctrl->refcon : 0);
		break;
	}

	/* ---- Dialog Manager ---- */
	case 0xA979: /* _CouldDialog(id.W) */
	case 0xA97A: /* _FreeDialog(id.W) */
		(void)vm_pop16(vm);
		break;
	case 0xA98C: /* _ErrorSound(proc.L) */
		(void)vm_pop32(vm);
		break;
	case 0xA97C: /* _GetNewDialog(id.W, storage.L, behind.L) -> DialogPtr */ {
		uint32_t behind = vm_pop32(vm);
		uint32_t storage = vm_pop32(vm);
		int16_t did = (int16_t)vm_pop16(vm);

		ret32(vm, create_dialog_from_res(vm, did, storage, behind));
		break;
	}
	case 0xA981: /* _DrawDialog(dlg.L) */
		draw_dialog(vm, dlg_by_addr(vm, vm_pop32(vm)));
		break;
	case 0xA982: /* _CloseDialog(dlg.L) */
		destroy_window(vm, vm_pop32(vm), 0);
		break;
	case 0xA983: /* _DisposDialog(dlg.L) */
		destroy_window(vm, vm_pop32(vm), 1);
		break;
	case 0xA97E: /* _SelIText(dlg.L, itemNo.W, strtSel.W, endSel.W) */ {
		(void)vm_pop16(vm);
		(void)vm_pop16(vm);
		int16_t item_no = (int16_t)vm_pop16(vm);
		MacDialog *dlg = dlg_by_addr(vm, vm_pop32(vm));

		if (dlg && item_no >= 1 && item_no <= dlg->item_count)
			dlg->edit_item = item_no;
		break;
	}
	case 0xA98D: /* _GetDItem(dlg.L, item.W, typeP.L, hdlP.L, boxP.L) */ {
		uint32_t box_p = vm_pop32(vm);
		uint32_t hdl_p = vm_pop32(vm);
		uint32_t type_p = vm_pop32(vm);
		int16_t item_no = (int16_t)vm_pop16(vm);
		MacDialog *dlg = dlg_by_addr(vm, vm_pop32(vm));

		if (dlg && item_no >= 1 && item_no <= dlg->item_count) {
			MacDlgItem *it = &dlg->items[item_no - 1];

			if (type_p)
				vm_wr16(vm, type_p, it->kind);
			if (hdl_p)
				vm_wr32(vm, hdl_p, it->handle);
			if (box_p)
				vm_wr_rect(vm, box_p, it->top, it->left,
					   it->bottom, it->right);
		} else {
			if (type_p) vm_wr16(vm, type_p, 0);
			if (hdl_p) vm_wr32(vm, hdl_p, 0);
		}
		break;
	}
	case 0xA98E: /* _SetDItem(dlg.L, item.W, type.W, hdl.L, boxP.L) */ {
		uint32_t box_p = vm_pop32(vm);
		uint32_t hdl = vm_pop32(vm);
		uint16_t kind = vm_pop16(vm);
		int16_t item_no = (int16_t)vm_pop16(vm);
		MacDialog *dlg = dlg_by_addr(vm, vm_pop32(vm));

		if (dlg && item_no >= 1 && item_no <= dlg->item_count) {
			MacDlgItem *it = &dlg->items[item_no - 1];

			it->kind = (uint8_t)kind;
			it->handle = hdl;
			if (box_p)
				vm_rd_rect(vm, box_p, &it->top, &it->left,
					   &it->bottom, &it->right);
		}
		break;
	}
	case 0xA98F: /* _SetIText(hdl.L, str.L) */ {
		uint32_t sp = vm_pop32(vm);
		uint32_t hdl = vm_pop32(vm);
		char txt[128];
		MacDialog *dlg = 0;
		MacDlgItem *it = dlg_item_by_handle(vm, hdl, &dlg);

		vm_read_pstr(vm, sp, txt, sizeof(txt));
		if (it) {
			snprintf(it->text, sizeof(it->text), "%s", txt);
			if (dlg) {
				int idx = (int)(it - dlg->items);
				MacWin *mw = win_by_addr(vm, dlg->win_addr);

				if (mw && mw->visible && mw->s8) {
					if ((it->kind & 0x7Fu) == 8)
						s8_fill(&mw->s8->surface,
							s8_rect(it->left, it->top,
								it->right - it->left,
								it->bottom - it->top),
							S8_WHITE);
					draw_one_dlg_item(vm, dlg, idx);
				}
			}
		}
		if (hdl) {
			size_t len = strlen(txt);

			if (!vm_set_handle_size(vm, hdl, (uint32_t)len) && len)
				vm_write_bytes(vm, vm_handle_deref(vm, hdl),
					       txt, (uint32_t)len);
		}
		break;
	}
	case 0xA990: /* _GetIText(hdl.L, str.L) */ {
		uint32_t sp = vm_pop32(vm);
		uint32_t hdl = vm_pop32(vm);
		MacDlgItem *it = dlg_item_by_handle(vm, hdl, 0);

		if (it) {
			vm_write_pstr(vm, sp, it->text);
		} else if (hdl) {
			int32_t len = vm_handle_size(vm, hdl);
			char txt[128] = "";

			if (len > 0) {
				int cp = len < (int)sizeof(txt) - 1
					 ? (int)len : (int)sizeof(txt) - 1;
				vm_read_bytes(vm, vm_handle_deref(vm, hdl), txt,
					      (uint32_t)cp);
				txt[cp] = 0;
			}
			vm_write_pstr(vm, sp, txt);
		} else {
			vm_write_pstr(vm, sp, "");
		}
		break;
	}
	case 0xA991: /* _ModalDialog(filterProc.L, itemHitPtr.L) */ {
		uint32_t hit_p = vm_pop32(vm);
		uint32_t fp = vm_pop32(vm);

		run_modal_dialog(vm, fp, hit_p);
		break;
	}
	case 0xA98B: /* _ParamText(p0, p1, p2, p3) */ {
		uint32_t p3 = vm_pop32(vm);
		uint32_t p2 = vm_pop32(vm);
		uint32_t p1 = vm_pop32(vm);
		uint32_t p0 = vm_pop32(vm);

		vm_read_pstr(vm, p0, vm->param_text[0], sizeof(vm->param_text[0]));
		vm_read_pstr(vm, p1, vm->param_text[1], sizeof(vm->param_text[1]));
		vm_read_pstr(vm, p2, vm->param_text[2], sizeof(vm->param_text[2]));
		vm_read_pstr(vm, p3, vm->param_text[3], sizeof(vm->param_text[3]));
		break;
	}
	case 0xA985: /* _Alert */
	case 0xA986: /* _StopAlert */
	case 0xA987: /* _NoteAlert */
	case 0xA988: /* _CautionAlert */ {
		const char *icon = trap == 0xA986 ? "alert_stop" :
				   trap == 0xA988 ? "alert_caution" : "alert_note";
		(void)vm_pop32(vm);	/* filterProc */
		int16_t aid = (int16_t)vm_pop16(vm);

		ret16(vm, (uint16_t)run_guest_alert(vm, icon, aid));
		break;
	}

	/* ---- Resource Manager ---- */
	case 0xA994: /* _CurResFile() -> int16 */
		ret16(vm, (uint16_t)vm->cur_res_file);
		break;
	case 0xA998: /* _UseResFile(ref.W) */ {
		int16_t r = (int16_t)vm_pop16(vm);

		if (r >= 0 && r < MAC_MAX_RESFILES)
			vm->cur_res_file = r;
		break;
	}
	case 0xA997: /* _OpenResFile(name.L) -> int16 */ {
		char path[256];

		vm_read_pstr(vm, vm_pop32(vm), path, sizeof(path));
		ret16(vm, (uint16_t)vm_open_res_file(vm, path));
		break;
	}
	case 0xA99A: /* _CloseResFile(ref.W) */
		vm_close_res_file(vm, (int16_t)vm_pop16(vm));
		break;
	case 0xA9AF: /* _ResError() -> int16 */
		ret16(vm, (uint16_t)vm->res_err);
		break;
	case 0xA9A0: /* _GetResource(type.L, id.W) -> Handle */
	case 0xA81F: /* _Get1Resource(type.L, id.W) -> Handle */ {
		int16_t id = (int16_t)vm_pop16(vm);
		uint32_t type = vm_pop32(vm);

		ret32(vm, vm_get_resource(vm, type, id, trap == 0xA81F));
		break;
	}
	case 0xA9A1: /* _GetNamedResource(type.L, name.L) -> Handle */
	case 0xA820: /* _Get1NamedResource */ {
		char name[64];
		uint32_t np = vm_pop32(vm);
		uint32_t type = vm_pop32(vm);

		vm_read_pstr(vm, np, name, sizeof(name));
		ret32(vm, vm_get_named_resource(vm, type, name, trap == 0xA820));
		break;
	}
	case 0xA99C: /* _CountResources(type.L) -> int16 */
	case 0xA80D: /* _Count1Resources */
		ret16(vm, (uint16_t)vm_count_resources(vm, vm_pop32(vm),
						       trap == 0xA80D));
		break;
	case 0xA99D: /* _GetIndResource(type.L, idx.W) -> Handle */
	case 0xA80E: /* _Get1IndResource */ {
		int16_t idx = (int16_t)vm_pop16(vm);
		uint32_t type = vm_pop32(vm);

		ret32(vm, vm_get_ind_resource(vm, type, idx, trap == 0xA80E));
		break;
	}
	case 0xA9A3: /* _ReleaseResource(h.L) */
		vm_release_resource(vm, vm_pop32(vm));
		break;
	case 0xA999: /* _UpdateResFile(ref.W) */
		(void)vm_pop16(vm);
		vm->res_err = noErr;
		break;
	case 0xA99B: /* _SetResLoad(load.B) */
		vm->res_load = (vm_pop16(vm) >> 8) != 0;
		break;
	case 0xA9A2: /* _LoadResource(h.L) */
		vm_load_resource(vm, vm_pop32(vm));
		break;
	case 0xA992: /* _DetachResource(h.L) */
		vm_detach_resource(vm, vm_pop32(vm));
		break;
	case 0xA9AA: /* _ChangedResource(h.L) */
		(void)vm_pop32(vm);
		vm->res_err = noErr;
		break;
	case 0xA9AB: /* _AddResource(h.L, type.L, id.W, name.L) */ {
		uint32_t np = vm_pop32(vm);
		int16_t rid = (int16_t)vm_pop16(vm);
		uint32_t rtype = vm_pop32(vm);
		uint32_t h = vm_pop32(vm);
		char rname[64];

		vm_read_pstr(vm, np, rname, sizeof(rname));
		vm_add_resource(vm, h, rtype, rid, rname);
		break;
	}
	case 0xA9A5: /* _SizeRsrc(h.L) -> int32 */
		ret32(vm, (uint32_t)vm_handle_size(vm, vm_pop32(vm)));
		break;
	case 0xA9BA: /* _GetString(id.W) -> StringHandle */
		ret32(vm, vm_get_resource(vm, s8_fourcc('S', 'T', 'R', ' '),
					  (int16_t)vm_pop16(vm), 0));
		break;

	/* ---- Scrap Manager ---- */
	case 0xA9F9: /* _InfoScrap() -> PScrapStuff */
		ret32(vm, MAC_SCRATCH_BASE);
		break;
	case 0xA9FA: /* _UnlodeScrap */
	case 0xA9FB: /* _LodeScrap */
		ret32(vm, 0);
		break;
	case 0xA9FC: /* _ZeroScrap() -> int32 */
		if (!vm->headless)
			s8_scrap_set("", 0);
		ret32(vm, 0);
		break;
	case 0xA9FE: /* _PutScrap(len.L, type.L, src.L) -> int32 */ {
		uint32_t src = vm_pop32(vm);
		uint32_t type = vm_pop32(vm);
		int32_t len = (int32_t)vm_pop32(vm);

		if (!vm->headless && type == s8_fourcc('T', 'E', 'X', 'T') &&
		    src && len >= 0 && len < S8_SCRAP_MAX) {
			char *tmp = malloc((size_t)len + 1);

			if (tmp) {
				vm_read_bytes(vm, src, tmp, (uint32_t)len);
				s8_scrap_set(tmp, (int)len);
				free(tmp);
			}
		}
		ret32(vm, 0);
		break;
	}
	case 0xA9FD: /* _GetScrap(hDest.L, type.L, offPtr.L) -> int32 */ {
		uint32_t off_p = vm_pop32(vm);
		uint32_t type = vm_pop32(vm);
		uint32_t hdest = vm_pop32(vm);

		if (off_p)
			vm_wr32(vm, off_p, 0);
		if (!vm->headless && type == s8_fourcc('T', 'E', 'X', 'T')) {
			int len = 0;
			char *txt = s8_scrap_get(&len);

			if (txt) {
				if (hdest && !vm_set_handle_size(vm, hdest, (uint32_t)len))
					vm_write_bytes(vm, vm_handle_deref(vm, hdest),
						       txt, (uint32_t)len);
				free(txt);
				ret32(vm, (uint32_t)len);
				break;
			}
		}
		ret32(vm, (uint32_t)-102);
		break;
	}

	/* ---- Pack 7 (NumToString / StringToNum) & Toolbox Utils ---- */
	case 0xA9EE: /* _Pack7(selector.W) */ {
		int16_t sel = (int16_t)vm_pop16(vm);

		if (sel == 0) {		/* NumToString: D0=num, A0=strPtr */
			char buf[32];

			snprintf(buf, sizeof(buf), "%ld",
				 (long)(int32_t)vm->cpu.d[0]);
			vm_write_pstr(vm, vm->cpu.a[0], buf);
		} else if (sel == 1) {	/* StringToNum: A0=strPtr -> D0=num */
			char buf[64];

			vm_read_pstr(vm, vm->cpu.a[0], buf, sizeof(buf));
			vm->cpu.d[0] = (uint32_t)(int32_t)strtol(buf, 0, 10);
		}
		break;
	}
	case 0xA868: /* _FixMul(a.L, b.L) -> Fixed.L */ {
		int32_t b = (int32_t)vm_pop32(vm);
		int32_t a = (int32_t)vm_pop32(vm);

		ret32(vm, (uint32_t)(int32_t)(((int64_t)a * (int64_t)b) >> 16));
		break;
	}
	case 0xA84D: /* _FixDiv(x.L, y.L) -> Fixed.L */ {
		int32_t y = (int32_t)vm_pop32(vm);
		int32_t x = (int32_t)vm_pop32(vm);

		if (y == 0)
			ret32(vm, x >= 0 ? 0x7FFFFFFFu : 0x80000000u);
		else
			ret32(vm, (uint32_t)(int32_t)(((int64_t)x << 16) / y));
		break;
	}
	case 0xA86A: /* _HiWord(x.L) -> int16 */
		ret16(vm, (uint16_t)(vm_pop32(vm) >> 16));
		break;
	case 0xA86B: /* _LoWord(x.L) -> int16 */
		ret16(vm, (uint16_t)(vm_pop32(vm) & 0xFFFFu));
		break;
	case 0xA858: /* _BitAnd(v1.L, v2.L) -> int32 */ {
		uint32_t v2 = vm_pop32(vm), v1 = vm_pop32(vm);

		ret32(vm, v1 & v2);
		break;
	}
	case 0xA859: /* _BitXor(v1.L, v2.L) -> int32 */ {
		uint32_t v2 = vm_pop32(vm), v1 = vm_pop32(vm);

		ret32(vm, v1 ^ v2);
		break;
	}
	case 0xA85A: /* _BitNot(v.L) -> int32 */
		ret32(vm, ~vm_pop32(vm));
		break;
	case 0xA85B: /* _BitOr(v1.L, v2.L) -> int32 */ {
		uint32_t v2 = vm_pop32(vm), v1 = vm_pop32(vm);

		ret32(vm, v1 | v2);
		break;
	}
	case 0xA85C: /* _BitShift(v.L, count.W) -> int32 */ {
		int16_t cnt = (int16_t)vm_pop16(vm);
		uint32_t v = vm_pop32(vm);
		int s = cnt % 32;

		if (s > 0)
			v <<= s;
		else if (s < 0)
			v >>= (-s);
		ret32(vm, v);
		break;
	}
	case 0xA9FF: /* _Debugger */
		break;
	case 0xABFF: /* _DebugStr(pstr.L) */
		(void)vm_pop32(vm);
		break;
	case 0xA85D: /* _BitTst(ptr.L, bitNum.L) -> Bool */ {
		int32_t bit = (int32_t)vm_pop32(vm);
		uint32_t ptr = vm_pop32(vm);
		uint8_t byte = vm_rd8(vm, ptr + (uint32_t)(bit >> 3));

		ret_bool(vm, (byte >> (7 - (bit & 7))) & 1);
		break;
	}
	case 0xA85E: /* _BitSet(ptr.L, bitNum.L) */
	case 0xA85F: /* _BitClr(ptr.L, bitNum.L) */ {
		int32_t bit = (int32_t)vm_pop32(vm);
		uint32_t ptr = vm_pop32(vm);
		uint32_t addr = ptr + (uint32_t)(bit >> 3);
		uint8_t mask = (uint8_t)(1u << (7 - (bit & 7)));
		uint8_t byte = vm_rd8(vm, addr);

		vm_wr8(vm, addr, trap == 0xA85E ? (uint8_t)(byte | mask)
						: (uint8_t)(byte & ~mask));
		break;
	}
	case 0xA9E3: /* _PtrToHand: A0=src, D0=size -> A0=h, D0=err */ {
		uint32_t src = vm->cpu.a[0], len = vm->cpu.d[0];
		uint32_t h = vm_alloc_handle(vm, len, 0);

		if (h && len)
			vm_write_bytes(vm, vm_handle_deref(vm, h),
				       vm->ram + vm_norm_addr(vm, src), len);
		vm->cpu.a[0] = h;
		vm->cpu.d[0] = (uint32_t)(int32_t)vm->mem_err;
		break;
	}
	case 0xA9E1: /* _HandToHand: A0=h -> A0=copy, D0=err */ {
		uint32_t src_h = vm->cpu.a[0];
		int32_t len = vm_handle_size(vm, src_h);
		uint32_t h = len >= 0 ? vm_alloc_handle(vm, (uint32_t)len, 0) : 0;

		if (h && len > 0)
			vm_write_bytes(vm, vm_handle_deref(vm, h),
				       vm->ram + vm_handle_deref(vm, src_h),
				       (uint32_t)len);
		vm->cpu.a[0] = h;
		vm->cpu.d[0] = (uint32_t)(int32_t)vm->mem_err;
		break;
	}

	/* ---- TextEdit ---- */
	case 0xA9D2: /* _TENew(destR.L, viewR.L) -> TEHandle */ {
		uint32_t vr = vm_pop32(vm);
		uint32_t dr = vm_pop32(vm);
		uint32_t th = 0;
		int i;

		for (i = 0; i < MAC_MAX_TES; i++) {
			if (!vm->tes[i].used) {
				MacTE *te = &vm->tes[i];

				th = vm_alloc_handle(vm, 104, 1);
				if (!th)
					break;
				memset(te, 0, sizeof(*te));
				te->used = 1;
				te->handle = th;
				te->port_addr = vm->cur_port;
				te->text_handle = vm_alloc_handle(vm, 0, 1);
				vm_rd_rect(vm, dr, &te->dest_t, &te->dest_l,
					   &te->dest_b, &te->dest_r);
				vm_rd_rect(vm, vr, &te->view_t, &te->view_l,
					   &te->view_b, &te->view_r);
				break;
			}
		}
		ret32(vm, th);
		break;
	}
	case 0xA9CD: /* _TEDispose(hTE.L) */ {
		uint32_t th = vm_norm_addr(vm, vm_pop32(vm));
		int i;

		for (i = 0; i < MAC_MAX_TES; i++) {
			if (vm->tes[i].used && vm->tes[i].handle == th) {
				vm_free_handle(vm, vm->tes[i].text_handle);
				vm_free_handle(vm, vm->tes[i].handle);
				vm->tes[i].used = 0;
				break;
			}
		}
		break;
	}
	case 0xA9CF: /* _TESetText(text.L, len.L, hTE.L) */ {
		uint32_t th = vm_norm_addr(vm, vm_pop32(vm));
		int32_t len = (int32_t)vm_pop32(vm);
		uint32_t tp = vm_norm_addr(vm, vm_pop32(vm));
		int i;

		for (i = 0; i < MAC_MAX_TES; i++) {
			if (vm->tes[i].used && vm->tes[i].handle == th &&
			    len >= 0) {
				if (!vm_set_handle_size(vm, vm->tes[i].text_handle, (uint32_t)len) &&
				    len > 0 && tp + (uint32_t)len <= vm->ram_size)
					vm_write_bytes(vm,
						       vm_handle_deref(vm, vm->tes[i].text_handle),
						       vm->ram + tp, (uint32_t)len);
				vm->tes[i].sel_start = vm->tes[i].sel_end = len;
				break;
			}
		}
		break;
	}
	case 0xA9CB: /* _TEGetText(hTE.L) -> CharsHandle */ {
		uint32_t th = vm_norm_addr(vm, vm_pop32(vm));
		uint32_t out = 0;
		int i;

		for (i = 0; i < MAC_MAX_TES; i++)
			if (vm->tes[i].used && vm->tes[i].handle == th)
				out = vm->tes[i].text_handle;
		ret32(vm, out);
		break;
	}
	case 0xA9DC: /* _TEKey(ch.W, hTE.L) */ {
		uint32_t th = vm_norm_addr(vm, vm_pop32(vm));
		char ch = (char)(vm_pop16(vm) & 0xFFu);
		int i;

		for (i = 0; i < MAC_MAX_TES; i++) {
			if (vm->tes[i].used && vm->tes[i].handle == th) {
				MacTE *te = &vm->tes[i];
				int32_t len = vm_handle_size(vm, te->text_handle);

				if (ch == 8 && len > 0) {
					vm_set_handle_size(vm, te->text_handle, (uint32_t)(len - 1));
				} else if ((ch >= 32 || ch == '\r') && len >= 0) {
					if (!vm_set_handle_size(vm, te->text_handle, (uint32_t)(len + 1)))
						vm_wr8(vm, vm_handle_deref(vm, te->text_handle) + (uint32_t)len,
						       (uint8_t)ch);
				}
				break;
			}
		}
		break;
	}
	case 0xA9D3: /* _TEUpdate(rUpdate.L, hTE.L) */ {
		uint32_t th = vm_norm_addr(vm, vm_pop32(vm));
		int i;

		(void)vm_pop32(vm);
		for (i = 0; i < MAC_MAX_TES; i++) {
			if (vm->tes[i].used && vm->tes[i].handle == th) {
				MacTE *te = &vm->tes[i];
				MacWin *mw = win_by_addr(vm, te->port_addr);
				int32_t len = vm_handle_size(vm, te->text_handle);

				if (mw && mw->s8) {
					S8Rect vr = s8_rect(te->view_l, te->view_t,
							    te->view_r - te->view_l,
							    te->view_b - te->view_t);
					uint32_t saved = vm->cur_port;

					s8_fill(&mw->s8->surface, vr, S8_WHITE);
					vm->cur_port = te->port_addr;
					if (len > 0) {
						char *buf = malloc((size_t)len + 1);

						if (buf) {
							char *p = buf, *line;
							int y = te->dest_t + 12;

							vm_read_bytes(vm, vm_handle_deref(vm, te->text_handle),
								      buf, (uint32_t)len);
							buf[len] = 0;
							while ((line = strsep(&p, "\r\n"))) {
								vm_wr16(vm, vm->cur_port + GP_PNLOC, (uint16_t)y);
								vm_wr16(vm, vm->cur_port + GP_PNLOC + 2, (uint16_t)(te->dest_l + 2));
								draw_qd_text(vm, line, (int)strlen(line));
								y += 14;
							}
							free(buf);
						}
					}
					vm->cur_port = saved;
					s8_invalidate(mw->s8, vr);
				}
				break;
			}
		}
		break;
	}
	case 0xA9DA: /* _TEIdle(hTE.L) */
	case 0xA9D8: /* _TEActivate(hTE.L) */
	case 0xA9D9: /* _TEDeactivate(hTE.L) */
	case 0xA9D0: /* _TECalText(hTE.L) */
		(void)vm_pop32(vm);
		break;
	case 0xA9D4: /* _TEClick(pt.L, extend.B, hTE.L) */
		(void)vm_pop32(vm);
		(void)vm_pop16(vm);
		(void)vm_pop32(vm);
		break;

	/* ---- Time ---- */
	case 0xA9C6: /* _Secs2Date: D0=secs, A0=DateTimeRec* */ {
		time_t ut = (time_t)((int64_t)vm->cpu.d[0] - 2082844800LL);
		struct tm *tm = localtime(&ut);
		uint32_t p = vm->cpu.a[0];

		if (tm && p) {
			vm_wr16(vm, p + 0, (uint16_t)(tm->tm_year + 1900));
			vm_wr16(vm, p + 2, (uint16_t)(tm->tm_mon + 1));
			vm_wr16(vm, p + 4, (uint16_t)tm->tm_mday);
			vm_wr16(vm, p + 6, (uint16_t)tm->tm_hour);
			vm_wr16(vm, p + 8, (uint16_t)tm->tm_min);
			vm_wr16(vm, p + 10, (uint16_t)tm->tm_sec);
			vm_wr16(vm, p + 12, (uint16_t)(tm->tm_wday + 1));
		}
		break;
	}

	default:
		snprintf(vm->cpu.fault, sizeof(vm->cpu.fault),
			 "unimplemented Mac OS trap 0x%04X", op);
		vm->cpu.halted = 1;
		vm->cpu.exit_code = 1;
		return;
	}

	vm_wr16(vm, LM_RESERR, (uint16_t)vm->res_err);
	vm_wr16(vm, LM_CURMAP, (uint16_t)vm->cur_res_file);
	if (autopop)
		vm->cpu.pc = vm_pop32(vm);
}
