/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Sheets: cell references (A1 and R1C1), formula parser, function library,
 * dependency-driven recalculation with cycle detection, and number formatting.
 */
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "sheets.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef struct {
	uint8_t kind;		/* CELL_EMPTY .. CELL_ERR */
	uint8_t err;		/* ERR_* */
	double num;
	char str[MAX_STR_LEN + 1];
} EvalVal;

typedef struct {
	Sheet *sheet;
	const char *p;
	int depth;
} EvalCtx;

const char *err_string(int err)
{
	switch (err) {
	case ERR_DIV0:   return "#DIV/0!";
	case ERR_REF:    return "#REF!";
	case ERR_VALUE:  return "#VALUE!";
	case ERR_NAME:   return "#NAME?";
	case ERR_CIRC:   return "#CIRC!";
	case ERR_NUM:    return "#NUM!";
	case ERR_NA:     return "#N/A";
	default:         return "#ERR!";
	}
}

/* ---- column names & cell references ---- */

void col_name(int col, char *out, int room)
{
	if (room < 2 || col < 0 || col >= SHEET_COLS) {
		if (room > 0)
			out[0] = 0;
		return;
	}
	if (col < 26) {
		out[0] = (char)('A' + col);
		out[1] = 0;
	} else if (room >= 3) {
		out[0] = (char)('A' + (col / 26) - 1);
		out[1] = (char)('A' + (col % 26));
		out[2] = 0;
	}
}

int parse_col(const char *s, int *out_col)
{
	int c = 0, n = 0;

	while (n < 2 && isalpha((unsigned char)s[n])) {
		c = c * 26 + (toupper((unsigned char)s[n]) - 'A' + 1);
		n++;
	}
	if (n == 0 || isalpha((unsigned char)s[n]))
		return 0;
	c--;
	if (c < 0 || c >= SHEET_COLS)
		return 0;
	*out_col = c;
	return n;
}

void cell_ref_name(int row, int col, char *out, int room)
{
	char cn[4];

	col_name(col, cn, sizeof(cn));
	snprintf(out, (size_t)room, "%s%d", cn, row + 1);
}

static int is_ident_char(unsigned char ch)
{
	return isalnum(ch) || ch == '_';
}

int parse_cell_ref(const char *s, int *row, int *col,
		   int *abs_col, int *abs_row)
{
	const char *p = s;
	int ac = 0, ar = 0, c = 0, r = 0, n;

	if (*p == '$') {
		ac = 1;
		p++;
	}
	n = parse_col(p, &c);
	if (!n)
		return 0;
	p += n;
	if (*p == '$') {
		ar = 1;
		p++;
	}
	if (!isdigit((unsigned char)*p) || *p == '0')
		return 0;
	while (isdigit((unsigned char)*p)) {
		r = r * 10 + (*p - '0');
		if (r > SHEET_ROWS)
			return 0;
		p++;
	}
	if (is_ident_char((unsigned char)*p) || *p == '(')
		return 0;
	*row = r - 1;
	*col = c;
	if (abs_col)
		*abs_col = ac;
	if (abs_row)
		*abs_row = ar;
	return (int)(p - s);
}

int parse_range_ref(const char *s, CellRange *out)
{
	const char *p = s;
	int r0, c0, r1, c1, n;

	while (*p == ' ' || *p == '\t')
		p++;
	n = parse_cell_ref(p, &r0, &c0, 0, 0);
	if (!n)
		return 0;
	p += n;
	while (*p == ' ' || *p == '\t')
		p++;
	if (*p == ':') {
		p++;
		while (*p == ' ' || *p == '\t')
			p++;
		n = parse_cell_ref(p, &r1, &c1, 0, 0);
		if (!n)
			return 0;
		p += n;
	} else {
		r1 = r0;
		c1 = c0;
	}
	while (*p == ' ' || *p == '\t')
		p++;
	if (*p)
		return 0;
	out->r0 = r0 < r1 ? r0 : r1;
	out->r1 = r0 < r1 ? r1 : r0;
	out->c0 = c0 < c1 ? c0 : c1;
	out->c1 = c0 < c1 ? c1 : c0;
	return 1;
}

/* ---- formula reference rewriting (shift, insert/delete, R1C1) ---- */

static void buf_add(char *out, int room, int *len, const char *s, int n)
{
	if (*len + n >= room)
		n = room - 1 - *len;
	if (n > 0) {
		memcpy(out + *len, s, (size_t)n);
		*len += n;
	}
	out[*len] = 0;
}

static void buf_add_ref(char *out, int room, int *len,
			int row, int col, int ac, int ar)
{
	char tmp[16], cn[4];

	if (row < 0 || row >= SHEET_ROWS || col < 0 || col >= SHEET_COLS) {
		buf_add(out, room, len, "#REF!", 5);
		return;
	}
	col_name(col, cn, sizeof(cn));
	snprintf(tmp, sizeof(tmp), "%s%s%s%d",
		 ac ? "$" : "", cn, ar ? "$" : "", row + 1);
	buf_add(out, room, len, tmp, (int)strlen(tmp));
}

void formula_shift(const char *raw, int drow, int dcol, char *out, int room)
{
	const char *p = raw;
	int len = 0, in_str = 0;

	if (room <= 0)
		return;
	out[0] = 0;
	while (*p) {
		if (*p == '"') {
			in_str = !in_str;
			buf_add(out, room, &len, p++, 1);
			continue;
		}
		if (!in_str &&
		    (p == raw || !is_ident_char((unsigned char)p[-1]))) {
			int r, c, ac, ar, n;

			n = parse_cell_ref(p, &r, &c, &ac, &ar);
			if (n) {
				if (!ar)
					r += drow;
				if (!ac)
					c += dcol;
				buf_add_ref(out, room, &len, r, c, ac, ar);
				p += n;
				continue;
			}
		}
		buf_add(out, room, &len, p++, 1);
	}
}

static int adjust_coord(int v, int at, int delta, int limit)
{
	if (delta > 0) {
		if (v >= at)
			v++;
		return v >= limit ? -1 : v;
	}
	if (v == at)
		return -1;
	if (v > at)
		v--;
	return v;
}

/* Adjusts a range endpoint pair along the affected axis when deleting a row
 * or column: deleting an interior or boundary row/col shrinks the range unless
 * the range collapses to nothing. Returns 0 on success, -1 if #REF!. */
static int adjust_range_axis(int *a, int *b, int at, int delta, int limit)
{
	if (delta > 0) {
		*a = adjust_coord(*a, at, +1, limit);
		*b = adjust_coord(*b, at, +1, limit);
		return (*a < 0 || *b < 0) ? -1 : 0;
	}
	int swapped = *a > *b;
	int lo = swapped ? *b : *a;
	int hi = swapped ? *a : *b;

	if (lo == at && hi == at)
		return -1;
	if (lo == at) {
		hi--;
	} else if (hi == at) {
		hi--;
	} else {
		if (lo > at)
			lo--;
		if (hi > at)
			hi--;
	}
	*a = swapped ? hi : lo;
	*b = swapped ? lo : hi;
	return 0;
}

