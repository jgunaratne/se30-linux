/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Write: setting a document out in lines, and drawing the lines.
 *
 * A paragraph is broken into lines between words, wherever the next word
 * would go past the right-hand edge of what its format allows. A line is
 * as tall as the tallest type on it. What is kept of each line is where it
 * starts and what it measures: its characters are walked along again, one
 * way, by whoever needs to know where one of them is, which keeps drawing,
 * the caret and the mouse of one mind about it.
 *
 * A change to the text sets out again only the paragraphs it touched; the
 * lines after are moved up or down as they are. (With S8_SELF_CHECK set,
 * every such time the whole document is then set out afresh as well, and
 * the two have to agree: the tests run that way.)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "write.h"

Line *lines;
int nlines;
int doc_height;

static int lines_room;
static const S8Font *fonts[FONT_COUNT];
/* How wide the plain characters are, and which of them are more than a
 * space: asked of every character at every key, so kept. */
static uint8_t plain_width[FONT_COUNT][0x7F - 0x20];
static uint8_t has_ink[FONT_COUNT][0x7F - 0x20];

const S8Font *face_font(Face face)
{
	return fonts[face.font < FONT_COUNT ? face.font : FONT_SMALL];
}

void layout_init(void)
{
	int f, c;

	fonts[FONT_SMALL] = s8_font_small();
	fonts[FONT_SYSTEM] = s8_font_system();
	fonts[FONT_FIXED] = s8_font_mono();
	for (f = 0; f < FONT_COUNT; f++) {
		for (c = 0x20; c < 0x7F; c++) {
			int plain = s8_char_advance(fonts[f], c, 0, 1);

			plain_width[f][c - 0x20] = plain;
			/* Bold widens what has a shape, and nothing else. */
			has_ink[f][c - 0x20] = s8_char_advance(fonts[f], c,
							       S8_BOLD, 1) !=
					       plain;
		}
	}
}

/* How far a character moves the pen. Not a tab: that depends on where. */
static int advance(Face face, const char *text)
{
	unsigned char c = text[0];
	int f = face.font < FONT_COUNT ? face.font : FONT_SMALL;
	int wide;

	if (c < 0x20 || c >= 0x7F)
		return s8_char_advance(fonts[f], s8_utf8_next(&text),
				       face.style, face.scale);
	wide = plain_width[f][c - 0x20];
	if (has_ink[f][c - 0x20]) {
		wide += (face.style & S8_BOLD) ? 1 : 0;
		wide += (face.style & S8_SHADOW) ? 3 :
			(face.style & S8_OUTLINE) ? 2 : 0;
	}
	return wide * face.scale;
}

/* The run a byte is in. */
static int run_index(int pos)
{
	int lo = 0, hi = doc.nruns - 1;

	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;

		if (doc.runs[mid].start <= pos)
			lo = mid;
		else
			hi = mid - 1;
	}
	return lo;
}

static Line *add_line(void)
{
	static Line nowhere;

	if (nlines == lines_room) {
		int room = lines_room ? lines_room * 2 : 64;
		Line *more = realloc(lines, room * sizeof(*more));

		if (!more)
			return &nowhere;	/* out of memory: it is lost */
		lines = more;
		lines_room = room;
	}
	return &lines[nlines++];
}

/*
 * Sets out the paragraph that begins at byte start, the first of its lines
 * at *y, which is moved on past the last. Returns where the next paragraph
 * begins, or -1 if there is none.
 */
