/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Sheets: sparse cell storage, parsing of literal entries, undo copies,
 * structural row/column edits, fill, sort and clipboard.
 */
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "sheets.h"

const CellFmt default_fmt = { NFMT_GENERAL, 2, HALIGN_AUTO, 0 };

/* ---- hash table (open addressing with backward-shift delete) ---- */

static uint32_t cell_hash(int row, int col)
{
	uint32_t k = (uint32_t)((row << 8) | col);

	k ^= k >> 16;
	k *= 0x7FEB352Du;
	k ^= k >> 15;
	return k;
}

static void cell_clear_fields(Cell *c)
{
	free(c->raw);
	free(c->str);
	c->raw = 0;
	c->str = 0;
	c->num = 0.0;
	c->kind = CELL_EMPTY;
	c->err = ERR_NONE;
	c->is_formula = 0;
	c->eval_state = 0;
}

int fmt_is_default(CellFmt f)
{
	return f.num_fmt == default_fmt.num_fmt &&
	       f.decimals == default_fmt.decimals &&
	       f.align == default_fmt.align &&
	       f.style == default_fmt.style;
}

int fmt_same(CellFmt a, CellFmt b)
{
	return a.num_fmt == b.num_fmt && a.decimals == b.decimals &&
	       a.align == b.align && a.style == b.style;
}

static int sheet_grow(Sheet *s, int new_cap)
{
	CellSlot *ns = calloc((size_t)new_cap, sizeof(*ns));
	int mask = new_cap - 1;
	int i;

	if (!ns)
		return -1;
	for (i = 0; i < s->cap; i++) {
		uint32_t idx;

		if (!s->slots[i].used)
			continue;
		idx = cell_hash(s->slots[i].cell.row, s->slots[i].cell.col) &
		      (uint32_t)mask;
		while (ns[idx].used)
			idx = (idx + 1) & (uint32_t)mask;
		ns[idx] = s->slots[i];
	}
	free(s->slots);
	s->slots = ns;
	s->cap = new_cap;
	return 0;
}

int sheet_init(Sheet *s)
{
	int c;

	memset(s, 0, sizeof(*s));
	for (c = 0; c < SHEET_COLS; c++)
		s->col_w[c] = COL_DEFAULT_W;
	return sheet_grow(s, 64);
}

void sheet_free(Sheet *s)
{
	int i;

	if (s->slots) {
		for (i = 0; i < s->cap; i++)
			if (s->slots[i].used)
				cell_clear_fields(&s->slots[i].cell);
		free(s->slots);
	}
	memset(s, 0, sizeof(*s));
}

void sheet_clear_all(Sheet *s)
{
	int i, c;

	for (i = 0; i < s->cap; i++) {
		if (s->slots[i].used) {
			cell_clear_fields(&s->slots[i].cell);
			s->slots[i].used = 0;
		}
	}
	s->count = 0;
	for (c = 0; c < SHEET_COLS; c++)
		s->col_w[c] = COL_DEFAULT_W;
}

int sheet_copy(Sheet *dst, const Sheet *src)
{
	Sheet fresh;
	int i;

	memset(&fresh, 0, sizeof(fresh));
	memcpy(fresh.col_w, src->col_w, sizeof(fresh.col_w));
	if (sheet_grow(&fresh, src->cap > 64 ? src->cap : 64))
		return -1;
	for (i = 0; i < src->cap; i++) {
		const Cell *sc;
		Cell *dc;

		if (!src->slots[i].used)
			continue;
		sc = &src->slots[i].cell;
		dc = sheet_ensure(&fresh, sc->row, sc->col);
		if (!dc) {
			sheet_free(&fresh);
			return -1;
		}
		if (sc->raw) {
			dc->raw = strdup(sc->raw);
			if (!dc->raw) {
				sheet_free(&fresh);
				return -1;
			}
		}
		if (sc->str) {
			dc->str = strdup(sc->str);
			if (!dc->str) {
				sheet_free(&fresh);
				return -1;
			}
		}
		dc->num = sc->num;
		dc->kind = sc->kind;
		dc->err = sc->err;
		dc->is_formula = sc->is_formula;
		dc->eval_state = sc->eval_state;
		dc->fmt = sc->fmt;
	}
	sheet_free(dst);
	*dst = fresh;
	return 0;
}

