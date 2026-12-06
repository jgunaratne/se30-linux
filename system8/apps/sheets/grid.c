/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Sheets: geometry, hit-testing and drawing of the formula bar, column/row
 * headers, cell grid, selection highlight, fill handle and status bar.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sheets.h"

#define CELL_PAD_X	4
#define HANDLE_HALF	2	/* 5x5 fill handle at bottom-right of selection */

/* ---- window geometry ---- */

S8Rect name_box_rect(void)
{
	return s8_rect(4, 4, NAME_BOX_W, BTN_H);
}

S8Rect cancel_btn_rect(void)
{
	return s8_rect(4 + NAME_BOX_W + 4, 4, BTN_W, BTN_H);
}

S8Rect confirm_btn_rect(void)
{
	return s8_rect(4 + NAME_BOX_W + 4 + BTN_W + 2, 4, BTN_W, BTN_H);
}

S8Rect formula_input_rect(void)
{
	int x = 4 + NAME_BOX_W + 4 + BTN_W + 2 + BTN_W + 4;
	int w = win->w - x - 4;

	return s8_rect(x, 3, w > 20 ? w : 20, 18);
}

S8Rect grid_area(void)
{
	int w = win->w - 15 - ROW_HDR_W;
	int h = win->h - 15 - GRID_TOP;

	return s8_rect(ROW_HDR_W, GRID_TOP, w > 0 ? w : 0, h > 0 ? h : 0);
}

static S8Rect status_bar_rect(void)
{
	int w = STATUS_W;

	if (w > win->w - 15 - 48)
		w = win->w - 15 - 48;
	if (w < 60)
		w = 60;
	return s8_rect(0, win->h - 15, w, 15);
}

int col_x(int col)
{
	int x = ROW_HDR_W, c;

	if (col >= scroll_c) {
		for (c = scroll_c; c < col && c < SHEET_COLS; c++)
			x += sheet.col_w[c];
	} else {
		for (c = scroll_c - 1; c >= col && c >= 0; c--)
			x -= sheet.col_w[c];
	}
	return x;
}

int row_y(int row)
{
	return GRID_TOP + (row - scroll_r) * ROW_H;
}

S8Rect cell_rect(int row, int col)
{
	if (row < 0 || row >= SHEET_ROWS || col < 0 || col >= SHEET_COLS)
		return s8_rect(0, 0, 0, 0);
	return s8_rect(col_x(col), row_y(row), sheet.col_w[col], ROW_H);
}

/* ---- hit-testing ---- */

int col_divider_at(int x, int y)
{
	S8Rect ga = grid_area();
	int cx = ROW_HDR_W, c;

	if (y < FORMULA_BAR_H || y >= GRID_TOP)
		return -1;
	for (c = scroll_c; c < SHEET_COLS && cx < ga.x + ga.w; c++) {
		cx += sheet.col_w[c];
		if (x >= cx - 3 && x <= cx + 3 && cx <= ga.x + ga.w + 3)
			return c;
	}
	return -1;
}

int fill_handle_hit(int x, int y)
{
	CellRange sel = selection_range();
	S8Rect br, hr;

	if (editing)
		return 0;
	br = cell_rect(sel.r1, sel.c1);
	hr = s8_rect(br.x + br.w - 3, br.y + br.h - 3, 7, 7);
	return s8_rect_has(hr, x, y);
}

void grid_cell_at(int x, int y, int *row, int *col)
{
	int r, c, cx;

	r = scroll_r + (y - GRID_TOP) / ROW_H;
	if (y < GRID_TOP)
		r = scroll_r - 1;
	if (r < 0)
		r = 0;
	if (r >= SHEET_ROWS)
		r = SHEET_ROWS - 1;

	if (x < ROW_HDR_W) {
		c = scroll_c > 0 ? scroll_c - 1 : 0;
	} else {
		cx = ROW_HDR_W;
		c = scroll_c;
		while (c < SHEET_COLS - 1 && x >= cx + sheet.col_w[c]) {
			cx += sheet.col_w[c];
			c++;
		}
	}
	*row = r;
	*col = c;
}

