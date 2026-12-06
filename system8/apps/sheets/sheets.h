/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Sheets: a spreadsheet program for System 8.
 *
 *   main.c   the window, menus, formula bar editing, keyboard and mouse, files
 *   grid.c   drawing the formula bar, column/row headers and cell grid
 *   sheet.c  sparse cell storage, formatting, undo, copy/paste, fill, sort
 *   eval.c   A1/R1C1 references, formula parser, function library, formatting
 *   file.c   SYLK (native) and CSV import/export
 *
 * Cells live in a 256-row by 64-column grid (A1..BL256), kept in a sparse
 * hash table so an empty or modest spreadsheet takes very little memory on
 * an 8 MB Macintosh SE/30.
 */
#ifndef SHEETS_H
#define SHEETS_H

#include <stdint.h>

#include "s8/app.h"

#define SHEET_ROWS	256
#define SHEET_COLS	64

#define COL_DEFAULT_W	66	/* 11 characters at 6 px; round-trips in SYLK */
#define COL_MIN_W	24
#define COL_MAX_W	276

#define MAX_RAW_LEN	255
#define MAX_STR_LEN	255
#define MAX_EVAL_DEPTH	64

/* Window chrome geometry (pixels). */
#define FORMULA_BAR_H	24
#define NAME_BOX_W	54
#define BTN_W		18
#define BTN_H		16
#define COL_HDR_H	17
#define ROW_HDR_W	34
#define ROW_H		16
#define GRID_TOP	(FORMULA_BAR_H + COL_HDR_H)
#define STATUS_W	172

enum {
	CELL_EMPTY = 0,
	CELL_NUM,
	CELL_TEXT,
	CELL_BOOL,
	CELL_ERR,
};

enum {
	ERR_NONE = 0,
	ERR_DIV0,		/* #DIV/0! */
	ERR_REF,		/* #REF! */
	ERR_VALUE,		/* #VALUE! */
	ERR_NAME,		/* #NAME? */
	ERR_CIRC,		/* #CIRC! */
	ERR_NUM,		/* #NUM! */
	ERR_NA,			/* #N/A */
	ERR_SYNTAX,		/* #ERR! */
};

enum {
	NFMT_GENERAL = 0,
	NFMT_FIXED,
	NFMT_CURRENCY,
	NFMT_PERCENT,
	NFMT_COMMA,
	NFMT_INT,
	NFMT_SCI,
};

enum {
	HALIGN_AUTO = 0,	/* text left, numbers right, bool/err center */
	HALIGN_LEFT,
	HALIGN_CENTER,
	HALIGN_RIGHT,
};

typedef struct {
	uint8_t num_fmt;	/* NFMT_* */
	uint8_t decimals;	/* 0..6 */
	uint8_t align;		/* HALIGN_* */
	uint8_t style;		/* S8_BOLD | S8_ITALIC */
} CellFmt;

typedef struct {
	uint16_t row;
	uint16_t col;
	char *raw;		/* what was typed, or NULL if format-only */
	char *str;		/* evaluated text for string-returning formulas */
	double num;		/* evaluated numeric value (1.0/0.0 for bool) */
	uint8_t kind;		/* CELL_* */
	uint8_t err;		/* ERR_* */
	uint8_t is_formula;	/* raw starts with '=' */
	uint8_t eval_state;	/* 0 unvisited, 1 visiting, 2 done */
	CellFmt fmt;
} Cell;

typedef struct {
	uint8_t used;
	Cell cell;
} CellSlot;

typedef struct {
	CellSlot *slots;
	int cap;		/* power of two */
	int count;		/* number of used slots */
	int16_t col_w[SHEET_COLS];
} Sheet;

/* A rectangular block of copied cells, with formulas preserved for
 * relative-reference pasting inside Sheets. */
typedef struct {
	int src_r, src_c;
	int rows, cols;
	char **raw;		/* rows * cols, nullable */
	CellFmt *fmt;		/* rows * cols */
} SheetClip;

typedef struct {
	int r0, c0, r1, c1;	/* normalized: r0 <= r1, c0 <= c1 */
} CellRange;

/* ---- sheet.c ---- */

extern const CellFmt default_fmt;

int sheet_init(Sheet *s);
void sheet_free(Sheet *s);
void sheet_clear_all(Sheet *s);
int sheet_copy(Sheet *dst, const Sheet *src);

Cell *sheet_get(const Sheet *s, int row, int col);
Cell *sheet_ensure(Sheet *s, int row, int col);
void sheet_prune(Sheet *s, int row, int col);

int fmt_is_default(CellFmt f);
int fmt_same(CellFmt a, CellFmt b);

/* Sets a cell's raw text (NULL or "" clears content, keeping format).
 * Parses literal numbers/booleans/formulas and recalculates the sheet. */
int sheet_set_raw(Sheet *s, int row, int col, const char *raw);
/* Same, without recalculating (for bulk loads; call sheet_recalc after). */
int sheet_set_raw_norecalc(Sheet *s, int row, int col, const char *raw);

/* Sets formatting on a cell; prunes if empty and default. */
int sheet_set_fmt(Sheet *s, int row, int col, CellFmt fmt);

/* Clears contents (and optionally formats) in a range, then recalculates. */
void sheet_clear_range(Sheet *s, CellRange r, int clear_fmt);

/* Bounds of populated cells; returns 0 if the sheet is completely empty. */
int sheet_bounds(const Sheet *s, int *max_row, int *max_col);