void formula_adjust(const char *raw, int is_col, int at, int delta,
		    char *out, int room)
{
	const char *p = raw;
	int len = 0, in_str = 0;

	if (room <= 0)
		return;
	out[0] = 0;
	while (*p) {
		if (*p == '"') {
			in_str = !in_str;
			buf_add(out, room, &len, p++, 1);
			continue;
		}
		if (!in_str &&
		    (p == raw || !is_ident_char((unsigned char)p[-1]))) {
			int r1, c1, ac1, ar1, n1;

			n1 = parse_cell_ref(p, &r1, &c1, &ac1, &ar1);
			if (n1) {
				if (p[n1] == ':') {
					int r2, c2, ac2, ar2, n2;

					n2 = parse_cell_ref(p + n1 + 1,
							    &r2, &c2,
							    &ac2, &ar2);
					if (n2) {
						int bad;

						if (is_col)
							bad = adjust_range_axis(
								&c1, &c2, at,
								delta,
								SHEET_COLS);
						else
							bad = adjust_range_axis(
								&r1, &r2, at,
								delta,
								SHEET_ROWS);
						if (bad) {
							buf_add(out, room, &len,
								"#REF!", 5);
						} else {
							buf_add_ref(out, room,
								    &len,
								    r1, c1,
								    ac1, ar1);
							buf_add(out, room, &len,
								":", 1);
							buf_add_ref(out, room,
								    &len,
								    r2, c2,
								    ac2, ar2);
						}
						p += n1 + 1 + n2;
						continue;
					}
				}
				if (is_col)
					c1 = adjust_coord(c1, at, delta,
							  SHEET_COLS);
				else
					r1 = adjust_coord(r1, at, delta,
							  SHEET_ROWS);
				buf_add_ref(out, room, &len, r1, c1, ac1, ar1);
				p += n1;
				continue;
			}
		}
		buf_add(out, room, &len, p++, 1);
	}
}

void formula_a1_to_r1c1(const char *expr, int base_r, int base_c,
			char *out, int room)
{
	const char *p = expr;
	int len = 0, in_str = 0;

	if (room <= 0)
		return;
	out[0] = 0;
	while (*p) {
		if (*p == '"') {
			in_str = !in_str;
			buf_add(out, room, &len, p++, 1);
			continue;
		}
		if (!in_str &&
		    (p == expr || !is_ident_char((unsigned char)p[-1]))) {
			int r, c, ac, ar, n;

			n = parse_cell_ref(p, &r, &c, &ac, &ar);
			if (n) {
				char tmp[32];
				int k = 0;

				if (ar)
					k += snprintf(tmp + k,
						      sizeof(tmp) - (size_t)k,
						      "R%d", r + 1);
				else if (r == base_r)
					k += snprintf(tmp + k,
						      sizeof(tmp) - (size_t)k,
						      "R");
				else
					k += snprintf(tmp + k,
						      sizeof(tmp) - (size_t)k,
						      "R[%d]", r - base_r);
				if (ac)
					k += snprintf(tmp + k,
						      sizeof(tmp) - (size_t)k,
						      "C%d", c + 1);
				else if (c == base_c)
					k += snprintf(tmp + k,
						      sizeof(tmp) - (size_t)k,
						      "C");
				else
					k += snprintf(tmp + k,
						      sizeof(tmp) - (size_t)k,
						      "C[%d]", c - base_c);
				buf_add(out, room, &len, tmp, k);
				p += n;
				continue;
			}
		}
		buf_add(out, room, &len, p++, 1);
	}
}

/* Parses one R or C component of an R1C1 reference. Returns chars consumed. */
static int parse_rc_part(const char *s, int base, int *out_idx, int *out_abs)
{
	const char *p = s;

	if (*p == '[') {
		char *end = 0;
		long off = strtol(p + 1, &end, 10);

		if (end == p + 1 || *end != ']')
			return 0;
		*out_idx = base + (int)off;
		*out_abs = 0;
		return (int)(end + 1 - s);
	}
	if (isdigit((unsigned char)*p) && *p != '0') {
		char *end = 0;
		long v = strtol(p, &end, 10);

		if (end == p || v < 1 || v > 10000)
			return 0;
		*out_idx = (int)v - 1;
		*out_abs = 1;
		return (int)(end - s);
	}
	*out_idx = base;
	*out_abs = 0;
	return 0;
}

void formula_r1c1_to_a1(const char *expr, int base_r, int base_c,
			char *out, int room)
{
	const char *p = expr;
	int len = 0, in_str = 0;

	if (room <= 0)
		return;
	out[0] = 0;
	while (*p) {
		if (*p == '"') {
			in_str = !in_str;
			buf_add(out, room, &len, p++, 1);
			continue;
		}
		if (!in_str && (*p == 'R' || *p == 'r') &&
		    (p == expr || !is_ident_char((unsigned char)p[-1]))) {
			const char *q = p + 1;
			int r, c, ar, ac, nr, nc;

			nr = parse_rc_part(q, base_r, &r, &ar);
			if (q[nr] == 'C' || q[nr] == 'c') {
				const char *cq = q + nr + 1;

				nc = parse_rc_part(cq, base_c, &c, &ac);
				if (!is_ident_char((unsigned char)cq[nc]) &&
				    cq[nc] != '(') {
					buf_add_ref(out, room, &len,
						    r, c, ac, ar);
					p = cq + nc;
					continue;
				}
			}
		}
		buf_add(out, room, &len, p++, 1);
	}
}

/* ---- evaluation helpers ---- */

static EvalVal v_empty(void)
{
	EvalVal v;

	memset(&v, 0, sizeof(v));
	v.kind = CELL_EMPTY;
	return v;
}

static EvalVal v_num(double x)
{
	EvalVal v;

	memset(&v, 0, sizeof(v));
	if (isnan(x) || isinf(x)) {
		v.kind = CELL_ERR;
		v.err = ERR_NUM;
		return v;
	}
	v.kind = CELL_NUM;
	v.num = x == 0.0 ? 0.0 : x;
	return v;
}

static EvalVal v_bool(int b)
{
	EvalVal v;

	memset(&v, 0, sizeof(v));
	v.kind = CELL_BOOL;
	v.num = b ? 1.0 : 0.0;
	return v;
}

static EvalVal v_text(const char *s)
{
	EvalVal v;

	memset(&v, 0, sizeof(v));
	v.kind = CELL_TEXT;
	snprintf(v.str, sizeof(v.str), "%s", s ? s : "");
	return v;
}

static EvalVal v_err(int err)
{
	EvalVal v;

	memset(&v, 0, sizeof(v));
	v.kind = CELL_ERR;
	v.err = (uint8_t)err;
	return v;
}

static EvalVal cell_to_val(Sheet *s, int row, int col, int depth)
{
	Cell *c;

	if (row < 0 || row >= SHEET_ROWS || col < 0 || col >= SHEET_COLS)
		return v_err(ERR_REF);
	c = sheet_get(s, row, col);
	if (!c)
		return v_empty();
	if (c->is_formula) {
		if (c->eval_state == 1)
			return v_err(ERR_CIRC);
		if (c->eval_state == 0)
			eval_cell(s, c, depth + 1);
	}
	switch (c->kind) {
	case CELL_EMPTY:
		return v_empty();
	case CELL_NUM:
		return v_num(c->num);
	case CELL_BOOL:
		return v_bool(c->num != 0.0);
	case CELL_ERR:
		return v_err(c->err);
	case CELL_TEXT:
		if (c->is_formula)
			return v_text(c->str ? c->str : "");
		return v_text(c->raw ? (c->raw[0] == '\'' ? c->raw + 1 : c->raw)
				     : "");
	}
	return v_empty();
}

static int val_to_num(EvalVal v, double *out, int *err)
{
	char *end = 0;
	double x;

	switch (v.kind) {
	case CELL_ERR:
		*err = v.err;
		return 0;
	case CELL_EMPTY:
		*out = 0.0;
		return 1;
	case CELL_NUM:
	case CELL_BOOL:
		*out = v.num;
		return 1;
	case CELL_TEXT:
		if (!v.str[0]) {
			*out = 0.0;
			return 1;
		}
		errno = 0;
		x = strtod(v.str, &end);
		while (end && (*end == ' ' || *end == '\t'))
			end++;
		if (end == v.str || !end || *end != 0 || errno == ERANGE ||
		    isnan(x) || isinf(x)) {
			*err = ERR_VALUE;
			return 0;
		}
		*out = x == 0.0 ? 0.0 : x;
		return 1;
	}
	*err = ERR_VALUE;
	return 0;
}