int col_autofit_width(const Sheet *s, int col)
{
	const S8Font *font = s8_font_small();
	char cn[4], disp[MAX_STR_LEN + 1];
	int best, i;

	col_name(col, cn, sizeof(cn));
	best = s8_text_width(font, cn, S8_BOLD) + 16;
	if (best < COL_MIN_W)
		best = COL_MIN_W;
	for (i = 0; i < s->cap; i++) {
		const Cell *c;
		int w;

		if (!s->slots[i].used)
			continue;
		c = &s->slots[i].cell;
		if (c->col != col || c->kind == CELL_EMPTY)
			continue;
		cell_format_display(c, show_formulas, disp, sizeof(disp));
		w = s8_text_width(font, disp, c->fmt.style) + 2 * CELL_PAD_X + 4;
		if (w > best)
			best = w;
	}
	if (best < COL_MIN_W)
		best = COL_MIN_W;
	if (best > COL_MAX_W)
		best = COL_MAX_W;
	return best;
}

/* ---- invalidation helpers ---- */

void invalidate_formula_bar(void)
{
	s8_invalidate(win, s8_rect(0, 0, win->w, FORMULA_BAR_H));
}

void invalidate_status_bar(void)
{
	s8_invalidate(win, status_bar_rect());
}

void invalidate_headers(void)
{
	s8_invalidate(win, s8_rect(0, FORMULA_BAR_H, win->w - 15, COL_HDR_H));
	s8_invalidate(win, s8_rect(0, GRID_TOP, ROW_HDR_W,
				   win->h - 15 - GRID_TOP));
}

void invalidate_grid(void)
{
	s8_invalidate(win, grid_area());
}

void invalidate_cell(int row, int col)
{
	S8Rect ga = grid_area();
	S8Rect r = cell_rect(row, col);

	/* Expand horizontally across the row to account for overflowing text
	 * to or from adjacent cells, and by 3px vertically for borders. */
	r = s8_rect(ga.x, r.y - 3, ga.w, r.h + 6);
	r = s8_rect_intersect(r, ga);
	if (!s8_rect_empty(r))
		s8_invalidate(win, r);
}

void invalidate_range(CellRange rng)
{
	S8Rect ga = grid_area();
	S8Rect tl = cell_rect(rng.r0, rng.c0);
	S8Rect br = cell_rect(rng.r1, rng.c1);
	S8Rect r = s8_rect(tl.x - 3, tl.y - 3,
			   (br.x + br.w) - tl.x + 6,
			   (br.y + br.h) - tl.y + 6);

	r = s8_rect_intersect(r, ga);
	if (!s8_rect_empty(r))
		s8_invalidate(win, r);
}

/* ---- drawing helpers ---- */

static int baseline_in(const S8Font *font, int y, int h)
{
	int cap = font->ascent - 1;

	return y + (h - cap) / 2 + cap - 1;
}

/* Window-coordinate-aligned dotted line for crisp 1-bit monochrome grids. */
static void hline_grid(S8Surface *s, int x, int y, int w,
		       const S8Theme *t, int grid_color)
{
	int x0 = x < s->clip.x ? s->clip.x : x;
	int x1 = x + w > s->clip.x + s->clip.w ? s->clip.x + s->clip.w : x + w;
	int px;

	if (y < s->clip.y || y >= s->clip.y + s->clip.h || x0 >= x1)
		return;
	if (!t->mono) {
		s8_hline(s, x0, y, x1 - x0, grid_color);
		return;
	}
	for (px = (x0 & 1) ? x0 + 1 : x0; px < x1; px += 2)
		s8_pixel(s, px, y, t->frame);
}

static void vline_grid(S8Surface *s, int x, int y, int h,
		       const S8Theme *t, int grid_color)
{
	int y0 = y < s->clip.y ? s->clip.y : y;
	int y1 = y + h > s->clip.y + s->clip.h ? s->clip.y + s->clip.h : y + h;
	int py;

	if (x < s->clip.x || x >= s->clip.x + s->clip.w || y0 >= y1)
		return;
	if (!t->mono) {
		s8_vline(s, x, y0, y1 - y0, grid_color);
		return;
	}
	for (py = (y0 & 1) ? y0 + 1 : y0; py < y1; py += 2)
		s8_pixel(s, x, py, t->frame);
}

/* ---- formula bar ---- */