/* Structural edits: shift cells and rewrite formula references. */
int sheet_insert_row(Sheet *s, int at);
int sheet_delete_row(Sheet *s, int at);
int sheet_insert_col(Sheet *s, int at);
int sheet_delete_col(Sheet *s, int at);

/* Fill down from top row of r; fill right from left column of r. */
int sheet_fill_down(Sheet *s, CellRange r);
int sheet_fill_right(Sheet *s, CellRange r);

/* Sorts rows r.r0..r.r1 within columns r.c0..r.c1 by key_col. */
int sheet_sort_range(Sheet *s, CellRange r, int key_col, int ascending);

/* Copies range into internal clip and builds TSV text (caller frees). */
int sheet_clip_copy(const Sheet *s, CellRange r, SheetClip *clip,
		    char **tsv_out);
void sheet_clip_free(SheetClip *clip);
int sheet_clip_paste(Sheet *s, int row, int col, const SheetClip *clip);
int sheet_paste_tsv(Sheet *s, int row, int col, const char *tsv, int len,
		    CellRange *pasted);

/* Searches for needle (case-insensitive) in raw or displayed text, starting
 * strictly after (start_r, start_c) and wrapping around. Returns 1 if found. */
int sheet_find(const Sheet *s, const char *needle, int start_r, int start_c,
	       int *out_r, int *out_c);

/* Verifies hash table and recalculation invariants; returns 0 if clean. */
int sheet_self_check(const Sheet *s, char *msg, int room);

/* ---- eval.c ---- */

const char *err_string(int err);
void col_name(int col, char *out, int room);
int parse_col(const char *s, int *out_col);
void cell_ref_name(int row, int col, char *out, int room);
/* Parses [$]COL[$]ROW; returns chars consumed or 0 if invalid. */
int parse_cell_ref(const char *s, int *row, int *col,
		   int *abs_col, int *abs_row);
/* Parses "A1" or "A1:C5" (whitespace allowed); returns 1 on success. */
int parse_range_ref(const char *s, CellRange *out);

/* Rewrites relative cell references in a formula by (drow, dcol). */
void formula_shift(const char *raw, int drow, int dcol, char *out, int room);
/* Rewrites cell references in a formula for row/col insert (+1) or delete (-1). */
void formula_adjust(const char *raw, int is_col, int at, int delta,
		    char *out, int room);
/* Converts between A1 formulas (without leading '=') and SYLK R1C1. */
void formula_a1_to_r1c1(const char *expr, int base_r, int base_c,
			char *out, int room);
void formula_r1c1_to_a1(const char *expr, int base_r, int base_c,
			char *out, int room);

/* Recalculates every formula cell in s (with cycle detection). */
void sheet_recalc(Sheet *s);
/* Evaluates a single cell (recursing into dependencies as needed). */
void eval_cell(Sheet *s, Cell *c, int depth);

/* Formats a cell for display into out. Returns 1 if numeric value. */
int cell_format_display(const Cell *c, int show_formulas, char *out, int room);
/* Formats a number according to fmt (without cell wrapper). */
void format_number(double v, CellFmt fmt, char *out, int room);

/* ---- file.c ---- */

/* Native format (SYLK, starts with "ID;P"). Returns 0 or -1. */
int sylk_read(const char *data, int len, Sheet *out);
int sylk_write(const char *path, const Sheet *s);
/* CSV (RFC-4180). Returns 0 or -1. */
int csv_read(const char *data, int len, Sheet *out);
int csv_write(const char *path, const Sheet *s);

/* ---- UI shared state (main.c / grid.c) ---- */

extern S8Window *win;
extern Sheet sheet;
extern int cur_r, cur_c;	/* active cell */
extern int anc_r, anc_c;	/* selection anchor */
extern int scroll_r, scroll_c;	/* top-left visible cell */
extern int show_grid;
extern int show_formulas;

/* Formula bar / cell editor state. */
extern int editing;
extern char edit_buf[MAX_RAW_LEN + 1];
extern int edit_len;
extern int edit_caret;
extern int edit_anchor;
extern int edit_scroll;
extern int caret_on;
extern int btn_pressed;		/* 0 none, 1 cancel, 2 confirm */

CellRange selection_range(void);

/* ---- grid.c ---- */

S8Rect grid_area(void);
S8Rect formula_input_rect(void);
S8Rect cancel_btn_rect(void);
S8Rect confirm_btn_rect(void);
S8Rect name_box_rect(void);

int col_x(int col);		/* left edge in window coords */
int row_y(int row);		/* top edge in window coords */
S8Rect cell_rect(int row, int col);

/* Hit-tests column resize divider in header; returns col index or -1. */
int col_divider_at(int x, int y);
/* Hit-tests fill handle at bottom-right of selection; returns 1 if hit. */
int fill_handle_hit(int x, int y);
/* Maps window pixel (x, y) to cell; clamps to grid bounds. */
void grid_cell_at(int x, int y, int *row, int *col);

/* Auto-fit width for a column based on its displayed cell contents. */
int col_autofit_width(const Sheet *s, int col);

void draw_window(S8Window *w, S8Surface *s, S8Rect dirty);
void invalidate_cell(int row, int col);
void invalidate_range(CellRange r);
void invalidate_formula_bar(void);
void invalidate_status_bar(void);
void invalidate_headers(void);
void invalidate_grid(void);

#endif