static int val_to_bool(EvalVal v, int *out, int *err)
{
	switch (v.kind) {
	case CELL_ERR:
		*err = v.err;
		return 0;
	case CELL_EMPTY:
		*out = 0;
		return 1;
	case CELL_NUM:
	case CELL_BOOL:
		*out = v.num != 0.0;
		return 1;
	case CELL_TEXT:
		if (!strcasecmp(v.str, "TRUE")) {
			*out = 1;
			return 1;
		}
		if (!strcasecmp(v.str, "FALSE")) {
			*out = 0;
			return 1;
		}
		*err = ERR_VALUE;
		return 0;
	}
	*err = ERR_VALUE;
	return 0;
}

static void val_to_str(EvalVal v, char *out, int room)
{
	switch (v.kind) {
	case CELL_EMPTY:
		out[0] = 0;
		break;
	case CELL_NUM:
		snprintf(out, (size_t)room, "%.10g", v.num == 0.0 ? 0.0 : v.num);
		break;
	case CELL_BOOL:
		snprintf(out, (size_t)room, "%s", v.num != 0.0 ? "TRUE" : "FALSE");
		break;
	case CELL_TEXT:
		snprintf(out, (size_t)room, "%s", v.str);
		break;
	case CELL_ERR:
		snprintf(out, (size_t)room, "%s", err_string(v.err));
		break;
	}
}

static int val_compare(EvalVal a, EvalVal b)
{
	/* Normalize empty against the other operand's type. */
	if (a.kind == CELL_EMPTY && b.kind == CELL_EMPTY)
		return 0;
	if (a.kind == CELL_EMPTY) {
		if (b.kind == CELL_NUM)
			a = v_num(0.0);
		else if (b.kind == CELL_TEXT)
			a = v_text("");
		else if (b.kind == CELL_BOOL)
			a = v_bool(0);
	} else if (b.kind == CELL_EMPTY) {
		if (a.kind == CELL_NUM)
			b = v_num(0.0);
		else if (a.kind == CELL_TEXT)
			b = v_text("");
		else if (a.kind == CELL_BOOL)
			b = v_bool(0);
	}
	if (a.kind == b.kind) {
		if (a.kind == CELL_NUM || a.kind == CELL_BOOL)
			return a.num < b.num ? -1 : a.num > b.num ? 1 : 0;
		if (a.kind == CELL_TEXT)
			return strcasecmp(a.str, b.str);
		return 0;
	}
	/* Type order: number < text < bool. */
	int oa = a.kind == CELL_NUM ? 0 : a.kind == CELL_TEXT ? 1 : 2;
	int ob = b.kind == CELL_NUM ? 0 : b.kind == CELL_TEXT ? 1 : 2;

	return oa < ob ? -1 : 1;
}

/* ---- recursive-descent parser ---- */

static void skip_ws(EvalCtx *ctx)
{
	while (*ctx->p == ' ' || *ctx->p == '\t')
		ctx->p++;
}

static EvalVal parse_expr(EvalCtx *ctx, int active);

/* Tries to consume a range argument REF1:REF2 followed by ',' or ')'. */
static int try_parse_range_arg(EvalCtx *ctx, CellRange *out)
{
	const char *save = ctx->p;
	int r0, c0, r1, c1, n1, n2;

	skip_ws(ctx);
	n1 = parse_cell_ref(ctx->p, &r0, &c0, 0, 0);
	if (!n1) {
		ctx->p = save;
		return 0;
	}
	ctx->p += n1;
	skip_ws(ctx);
	if (*ctx->p != ':') {
		ctx->p = save;
		return 0;
	}
	ctx->p++;
	skip_ws(ctx);
	n2 = parse_cell_ref(ctx->p, &r1, &c1, 0, 0);
	if (!n2) {
		ctx->p = save;
		return 0;
	}
	ctx->p += n2;
	skip_ws(ctx);
	if (*ctx->p != ',' && *ctx->p != ')') {
		ctx->p = save;
		return 0;
	}
	out->r0 = r0 < r1 ? r0 : r1;
	out->r1 = r0 < r1 ? r1 : r0;
	out->c0 = c0 < c1 ? c0 : c1;
	out->c1 = c0 < c1 ? c1 : c0;
	return 1;
}

/* Matches a SUMIF/COUNTIF criterion against a cell value. */
static int match_criteria(EvalVal cell, EvalVal crit)
{
	char cstr[MAX_STR_LEN + 1];
	const char *p;
	int op = 0;	/* 0:=, 1:<>, 2:<, 3:<=, 4:>, 5:>= */
	EvalVal rhs;
	double x;
	char *end = 0;

	if (crit.kind == CELL_NUM || crit.kind == CELL_BOOL ||
	    crit.kind == CELL_EMPTY)
		return cell.kind != CELL_ERR && val_compare(cell, crit) == 0;
	val_to_str(crit, cstr, sizeof(cstr));
	p = cstr;
	if (!strncmp(p, "<>", 2) || !strncmp(p, "!=", 2)) {
		op = 1;
		p += 2;
	} else if (!strncmp(p, "<=", 2)) {
		op = 3;
		p += 2;
	} else if (!strncmp(p, ">=", 2)) {
		op = 5;
		p += 2;
	} else if (*p == '<') {
		op = 2;
		p++;
	} else if (*p == '>') {
		op = 4;
		p++;
	} else if (*p == '=') {
		op = 0;
		p++;
	}
	while (*p == ' ' || *p == '\t')
		p++;
	errno = 0;
	x = strtod(p, &end);
	if (*p && end != p && *end == 0 && errno != ERANGE &&
	    !isnan(x) && !isinf(x))
		rhs = v_num(x);
	else
		rhs = v_text(p);
	if (cell.kind == CELL_ERR)
		return 0;
	/* Empty cells don't match numeric inequalities. */
	if (cell.kind == CELL_EMPTY && op >= 2)
		return 0;
	{
		int cmp = val_compare(cell, rhs);

		switch (op) {
		case 0: return cmp == 0;
		case 1: return cmp != 0;
		case 2: return cmp < 0;
		case 3: return cmp <= 0;
		case 4: return cmp > 0;
		case 5: return cmp >= 0;
		}
	}
	return 0;
}

static int cmp_double(const void *va, const void *vb)
{
	double a = *(const double *)va, b = *(const double *)vb;

	return a < b ? -1 : a > b ? 1 : 0;
}

typedef struct {
	int is_range;
	CellRange range;
	EvalVal val;
} FnArg;

/* Parses a comma-separated argument list (up to max_args) after '('. */
static int parse_args(EvalCtx *ctx, int active, FnArg *args, int max_args,
		      int *argc, int allow_ranges)
{
	*argc = 0;
	skip_ws(ctx);
	if (*ctx->p == ')') {
		ctx->p++;
		return 1;
	}
	for (;;) {
		CellRange rng;

		if (*argc >= max_args)
			return 0;
		if (allow_ranges && try_parse_range_arg(ctx, &rng)) {
			args[*argc].is_range = 1;
			args[*argc].range = rng;
			args[*argc].val = v_empty();
		} else {
			args[*argc].is_range = 0;
			args[*argc].val = parse_expr(ctx, active);
		}
		(*argc)++;
		skip_ws(ctx);
		if (*ctx->p == ',') {
			ctx->p++;
			continue;
		}
		if (*ctx->p == ')') {
			ctx->p++;
			return 1;
		}
		return 0;
	}
}

