/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Write: a word processor.
 *
 *   main.c    the window, the menus, the keyboard and mouse, files
 *   text.c    what a document is made of, and changing it
 *   layout.c  breaking it into lines, and drawing them
 *   ruler.c   the ruler across the top of the window
 *   rtf.c     documents on disk
 *
 * A document is its characters, with two things said about them. Every
 * character has a face: a font, a size and a style; and a stretch of
 * characters that share one is a run. Every paragraph has a format: how
 * its lines are set between the margins, how far apart, and how far in.
 */
#ifndef WRITE_H
#define WRITE_H

#include "s8/app.h"

#define COL_W		432	/* six inches wide, at 72 pixels to the inch */
#define MARGIN		12	/* and this much white either side */
#define RULER_H		30
#define TOP_GAP		6	/* white above the first line and below last */
#define TAB		36	/* a tab goes to the next half inch */
#define NOTCH		9	/* ruler markers keep to eighths of an inch */
#define LEAST_W		72	/* the narrowest a paragraph can be made */

enum { FONT_SMALL, FONT_SYSTEM, FONT_FIXED, FONT_COUNT };
enum { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT, ALIGN_FULL };
enum { SPACE_SINGLE, SPACE_HALF, SPACE_DOUBLE };

typedef struct {
	uint8_t font;		/* FONT_* */
	uint8_t scale;		/* 1, or 2 for twice the size */
	uint8_t style;		/* S8_BOLD and the rest, or'ed together */
} Face;

typedef struct {
	int start;		/* the byte of the text it begins at */
	Face face;
} Run;

typedef struct {
	uint8_t align;		/* ALIGN_* */
	uint8_t spacing;	/* SPACE_* */
	int16_t left;		/* how far in from the left its lines begin, */
	int16_t first;		/* how much further the first of them, */
	int16_t right;		/* and how far short of the right they stop */
} Para;

/*
 * The text is UTF-8, and a line end ends a paragraph. The first run begins
 * at 0 and each goes on to where the next begins; there is always one.
 * There is one format for each paragraph: one more than there are line
 * ends.
 */
typedef struct {
	char *text;
	int len, room;
	Run *runs;
	int nruns, runs_room;
	Para *paras;
	int nparas, paras_room;
} Content;

/* A line as it is set out in the window. */
typedef struct {
	int start;		/* its first byte */
	int para;		/* the paragraph it is of */
	int y;			/* its top, from the top of the document */
	int16_t height;
	int16_t body;		/* how much of that its type takes up; the
				 * rest is what its spacing adds below */
	int16_t ascent;		/* from its top down to the baseline */
	int16_t indent;		/* where its text would begin at the left */
	int16_t x;		/* and where it does, set as its paragraph is */
	int16_t ink;		/* bytes up to the spaces it ends with */
	int16_t gaps;		/* when spread to both margins: the spaces */
	int16_t slack;		/* that take up this many pixels between them */
} Line;

/* ---- the document (main.c) ---- */

extern S8Window *win;
extern Content doc;
extern int caret, anchor;	/* the selection runs between the two */
extern int scroll;		/* pixels of document above the window's top */
extern int caret_on;		/* the caret is in the half of its wink that
				 * shows */

/* The first and last paragraphs that the selection touches. */
void selected_paras(int *first, int *last);
/* Changes the formats of those through fn, for the menus and the ruler:
 * Undo can take it back, and the window shows it. */
void change_paras(void (*fn)(Para *para, int arg), int arg);

/* ---- text.c ---- */

extern const Face plain_face;
extern const Para plain_para;

int content_init(Content *c);
void content_free(Content *c);
/* Makes dst the same as src. dst is one that has been set up or freed. */
int content_copy(Content *dst, const Content *src);
Face content_face(const Content *c, int pos);
/* Which paragraph a byte is in: counted, so not for every key. */
int content_para_of(const Content *c, int pos);
/* Each returns 0, or -1 if there was no memory and nothing was changed. */
int content_insert(Content *c, int at, const char *text, int n, Face face);
void content_delete(Content *c, int from, int to);
int content_restyle(Content *c, int from, int to,
		    void (*change)(Face *face, int arg), int arg);
/* Adds to the end, which costs no more than what is added: for reading a
 * document in. Every paragraph that the text ends is set as para is. */
int content_append(Content *c, const char *text, int n, Face face,
		   Para para);
/* Makes dst the part of src from one byte to another, with its looks. */
int content_slice(Content *dst, const Content *src, int from, int to);
/* Puts such a part into a document. */
int content_paste(Content *c, int at, const Content *part);
int face_same(Face a, Face b);
int para_same(const Para *a, const Para *b);
/* Keeps a format to what the column has room for. */
void para_fit(Para *p);

/* Writes a character as UTF-8: returns how many bytes, 4 at most. */
int utf8_put(char *out, unsigned code);
/* How many bytes the character at text is, of the avail there are, if it
 * is proper UTF-8: 0 if not. */
int utf8_proper(const char *text, int avail);
/* What a byte above 0x7F stands for in a file from Windows. */
unsigned ansi_code(unsigned char byte);
/*
 * Text from outside, made fit to be part of a document: proper UTF-8 (a
 * byte that is not is taken for Windows' Latin), its lines ended our way,
 * and without characters that are neither seen nor understood. Returns
 * it, to be freed, with its length in *out_n; or 0.
 */
char *utf8_clean(const char *in, int n, int *out_n);

/* ---- layout.c ---- */

extern Line *lines;
extern int nlines;
extern int doc_height;

const S8Font *face_font(Face face);
void layout_init(void);
/* Sets out all of the document. */
void layout_all(void);
/*
 * Sets out again what a change touched: beginning with paragraph first, as
 * many paragraphs as old are now as many as now, and the text from there
 * on is delta bytes further along.
 */
void layout_change(int first, int old, int now, int delta);
int line_of(int pos);		/* the line a byte is on */
int line_end(int line);		/* where what shows of a line stops */
/* The furthest along a line that the caret can be and still be on it. */
int line_stop(int line);
int line_at(int y);		/* the line at a height in the document */
/* Where a byte is across the column, on the line it is on. */
int pos_x(int pos);
/* The byte nearest a place across a line. */
int pos_at(int line, int x);
S8Rect text_area(void);
void draw_text(S8Surface *s, S8Rect dirty);
/* Has lines drawn again, from one to another; a last that is as many as
 * there are or more means everything below the first as well. */
void redraw_lines(int first, int last);

/* ---- ruler.c ---- */

void draw_ruler(S8Surface *s, S8Rect dirty);
void ruler_down(S8Event *ev);

/* ---- rtf.c ---- */

/* Each returns 0, or -1. What is read replaces what out had. */
int rtf_read(const char *data, int len, Content *out);
int rtf_write(const char *path, const Content *c);
int plain_read(const char *data, int len, Content *out);

#endif