static int find_slot(const Sheet *s, int row, int col)
{
	uint32_t mask, idx;

	if (!s->slots || row < 0 || row >= SHEET_ROWS ||
	    col < 0 || col >= SHEET_COLS)
		return -1;
	mask = (uint32_t)(s->cap - 1);
	idx = cell_hash(row, col) & mask;
	while (s->slots[idx].used) {
		if (s->slots[idx].cell.row == row &&
		    s->slots[idx].cell.col == col)
			return (int)idx;
		idx = (idx + 1) & mask;
	}
	return -1;
}

Cell *sheet_get(const Sheet *s, int row, int col)
{
	int idx = find_slot(s, row, col);

	return idx >= 0 ? &s->slots[idx].cell : 0;
}

Cell *sheet_ensure(Sheet *s, int row, int col)
{
	uint32_t mask, idx;
	int found;

	if (row < 0 || row >= SHEET_ROWS || col < 0 || col >= SHEET_COLS)
		return 0;
	found = find_slot(s, row, col);
	if (found >= 0)
		return &s->slots[found].cell;
	if ((s->count + 1) * 10 >= s->cap * 7) {
		if (sheet_grow(s, s->cap ? s->cap * 2 : 64))
			return 0;
	}
	mask = (uint32_t)(s->cap - 1);
	idx = cell_hash(row, col) & mask;
	while (s->slots[idx].used)
		idx = (idx + 1) & mask;
	s->slots[idx].used = 1;
	memset(&s->slots[idx].cell, 0, sizeof(Cell));
	s->slots[idx].cell.row = (uint16_t)row;
	s->slots[idx].cell.col = (uint16_t)col;
	s->slots[idx].cell.fmt = default_fmt;
	s->count++;
	return &s->slots[idx].cell;
}

static void delete_slot(Sheet *s, int hole)
{
	uint32_t mask = (uint32_t)(s->cap - 1);
	uint32_t cur = (uint32_t)hole;
	uint32_t next;

	cell_clear_fields(&s->slots[cur].cell);
	s->slots[cur].used = 0;
	s->count--;
	/* Backward-shift subsequent entries in the same probe chain. */
	for (;;) {
		uint32_t natural;

		next = (cur + 1) & mask;
		if (!s->slots[next].used)
			break;
		natural = cell_hash(s->slots[next].cell.row,
				    s->slots[next].cell.col) & mask;
		if (((cur - natural) & mask) < ((next - natural) & mask)) {
			s->slots[cur] = s->slots[next];
			s->slots[next].used = 0;
			cur = next;
		} else {
			/* Keep scanning in case a later entry belongs before cur. */
			uint32_t scan = (next + 1) & mask;

			while (s->slots[scan].used) {
				natural = cell_hash(s->slots[scan].cell.row,
						    s->slots[scan].cell.col) &
					  mask;
				if (((cur - natural) & mask) <
				    ((scan - natural) & mask)) {
					s->slots[cur] = s->slots[scan];
					s->slots[scan].used = 0;
					cur = scan;
					break;
				}
				scan = (scan + 1) & mask;
			}
			if (!s->slots[scan].used)
				break;
		}
	}
}

void sheet_prune(Sheet *s, int row, int col)
{
	int idx = find_slot(s, row, col);

	if (idx < 0)
		return;
	if ((!s->slots[idx].cell.raw || !s->slots[idx].cell.raw[0]) &&
	    fmt_is_default(s->slots[idx].cell.fmt))
		delete_slot(s, idx);
}

/* ---- literal parsing ---- */