/* Evaluates IF(cond, then_expr [, else_expr]) with short-circuiting. */
static EvalVal eval_fn_if(EvalCtx *ctx, int active)
{
	EvalVal cond, res;
	int take = 0, err = 0;

	cond = parse_expr(ctx, active);
	skip_ws(ctx);
	if (*ctx->p != ',')
		return v_err(ERR_SYNTAX);
	ctx->p++;
	if (active) {
		if (!val_to_bool(cond, &take, &err)) {
			/* Still parse remaining args for syntax validity. */
			parse_expr(ctx, 0);
			skip_ws(ctx);
			if (*ctx->p == ',') {
				ctx->p++;
				parse_expr(ctx, 0);
			}
			skip_ws(ctx);
			if (*ctx->p != ')')
				return v_err(ERR_SYNTAX);
			ctx->p++;
			return v_err(err);
		}
	}
	res = parse_expr(ctx, active && take);
	skip_ws(ctx);
	if (*ctx->p == ',') {
		EvalVal els;

		ctx->p++;
		els = parse_expr(ctx, active && !take);
		if (active && !take)
			res = els;
	} else if (active && !take) {
		res = v_bool(0);
	}
	skip_ws(ctx);
	if (*ctx->p != ')')
		return v_err(ERR_SYNTAX);
	ctx->p++;
	return active ? res : v_empty();
}

