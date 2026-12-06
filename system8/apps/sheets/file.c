/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Sheets: reading and writing SYLK (Symbolic Link, native format) and
 * RFC-4180 CSV files.
 *
 * SYLK is the classic plain-ASCII Macintosh spreadsheet interchange format
 * (Multiplan, Excel, ClarisWorks, LibreOffice). Files begin "ID;P", keep
 * formulas in R1C1 notation alongside cached values, and store column widths,
 * number formats, alignment and text styles.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "sheets.h"

/* ---- SYLK writing ---- */

typedef struct {
	int row, col;
	const Cell *cell;
} CellPtr;

static int cmp_cell_ptr(const void *va, const void *vb)
{
	const CellPtr *a = va, *b = vb;

	if (a->row != b->row)
		return a->row - b->row;
	return a->col - b->col;
}

static char sylk_num_code(uint8_t nf)
{
	switch (nf) {
	case NFMT_FIXED:    return 'F';
	case NFMT_CURRENCY: return '$';
	case NFMT_PERCENT:  return '%';
	case NFMT_COMMA:    return ',';
	case NFMT_INT:      return 'I';
	case NFMT_SCI:      return 'E';
	default:            return 'G';
	}
}

static uint8_t parse_sylk_num_code(char ch)
{
	switch (toupper((unsigned char)ch)) {
	case 'F': return NFMT_FIXED;
	case '$':
	case 'C': return NFMT_CURRENCY;
	case '%': return NFMT_PERCENT;
	case ',': return NFMT_COMMA;
	case 'I': return NFMT_INT;
	case 'E': return NFMT_SCI;
	default:  return NFMT_GENERAL;
	}
}

static char sylk_align_code(uint8_t al)
{
	switch (al) {
	case HALIGN_LEFT:   return 'L';
	case HALIGN_CENTER: return 'C';
	case HALIGN_RIGHT:  return 'R';
	default:            return 'D';
	}
}

static uint8_t parse_sylk_align_code(char ch)
{
	switch (toupper((unsigned char)ch)) {
	case 'L': return HALIGN_LEFT;
	case 'C': return HALIGN_CENTER;
	case 'R': return HALIGN_RIGHT;
	default:  return HALIGN_AUTO;
	}
}

static void write_sylk_escaped(FILE *f, const char *s, int quote_dquotes)
{
	for (; *s; s++) {
		if (*s == ';')
			fputs(";;", f);
		else if (*s == '"' && quote_dquotes)
			fputs("\"\"", f);
		else if (*s == '\r' || *s == '\n')
			fputc(' ', f);
		else
			fputc((unsigned char)*s, f);
	}
}