/* Tries to parse a plain number, optionally with leading '$' or trailing '%'
 * (and optional thousands commas). Returns 1 if parsed; sets *auto_fmt to
 * NFMT_GENERAL, NFMT_CURRENCY, NFMT_PERCENT, or NFMT_COMMA. */
static int parse_literal_number(const char *raw, double *out, int *auto_fmt)
{
	const char *p = raw;
	char clean[MAX_RAW_LEN + 1];
	char *end = 0;
	int neg = 0, dollar = 0, pct = 0, commas = 0, n = 0;
	double v;

	while (*p == ' ' || *p == '\t')
		p++;
	if (!*p)
		return 0;
	if (*p == '-') {
		neg = 1;
		p++;
	} else if (*p == '+') {
		p++;
	}
	if (*p == '$') {
		dollar = 1;
		p++;
		if (!neg && *p == '-') {
			neg = 1;
			p++;
		}
	}
	if (neg)
		clean[n++] = '-';
	while (*p && n < MAX_RAW_LEN - 1) {
		if (*p == ',') {
			/* Only allow commas between digits. */
			if (n == 0 || !isdigit((unsigned char)clean[n - 1]) ||
			    !isdigit((unsigned char)p[1]))
				return 0;
			commas = 1;
			p++;
			continue;
		}
		if (*p == '%') {
			pct = 1;
			p++;
			break;
		}
		if (*p == ' ' || *p == '\t')
			break;
		clean[n++] = *p++;
	}
	while (*p == ' ' || *p == '\t')
		p++;
	if (*p || n == 0 || (dollar && pct))
		return 0;
	clean[n] = 0;
	/* Reject leading/trailing non-number strings like "nan" or "inf". */
	{
		const char *q = clean + (clean[0] == '-' ? 1 : 0);

		if (!isdigit((unsigned char)*q) && *q != '.')
			return 0;
	}
	errno = 0;
	v = strtod(clean, &end);
	if (end == clean || *end != 0 || errno == ERANGE ||
	    isnan(v) || isinf(v))
		return 0;
	if (pct) {
		v /= 100.0;
		*auto_fmt = NFMT_PERCENT;
	} else if (dollar) {
		*auto_fmt = NFMT_CURRENCY;
	} else if (commas) {
		*auto_fmt = NFMT_COMMA;
	} else {
		*auto_fmt = NFMT_GENERAL;
	}
	*out = v == 0.0 ? 0.0 : v;
	return 1;
}

static void apply_raw(Cell *c, const char *raw)
{
	double v = 0.0;
	int auto_fmt = NFMT_GENERAL;

	cell_clear_fields(c);
	if (!raw || !raw[0])
		return;
	c->raw = strdup(raw);
	if (!c->raw)
		return;
	if (raw[0] == '=') {
		c->is_formula = 1;
		c->kind = CELL_EMPTY;
		return;
	}
	if (raw[0] == '\'') {
		c->kind = CELL_TEXT;
		return;
	}
	if (!strcasecmp(raw, "TRUE")) {
		c->kind = CELL_BOOL;
		c->num = 1.0;
		return;
	}
	if (!strcasecmp(raw, "FALSE")) {
		c->kind = CELL_BOOL;
		c->num = 0.0;
		return;
	}
	if (parse_literal_number(raw, &v, &auto_fmt)) {
		c->kind = CELL_NUM;
		c->num = v;
		if (auto_fmt != NFMT_GENERAL && c->fmt.num_fmt == NFMT_GENERAL) {
			c->fmt.num_fmt = (uint8_t)auto_fmt;
			c->fmt.decimals = auto_fmt == NFMT_PERCENT ? 1 : 2;
		}
		return;
	}
	c->kind = CELL_TEXT;
}

int sheet_set_raw_norecalc(Sheet *s, int row, int col, const char *raw)
{
	char clipped[MAX_RAW_LEN + 1];
	Cell *c;

	if (row < 0 || row >= SHEET_ROWS || col < 0 || col >= SHEET_COLS)
		return -1;
	if (!raw || !raw[0]) {
		c = sheet_get(s, row, col);
		if (c) {
			cell_clear_fields(c);
			sheet_prune(s, row, col);
		}
		return 0;
	}
	snprintf(clipped, sizeof(clipped), "%s", raw);
	c = sheet_ensure(s, row, col);
	if (!c)
		return -1;
	apply_raw(c, clipped);
	return 0;
}