static void draw_mini_btn(S8Surface *s, const S8Theme *t, S8Rect r,
			  int is_ok, int enabled, int pressed)
{
	int ink;
	int cx = r.x + r.w / 2;
	int cy = r.y + r.h / 2;

	if (!enabled)
		ink = t->text_dim;
	else if (pressed)
		ink = t->pressed_text;
	else if (!t->mono && t->look == S8_LOOK_PLATINUM)
		ink = is_ok ? s8_rgb(0x00, 0x66, 0x33) : s8_rgb(0xCC, 0x00, 0x00);
	else
		ink = t->text;

	s8_draw_raised(s, t, r, enabled && pressed ? S8_PRESSED : 0);
	s8_frame(s, r, !enabled && !t->mono ? t->dark : t->frame);
	if (is_ok) {
		/* Crisp 2-pixel tick (stays visible under 1-bit gray dither). */
		s8_line(s, cx - 4, cy,     cx - 1, cy + 3, ink);
		s8_line(s, cx - 4, cy + 1, cx - 1, cy + 4, ink);
		s8_line(s, cx - 1, cy + 3, cx + 4, cy - 2, ink);
		s8_line(s, cx - 1, cy + 4, cx + 4, cy - 1, ink);
	} else {
		/* Crisp 2-pixel cross. */
		s8_line(s, cx - 3, cy - 3, cx + 3, cy + 3, ink);
		s8_line(s, cx - 2, cy - 3, cx + 3, cy + 2, ink);
		s8_line(s, cx - 3, cy + 3, cx + 3, cy - 3, ink);
		s8_line(s, cx - 2, cy + 3, cx + 3, cy - 2, ink);
	}
}

static void draw_formula_bar(S8Surface *s, const S8Theme *t, S8Rect dirty)
{
	S8Rect bar = s8_rect(0, 0, win->w, FORMULA_BAR_H);
	S8Rect part = s8_rect_intersect(dirty, bar), was;
	const S8Font *font = s8_font_small();
	S8Rect nb = name_box_rect();
	S8Rect cb = cancel_btn_rect();
	S8Rect ok = confirm_btn_rect();
	S8Rect in = formula_input_rect();
	S8Rect inner = s8_rect_inset(in, 3, 2);
	CellRange sel = selection_range();
	char ref[24];
	const char *text;
	int len, base;

	if (s8_rect_empty(part))
		return;
	was = s8_clip(s, part);
	s8_draw_placard(s, t, bar);

	/* Name box: active cell or range (e.g. "A1" or "A1:C4"). */
	s8_fill(s, nb, t->window);
	s8_frame(s, nb, t->frame);
	if (sel.r0 == sel.r1 && sel.c0 == sel.c1) {
		cell_ref_name(cur_r, cur_c, ref, sizeof(ref));
	} else {
		char a[10], b[10];

		cell_ref_name(sel.r0, sel.c0, a, sizeof(a));
		cell_ref_name(sel.r1, sel.c1, b, sizeof(b));
		snprintf(ref, sizeof(ref), "%s:%s", a, b);
	}
	s8_text_center(s, nb.x + 2, baseline_in(font, nb.y, nb.h),
		       nb.w - 4, font, ref, t->window_text, S8_BOLD);

	/* Cancel (×) and Confirm (✓) buttons. */
	draw_mini_btn(s, t, cb, 0, editing, btn_pressed == 1);
	draw_mini_btn(s, t, ok, 1, editing, btn_pressed == 2);

	/* Formula input box. */
	s8_fill(s, s8_rect_inset(in, 2, 2), t->window);
	s8_draw_well(s, t, in, win->active ? 0 : S8_INACTIVE);

	if (editing) {
		text = edit_buf;
		len = edit_len;
	} else {
		const Cell *c = sheet_get(&sheet, cur_r, cur_c);

		text = (c && c->raw) ? c->raw : "";
		len = (int)strlen(text);
	}
	base = baseline_in(font, inner.y, inner.h);
	s8_clip(s, s8_rect_intersect(part, inner));
	{
		int x = inner.x - (editing ? edit_scroll : 0);

		s8_text_n(s, x, base, font, text, len, t->window_text, 0);
		if (editing && win->active) {
			int lo = edit_caret < edit_anchor ? edit_caret
							  : edit_anchor;
			int hi = edit_caret < edit_anchor ? edit_anchor
							  : edit_caret;

			if (lo != hi) {
				int x0 = x + s8_text_width_n(font, edit_buf,
							     lo, 0);
				int x1 = x + s8_text_width_n(font, edit_buf,
							     hi, 0);

				s8_fill(s, s8_rect(x0, inner.y, x1 - x0,
						   inner.h), t->hilite);
				s8_text_n(s, x0, base, font, edit_buf + lo,
					  hi - lo, t->hilite_text, 0);
			} else if (caret_on) {
				int cx = x + s8_text_width_n(font, edit_buf,
							     edit_caret, 0);

				s8_vline(s, cx, inner.y + 1, inner.h - 2,
					 t->window_text);
			}
		}
	}
	s8_clip(s, was);
}