static EvalVal eval_function(EvalCtx *ctx, const char *name, int active)
{
	FnArg args[32];
	int argc = 0, i, r, c;

	if (!strcasecmp(name, "IF"))
		return eval_fn_if(ctx, active);

	if (!parse_args(ctx, active, args, 32, &argc, 1))
		return v_err(ERR_SYNTAX);
	if (!active)
		return v_empty();

	/* ---- Logic / info functions ---- */
	if (!strcasecmp(name, "IFERROR")) {
		if (argc != 2 || args[0].is_range || args[1].is_range)
			return v_err(ERR_VALUE);
		return args[0].val.kind == CELL_ERR ? args[1].val : args[0].val;
	}
	if (!strcasecmp(name, "ISERROR")) {
		if (argc != 1 || args[0].is_range)
			return v_err(ERR_VALUE);
		return v_bool(args[0].val.kind == CELL_ERR);
	}
	if (!strcasecmp(name, "ISBLANK")) {
		if (argc != 1 || args[0].is_range)
			return v_err(ERR_VALUE);
		return v_bool(args[0].val.kind == CELL_EMPTY);
	}
	if (!strcasecmp(name, "ISNUMBER")) {
		if (argc != 1 || args[0].is_range)
			return v_err(ERR_VALUE);
		return v_bool(args[0].val.kind == CELL_NUM);
	}
	if (!strcasecmp(name, "ISTEXT")) {
		if (argc != 1 || args[0].is_range)
			return v_err(ERR_VALUE);
		return v_bool(args[0].val.kind == CELL_TEXT);
	}
	if (!strcasecmp(name, "NOT")) {
		int b = 0, err = 0;

		if (argc != 1 || args[0].is_range)
			return v_err(ERR_VALUE);
		if (!val_to_bool(args[0].val, &b, &err))
			return v_err(err);
		return v_bool(!b);
	}
	if (!strcasecmp(name, "AND") || !strcasecmp(name, "OR")) {
		int is_and = !strcasecmp(name, "AND");
		int res = is_and ? 1 : 0, any = 0;

		if (argc < 1)
			return v_err(ERR_VALUE);
		for (i = 0; i < argc; i++) {
			if (args[i].is_range) {
				for (r = args[i].range.r0;
				     r <= args[i].range.r1; r++) {
					for (c = args[i].range.c0;
					     c <= args[i].range.c1; c++) {
						EvalVal v = cell_to_val(
							ctx->sheet, r, c,
							ctx->depth);
						int b = 0, err = 0;

						if (v.kind == CELL_ERR)
							return v;
						if (v.kind == CELL_EMPTY ||
						    v.kind == CELL_TEXT)
							continue;
						if (!val_to_bool(v, &b, &err))
							return v_err(err);
						any = 1;
						res = is_and ? (res && b)
							     : (res || b);
					}
				}
			} else {
				int b = 0, err = 0;

				if (!val_to_bool(args[i].val, &b, &err))
					return v_err(err);
				any = 1;
				res = is_and ? (res && b) : (res || b);
			}
		}
		return any ? v_bool(res) : v_err(ERR_VALUE);
	}

	/* ---- Aggregation functions ---- */
	if (!strcasecmp(name, "SUM") || !strcasecmp(name, "AVERAGE") ||
	    !strcasecmp(name, "AVG") || !strcasecmp(name, "MIN") ||
	    !strcasecmp(name, "MAX") || !strcasecmp(name, "COUNT") ||
	    !strcasecmp(name, "COUNTA") || !strcasecmp(name, "PRODUCT") ||
	    !strcasecmp(name, "MEDIAN") || !strcasecmp(name, "STDEV")) {
		int is_sum = !strcasecmp(name, "SUM");
		int is_avg = !strcasecmp(name, "AVERAGE") ||
			     !strcasecmp(name, "AVG");
		int is_min = !strcasecmp(name, "MIN");
		int is_max = !strcasecmp(name, "MAX");
		int is_cnt = !strcasecmp(name, "COUNT");
		int is_cnta = !strcasecmp(name, "COUNTA");
		int is_prod = !strcasecmp(name, "PRODUCT");
		int is_med = !strcasecmp(name, "MEDIAN");
		int is_sd = !strcasecmp(name, "STDEV");
		double sum = 0.0, prod = 1.0, mn = 0.0, mx = 0.0;
		double *vals = 0;
		int vcap = 0, count = 0;

		if (argc < 1)
			return v_err(ERR_VALUE);
		for (i = 0; i < argc; i++) {
			if (args[i].is_range) {
				for (r = args[i].range.r0;
				     r <= args[i].range.r1; r++) {
					for (c = args[i].range.c0;
					     c <= args[i].range.c1; c++) {
						EvalVal v = cell_to_val(
							ctx->sheet, r, c,
							ctx->depth);

						if (is_cnta) {
							if (v.kind != CELL_EMPTY)
								count++;
							continue;
						}
						if (is_cnt) {
							if (v.kind == CELL_NUM)
								count++;
							continue;
						}
						if (v.kind == CELL_ERR) {
							free(vals);
							return v;
						}
						if (v.kind != CELL_NUM)
							continue;
						if (count == 0)
							mn = mx = v.num;
						else {
							if (v.num < mn)
								mn = v.num;
							if (v.num > mx)
								mx = v.num;
						}
						sum += v.num;
						prod *= v.num;
						if (is_med || is_sd) {
							if (count == vcap) {
								int nc = vcap ? vcap * 2 : 32;
								double *nv = realloc(vals, (size_t)nc * sizeof(*nv));

								if (!nv) {
									free(vals);
									return v_err(ERR_NUM);
								}
								vals = nv;
								vcap = nc;
							}
							vals[count] = v.num;
						}
						count++;
					}
				}
			} else {
				EvalVal v = args[i].val;
				double x = 0.0;
				int err = 0;

				if (is_cnta) {
					if (v.kind != CELL_EMPTY)
						count++;
					continue;
				}
				if (is_cnt) {
					if (v.kind == CELL_NUM ||
					    v.kind == CELL_BOOL)
						count++;
					continue;
				}
				if (!val_to_num(v, &x, &err)) {
					free(vals);
					return v_err(err);
				}
				if (count == 0)
					mn = mx = x;
				else {
					if (x < mn)
						mn = x;
					if (x > mx)
						mx = x;
				}
				sum += x;
				prod *= x;
				if (is_med || is_sd) {
					if (count == vcap) {
						int nc = vcap ? vcap * 2 : 32;
						double *nv = realloc(vals, (size_t)nc * sizeof(*nv));

						if (!nv) {
							free(vals);
							return v_err(ERR_NUM);
						}
						vals = nv;
						vcap = nc;
					}
					vals[count] = x;
				}
				count++;
			}
		}
		if (is_cnt || is_cnta) {
			free(vals);
			return v_num((double)count);
		}
		if (is_sum) {
			free(vals);
			return v_num(sum);
		}
		if (is_prod) {
			free(vals);
			return v_num(count ? prod : 0.0);
		}
		if (is_avg) {
			free(vals);
			return count ? v_num(sum / count) : v_err(ERR_DIV0);
		}
		if (is_min) {
			free(vals);
			return v_num(count ? mn : 0.0);
		}
		if (is_max) {
			free(vals);
			return v_num(count ? mx : 0.0);
		}
		if (is_med) {
			double m;

			if (!count) {
				free(vals);
				return v_err(ERR_NUM);
			}
			qsort(vals, (size_t)count, sizeof(*vals), cmp_double);
			m = (count & 1) ? vals[count / 2]
					: 0.5 * (vals[count / 2 - 1] +
						 vals[count / 2]);
			free(vals);
			return v_num(m);
		}
		if (is_sd) {
			double mean, ss = 0.0;

			if (count < 2) {
				free(vals);
				return v_err(ERR_DIV0);
			}
			mean = sum / count;
			for (i = 0; i < count; i++) {
				double d = vals[i] - mean;

				ss += d * d;
			}
			free(vals);
			return v_num(sqrt(ss / (count - 1)));
		}
	}

	if (!strcasecmp(name, "COUNTBLANK")) {
		int blanks = 0;

		if (argc != 1 || !args[0].is_range)
			return v_err(ERR_VALUE);
		for (r = args[0].range.r0; r <= args[0].range.r1; r++) {
			for (c = args[0].range.c0; c <= args[0].range.c1; c++) {
				EvalVal v = cell_to_val(ctx->sheet, r, c,
							ctx->depth);

				if (v.kind == CELL_EMPTY ||
				    (v.kind == CELL_TEXT && !v.str[0]))
					blanks++;
			}
		}
		return v_num((double)blanks);
	}

	if (!strcasecmp(name, "COUNTIF")) {
		int hits = 0;

		if (argc != 2 || !args[0].is_range || args[1].is_range)
			return v_err(ERR_VALUE);
		if (args[1].val.kind == CELL_ERR)
			return args[1].val;
		for (r = args[0].range.r0; r <= args[0].range.r1; r++) {
			for (c = args[0].range.c0; c <= args[0].range.c1; c++) {
				EvalVal v = cell_to_val(ctx->sheet, r, c,
							ctx->depth);

				if (match_criteria(v, args[1].val))
					hits++;
			}
		}
		return v_num((double)hits);
	}

	if (!strcasecmp(name, "SUMIF")) {
		CellRange sr;
		double total = 0.0;

		if ((argc != 2 && argc != 3) || !args[0].is_range ||
		    args[1].is_range || (argc == 3 && !args[2].is_range))
			return v_err(ERR_VALUE);
		if (args[1].val.kind == CELL_ERR)
			return args[1].val;
		sr = argc == 3 ? args[2].range : args[0].range;
		for (r = args[0].range.r0; r <= args[0].range.r1; r++) {
			for (c = args[0].range.c0; c <= args[0].range.c1; c++) {
				EvalVal v = cell_to_val(ctx->sheet, r, c,
							ctx->depth);

				if (match_criteria(v, args[1].val)) {
					int tr = sr.r0 + (r - args[0].range.r0);
					int tc = sr.c0 + (c - args[0].range.c0);
					EvalVal sv = cell_to_val(ctx->sheet,
								 tr, tc,
								 ctx->depth);

					if (sv.kind == CELL_ERR)
						return sv;
					if (sv.kind == CELL_NUM)
						total += sv.num;
				}
			}
		}
		return v_num(total);
	}

	/* ---- Lookup functions ---- */
	if (!strcasecmp(name, "VLOOKUP")) {
		CellRange tbl;
		double col_idx = 0.0;
		int approx = 1, err = 0, ci, best = -1;

		if ((argc != 3 && argc != 4) || args[0].is_range ||
		    !args[1].is_range || args[2].is_range ||
		    (argc == 4 && args[3].is_range))
			return v_err(ERR_VALUE);
		if (args[0].val.kind == CELL_ERR)
			return args[0].val;
		if (!val_to_num(args[2].val, &col_idx, &err))
			return v_err(err);
		if (argc == 4 && !val_to_bool(args[3].val, &approx, &err))
			return v_err(err);
		tbl = args[1].range;
		ci = (int)floor(col_idx);
		if (ci < 1)
			return v_err(ERR_VALUE);
		if (tbl.c0 + ci - 1 > tbl.c1)
			return v_err(ERR_REF);
		for (r = tbl.r0; r <= tbl.r1; r++) {
			EvalVal kv = cell_to_val(ctx->sheet, r, tbl.c0,
						 ctx->depth);
			int cmp;

			if (kv.kind == CELL_ERR)
				continue;
			cmp = val_compare(kv, args[0].val);
			if (cmp == 0) {
				best = r;
				break;
			}
			if (approx && kv.kind == args[0].val.kind && cmp < 0)
				best = r;
		}
		if (best < 0)
			return v_err(ERR_NA);
		return cell_to_val(ctx->sheet, best, tbl.c0 + ci - 1,
				   ctx->depth);
	}

	if (!strcasecmp(name, "INDEX")) {
		CellRange rng;
		double rn = 1.0, cn = 1.0;
		int err = 0, ri, ci;

		if ((argc != 2 && argc != 3) || !args[0].is_range ||
		    args[1].is_range || (argc == 3 && args[2].is_range))
			return v_err(ERR_VALUE);
		if (!val_to_num(args[1].val, &rn, &err))
			return v_err(err);
		if (argc == 3 && !val_to_num(args[2].val, &cn, &err))
			return v_err(err);
		rng = args[0].range;
		ri = (int)floor(rn);
		ci = (int)floor(cn);
		if (argc == 2 && rng.r0 == rng.r1) {
			/* 1-row vector: second arg is column index. */
			ci = ri;
			ri = 1;
		}
		if (ri < 1 || ci < 1 ||
		    rng.r0 + ri - 1 > rng.r1 || rng.c0 + ci - 1 > rng.c1)
			return v_err(ERR_REF);
		return cell_to_val(ctx->sheet, rng.r0 + ri - 1,
				   rng.c0 + ci - 1, ctx->depth);
	}

	if (!strcasecmp(name, "MATCH")) {
		CellRange rng;
		double mt = 1.0;
		int err = 0, mtype, idx = 0, best = 0;

		if ((argc != 2 && argc != 3) || args[0].is_range ||
		    !args[1].is_range || (argc == 3 && args[2].is_range))
			return v_err(ERR_VALUE);
		if (args[0].val.kind == CELL_ERR)
			return args[0].val;
		if (argc == 3 && !val_to_num(args[2].val, &mt, &err))
			return v_err(err);
		mtype = mt < 0 ? -1 : mt > 0 ? 1 : 0;
		rng = args[1].range;
		if (rng.r0 != rng.r1 && rng.c0 != rng.c1)
			return v_err(ERR_VALUE);
		for (r = rng.r0; r <= rng.r1; r++) {
			for (c = rng.c0; c <= rng.c1; c++) {
				EvalVal kv = cell_to_val(ctx->sheet, r, c,
							 ctx->depth);
				int cmp;

				idx++;
				if (kv.kind == CELL_ERR)
					continue;
				cmp = val_compare(kv, args[0].val);
				if (cmp == 0)
					return v_num((double)idx);
				if (mtype == 1 && cmp < 0)
					best = idx;
				else if (mtype == -1 && cmp > 0)
					best = idx;
			}
		}
		return best > 0 ? v_num((double)best) : v_err(ERR_NA);
	}

	/* ---- Math functions ---- */
	if (!strcasecmp(name, "PI")) {
		if (argc != 0)
			return v_err(ERR_VALUE);
		return v_num(M_PI);
	}
	if (!strcasecmp(name, "ABS") || !strcasecmp(name, "SQRT") ||
	    !strcasecmp(name, "FLOOR") || !strcasecmp(name, "INT") ||
	    !strcasecmp(name, "CEIL") || !strcasecmp(name, "CEILING") ||
	    !strcasecmp(name, "EXP") || !strcasecmp(name, "LN") ||
	    !strcasecmp(name, "LOG10") || !strcasecmp(name, "SIN") ||
	    !strcasecmp(name, "COS") || !strcasecmp(name, "TAN") ||
	    !strcasecmp(name, "SIGN")) {
		double x = 0.0;
		int err = 0;

		if (argc != 1 || args[0].is_range)
			return v_err(ERR_VALUE);
		if (!val_to_num(args[0].val, &x, &err))
			return v_err(err);
		if (!strcasecmp(name, "ABS"))     return v_num(fabs(x));
		if (!strcasecmp(name, "FLOOR") ||
		    !strcasecmp(name, "INT"))     return v_num(floor(x));
		if (!strcasecmp(name, "CEIL") ||
		    !strcasecmp(name, "CEILING")) return v_num(ceil(x));
		if (!strcasecmp(name, "EXP"))     return v_num(exp(x));
		if (!strcasecmp(name, "SIN"))     return v_num(sin(x));
		if (!strcasecmp(name, "COS"))     return v_num(cos(x));
		if (!strcasecmp(name, "TAN"))     return v_num(tan(x));
		if (!strcasecmp(name, "SIGN"))
			return v_num(x > 0 ? 1.0 : x < 0 ? -1.0 : 0.0);
		if (!strcasecmp(name, "SQRT"))
			return x < 0 ? v_err(ERR_NUM) : v_num(sqrt(x));
		if (!strcasecmp(name, "LN"))
			return x <= 0 ? v_err(ERR_NUM) : v_num(log(x));
		return x <= 0 ? v_err(ERR_NUM) : v_num(log10(x));
	}
	if (!strcasecmp(name, "ROUND")) {
		double x = 0.0, d = 0.0, p10;
		int err = 0, digits;

		if ((argc != 1 && argc != 2) || args[0].is_range ||
		    (argc == 2 && args[1].is_range))
			return v_err(ERR_VALUE);
		if (!val_to_num(args[0].val, &x, &err))
			return v_err(err);
		if (argc == 2 && !val_to_num(args[1].val, &d, &err))
			return v_err(err);
		digits = (int)trunc(d);
		if (digits > 12)
			digits = 12;
		if (digits < -12)
			digits = -12;
		p10 = pow(10.0, (double)digits);
		return v_num(round(x * p10) / p10);
	}
	if (!strcasecmp(name, "MOD") || !strcasecmp(name, "POWER") ||
	    !strcasecmp(name, "LOG")) {
		double a = 0.0, b = 10.0;
		int err = 0;

		if ((!strcasecmp(name, "LOG") && (argc != 1 && argc != 2)) ||
		    (strcasecmp(name, "LOG") && argc != 2) ||
		    args[0].is_range || (argc == 2 && args[1].is_range))
			return v_err(ERR_VALUE);
		if (!val_to_num(args[0].val, &a, &err))
			return v_err(err);
		if (argc == 2 && !val_to_num(args[1].val, &b, &err))
			return v_err(err);
		if (!strcasecmp(name, "MOD")) {
			double rem;

			if (b == 0.0)
				return v_err(ERR_DIV0);
			rem = fmod(a, b);
			if (rem != 0.0 && ((rem < 0) != (b < 0)))
				rem += b;
			return v_num(rem);
		}
		if (!strcasecmp(name, "POWER")) {
			if (a == 0.0 && b < 0.0)
				return v_err(ERR_DIV0);
			return v_num(pow(a, b));
		}
		if (a <= 0.0 || b <= 0.0 || b == 1.0)
			return v_err(ERR_NUM);
		return v_num(log(a) / log(b));
	}

	/* ---- Text functions ---- */
	if (!strcasecmp(name, "LEN") || !strcasecmp(name, "UPPER") ||
	    !strcasecmp(name, "LOWER") || !strcasecmp(name, "TRIM") ||
	    !strcasecmp(name, "VALUE")) {
		char sbuf[MAX_STR_LEN + 1];

		if (argc != 1 || args[0].is_range)
			return v_err(ERR_VALUE);
		if (args[0].val.kind == CELL_ERR)
			return args[0].val;
		val_to_str(args[0].val, sbuf, sizeof(sbuf));
		if (!strcasecmp(name, "LEN"))
			return v_num((double)strlen(sbuf));
		if (!strcasecmp(name, "UPPER")) {
			for (i = 0; sbuf[i]; i++)
				sbuf[i] = (char)toupper((unsigned char)sbuf[i]);
			return v_text(sbuf);
		}
		if (!strcasecmp(name, "LOWER")) {
			for (i = 0; sbuf[i]; i++)
				sbuf[i] = (char)tolower((unsigned char)sbuf[i]);
			return v_text(sbuf);
		}
		if (!strcasecmp(name, "TRIM")) {
			char out[MAX_STR_LEN + 1];
			int k = 0, sp = 0;
			const char *p = sbuf;

			while (*p == ' ' || *p == '\t')
				p++;
			while (*p && k < MAX_STR_LEN) {
				if (*p == ' ' || *p == '\t') {
					sp = 1;
				} else {
					if (sp && k > 0 && k < MAX_STR_LEN)
						out[k++] = ' ';
					sp = 0;
					if (k < MAX_STR_LEN)
						out[k++] = *p;
				}
				p++;
			}
			out[k] = 0;
			return v_text(out);
		}
		{
			double x = 0.0;
			int err = 0;

			if (!val_to_num(v_text(sbuf), &x, &err))
				return v_err(err);
			return v_num(x);
		}
	}
	if (!strcasecmp(name, "LEFT") || !strcasecmp(name, "RIGHT")) {
		char sbuf[MAX_STR_LEN + 1], out[MAX_STR_LEN + 1];
		double dn = 1.0;
		int err = 0, n, slen;

		if ((argc != 1 && argc != 2) || args[0].is_range ||
		    (argc == 2 && args[1].is_range))
			return v_err(ERR_VALUE);
		if (args[0].val.kind == CELL_ERR)
			return args[0].val;
		if (argc == 2 && !val_to_num(args[1].val, &dn, &err))
			return v_err(err);
		n = (int)floor(dn);
		if (n < 0)
			return v_err(ERR_VALUE);
		val_to_str(args[0].val, sbuf, sizeof(sbuf));
		slen = (int)strlen(sbuf);
		if (n > slen)
			n = slen;
		if (!strcasecmp(name, "LEFT")) {
			memcpy(out, sbuf, (size_t)n);
			out[n] = 0;
		} else {
			memcpy(out, sbuf + slen - n, (size_t)n);
			out[n] = 0;
		}
		return v_text(out);
	}
	if (!strcasecmp(name, "MID")) {
		char sbuf[MAX_STR_LEN + 1], out[MAX_STR_LEN + 1];
		double ds = 1.0, dn = 0.0;
		int err = 0, st, n, slen;

		if (argc != 3 || args[0].is_range || args[1].is_range ||
		    args[2].is_range)
			return v_err(ERR_VALUE);
		if (args[0].val.kind == CELL_ERR)
			return args[0].val;
		if (!val_to_num(args[1].val, &ds, &err) ||
		    !val_to_num(args[2].val, &dn, &err))
			return v_err(err);
		st = (int)floor(ds) - 1;
		n = (int)floor(dn);
		if (st < 0 || n < 0)
			return v_err(ERR_VALUE);
		val_to_str(args[0].val, sbuf, sizeof(sbuf));
		slen = (int)strlen(sbuf);
		if (st >= slen || n == 0)
			return v_text("");
		if (st + n > slen)
			n = slen - st;
		memcpy(out, sbuf + st, (size_t)n);
		out[n] = 0;
		return v_text(out);
	}
	if (!strcasecmp(name, "CONCAT") || !strcasecmp(name, "CONCATENATE")) {
		char out[MAX_STR_LEN + 1], part[MAX_STR_LEN + 1];
		int len = 0;

		out[0] = 0;
		for (i = 0; i < argc; i++) {
			if (args[i].is_range) {
				for (r = args[i].range.r0;
				     r <= args[i].range.r1; r++) {
					for (c = args[i].range.c0;
					     c <= args[i].range.c1; c++) {
						EvalVal v = cell_to_val(
							ctx->sheet, r, c,
							ctx->depth);

						if (v.kind == CELL_ERR)
							return v;
						val_to_str(v, part,
							   sizeof(part));
						buf_add(out, sizeof(out), &len,
							part,
							(int)strlen(part));
					}
				}
			} else {
				if (args[i].val.kind == CELL_ERR)
					return args[i].val;
				val_to_str(args[i].val, part, sizeof(part));
				buf_add(out, sizeof(out), &len, part,
					(int)strlen(part));
			}
		}
		return v_text(out);
	}

	return v_err(ERR_NAME);
}