int sheet_set_raw(Sheet *s, int row, int col, const char *raw)
{
	if (sheet_set_raw_norecalc(s, row, col, raw))
		return -1;
	sheet_recalc(s);
	return 0;
}

int sheet_set_fmt(Sheet *s, int row, int col, CellFmt fmt)
{
	Cell *c;

	if (row < 0 || row >= SHEET_ROWS || col < 0 || col >= SHEET_COLS)
		return -1;
	c = sheet_get(s, row, col);
	if (!c && fmt_is_default(fmt))
		return 0;
	c = sheet_ensure(s, row, col);
	if (!c)
		return -1;
	c->fmt = fmt;
	sheet_prune(s, row, col);
	return 0;
}

void sheet_clear_range(Sheet *s, CellRange r, int clear_fmt)
{
	int row, col;

	for (row = r.r0; row <= r.r1; row++) {
		for (col = r.c0; col <= r.c1; col++) {
			Cell *c = sheet_get(s, row, col);

			if (!c)
				continue;
			cell_clear_fields(c);
			if (clear_fmt)
				c->fmt = default_fmt;
			sheet_prune(s, row, col);
		}
	}
	sheet_recalc(s);
}

int sheet_bounds(const Sheet *s, int *max_row, int *max_col)
{
	int i, mr = -1, mc = -1;

	for (i = 0; i < s->cap; i++) {
		const Cell *c;

		if (!s->slots[i].used)
			continue;
		c = &s->slots[i].cell;
		if (!c->raw && fmt_is_default(c->fmt))
			continue;
		if ((int)c->row > mr)
			mr = c->row;
		if ((int)c->col > mc)
			mc = c->col;
	}
	if (max_row)
		*max_row = mr;
	if (max_col)
		*max_col = mc;
	return mr >= 0;
}

/* ---- structural row / column insert and delete ---- */

static int structural_shift(Sheet *s, int is_col, int at, int delta)
{
	Sheet fresh;
	char adj[MAX_RAW_LEN + 1];
	int i;

	if (sheet_init(&fresh))
		return -1;
	memcpy(fresh.col_w, s->col_w, sizeof(fresh.col_w));
	if (is_col) {
		if (delta > 0) {
			for (i = SHEET_COLS - 1; i > at; i--)
				fresh.col_w[i] = fresh.col_w[i - 1];
			fresh.col_w[at] = COL_DEFAULT_W;
		} else {
			for (i = at; i < SHEET_COLS - 1; i++)
				fresh.col_w[i] = fresh.col_w[i + 1];
			fresh.col_w[SHEET_COLS - 1] = COL_DEFAULT_W;
		}
	}
	for (i = 0; i < s->cap; i++) {
		const Cell *sc;
		Cell *dc;
		int nr, nc;

		if (!s->slots[i].used)
			continue;
		sc = &s->slots[i].cell;
		nr = sc->row;
		nc = sc->col;
		if (!is_col) {
			if (delta > 0 && nr >= at)
				nr++;
			else if (delta < 0) {
				if (nr == at)
					continue;
				if (nr > at)
					nr--;
			}
		} else {
			if (delta > 0 && nc >= at)
				nc++;
			else if (delta < 0) {
				if (nc == at)
					continue;
				if (nc > at)
					nc--;
			}
		}
		if (nr < 0 || nr >= SHEET_ROWS || nc < 0 || nc >= SHEET_COLS)
			continue;
		dc = sheet_ensure(&fresh, nr, nc);
		if (!dc) {
			sheet_free(&fresh);
			return -1;
		}
		dc->fmt = sc->fmt;
		if (sc->raw) {
			if (sc->is_formula) {
				formula_adjust(sc->raw, is_col, at, delta,
					       adj, sizeof(adj));
				apply_raw(dc, adj);
			} else {
				apply_raw(dc, sc->raw);
			}
		}
	}
	sheet_recalc(&fresh);
	sheet_free(s);
	*s = fresh;
	return 0;
}