int sylk_write(const char *path, const Sheet *s)
{
	FILE *f;
	CellPtr *list = 0;
	int n = 0, i, max_r = 0, max_c = 0;

	f = fopen(path, "wb");
	if (!f)
		return -1;
	fprintf(f, "ID;PSheets;N;E\n");
	if (sheet_bounds(s, &max_r, &max_c))
		fprintf(f, "B;Y%d;X%d\n", max_r + 1, max_c + 1);
	else
		fprintf(f, "B;Y1;X1\n");

	/* Non-default column widths (1 char = 6 px). */
	for (i = 0; i < SHEET_COLS; i++) {
		if (s->col_w[i] != COL_DEFAULT_W) {
			int chars = (s->col_w[i] + 3) / 6;

			if (chars < 4)
				chars = 4;
			fprintf(f, "F;W%d %d %d\n", i + 1, i + 1, chars);
		}
	}

	if (s->count > 0) {
		list = malloc((size_t)s->count * sizeof(*list));
		if (!list) {
			fclose(f);
			errno = ENOMEM;
			return -1;
		}
		for (i = 0; i < s->cap; i++) {
			if (!s->slots[i].used)
				continue;
			list[n].row = s->slots[i].cell.row;
			list[n].col = s->slots[i].cell.col;
			list[n].cell = &s->slots[i].cell;
			n++;
		}
		qsort(list, (size_t)n, sizeof(*list), cmp_cell_ptr);
	}

	for (i = 0; i < n; i++) {
		const Cell *c = list[i].cell;

		if (!fmt_is_default(c->fmt)) {
			fprintf(f, "F;Y%d;X%d;F%c%d%c",
				c->row + 1, c->col + 1,
				sylk_num_code(c->fmt.num_fmt),
				(int)(c->fmt.decimals <= 6 ? c->fmt.decimals : 2),
				sylk_align_code(c->fmt.align));
			if (c->fmt.style & (S8_BOLD | S8_ITALIC)) {
				fputs(";S", f);
				if (c->fmt.style & S8_BOLD)
					fputc('D', f);
				if (c->fmt.style & S8_ITALIC)
					fputc('I', f);
			}
			fputc('\n', f);
		}
		if (!c->raw || !c->raw[0])
			continue;
		fprintf(f, "C;Y%d;X%d;K", c->row + 1, c->col + 1);
		switch (c->kind) {
		case CELL_NUM:
			fprintf(f, "%.15g", c->num == 0.0 ? 0.0 : c->num);
			break;
		case CELL_BOOL:
			fputs(c->num != 0.0 ? "TRUE" : "FALSE", f);
			break;
		case CELL_ERR:
			fputs(err_string(c->err), f);
			break;
		case CELL_TEXT: {
			const char *txt = c->is_formula
				? (c->str ? c->str : "")
				: (c->raw[0] == '\'' ? c->raw + 1 : c->raw);

			fputc('"', f);
			write_sylk_escaped(f, txt, 1);
			fputc('"', f);
			break;
		}
		default:
			fputs("\"\"", f);
			break;
		}
		if (c->is_formula) {
			char r1c1[MAX_RAW_LEN * 2];

			formula_a1_to_r1c1(c->raw + 1, c->row, c->col,
					   r1c1, sizeof(r1c1));
			fputs(";E", f);
			write_sylk_escaped(f, r1c1, 0);
		}
		fputc('\n', f);
	}
	free(list);
	fprintf(f, "E\n");
	if (ferror(f)) {
		int saved = errno;

		fclose(f);
		errno = saved ? saved : EIO;
		return -1;
	}
	return fclose(f) ? -1 : 0;
}

/* ---- SYLK reading ---- */

/* Reads the next semicolon-separated field from *pp up to end, unescaping
 * ";;" -> ";". Returns 1 if a field was read. */
static int next_sylk_field(const char **pp, const char *end,
			   char *out, int room)
{
	const char *p = *pp;
	int n = 0;

	if (p >= end)
		return 0;
	while (p < end) {
		if (*p == ';') {
			if (p + 1 < end && p[1] == ';') {
				if (n < room - 1)
					out[n++] = ';';
				p += 2;
				continue;
			}
			p++;
			break;
		}
		if (n < room - 1)
			out[n++] = *p;
		p++;
	}
	out[n] = 0;
	*pp = p;
	return 1;
}

/* Ensures text that would otherwise be parsed as a number/bool/formula stays
 * literal text by prefixing an apostrophe when needed. */
static void make_literal_text_raw(const char *txt, char *out, int room)
{
	char *end = 0;
	int need_quote = 0;

	if (!txt[0]) {
		out[0] = 0;
		return;
	}
	if (txt[0] == '=' || txt[0] == '\'' || txt[0] == '$' ||
	    !strcasecmp(txt, "TRUE") || !strcasecmp(txt, "FALSE")) {
		need_quote = 1;
	} else {
		double v = strtod(txt, &end);

		(void)v;
		if (end != txt) {
			while (*end == ' ' || *end == '\t' || *end == '%')
				end++;
			if (*end == 0)
				need_quote = 1;
		}
	}
	if (need_quote)
		snprintf(out, (size_t)room, "'%s", txt);
	else
		snprintf(out, (size_t)room, "%s", txt);
}