/* ---- column & row headers ---- */

static void draw_headers(S8Surface *s, const S8Theme *t, S8Rect dirty)
{
	const S8Font *font = s8_font_small();
	S8Rect ga = grid_area();
	CellRange sel = selection_range();
	int all_sel = sel.r0 == 0 && sel.r1 == SHEET_ROWS - 1 &&
		      sel.c0 == 0 && sel.c1 == SHEET_COLS - 1;
	S8Rect corner = s8_rect(0, FORMULA_BAR_H, ROW_HDR_W, COL_HDR_H);
	S8Rect ch_band = s8_rect(ROW_HDR_W, FORMULA_BAR_H, ga.w, COL_HDR_H);
	S8Rect rh_band = s8_rect(0, GRID_TOP, ROW_HDR_W, ga.h);
	S8Rect part, was;

	/* Top-left select-all corner. */
	part = s8_rect_intersect(dirty, corner);
	if (!s8_rect_empty(part)) {
		was = s8_clip(s, part);
		s8_draw_header(s, t, corner, "", all_sel ? S8_PRESSED : 0);
		s8_clip(s, was);
	}

	/* Column headers (A, B, ..., BL). */
	part = s8_rect_intersect(dirty, ch_band);
	if (!s8_rect_empty(part)) {
		int cx = ROW_HDR_W, c;

		was = s8_clip(s, part);
		for (c = scroll_c; c < SHEET_COLS && cx < ga.x + ga.w; c++) {
			int cw = sheet.col_w[c];
			S8Rect hr = s8_rect(cx, FORMULA_BAR_H, cw, COL_HDR_H);
			int hit = win->active && c >= sel.c0 && c <= sel.c1;
			char name[4];

			if (cx + cw > part.x && cx < part.x + part.w) {
				col_name(c, name, sizeof(name));
				s8_draw_header(s, t, hr, "",
					       hit ? S8_PRESSED : 0);
				s8_text_center(s, hr.x + 2,
					       baseline_in(font, hr.y,
							   hr.h - 1),
					       hr.w - 4, font, name,
					       hit ? t->pressed_text : t->text,
					       hit ? S8_BOLD : 0);
			}
			cx += cw;
		}
		if (cx < ga.x + ga.w)
			s8_fill(s, s8_rect(cx, FORMULA_BAR_H,
					   ga.x + ga.w - cx, COL_HDR_H),
				t->face);
		s8_clip(s, was);
	}

	/* Row headers (1 .. 256). */
	part = s8_rect_intersect(dirty, rh_band);
	if (!s8_rect_empty(part)) {
		int r, ry = GRID_TOP;

		was = s8_clip(s, part);
		for (r = scroll_r; r < SHEET_ROWS && ry < ga.y + ga.h; r++) {
			S8Rect hr = s8_rect(0, ry, ROW_HDR_W, ROW_H);
			int hit = win->active && r >= sel.r0 && r <= sel.r1;
			char num[8];

			if (ry + ROW_H > part.y && ry < part.y + part.h) {
				snprintf(num, sizeof(num), "%d", r + 1);
				s8_draw_header(s, t, hr, "",
					       hit ? S8_PRESSED : 0);
				s8_text_center(s, hr.x + 2,
					       baseline_in(font, hr.y,
							   hr.h - 1),
					       hr.w - 4, font, num,
					       hit ? t->pressed_text : t->text,
					       hit ? S8_BOLD : 0);
			}
			ry += ROW_H;
		}
		if (ry < ga.y + ga.h)
			s8_fill(s, s8_rect(0, ry, ROW_HDR_W, ga.y + ga.h - ry),
				t->face);
		s8_clip(s, was);
	}
}

/* ---- cell grid ---- */