static int wrap_para(int start, int para, int *y)
{
	const Para *pf = &doc.paras[para < doc.nparas ? para : doc.nparas - 1];
	int end = start, i = start, first = 1;

	while (end < doc.len && doc.text[end] != '\n')
		end++;
	do {
		int indent = pf->left + (first ? pf->first : 0);
		int avail, from = i, along = 0, space = -1;
		int run = run_index(i), r = run, k;
		int asc = 0, desc = 0, ink = 0, ink_w = 0, gaps = 0, loose = 0;
		int height;
		Line *ln;

		if (indent < 0)
			indent = 0;
		avail = COL_W - indent - pf->right;
		if (avail < 2 * TAB)
			avail = 2 * TAB;
		/* How much of it goes on this line: up to the word that
		 * would not fit, or to the letter, in a word too long for
		 * any line. Spaces may hang over the edge. */
		while (i < end) {
			unsigned char c = doc.text[i];
			int len = c < 0x80 ? 1 : s8_utf8_len(doc.text + i);
			int wide;

			while (r + 1 < doc.nruns && doc.runs[r + 1].start <= i)
				r++;
			wide = c == '\t' ? TAB - (indent + along) % TAB :
			       advance(doc.runs[r].face, doc.text + i);
			if (c != ' ' && along + wide > avail && i > from) {
				if (space >= from)
					i = space + 1;
				break;
			}
			if (c == ' ')
				space = i;
			along += wide;
			i += len;
		}
		/* What is on it, then: how tall its type is, how wide it
		 * is without the spaces it ends with, and how many spaces
		 * there are before those. */
		r = run;
		along = 0;
		for (k = from; k < i || k == from; ) {
			unsigned char c = k < doc.len ? doc.text[k] : '\n';
			int len = c < 0x80 ? 1 : s8_utf8_len(doc.text + k);
			const S8Font *font;
			Face f;

			while (r + 1 < doc.nruns && doc.runs[r + 1].start <= k)
				r++;
			f = doc.runs[r].face;
			font = face_font(f);
			if (font->ascent * f.scale > asc)
				asc = font->ascent * f.scale;
			if (font->descent * f.scale > desc)
				desc = font->descent * f.scale;
			if (k >= i)
				break;	/* an empty line: only its height */
			along += c == '\t' ? TAB - (indent + along) % TAB :
				 advance(f, doc.text + k);
			if (c == ' ') {
				loose++;
			} else {
				ink = k + len - from;
				ink_w = along;
				gaps += loose;
				loose = 0;
			}
			k += len;
		}
		height = asc + desc + 2;
		ln = add_line();
		ln->body = height;
		if (pf->spacing == SPACE_HALF)
			height += height / 2;
		else if (pf->spacing == SPACE_DOUBLE)
			height *= 2;
		ln->start = from;
		ln->para = para;
		ln->y = *y;
		ln->height = height;
		ln->ascent = asc;
		ln->indent = indent;
		ln->x = indent;
		ln->ink = ink;
		ln->gaps = 0;
		ln->slack = 0;
		if (pf->align == ALIGN_CENTER && ink_w < avail)
			ln->x += (avail - ink_w) / 2;
		else if (pf->align == ALIGN_RIGHT && ink_w < avail)
			ln->x += avail - ink_w;
		else if (pf->align == ALIGN_FULL && i < end && gaps &&
			 ink_w < avail) {
			/* Spread to both edges: but not a paragraph's last
			 * line, which stops where it stops. */
			ln->gaps = gaps;
			ln->slack = avail - ink_w;
		}
		*y += height;
		first = 0;
	} while (i < end);
	return end < doc.len ? end + 1 : -1;
}

void layout_all(void)
{
	int start = 0, para = 0, y = 0;

	nlines = 0;
	while (start >= 0)
		start = wrap_para(start, para++, &y);
	doc_height = y;
}

/* Sets everything out afresh and says so if that is not what was there. */
static void self_check(void)
{
	Line *was = malloc(nlines * sizeof(*was));
	int n = nlines, height = doc_height, i;

	if (!was)
		return;
	memcpy(was, lines, n * sizeof(*was));
	layout_all();
	for (i = 0; i < n && i < nlines; i++) {
		const Line *a = &was[i], *b = &lines[i];

		if (a->start != b->start || a->para != b->para ||
		    a->y != b->y || a->height != b->height ||
		    a->body != b->body ||
		    a->ascent != b->ascent || a->indent != b->indent ||
		    a->x != b->x || a->ink != b->ink || a->gaps != b->gaps ||
		    a->slack != b->slack)
			break;
	}
	if (i < n || n != nlines || height != doc_height)
		fprintf(stderr, "Write: self-check: set out a part at a "
			"time, line %d of %d (%d high) is not as it is with "
			"all %d (%d high) set out afresh\n", i, n, height,
			nlines, doc_height);
	free(was);
}