int sylk_read(const char *data, int len, Sheet *out)
{
	Sheet fresh;
	const char *p = data, *end = data + len;
	int cur_r = 0, cur_c = 0;
	int saw_id = 0;

	if (len < 3 || memcmp(data, "ID;", 3) != 0)
		return -1;
	if (sheet_init(&fresh))
		return -1;

	while (p < end) {
		const char *lstart = p, *lend;
		char rec[16], fld[MAX_RAW_LEN * 2 + 16];
		const char *fp;

		while (p < end && *p != '\n' && *p != '\r')
			p++;
		lend = p;
		if (p < end && *p == '\r')
			p++;
		if (p < end && *p == '\n')
			p++;
		if (lstart == lend)
			continue;

		fp = lstart;
		if (!next_sylk_field(&fp, lend, rec, sizeof(rec)))
			continue;
		if (!strcmp(rec, "ID")) {
			saw_id = 1;
			continue;
		}
		if (!strcmp(rec, "E"))
			break;

		if (!strcmp(rec, "F")) {
			int has_fmt = 0, has_style = 0, in_bounds = 1;
			int row = cur_r, col = cur_c;
			int have_cell = 0;
			CellFmt fmt = default_fmt;

			/* Check existing format on the cell once Y/X are known;
			 * parse fields in two passes via small local vars. */
			uint8_t nf = NFMT_GENERAL, dec = 2, al = HALIGN_AUTO;
			uint8_t sty = 0;

			while (next_sylk_field(&fp, lend, fld, sizeof(fld))) {
				if (fld[0] == 'Y') {
					int y = atoi(fld + 1) - 1;

					if (y >= 0 && y < SHEET_ROWS) {
						row = cur_r = y;
						have_cell = 1;
					} else {
						in_bounds = 0;
					}
				} else if (fld[0] == 'X') {
					int x = atoi(fld + 1) - 1;

					if (x >= 0 && x < SHEET_COLS) {
						col = cur_c = x;
						have_cell = 1;
					} else {
						in_bounds = 0;
					}
				} else if (fld[0] == 'W') {
					int c1 = 0, c2 = 0, w = 0;

					if (sscanf(fld + 1, "%d %d %d",
						   &c1, &c2, &w) == 3 &&
					    w > 0) {
						int px = w * 6;
						int c;

						if (px < COL_MIN_W)
							px = COL_MIN_W;
						if (px > COL_MAX_W)
							px = COL_MAX_W;
						for (c = c1 - 1;
						     c <= c2 - 1; c++) {
							if (c >= 0 &&
							    c < SHEET_COLS)
								fresh.col_w[c] =
									(int16_t)px;
						}
					}
				} else if (fld[0] == 'F' && fld[1]) {
					nf = parse_sylk_num_code(fld[1]);
					if (isdigit((unsigned char)fld[2])) {
						dec = (uint8_t)(fld[2] - '0');
						if (dec > 6)
							dec = 6;
						if (fld[3])
							al = parse_sylk_align_code(
								fld[3]);
					} else if (fld[2]) {
						al = parse_sylk_align_code(
							fld[2]);
					}
					has_fmt = 1;
				} else if (fld[0] == 'S') {
					const char *sp = fld + 1;

					for (; *sp; sp++) {
						if (*sp == 'D')
							sty |= S8_BOLD;
						else if (*sp == 'I')
							sty |= S8_ITALIC;
					}
					has_style = 1;
				}
			}
			if (in_bounds && (has_fmt || has_style) &&
			    (have_cell || (row >= 0 && col >= 0))) {
				const Cell *ex = sheet_get(&fresh, row, col);

				if (ex)
					fmt = ex->fmt;
				if (has_fmt) {
					fmt.num_fmt = nf;
					fmt.decimals = dec;
					fmt.align = al;
				}
				if (has_style)
					fmt.style = sty;
				sheet_set_fmt(&fresh, row, col, fmt);
			}
			continue;
		}

		if (!strcmp(rec, "C")) {
			char kval[MAX_RAW_LEN + 16] = "";
			char eval_str[MAX_RAW_LEN * 2 + 16] = "";
			int has_k = 0, has_e = 0, in_bounds = 1;

			while (next_sylk_field(&fp, lend, fld, sizeof(fld))) {
				if (fld[0] == 'Y') {
					int y = atoi(fld + 1) - 1;

					if (y >= 0 && y < SHEET_ROWS)
						cur_r = y;
					else
						in_bounds = 0;
				} else if (fld[0] == 'X') {
					int x = atoi(fld + 1) - 1;

					if (x >= 0 && x < SHEET_COLS)
						cur_c = x;
					else
						in_bounds = 0;
				} else if (fld[0] == 'K') {
					snprintf(kval, sizeof(kval), "%s",
						 fld + 1);
					has_k = 1;
				} else if (fld[0] == 'E') {
					snprintf(eval_str, sizeof(eval_str),
						 "%s", fld + 1);
					has_e = 1;
				}
			}
			if (!in_bounds)
				continue;
			if (has_e) {
				char a1[MAX_RAW_LEN + 1];
				char raw[MAX_RAW_LEN + 1];

				formula_r1c1_to_a1(eval_str, cur_r, cur_c,
						   a1, sizeof(a1));
				snprintf(raw, sizeof(raw), "=%s", a1);
				sheet_set_raw_norecalc(&fresh, cur_r, cur_c,
						       raw);
			} else if (has_k) {
				if (kval[0] == '"') {
					char txt[MAX_RAW_LEN + 1];
					char raw[MAX_RAW_LEN + 1];
					const char *kp = kval + 1;
					int tn = 0;

					while (*kp && tn < MAX_RAW_LEN - 1) {
						if (*kp == '"') {
							if (kp[1] == '"') {
								txt[tn++] = '"';
								kp += 2;
								continue;
							}
							break;
						}
						txt[tn++] = *kp++;
					}
					txt[tn] = 0;
					make_literal_text_raw(txt, raw,
							      sizeof(raw));
					sheet_set_raw_norecalc(&fresh, cur_r,
							       cur_c, raw);
				} else {
					sheet_set_raw_norecalc(&fresh, cur_r,
							       cur_c, kval);
				}
			}
		}
	}

	if (!saw_id) {
		sheet_free(&fresh);
		return -1;
	}
	sheet_recalc(&fresh);
	sheet_free(out);
	*out = fresh;
	return 0;
}