static EvalVal parse_primary(EvalCtx *ctx, int active)
{
	skip_ws(ctx);
	if (ctx->depth > MAX_EVAL_DEPTH)
		return v_err(ERR_CIRC);

	/* Parenthesized subexpression. */
	if (*ctx->p == '(') {
		EvalVal v;

		ctx->p++;
		ctx->depth++;
		v = parse_expr(ctx, active);
		ctx->depth--;
		skip_ws(ctx);
		if (*ctx->p != ')')
			return v_err(ERR_SYNTAX);
		ctx->p++;
		return v;
	}

	/* String literal "..." with "" escape. */
	if (*ctx->p == '"') {
		char buf[MAX_STR_LEN + 1];
		int n = 0;

		ctx->p++;
		while (*ctx->p) {
			if (*ctx->p == '"') {
				if (ctx->p[1] == '"') {
					if (n < MAX_STR_LEN)
						buf[n++] = '"';
					ctx->p += 2;
					continue;
				}
				ctx->p++;
				buf[n] = 0;
				return v_text(buf);
			}
			if (n < MAX_STR_LEN)
				buf[n++] = *ctx->p;
			ctx->p++;
		}
		return v_err(ERR_SYNTAX);
	}

	/* Error literal (e.g. #REF! produced by deleting a referenced row). */
	if (*ctx->p == '#') {
		if (!strncasecmp(ctx->p, "#DIV/0!", 7)) {
			ctx->p += 7;
			return v_err(ERR_DIV0);
		}
		if (!strncasecmp(ctx->p, "#REF!", 5)) {
			ctx->p += 5;
			return v_err(ERR_REF);
		}
		if (!strncasecmp(ctx->p, "#VALUE!", 7)) {
			ctx->p += 7;
			return v_err(ERR_VALUE);
		}
		if (!strncasecmp(ctx->p, "#NAME?", 6)) {
			ctx->p += 6;
			return v_err(ERR_NAME);
		}
		if (!strncasecmp(ctx->p, "#CIRC!", 6)) {
			ctx->p += 6;
			return v_err(ERR_CIRC);
		}
		if (!strncasecmp(ctx->p, "#NUM!", 5)) {
			ctx->p += 5;
			return v_err(ERR_NUM);
		}
		if (!strncasecmp(ctx->p, "#N/A", 4)) {
			ctx->p += 4;
			return v_err(ERR_NA);
		}
		if (!strncasecmp(ctx->p, "#ERR!", 5)) {
			ctx->p += 5;
			return v_err(ERR_SYNTAX);
		}
		return v_err(ERR_SYNTAX);
	}

	/* Number literal. */
	if (isdigit((unsigned char)*ctx->p) ||
	    (*ctx->p == '.' && isdigit((unsigned char)ctx->p[1]))) {
		char *end = 0;
		double x;

		errno = 0;
		x = strtod(ctx->p, &end);
		if (end == ctx->p)
			return v_err(ERR_SYNTAX);
		ctx->p = end;
		if (errno == ERANGE)
			return v_err(ERR_NUM);
		return v_num(x);
	}

	/* Cell reference (e.g. A1, $B$2). */
	{
		int r, c, n = parse_cell_ref(ctx->p, &r, &c, 0, 0);

		if (n) {
			ctx->p += n;
			return active ? cell_to_val(ctx->sheet, r, c,
						    ctx->depth)
				      : v_empty();
		}
	}

	/* Identifier: TRUE, FALSE, or Function(...). */
	if (isalpha((unsigned char)*ctx->p)) {
		char ident[32];
		int n = 0;

		while (is_ident_char((unsigned char)*ctx->p) &&
		       n < (int)sizeof(ident) - 1)
			ident[n++] = *ctx->p++;
		ident[n] = 0;
		skip_ws(ctx);
		if (*ctx->p == '(') {
			EvalVal v;

			ctx->p++;
			ctx->depth++;
			v = eval_function(ctx, ident, active);
			ctx->depth--;
			return v;
		}
		if (!strcasecmp(ident, "TRUE"))
			return v_bool(1);
		if (!strcasecmp(ident, "FALSE"))
			return v_bool(0);
		return v_err(ERR_NAME);
	}

	return v_err(ERR_SYNTAX);
}