int sheet_insert_row(Sheet *s, int at)
{
	if (at < 0 || at >= SHEET_ROWS)
		return -1;
	return structural_shift(s, 0, at, +1);
}

int sheet_delete_row(Sheet *s, int at)
{
	if (at < 0 || at >= SHEET_ROWS)
		return -1;
	return structural_shift(s, 0, at, -1);
}

int sheet_insert_col(Sheet *s, int at)
{
	if (at < 0 || at >= SHEET_COLS)
		return -1;
	return structural_shift(s, 1, at, +1);
}

int sheet_delete_col(Sheet *s, int at)
{
	if (at < 0 || at >= SHEET_COLS)
		return -1;
	return structural_shift(s, 1, at, -1);
}

/* ---- fill down / fill right ---- */

int sheet_fill_down(Sheet *s, CellRange r)
{
	char shifted[MAX_RAW_LEN + 1];
	int row, col;

	if (r.r1 <= r.r0)
		return 0;
	for (col = r.c0; col <= r.c1; col++) {
		const Cell *src = sheet_get(s, r.r0, col);
		char *src_raw = src && src->raw ? strdup(src->raw) : 0;
		CellFmt src_fmt = src ? src->fmt : default_fmt;
		int src_formula = src && src->is_formula;

		for (row = r.r0 + 1; row <= r.r1; row++) {
			if (src_raw) {
				if (src_formula) {
					formula_shift(src_raw, row - r.r0, 0,
						      shifted, sizeof(shifted));
					sheet_set_raw_norecalc(s, row, col,
							       shifted);
				} else {
					sheet_set_raw_norecalc(s, row, col,
							       src_raw);
				}
			} else {
				sheet_set_raw_norecalc(s, row, col, 0);
			}
			sheet_set_fmt(s, row, col, src_fmt);
		}
		free(src_raw);
	}
	sheet_recalc(s);
	return 0;
}

int sheet_fill_right(Sheet *s, CellRange r)
{
	char shifted[MAX_RAW_LEN + 1];
	int row, col;

	if (r.c1 <= r.c0)
		return 0;
	for (row = r.r0; row <= r.r1; row++) {
		const Cell *src = sheet_get(s, row, r.c0);
		char *src_raw = src && src->raw ? strdup(src->raw) : 0;
		CellFmt src_fmt = src ? src->fmt : default_fmt;
		int src_formula = src && src->is_formula;

		for (col = r.c0 + 1; col <= r.c1; col++) {
			if (src_raw) {
				if (src_formula) {
					formula_shift(src_raw, 0, col - r.c0,
						      shifted, sizeof(shifted));
					sheet_set_raw_norecalc(s, row, col,
							       shifted);
				} else {
					sheet_set_raw_norecalc(s, row, col,
							       src_raw);
				}
			} else {
				sheet_set_raw_norecalc(s, row, col, 0);
			}
			sheet_set_fmt(s, row, col, src_fmt);
		}
		free(src_raw);
	}
	sheet_recalc(s);
	return 0;
}

/* ---- sorting ---- */

typedef struct {
	int orig_row;
	uint8_t kind;
	double num;
	char text[MAX_STR_LEN + 1];
} SortRow;

static int sort_dir;

static int cmp_sort_row(const void *va, const void *vb)
{
	const SortRow *a = va, *b = vb;
	int cmp = 0;

	/* Empty cells always sort to the bottom, regardless of direction. */
	if (a->kind == CELL_EMPTY && b->kind == CELL_EMPTY)
		return a->orig_row - b->orig_row;
	if (a->kind == CELL_EMPTY)
		return 1;
	if (b->kind == CELL_EMPTY)
		return -1;
	if (a->kind == CELL_NUM && b->kind == CELL_NUM) {
		cmp = a->num < b->num ? -1 : a->num > b->num ? 1 : 0;
	} else if (a->kind == CELL_NUM) {
		cmp = -1;
	} else if (b->kind == CELL_NUM) {
		cmp = 1;
	} else {
		cmp = strcasecmp(a->text, b->text);
	}
	if (cmp == 0)
		return a->orig_row - b->orig_row;
	return sort_dir * cmp;
}