/* ---- CSV reading & writing (RFC-4180) ---- */

int csv_read(const char *data, int len, Sheet *out)
{
	Sheet fresh;
	const char *p = data, *end = data + len;
	int row = 0, col = 0;

	if (sheet_init(&fresh))
		return -1;
	/* Skip optional UTF-8 BOM. */
	if (len >= 3 && (unsigned char)p[0] == 0xEF &&
	    (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF)
		p += 3;

	while (p < end && row < SHEET_ROWS) {
		char buf[MAX_RAW_LEN + 1];
		int n = 0;

		if (*p == '"') {
			p++;
			while (p < end) {
				if (*p == '"') {
					if (p + 1 < end && p[1] == '"') {
						if (n < MAX_RAW_LEN)
							buf[n++] = '"';
						p += 2;
						continue;
					}
					p++;
					break;
				}
				if (*p != '\r' && *p != '\n' && n < MAX_RAW_LEN)
					buf[n++] = *p;
				p++;
			}
			while (p < end && *p != ',' && *p != '\n' && *p != '\r')
				p++;
		} else {
			while (p < end && *p != ',' && *p != '\n' && *p != '\r') {
				if (n < MAX_RAW_LEN)
					buf[n++] = *p;
				p++;
			}
		}
		buf[n] = 0;
		if (n > 0 && col < SHEET_COLS)
			sheet_set_raw_norecalc(&fresh, row, col, buf);
		if (p < end && *p == ',') {
			col++;
			p++;
		} else {
			if (p < end && *p == '\r')
				p++;
			if (p < end && *p == '\n')
				p++;
			row++;
			col = 0;
		}
	}
	sheet_recalc(&fresh);
	sheet_free(out);
	*out = fresh;
	return 0;
}

int csv_write(const char *path, const Sheet *s)
{
	FILE *f;
	int max_r = -1, max_c = -1, r, c;

	f = fopen(path, "wb");
	if (!f)
		return -1;
	if (sheet_bounds(s, &max_r, &max_c)) {
		for (r = 0; r <= max_r; r++) {
			for (c = 0; c <= max_c; c++) {
				const Cell *cell = sheet_get(s, r, c);
				char disp[MAX_STR_LEN + 1];
				int quote = 0;
				const char *q;

				if (c > 0)
					fputc(',', f);
				if (!cell || cell->kind == CELL_EMPTY)
					continue;
				cell_format_display(cell, 0, disp, sizeof(disp));
				for (q = disp; *q; q++)
					if (*q == ',' || *q == '"' ||
					    *q == '\n' || *q == '\r')
						quote = 1;
				if (quote) {
					fputc('"', f);
					for (q = disp; *q; q++) {
						if (*q == '"')
							fputs("\"\"", f);
						else
							fputc((unsigned char)*q,
							      f);
					}
					fputc('"', f);
				} else {
					fputs(disp, f);
				}
			}
			fputc('\n', f);
		}
	}
	if (ferror(f)) {
		int saved = errno;

		fclose(f);
		errno = saved ? saved : EIO;
		return -1;
	}
	return fclose(f) ? -1 : 0;
}