static int effective_align(const Cell *c, int is_num)
{
	if (c->fmt.align != HALIGN_AUTO)
		return c->fmt.align;
	if (show_formulas && c->is_formula)
		return HALIGN_LEFT;
	if (is_num)
		return HALIGN_RIGHT;
	if (c->kind == CELL_BOOL || c->kind == CELL_ERR)
		return HALIGN_CENTER;
	return HALIGN_LEFT;
}

static void draw_cell_content(S8Surface *s, const S8Theme *t, S8Rect part,
			      int r, int c, int cx, int ry, int cw,
			      int selected, int grid_color)
{
	const S8Font *font = s8_font_small();
	const Cell *cell = sheet_get(&sheet, r, c);
	int is_active = (r == cur_r && c == cur_c);
	int is_editing_here = editing && is_active;
	char disp[MAX_STR_LEN + 1];
	int is_num = 0, align, style, tw, avail, ink, base, tx;
	S8Rect clip_r, old_clip;

	if (!is_editing_here && (!cell || cell->kind == CELL_EMPTY))
		return;
	if (is_editing_here) {
		snprintf(disp, sizeof(disp), "%s", edit_buf);
		align = HALIGN_LEFT;
		style = cell ? cell->fmt.style : 0;
	} else {
		is_num = cell_format_display(cell, show_formulas, disp,
					     sizeof(disp));
		align = effective_align(cell, is_num);
		style = cell->fmt.style;
	}
	if (!disp[0])
		return;
	ink = selected ? t->hilite_text : t->window_text;
	base = baseline_in(font, ry, ROW_H - 1);
	tw = s8_text_width(font, disp, style);
	avail = cw - 2 * CELL_PAD_X;

	/* Formatted numbers that don't fit show "###" instead of clipping digits. */
	if (is_num && !show_formulas && tw > avail && avail > 0) {
		int hw = s8_text_width(font, "#", style);
		int nh = hw > 0 ? avail / hw : 1;
		int k;

		if (nh < 1)
			nh = 1;
		if (nh > (int)sizeof(disp) - 1)
			nh = (int)sizeof(disp) - 1;
		for (k = 0; k < nh; k++)
			disp[k] = '#';
		disp[nh] = 0;
		tw = s8_text_width(font, disp, style);
	}

	/* Left-aligned text (or live edit) overflows into empty cells to the right. */
	clip_r = s8_rect(cx + 1, ry + 1, cw - 2, ROW_H - 2);
	if (align == HALIGN_LEFT && tw > avail) {
		S8Rect ga = grid_area();
		int nc = c + 1;
		int span = cw;

		while (nc < SHEET_COLS && cx + span < ga.x + ga.w &&
		       span - 2 * CELL_PAD_X < tw) {
			const Cell *nb = sheet_get(&sheet, r, nc);

			if ((editing && r == cur_r && nc == cur_c) ||
			    (nb && nb->kind != CELL_EMPTY))
				break;
			/* Erase the vertical gridline we're overflowing across
			 * so text stays legible. */
			if (show_grid && !selected)
				s8_vline(s, cx + span - 1, ry + 1, ROW_H - 2,
					 t->window);
			span += sheet.col_w[nc];
			nc++;
		}
		clip_r = s8_rect(cx + 1, ry + 1, span - 2, ROW_H - 2);
	}
	clip_r = s8_rect_intersect(clip_r, part);
	if (s8_rect_empty(clip_r))
		return;
	if (align == HALIGN_RIGHT)
		tx = cx + cw - CELL_PAD_X - tw;
	else if (align == HALIGN_CENTER)
		tx = cx + (cw - tw) / 2;
	else
		tx = cx + CELL_PAD_X;
	if (align != HALIGN_LEFT && tx < cx + CELL_PAD_X)
		tx = cx + CELL_PAD_X;

	(void)grid_color;
	old_clip = s8_clip(s, clip_r);
	s8_text(s, tx, base, font, disp, ink, style);
	s8_clip(s, old_clip);
}