int sheet_sort_range(Sheet *s, CellRange r, int key_col, int ascending)
{
	int nrows = r.r1 - r.r0 + 1;
	int ncols = r.c1 - r.c0 + 1;
	SortRow *order;
	char **saved_raw;
	CellFmt *saved_fmt;
	int i, j;

	if (nrows <= 1 || key_col < r.c0 || key_col > r.c1)
		return 0;
	order = calloc((size_t)nrows, sizeof(*order));
	saved_raw = calloc((size_t)(nrows * ncols), sizeof(*saved_raw));
	saved_fmt = calloc((size_t)(nrows * ncols), sizeof(*saved_fmt));
	if (!order || !saved_raw || !saved_fmt) {
		free(order);
		free(saved_raw);
		free(saved_fmt);
		return -1;
	}
	for (i = 0; i < nrows; i++) {
		int row = r.r0 + i;
		const Cell *k = sheet_get(s, row, key_col);

		order[i].orig_row = i;
		if (!k || k->kind == CELL_EMPTY) {
			order[i].kind = CELL_EMPTY;
		} else if (k->kind == CELL_NUM) {
			order[i].kind = CELL_NUM;
			order[i].num = k->num;
		} else {
			order[i].kind = k->kind;
			cell_format_display(k, 0, order[i].text,
					    sizeof(order[i].text));
		}
		for (j = 0; j < ncols; j++) {
			const Cell *c = sheet_get(s, row, r.c0 + j);
			int idx = i * ncols + j;

			saved_fmt[idx] = c ? c->fmt : default_fmt;
			if (c && c->raw)
				saved_raw[idx] = strdup(c->raw);
		}
	}
	sort_dir = ascending ? 1 : -1;
	qsort(order, (size_t)nrows, sizeof(*order), cmp_sort_row);
	for (i = 0; i < nrows; i++) {
		int src_i = order[i].orig_row;
		int row = r.r0 + i;
		int drow = i - src_i;

		for (j = 0; j < ncols; j++) {
			int idx = src_i * ncols + j;
			char shifted[MAX_RAW_LEN + 1];

			if (saved_raw[idx] && saved_raw[idx][0] == '=' &&
			    drow != 0) {
				formula_shift(saved_raw[idx], drow, 0,
					      shifted, sizeof(shifted));
				sheet_set_raw_norecalc(s, row, r.c0 + j,
						       shifted);
			} else {
				sheet_set_raw_norecalc(s, row, r.c0 + j,
						       saved_raw[idx]);
			}
			sheet_set_fmt(s, row, r.c0 + j, saved_fmt[idx]);
		}
	}
	for (i = 0; i < nrows * ncols; i++)
		free(saved_raw[i]);
	free(order);
	free(saved_raw);
	free(saved_fmt);
	sheet_recalc(s);
	return 0;
}

/* ---- clipboard (internal formula-preserving + TSV for system scrap) ---- */

void sheet_clip_free(SheetClip *clip)
{
	int i, n = clip->rows * clip->cols;

	if (clip->raw) {
		for (i = 0; i < n; i++)
			free(clip->raw[i]);
		free(clip->raw);
	}
	free(clip->fmt);
	memset(clip, 0, sizeof(*clip));
}