void layout_change(int first, int old, int now, int delta)
{
	Line *tail = 0;
	int a = 0, b, count, start, y, was_y, k, shift;

	while (a < nlines && lines[a].para < first)
		a++;
	for (b = a; b < nlines && lines[b].para < first + old; )
		b++;
	count = nlines - b;
	if (a == nlines || (count && !(tail = malloc(count * sizeof(*tail))))) {
		layout_all();
		return;
	}
	if (count)
		memcpy(tail, lines + b, count * sizeof(*tail));
	start = lines[a].start;
	y = lines[a].y;
	was_y = count ? lines[b].y : doc_height;
	nlines = a;
	for (k = 0; k < now && start >= 0; k++)
		start = wrap_para(start, first + k, &y);
	/* What came after is where it was in itself: only further on. */
	shift = y - was_y;
	for (k = 0; k < count; k++) {
		Line *ln = add_line();

		*ln = tail[k];
		ln->start += delta;
		ln->para += now - old;
		ln->y += shift;
	}
	free(tail);
	doc_height += shift;
	if (getenv("S8_SELF_CHECK"))
		self_check();
}

int line_of(int pos)
{
	int lo = 0, hi = nlines - 1;

	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;

		if (lines[mid].start <= pos)
			lo = mid;
		else
			hi = mid - 1;
	}
	return lo;
}

int line_end(int line)
{
	int end = line + 1 < nlines ? lines[line + 1].start : doc.len;

	/* The line end itself is not part of what shows. */
	if (end > lines[line].start && doc.text[end - 1] == '\n')
		end--;
	return end;
}

int line_stop(int line)
{
	int end = line_end(line);

	/* Where a paragraph goes on to its next line, the place after the
	 * last character is the start of that line, and is shown there:
	 * so on this one the caret stops before it, which is most often
	 * before the space the line was broken at. */
	if (line + 1 < nlines && lines[line + 1].start == end &&
	    end > lines[line].start) {
		end--;
		while (end > lines[line].start &&
		       ((unsigned char)doc.text[end] & 0xC0) == 0x80)
			end--;
	}
	return end;
}

int line_at(int y)
{
	int lo = 0, hi = nlines - 1;

	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;

		if (lines[mid].y <= y)
			lo = mid;
		else
			hi = mid - 1;
	}
	return lo;
}

/* ---- along a line, a character at a time ---- */

typedef struct {
	const Line *ln;
	int pos;		/* the byte that comes next */
	int end;		/* where what shows of the line stops */
	int along;		/* how far across, were nothing spread out */
	int x;			/* where the next character is in the column */
	int run;
	int spaces;		/* of those that are spread, how many so far */
} Walk;

static void walk_start(Walk *w, int line)
{
	w->ln = &lines[line];
	w->pos = w->ln->start;
	w->end = line_end(line);
	w->along = 0;
	w->x = w->ln->x;
	w->run = run_index(w->pos);
	w->spaces = 0;
}

/* Whether the space at a byte is one of those that take up the slack. */
static int is_spread(const Line *ln, int at)
{
	return ln->gaps && doc.text[at] == ' ' && at - ln->start < ln->ink;
}

/* Moves past one character: returns how many bytes it is, 0 at the end of
 * the line, and says how wide it is and in what face. */
static int walk_step(Walk *w, int *width, Face *face)
{
	const Line *ln = w->ln;
	unsigned char c;
	int len, wide;

	if (w->pos >= w->end)
		return 0;
	while (w->run + 1 < doc.nruns && doc.runs[w->run + 1].start <= w->pos)
		w->run++;
	*face = doc.runs[w->run].face;
	c = doc.text[w->pos];
	len = c < 0x80 ? 1 : s8_utf8_len(doc.text + w->pos);
	wide = c == '\t' ? TAB - (ln->indent + w->along) % TAB :
	       advance(*face, doc.text + w->pos);
	w->along += wide;
	if (is_spread(ln, w->pos)) {
		/* Its share, and one of the pixels left over while there
		 * are any. */
		wide += ln->slack / ln->gaps +
			(w->spaces < ln->slack % ln->gaps);
		w->spaces++;
	}
	*width = wide;
	w->pos += len;
	w->x += wide;
	return len;
}

/* Where a byte is across the column, taken as one of a given line: the
 * byte after the last of a line is at that line's end, though it may also
 * be the first of the next. */
static int x_on(int line, int pos)
{
	Walk w;
	Face face;
	int width;

	walk_start(&w, line);
	while (w.pos < pos && walk_step(&w, &width, &face))
		;
	return w.x;
}

int pos_x(int pos)
{
	return x_on(line_of(pos), pos);
}