static EvalVal parse_postfix(EvalCtx *ctx, int active)
{
	EvalVal v = parse_primary(ctx, active);

	for (;;) {
		skip_ws(ctx);
		if (*ctx->p == '%') {
			ctx->p++;
			if (active) {
				double x = 0.0;
				int err = 0;

				if (!val_to_num(v, &x, &err))
					v = v_err(err);
				else
					v = v_num(x / 100.0);
			}
			continue;
		}
		break;
	}
	return v;
}

static EvalVal parse_unary(EvalCtx *ctx, int active)
{
	skip_ws(ctx);
	if (*ctx->p == '+' || *ctx->p == '-') {
		char op = *ctx->p++;
		EvalVal v;

		if (ctx->depth > MAX_EVAL_DEPTH)
			return v_err(ERR_CIRC);
		ctx->depth++;
		v = parse_unary(ctx, active);
		ctx->depth--;
		if (!active)
			return v_empty();
		{
			double x = 0.0;
			int err = 0;

			if (!val_to_num(v, &x, &err))
				return v_err(err);
			return v_num(op == '-' ? -x : x);
		}
	}
	return parse_postfix(ctx, active);
}

static EvalVal parse_power(EvalCtx *ctx, int active)
{
	EvalVal left = parse_unary(ctx, active);

	skip_ws(ctx);
	if (*ctx->p == '^') {
		EvalVal right;

		ctx->p++;
		if (ctx->depth > MAX_EVAL_DEPTH)
			return v_err(ERR_CIRC);
		ctx->depth++;
		right = parse_power(ctx, active);
		ctx->depth--;
		if (!active)
			return v_empty();
		{
			double a = 0.0, b = 0.0;
			int err = 0;

			if (!val_to_num(left, &a, &err) ||
			    !val_to_num(right, &b, &err))
				return v_err(err);
			if (a == 0.0 && b < 0.0)
				return v_err(ERR_DIV0);
			return v_num(pow(a, b));
		}
	}
	return left;
}

static EvalVal parse_mul(EvalCtx *ctx, int active)
{
	EvalVal left = parse_power(ctx, active);

	for (;;) {
		char op;
		EvalVal right;

		skip_ws(ctx);
		if (*ctx->p != '*' && *ctx->p != '/')
			break;
		op = *ctx->p++;
		right = parse_power(ctx, active);
		if (!active)
			continue;
		{
			double a = 0.0, b = 0.0;
			int err = 0;

			if (!val_to_num(left, &a, &err) ||
			    !val_to_num(right, &b, &err)) {
				left = v_err(err);
			} else if (op == '*') {
				left = v_num(a * b);
			} else if (b == 0.0) {
				left = v_err(ERR_DIV0);
			} else {
				left = v_num(a / b);
			}
		}
	}
	return left;
}