int sheet_clip_copy(const Sheet *s, CellRange r, SheetClip *clip,
		    char **tsv_out)
{
	int rows = r.r1 - r.r0 + 1;
	int cols = r.c1 - r.c0 + 1;
	int n = rows * cols;
	char *tsv = 0;
	int tlen = 0, troom = 0;
	int i, j;

	sheet_clip_free(clip);
	clip->raw = calloc((size_t)n, sizeof(*clip->raw));
	clip->fmt = calloc((size_t)n, sizeof(*clip->fmt));
	if (!clip->raw || !clip->fmt) {
		sheet_clip_free(clip);
		return -1;
	}
	clip->src_r = r.r0;
	clip->src_c = r.c0;
	clip->rows = rows;
	clip->cols = cols;
	troom = 256;
	tsv = malloc((size_t)troom);
	if (!tsv) {
		sheet_clip_free(clip);
		return -1;
	}
	for (i = 0; i < rows; i++) {
		for (j = 0; j < cols; j++) {
			const Cell *c = sheet_get(s, r.r0 + i, r.c0 + j);
			char disp[MAX_STR_LEN + 1];
			int dlen;

			clip->fmt[i * cols + j] = c ? c->fmt : default_fmt;
			if (c && c->raw)
				clip->raw[i * cols + j] = strdup(c->raw);
			disp[0] = 0;
			if (c)
				cell_format_display(c, 0, disp, sizeof(disp));
			dlen = (int)strlen(disp);
			if (tlen + dlen + 4 > troom) {
				char *more;

				while (tlen + dlen + 4 > troom)
					troom *= 2;
				more = realloc(tsv, (size_t)troom);
				if (!more) {
					free(tsv);
					sheet_clip_free(clip);
					return -1;
				}
				tsv = more;
			}
			memcpy(tsv + tlen, disp, (size_t)dlen);
			tlen += dlen;
			if (j + 1 < cols)
				tsv[tlen++] = '\t';
		}
		if (i + 1 < rows)
			tsv[tlen++] = '\n';
	}
	tsv[tlen] = 0;
	if (tsv_out)
		*tsv_out = tsv;
	else
		free(tsv);
	return 0;
}

int sheet_clip_paste(Sheet *s, int row, int col, const SheetClip *clip)
{
	char shifted[MAX_RAW_LEN + 1];
	int drow = row - clip->src_r;
	int dcol = col - clip->src_c;
	int i, j;

	if (!clip->rows || !clip->cols)
		return 0;
	for (i = 0; i < clip->rows; i++) {
		for (j = 0; j < clip->cols; j++) {
			const char *raw = clip->raw[i * clip->cols + j];
			int r = row + i, c = col + j;

			if (r >= SHEET_ROWS || c >= SHEET_COLS)
				continue;
			if (raw && raw[0] == '=' && (drow || dcol)) {
				formula_shift(raw, drow, dcol, shifted,
					      sizeof(shifted));
				sheet_set_raw_norecalc(s, r, c, shifted);
			} else {
				sheet_set_raw_norecalc(s, r, c, raw);
			}
			sheet_set_fmt(s, r, c, clip->fmt[i * clip->cols + j]);
		}
	}
	sheet_recalc(s);
	return 0;
}

int sheet_paste_tsv(Sheet *s, int row, int col, const char *tsv, int len,
		    CellRange *pasted)
{
	int r = row, c = col, max_r = row, max_c = col;
	char buf[MAX_RAW_LEN + 1];
	int i = 0, n = 0;

	while (i <= len) {
		char ch = i < len ? tsv[i] : '\0';

		if (ch == '\r') {
			i++;
			continue;
		}
		if (ch == '\t' || ch == '\n' || ch == '\0') {
			buf[n] = 0;
			if (r < SHEET_ROWS && c < SHEET_COLS &&
			    (n > 0 || ch == '\t' || (r == row && c == col))) {
				sheet_set_raw_norecalc(s, r, c, buf);
				if (r > max_r)
					max_r = r;
				if (c > max_c)
					max_c = c;
			}
			n = 0;
			if (ch == '\t') {
				c++;
			} else if (ch == '\n') {
				r++;
				c = col;
			}
		} else if (n < MAX_RAW_LEN) {
			buf[n++] = ch;
		}
		i++;
	}
	sheet_recalc(s);
	if (pasted) {
		pasted->r0 = row;
		pasted->c0 = col;
		pasted->r1 = max_r < SHEET_ROWS ? max_r : SHEET_ROWS - 1;
		pasted->c1 = max_c < SHEET_COLS ? max_c : SHEET_COLS - 1;
	}
	return 0;
}