int pos_at(int line, int x)
{
	int stop = line_stop(line);
	Walk w;
	Face face;
	int width;

	walk_start(&w, line);
	for (;;) {
		int at = w.pos, left = w.x;

		if (at >= stop || !walk_step(&w, &width, &face) ||
		    x < left + width / 2)
			return at;
	}
}

/* ---- drawing ---- */

S8Rect text_area(void)
{
	return s8_rect(0, RULER_H, win->w - 15, win->h - RULER_H);
}

/* Where the top of the document is in the window. */
static int doc_top(void)
{
	return RULER_H + TOP_GAP - scroll;
}

static void draw_line(S8Surface *s, int line, int from, int to)
{
	const S8Theme *t = s8_theme();
	const Line *ln = &lines[line];
	int end = line_end(line);
	int y = doc_top() + ln->y, base = y + ln->ascent;
	/* What is selected of it; and whether the line end it stops at is,
	 * which shows as a little more. */
	int a = from > ln->start ? from : ln->start;
	int b = to < end ? to : end;
	int ends_para = end < doc.len && doc.text[end] == '\n';
	int end_lit = ends_para && from <= end && to > end;
	int lit = win->active && from != to && (a < b || end_lit);
	int chunk = -1, chunk_x = 0, chunk_lit = 0, width;
	Face chunk_face = plain_face, face;
	Walk w;

	if (lit) {
		int xa = x_on(line, a < end ? a : end);
		int xb = (a < b ? x_on(line, b) : xa) + (end_lit ? 4 : 0);

		s8_fill(s, s8_rect(MARGIN + xa, y, xb - xa, ln->height),
			t->hilite);
	}
	/* Its characters, as many at a time as are of one face and stand
	 * side by side: a tab, or a space that has been spread, is a gap
	 * between two such lots. */
	walk_start(&w, line);
	for (;;) {
		int at = w.pos, x = w.x;
		int len = walk_step(&w, &width, &face);
		int now_lit = lit && at >= from && at < to;
		int gap = len && (doc.text[at] == '\t' || is_spread(ln, at));

		if (chunk >= 0 && (!len || gap || now_lit != chunk_lit ||
				   !face_same(face, chunk_face))) {
			s8_text_scaled(s, MARGIN + chunk_x, base,
				       face_font(chunk_face), doc.text + chunk,
				       at - chunk, chunk_lit ? t->hilite_text :
				       t->window_text, chunk_face.style,
				       chunk_face.scale);
			chunk = -1;
		}
		if (!len)
			break;
		if (gap) {
			/* Nothing to draw but the line under it, if any. */
			if (face.style & S8_UNDERLINE)
				s8_fill(s, s8_rect(MARGIN + x,
						   base + 2 * face.scale, width,
						   face.scale),
					now_lit ? t->hilite_text :
					t->window_text);
			continue;
		}
		if (chunk < 0) {
			chunk = at;
			chunk_x = x;
			chunk_lit = now_lit;
			chunk_face = face;
		}
	}
}

void draw_text(S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();
	S8Rect part = s8_rect_intersect(dirty, text_area()), was;
	int from = caret < anchor ? caret : anchor;
	int to = caret < anchor ? anchor : caret;
	int top = doc_top(), line;

	if (s8_rect_empty(part))
		return;
	s8_fill(s, part, t->window);
	was = s8_clip(s, part);
	for (line = line_at(part.y - top);
	     line < nlines && top + lines[line].y < part.y + part.h; line++)
		draw_line(s, line, from, to);
	if (win->active && from == to && caret_on) {
		line = line_of(caret);
		s8_vline(s, MARGIN + pos_x(caret) - 1, top + lines[line].y,
			 lines[line].body, t->window_text);
	}
	s8_clip(s, was);
}

void redraw_lines(int first, int last)
{
	S8Rect area = text_area();
	int top = doc_top();
	int y0, y1;

	if (first < 0)
		first = 0;
	if (first >= nlines)
		first = nlines - 1;
	y0 = first ? top + lines[first].y : area.y;
	y1 = last >= nlines ? area.y + area.h :
	     top + lines[last].y + lines[last].height;
	if (y0 < area.y)
		y0 = area.y;
	if (y1 > area.y + area.h)
		y1 = area.y + area.h;
	if (y1 > y0)
		s8_invalidate(win, s8_rect(area.x, y0, area.w, y1 - y0));
}