static void draw_grid(S8Surface *s, const S8Theme *t, S8Rect dirty)
{
	S8Rect ga = grid_area();
	S8Rect part = s8_rect_intersect(dirty, ga), was;
	CellRange sel = selection_range();
	int grid_color = t->mono ? t->frame : s8_gray(0xCC);
	int r, ry, c, cx;

	if (s8_rect_empty(part))
		return;
	was = s8_clip(s, part);
	s8_fill(s, part, t->window);

	/* Compute extent of cells that exist on screen (stop at SHEET_ROWS/COLS). */
	{
		int max_x = ga.x, max_y = ga.y;

		for (c = scroll_c; c < SHEET_COLS && max_x < ga.x + ga.w; c++)
			max_x += sheet.col_w[c];
		if (max_x > ga.x + ga.w)
			max_x = ga.x + ga.w;
		max_y = GRID_TOP + (SHEET_ROWS - scroll_r) * ROW_H;
		if (max_y > ga.y + ga.h)
			max_y = ga.y + ga.h;

		/* Out-of-bounds area beyond last row/col (when scrolled to edge). */
		if (max_x < ga.x + ga.w)
			s8_fill(s, s8_rect(max_x, ga.y, ga.x + ga.w - max_x,
					   ga.h), t->face);
		if (max_y < ga.y + ga.h)
			s8_fill(s, s8_rect(ga.x, max_y, ga.w,
					   ga.y + ga.h - max_y), t->face);

		/* Selection background fill (all selected cells except active cell). */
		if (win->active && (sel.r0 != sel.r1 || sel.c0 != sel.c1)) {
			S8Rect sr, act;

			sr = s8_rect(col_x(sel.c0), row_y(sel.r0),
				     col_x(sel.c1) + sheet.col_w[sel.c1] -
				     col_x(sel.c0),
				     (sel.r1 - sel.r0 + 1) * ROW_H);
			sr = s8_rect_intersect(sr, part);
			if (!s8_rect_empty(sr))
				s8_fill(s, sr, t->hilite);
			act = s8_rect_intersect(cell_rect(cur_r, cur_c), part);
			if (!s8_rect_empty(act))
				s8_fill(s, act, t->window);
		}

		/* Gridlines. */
		if (show_grid) {
			for (r = scroll_r, ry = GRID_TOP;
			     r < SHEET_ROWS && ry < max_y;
			     r++, ry += ROW_H) {
				int gy = ry + ROW_H - 1;

				if (gy >= part.y && gy < part.y + part.h)
					hline_grid(s, ga.x, gy, max_x - ga.x,
						   t, grid_color);
			}
			for (c = scroll_c, cx = ROW_HDR_W;
			     c < SHEET_COLS && cx < max_x; c++) {
				int gx = cx + sheet.col_w[c] - 1;

				if (gx >= part.x && gx < part.x + part.w)
					vline_grid(s, gx, ga.y, max_y - ga.y,
						   t, grid_color);
				cx += sheet.col_w[c];
			}
		}
	}

	/* Cell text / values: scan back left from part.x so overflowing left-aligned
	 * text from an earlier column redraws identically during partial updates. */
	for (r = scroll_r, ry = GRID_TOP;
	     r < SHEET_ROWS && ry < part.y + part.h; r++, ry += ROW_H) {
		int first_c;

		if (ry + ROW_H <= part.y)
			continue;
		first_c = scroll_c;
		cx = ROW_HDR_W;
		while (first_c < SHEET_COLS &&
		       cx + sheet.col_w[first_c] <= part.x) {
			cx += sheet.col_w[first_c];
			first_c++;
		}
		/* Step back left through empty cells to find any overflowing cell. */
		while (first_c > scroll_c) {
			const Cell *prev = sheet_get(&sheet, r, first_c - 1);

			first_c--;
			cx -= sheet.col_w[first_c];
			if ((editing && r == cur_r && first_c == cur_c) ||
			    (prev && prev->kind != CELL_EMPTY))
				break;
		}
		for (c = first_c; c < SHEET_COLS && cx < part.x + part.w; c++) {
			int in_sel = win->active &&
				     r >= sel.r0 && r <= sel.r1 &&
				     c >= sel.c0 && c <= sel.c1 &&
				     !(r == cur_r && c == cur_c);

			draw_cell_content(s, t, part, r, c, cx, ry,
					  sheet.col_w[c], in_sel, grid_color);
			cx += sheet.col_w[c];
		}
	}

	/* Selection frame and active cell border + fill handle. */
	{
		int x0 = col_x(sel.c0), y0 = row_y(sel.r0);
		int x1 = col_x(sel.c1) + sheet.col_w[sel.c1];
		int y1 = row_y(sel.r1) + ROW_H;
		S8Rect sr = s8_rect(x0 - 1, y0 - 1, x1 - x0 + 1, y1 - y0 + 1);
		int bcol = win->active ? t->frame : (t->mono ? t->frame : t->dark);

		s8_frame(s, sr, bcol);
		if (win->active) {
			S8Rect inner = s8_rect_inset(sr, 1, 1);

			s8_frame(s, inner,
				 t->mono ? t->frame : t->accent_dark);
			/* Fill handle square at bottom-right corner. */
			if (!editing) {
				S8Rect h = s8_rect(x1 - HANDLE_HALF - 1,
						   y1 - HANDLE_HALF - 1,
						   HANDLE_HALF * 2 + 1,
						   HANDLE_HALF * 2 + 1);

				s8_fill(s, h,
					t->mono ? t->frame : t->accent_dark);
				s8_frame(s, h, t->frame);
			}
		}
	}

	s8_clip(s, was);
}