/* ---- search ---- */

static int contains_ci(const char *hay, const char *needle)
{
	int nlen = (int)strlen(needle);
	const char *p;

	if (!nlen)
		return 0;
	for (p = hay; *p; p++)
		if (!strncasecmp(p, needle, (size_t)nlen))
			return 1;
	return 0;
}

int sheet_find(const Sheet *s, const char *needle, int start_r, int start_c,
	       int *out_r, int *out_c)
{
	int start = start_r * SHEET_COLS + start_c;
	int best_after = -1, best_wrap = -1;
	int i;

	if (!needle || !needle[0])
		return 0;
	for (i = 0; i < s->cap; i++) {
		const Cell *c;
		char disp[MAX_STR_LEN + 1];
		int pos;

		if (!s->slots[i].used)
			continue;
		c = &s->slots[i].cell;
		if (!c->raw)
			continue;
		cell_format_display(c, 0, disp, sizeof(disp));
		if (!contains_ci(disp, needle) && !contains_ci(c->raw, needle))
			continue;
		pos = c->row * SHEET_COLS + c->col;
		if (pos > start) {
			if (best_after < 0 || pos < best_after)
				best_after = pos;
		} else {
			if (best_wrap < 0 || pos < best_wrap)
				best_wrap = pos;
		}
	}
	if (best_after < 0)
		best_after = best_wrap;
	if (best_after < 0)
		return 0;
	*out_r = best_after / SHEET_COLS;
	*out_c = best_after % SHEET_COLS;
	return 1;
}

/* ---- self-check (S8_SELF_CHECK=1) ---- */

int sheet_self_check(const Sheet *s, char *msg, int room)
{
	Sheet fresh = { 0 };
	int i, seen = 0;

	if (s->cap <= 0 || (s->cap & (s->cap - 1)) != 0) {
		snprintf(msg, room, "bad hash capacity %d", s->cap);
		return -1;
	}
	for (i = 0; i < s->cap; i++) {
		const Cell *c;

		if (!s->slots[i].used)
			continue;
		seen++;
		c = &s->slots[i].cell;
		if (sheet_get(s, c->row, c->col) != c) {
			snprintf(msg, room, "cell (%d,%d) unreachable in hash",
				 c->row, c->col);
			return -1;
		}
		if ((!c->raw || !c->raw[0]) && fmt_is_default(c->fmt)) {
			snprintf(msg, room, "unpruned empty cell (%d,%d)",
				 c->row, c->col);
			return -1;
		}
	}
	if (seen != s->count) {
		snprintf(msg, room, "count %d != seen %d", s->count, seen);
		return -1;
	}
	if (sheet_copy(&fresh, s))
		return 0;
	sheet_recalc(&fresh);
	for (i = 0; i < s->cap; i++) {
		const Cell *a, *b;
		char da[MAX_STR_LEN + 1], db[MAX_STR_LEN + 1];

		if (!s->slots[i].used)
			continue;
		a = &s->slots[i].cell;
		b = sheet_get(&fresh, a->row, a->col);
		if (!b) {
			snprintf(msg, room, "missing cell (%d,%d) after recalc",
				 a->row, a->col);
			sheet_free(&fresh);
			return -1;
		}
		cell_format_display(a, 0, da, sizeof(da));
		cell_format_display(b, 0, db, sizeof(db));
		if (a->kind != b->kind || a->err != b->err || strcmp(da, db)) {
			snprintf(msg, room,
				 "cell (%d,%d) stale: '%s' vs recalc '%s'",
				 a->row, a->col, da, db);
			sheet_free(&fresh);
			return -1;
		}
	}
	sheet_free(&fresh);
	return 0;
}