static EvalVal parse_add(EvalCtx *ctx, int active)
{
	EvalVal left = parse_mul(ctx, active);

	for (;;) {
		char op;
		EvalVal right;

		skip_ws(ctx);
		if (*ctx->p != '+' && *ctx->p != '-')
			break;
		op = *ctx->p++;
		right = parse_mul(ctx, active);
		if (!active)
			continue;
		{
			double a = 0.0, b = 0.0;
			int err = 0;

			if (!val_to_num(left, &a, &err) ||
			    !val_to_num(right, &b, &err))
				left = v_err(err);
			else
				left = v_num(op == '+' ? a + b : a - b);
		}
	}
	return left;
}

static EvalVal parse_concat(EvalCtx *ctx, int active)
{
	EvalVal left = parse_add(ctx, active);

	for (;;) {
		EvalVal right;

		skip_ws(ctx);
		if (*ctx->p != '&')
			break;
		ctx->p++;
		right = parse_add(ctx, active);
		if (!active)
			continue;
		if (left.kind == CELL_ERR)
			continue;
		if (right.kind == CELL_ERR) {
			left = right;
		} else {
			char a[MAX_STR_LEN + 1], b[MAX_STR_LEN + 1];
			char out[MAX_STR_LEN + 1];

			val_to_str(left, a, sizeof(a));
			val_to_str(right, b, sizeof(b));
			snprintf(out, sizeof(out), "%s%s", a, b);
			left = v_text(out);
		}
	}
	return left;
}

static EvalVal parse_expr(EvalCtx *ctx, int active)
{
	EvalVal left = parse_concat(ctx, active);

	for (;;) {
		int op = -1;
		EvalVal right;

		skip_ws(ctx);
		if (!strncmp(ctx->p, "<>", 2) || !strncmp(ctx->p, "!=", 2)) {
			op = 1;
			ctx->p += 2;
		} else if (!strncmp(ctx->p, "<=", 2)) {
			op = 3;
			ctx->p += 2;
		} else if (!strncmp(ctx->p, ">=", 2)) {
			op = 5;
			ctx->p += 2;
		} else if (*ctx->p == '=') {
			op = 0;
			ctx->p++;
		} else if (*ctx->p == '<') {
			op = 2;
			ctx->p++;
		} else if (*ctx->p == '>') {
			op = 4;
			ctx->p++;
		} else {
			break;
		}
		right = parse_concat(ctx, active);
		if (!active)
			continue;
		if (left.kind == CELL_ERR)
			continue;
		if (right.kind == CELL_ERR) {
			left = right;
		} else {
			int cmp = val_compare(left, right);

			switch (op) {
			case 0: left = v_bool(cmp == 0); break;
			case 1: left = v_bool(cmp != 0); break;
			case 2: left = v_bool(cmp < 0);  break;
			case 3: left = v_bool(cmp <= 0); break;
			case 4: left = v_bool(cmp > 0);  break;
			case 5: left = v_bool(cmp >= 0); break;
			}
		}
	}
	return left;
}

/* ---- sheet recalculation ---- */

void eval_cell(Sheet *s, Cell *c, int depth)
{
	EvalCtx ctx;
	EvalVal v;

	if (!c->is_formula || !c->raw)
		return;
	if (c->eval_state == 2)
		return;
	if (c->eval_state == 1 || depth > MAX_EVAL_DEPTH) {
		c->kind = CELL_ERR;
		c->err = ERR_CIRC;
		c->num = 0.0;
		free(c->str);
		c->str = 0;
		return;
	}
	c->eval_state = 1;
	ctx.sheet = s;
	ctx.p = c->raw + 1;
	ctx.depth = depth;
	skip_ws(&ctx);
	if (!*ctx.p) {
		v = v_err(ERR_SYNTAX);
	} else {
		v = parse_expr(&ctx, 1);
		skip_ws(&ctx);
		if (*ctx.p && v.kind != CELL_ERR)
			v = v_err(ERR_SYNTAX);
	}
	free(c->str);
	c->str = 0;
	c->kind = v.kind;
	c->err = v.err;
	c->num = v.num;
	if (v.kind == CELL_TEXT)
		c->str = strdup(v.str);
	c->eval_state = 2;
}

void sheet_recalc(Sheet *s)
{
	int i;

	for (i = 0; i < s->cap; i++)
		if (s->slots[i].used && s->slots[i].cell.is_formula)
			s->slots[i].cell.eval_state = 0;
	for (i = 0; i < s->cap; i++)
		if (s->slots[i].used && s->slots[i].cell.is_formula &&
		    s->slots[i].cell.eval_state == 0)
			eval_cell(s, &s->slots[i].cell, 0);
}

/* ---- display formatting ---- */

static void insert_commas(const char *src, char *out, int room)
{
	const char *dot = strchr(src, '.');
	const char *neg = src[0] == '-' ? src + 1 : src;
	int int_len = dot ? (int)(dot - neg) : (int)strlen(neg);
	int i, n = 0;

	if (src[0] == '-' && n < room - 1)
		out[n++] = '-';
	for (i = 0; i < int_len && n < room - 1; i++) {
		if (i > 0 && (int_len - i) % 3 == 0 && n < room - 1)
			out[n++] = ',';
		if (n < room - 1)
			out[n++] = neg[i];
	}
	if (dot) {
		while (*dot && n < room - 1)
			out[n++] = *dot++;
	}
	out[n] = 0;
}

void format_number(double v, CellFmt fmt, char *out, int room)
{
	char tmp[80], com[96];
	int dec = fmt.decimals <= 6 ? fmt.decimals : 6;

	if (isnan(v) || isinf(v)) {
		snprintf(out, (size_t)room, "#NUM!");
		return;
	}
	if (v == 0.0)
		v = 0.0;
	switch (fmt.num_fmt) {
	case NFMT_FIXED:
		snprintf(out, (size_t)room, "%.*f", dec, v);
		break;
	case NFMT_INT:
		snprintf(out, (size_t)room, "%.0f", round(v) == 0.0 ? 0.0 : v);
		break;
	case NFMT_COMMA:
		snprintf(tmp, sizeof(tmp), "%.*f", dec, v);
		insert_commas(tmp, out, room);
		break;
	case NFMT_CURRENCY: {
		double av = fabs(v);

		snprintf(tmp, sizeof(tmp), "%.*f", dec, av);
		insert_commas(tmp, com, sizeof(com));
		snprintf(out, (size_t)room, "%s$%s", v < 0.0 ? "-" : "", com);
		break;
	}
	case NFMT_PERCENT:
		snprintf(out, (size_t)room, "%.*f%%", dec, v * 100.0);
		break;
	case NFMT_SCI:
		snprintf(out, (size_t)room, "%.*e", dec, v);
		break;
	default:
		snprintf(out, (size_t)room, "%.10g", v);
		break;
	}
}

int cell_format_display(const Cell *c, int show_formulas, char *out, int room)
{
	if (!c || room <= 0) {
		if (room > 0)
			out[0] = 0;
		return 0;
	}
	if (show_formulas && c->is_formula && c->raw) {
		snprintf(out, (size_t)room, "%s", c->raw);
		return 0;
	}
	switch (c->kind) {
	case CELL_EMPTY:
		out[0] = 0;
		return 0;
	case CELL_NUM:
		format_number(c->num, c->fmt, out, room);
		return 1;
	case CELL_BOOL:
		snprintf(out, (size_t)room, "%s",
			 c->num != 0.0 ? "TRUE" : "FALSE");
		return 0;
	case CELL_ERR:
		snprintf(out, (size_t)room, "%s", err_string(c->err));
		return 0;
	case CELL_TEXT:
		if (c->is_formula)
			snprintf(out, (size_t)room, "%s", c->str ? c->str : "");
		else if (c->raw)
			snprintf(out, (size_t)room, "%s",
				 c->raw[0] == '\'' ? c->raw + 1 : c->raw);
		else
			out[0] = 0;
		return 0;
	}
	out[0] = 0;
	return 0;
}