/* ---- status bar ---- */

static void draw_status_bar(S8Surface *s, const S8Theme *t, S8Rect dirty)
{
	S8Rect sb = status_bar_rect();
	S8Rect part = s8_rect_intersect(dirty, sb), was;
	const S8Font *font = s8_font_small();
	char msg[80] = "Ready";

	if (s8_rect_empty(part))
		return;
	was = s8_clip(s, part);
	s8_fill(s, sb, t->face);
	s8_hline(s, sb.x, sb.y, sb.w, t->frame);
	if (!t->mono)
		s8_hline(s, sb.x, sb.y + 1, sb.w - 1, t->light);
	s8_vline(s, sb.x + sb.w - 1, sb.y, sb.h, t->frame);

	if (editing) {
		snprintf(msg, sizeof(msg), "%s",
			 edit_buf[0] == '=' ? "Formula" : "Edit");
	} else {
		CellRange sel = selection_range();

		if (sel.r0 != sel.r1 || sel.c0 != sel.c1) {
			double sum = 0.0;
			int nnum = 0, nnon = 0, i;

			/* Iterate sparse table so whole-column selection stays O(populated). */
			for (i = 0; i < sheet.cap; i++) {
				const Cell *c;

				if (!sheet.slots[i].used)
					continue;
				c = &sheet.slots[i].cell;
				if (c->row < sel.r0 || c->row > sel.r1 ||
				    c->col < sel.c0 || c->col > sel.c1)
					continue;
				if (c->kind != CELL_EMPTY)
					nnon++;
				if (c->kind == CELL_NUM) {
					sum += c->num;
					nnum++;
				}
			}
			if (nnum > 0)
				snprintf(msg, sizeof(msg),
					 "Sum=%.6g  Avg=%.5g",
					 sum == 0.0 ? 0.0 : sum,
					 (sum / nnum) == 0.0 ? 0.0
							     : sum / nnum);
			else if (nnon > 0)
				snprintf(msg, sizeof(msg), "Count=%d", nnon);
		} else {
			const Cell *c = sheet_get(&sheet, cur_r, cur_c);

			if (c && c->kind == CELL_ERR) {
				switch (c->err) {
				case ERR_DIV0:   snprintf(msg, sizeof(msg), "Divide by zero"); break;
				case ERR_REF:    snprintf(msg, sizeof(msg), "Invalid reference"); break;
				case ERR_VALUE:  snprintf(msg, sizeof(msg), "Wrong value type"); break;
				case ERR_NAME:   snprintf(msg, sizeof(msg), "Unknown name"); break;
				case ERR_CIRC:   snprintf(msg, sizeof(msg), "Circular reference"); break;
				case ERR_NUM:    snprintf(msg, sizeof(msg), "Numeric error"); break;
				case ERR_NA:     snprintf(msg, sizeof(msg), "Value not found"); break;
				default:         snprintf(msg, sizeof(msg), "Formula error"); break;
				}
			}
		}
	}
	s8_text_fit(s, sb.x + 5, baseline_in(font, sb.y + 1, sb.h - 1),
		    sb.w - 10, font, msg, t->text, 0);
	s8_clip(s, was);
}

void draw_window(S8Window *w, S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();

	draw_formula_bar(s, t, dirty);
	draw_headers(s, t, dirty);
	draw_grid(s, t, dirty);
	draw_status_bar(s, t, dirty);
	s8_fill(s, s8_rect(w->w - 15, w->h - 15, 15, 15), t->face);
}
