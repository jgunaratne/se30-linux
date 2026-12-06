/* SPDX-License-Identifier: GPL-2.0 */
/* What a document is made of, and changing it: see write.h. */
#include <stdlib.h>
#include <string.h>

#include "write.h"

const Face plain_face = { FONT_SMALL, 1, 0 };
const Para plain_para = { ALIGN_LEFT, SPACE_SINGLE, 0, 0, 0 };

int face_same(Face a, Face b)
{
	return a.font == b.font && a.scale == b.scale && a.style == b.style;
}

/* Room for want things of size bytes each in the array that array points
 * at, where there is room for *room. Returns 0, or -1 with everything as
 * it was. */
static int grow(void *array, int *room, int want, int size)
{
	void *old, *bigger;
	int more = *room;

	if (want <= *room)
		return 0;
	while (more < want)
		more = more ? more * 2 : 16;
	memcpy(&old, array, sizeof(old));
	bigger = realloc(old, (size_t)more * size);
	if (!bigger)
		return -1;
	memcpy(array, &bigger, sizeof(bigger));
	*room = more;
	return 0;
}

int content_init(Content *c)
{
	memset(c, 0, sizeof(*c));
	if (grow(&c->text, &c->room, 256, 1) ||
	    grow(&c->runs, &c->runs_room, 8, sizeof(Run)) ||
	    grow(&c->paras, &c->paras_room, 8, sizeof(Para))) {
		content_free(c);
		return -1;
	}
	c->runs[0].start = 0;
	c->runs[0].face = plain_face;
	c->nruns = 1;
	c->paras[0] = plain_para;
	c->nparas = 1;
	return 0;
}

void content_free(Content *c)
{
	free(c->text);
	free(c->runs);
	free(c->paras);
	memset(c, 0, sizeof(*c));
}

int content_copy(Content *dst, const Content *src)
{
	Content copy = { 0 };

	if (grow(&copy.text, &copy.room, src->len + 1, 1) ||
	    grow(&copy.runs, &copy.runs_room, src->nruns, sizeof(Run)) ||
	    grow(&copy.paras, &copy.paras_room, src->nparas, sizeof(Para))) {
		content_free(&copy);
		return -1;
	}
	memcpy(copy.text, src->text, src->len);
	memcpy(copy.runs, src->runs, src->nruns * sizeof(Run));
	memcpy(copy.paras, src->paras, src->nparas * sizeof(Para));
	copy.len = src->len;
	copy.nruns = src->nruns;
	copy.nparas = src->nparas;
	content_free(dst);
	*dst = copy;
	return 0;
}

/* The run a byte is in: the last that begins at or before it. */
static int run_at(const Content *c, int pos)
{
	int lo = 0, hi = c->nruns - 1;

	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;

		if (c->runs[mid].start <= pos)
			lo = mid;
		else
			hi = mid - 1;
	}
	return lo;
}

Face content_face(const Content *c, int pos)
{
	return c->runs[run_at(c, pos)].face;
}

int content_para_of(const Content *c, int pos)
{
	const char *p = c->text, *end = c->text + pos;
	int n = 0;

	while (p < end && (p = memchr(p, '\n', end - p))) {
		n++;
		p++;
	}
	return n;
}

/*
 * Puts the runs to rights after a change: one with nothing in it goes,
 * and two alike that have come to be next to each other become one.
 */
static void tidy(Content *c)
{
	int i, n = 0;

	for (i = 0; i < c->nruns; i++) {
		int end = i + 1 < c->nruns ? c->runs[i + 1].start : c->len;

		/* The last may be empty if it is all there is. */
		if (c->runs[i].start >= end && (i + 1 < c->nruns || n))
			continue;
		if (n && face_same(c->runs[n - 1].face, c->runs[i].face))
			continue;
		c->runs[n++] = c->runs[i];
	}
	c->runs[0].start = 0;
	c->nruns = n;
}

/* Has a run begin at pos, if one does not already. The caller has seen
 * to it that there is room for one more. */
static void split(Content *c, int pos)
{
	int i = run_at(c, pos);

	if (pos <= 0 || pos >= c->len || c->runs[i].start == pos)
		return;
	memmove(&c->runs[i + 2], &c->runs[i + 1],
		(c->nruns - i - 1) * sizeof(Run));
	c->runs[i + 1].start = pos;
	c->runs[i + 1].face = c->runs[i].face;
	c->nruns++;
}

static int count_ends(const char *text, int n)
{
	int i, ends = 0;

	for (i = 0; i < n; i++)
		ends += text[i] == '\n';
	return ends;
}

int content_insert(Content *c, int at, const char *text, int n, Face face)
{
	int ends = count_ends(text, n);
	int para = ends ? content_para_of(c, at) : 0;
	int i, k;

	if (n <= 0)
		return 0;
	if (grow(&c->text, &c->room, c->len + n + 1, 1) ||
	    grow(&c->runs, &c->runs_room, c->nruns + 2, sizeof(Run)) ||
	    grow(&c->paras, &c->paras_room, c->nparas + ends, sizeof(Para)))
		return -1;
	split(c, at);
	memmove(c->text + at + n, c->text + at, c->len - at);
	memcpy(c->text + at, text, n);
	c->len += n;
	/* The runs from here on are further along, and before them there
	 * is a new one for what was put in. */
	for (i = 0; i < c->nruns && c->runs[i].start < at; i++)
		;
	if (i < c->nruns && c->runs[i].start == at && at == 0 &&
	    c->len == n) {
		/* Into nothing: the one run there is takes the face. */
		c->runs[0].face = face;
	} else {
		for (k = i; k < c->nruns; k++)
			c->runs[k].start += n;
		memmove(&c->runs[i + 1], &c->runs[i],
			(c->nruns - i) * sizeof(Run));
		c->runs[i].start = at;
		c->runs[i].face = face;
		c->nruns++;
	}
	tidy(c);
	/* A line end makes two paragraphs of one, set alike. */
	if (ends) {
		memmove(&c->paras[para + 1 + ends], &c->paras[para + 1],
			(c->nparas - para - 1) * sizeof(Para));
		for (k = 1; k <= ends; k++)
			c->paras[para + k] = c->paras[para];
		c->nparas += ends;
	}
	return 0;
}

int content_append(Content *c, const char *text, int n, Face face, Para para)
{
	int ends = count_ends(text, n);
	int i;

	if (n <= 0)
		return 0;
	if (grow(&c->text, &c->room, c->len + n + 1, 1) ||
	    grow(&c->runs, &c->runs_room, c->nruns + 1, sizeof(Run)) ||
	    grow(&c->paras, &c->paras_room, c->nparas + ends, sizeof(Para)))
		return -1;
	if (!c->len) {
		c->runs[0].face = face;
	} else if (!face_same(c->runs[c->nruns - 1].face, face)) {
		c->runs[c->nruns].start = c->len;
		c->runs[c->nruns].face = face;
		c->nruns++;
	}
	memcpy(c->text + c->len, text, n);
	c->len += n;
	/* Each line end ends the last paragraph there was, and begins
	 * another: set alike until something more is known of it. */
	for (i = 0; i < ends; i++) {
		c->paras[c->nparas - 1] = para;
		c->paras[c->nparas] = para;
		c->nparas++;
	}
	return 0;
}

void content_delete(Content *c, int from, int to)
{
	int n = to - from, ends, para, i;
	Face face;

	if (n <= 0)
		return;
	ends = count_ends(c->text + from, n);
	para = ends ? content_para_of(c, from) : 0;
	face = content_face(c, from);
	memmove(c->text + from, c->text + to, c->len - to);
	c->len -= n;
	for (i = 0; i < c->nruns; i++) {
		int start = c->runs[i].start;

		c->runs[i].start = start <= from ? start :
				   start >= to ? start - n : from;
	}
	tidy(c);
	/* With nothing left, what is typed next is as the first of what
	 * went was. */
	if (!c->len)
		c->runs[0].face = face;
	/* With a line end gone, two paragraphs are one, set as the first
	 * of them was. */
	if (ends) {
		memmove(&c->paras[para + 1], &c->paras[para + 1 + ends],
			(c->nparas - para - 1 - ends) * sizeof(Para));
		c->nparas -= ends;
	}
}

int content_restyle(Content *c, int from, int to,
		    void (*change)(Face *face, int arg), int arg)
{
	int i;

	if (from >= to)
		return 0;
	if (grow(&c->runs, &c->runs_room, c->nruns + 2, sizeof(Run)))
		return -1;
	split(c, from);
	split(c, to);
	for (i = 0; i < c->nruns; i++)
		if (c->runs[i].start >= from && c->runs[i].start < to)
			change(&c->runs[i].face, arg);
	tidy(c);
	return 0;
}

/* ---- pieces of documents: what Cut and Copy take, and Paste puts ---- */

int content_slice(Content *dst, const Content *src, int from, int to)
{
	Content part;
	int para = content_para_of(src, from);
	int run = run_at(src, from);
	int at = from;

	if (content_init(&part))
		return -1;
	/* A stretch at a time that is all of one run and of one paragraph. */
	while (at < to) {
		const char *end;
		int stop = to;

		if (run + 1 < src->nruns && src->runs[run + 1].start < stop)
			stop = src->runs[run + 1].start;
		end = memchr(src->text + at, '\n', stop - at);
		if (end)
			stop = end - src->text + 1;
		if (content_append(&part, src->text + at, stop - at,
				   src->runs[run].face, src->paras[para])) {
			content_free(&part);
			return -1;
		}
		if (end && para + 1 < src->nparas)
			para++;
		at = stop;
		while (run + 1 < src->nruns && src->runs[run + 1].start <= at)
			run++;
	}
	part.paras[part.nparas - 1] = src->paras[para];
	content_free(dst);
	*dst = part;
	return 0;
}

int content_paste(Content *c, int at, const Content *part)
{
	int ends = part->nparas - 1;
	int para = ends ? content_para_of(c, at) : 0;
	int i;

	/* Room for all of it first: then none of it can fail. */
	if (grow(&c->text, &c->room, c->len + part->len + 1, 1) ||
	    grow(&c->runs, &c->runs_room, c->nruns + 2 * part->nruns + 2,
		 sizeof(Run)) ||
	    grow(&c->paras, &c->paras_room, c->nparas + ends, sizeof(Para)))
		return -1;
	for (i = 0; i < part->nruns; i++) {
		int start = part->runs[i].start;
		int end = i + 1 < part->nruns ? part->runs[i + 1].start :
			  part->len;

		content_insert(c, at + start, part->text + start, end - start,
			       part->runs[i].face);
	}
	/* A paragraph's format goes with its end: those that the piece
	 * brought the ends of are set as they were where it came from. */
	for (i = 0; i < ends; i++)
		c->paras[para + i] = part->paras[i];
	return 0;
}

void para_fit(Para *p)
{
	int most = COL_W - LEAST_W;

	if (p->align > ALIGN_FULL)
		p->align = ALIGN_LEFT;
	if (p->spacing > SPACE_DOUBLE)
		p->spacing = SPACE_SINGLE;
	if (p->right < 0)
		p->right = 0;
	if (p->right > most)
		p->right = most;
	most -= p->right;
	if (p->left < 0)
		p->left = 0;
	if (p->left > most)
		p->left = most;
	if (p->left + p->first < 0)
		p->first = -p->left;
	if (p->left + p->first > most)
		p->first = most - p->left;
}

int para_same(const Para *a, const Para *b)
{
	return a->align == b->align && a->spacing == b->spacing &&
	       a->left == b->left && a->first == b->first &&
	       a->right == b->right;
}

/* ---- characters ---- */

int utf8_put(char *out, unsigned code)
{
	if (code < 0x80) {
		out[0] = code;
		return 1;
	}
	if (code < 0x800) {
		out[0] = 0xC0 | code >> 6;
		out[1] = 0x80 | (code & 0x3F);
		return 2;
	}
	if (code < 0x10000) {
		out[0] = 0xE0 | code >> 12;
		out[1] = 0x80 | (code >> 6 & 0x3F);
		out[2] = 0x80 | (code & 0x3F);
		return 3;
	}
	out[0] = 0xF0 | (code >> 18 & 0x07);
	out[1] = 0x80 | (code >> 12 & 0x3F);
	out[2] = 0x80 | (code >> 6 & 0x3F);
	out[3] = 0x80 | (code & 0x3F);
	return 4;
}

unsigned ansi_code(unsigned char byte)
{
	/* 0x80 to 0x9F, where Windows has characters and Latin-1 none. */
	static const uint16_t high[32] = {
		0x20AC, '?', 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
		0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, '?', 0x017D, '?',
		'?', 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
		0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, '?', 0x017E, 0x0178,
	};

	return byte >= 0x80 && byte < 0xA0 ? high[byte - 0x80] : byte;
}

int utf8_proper(const char *text, int avail)
{
	const unsigned char *p = (const unsigned char *)text;
	unsigned code;
	int len, i;

	if (avail < 1)
		return 0;
	if (p[0] < 0x80)
		return 1;
	len = p[0] < 0xC2 ? 0 : p[0] < 0xE0 ? 2 : p[0] < 0xF0 ? 3 :
	      p[0] < 0xF5 ? 4 : 0;
	if (!len || len > avail)
		return 0;
	code = p[0] & (0xFF >> (len + 1));
	for (i = 1; i < len; i++) {
		if ((p[i] & 0xC0) != 0x80)
			return 0;
		code = code << 6 | (p[i] & 0x3F);
	}
	/* Not the long way of writing a short one, nor half of a pair. */
	if ((len == 3 && (code < 0x800 || (code >= 0xD800 && code < 0xE000))) ||
	    (len == 4 && (code < 0x10000 || code > 0x10FFFF)))
		return 0;
	return len;
}

char *utf8_clean(const char *in, int n, int *out_n)
{
	/* The most one byte can become is the three of a character from
	 * the table above. */
	char *out = malloc((size_t)n * 3 + 1);
	int i = 0, k = 0;

	if (!out)
		return 0;
	while (i < n) {
		unsigned char c = in[i];
		int len;

		if (c == '\r') {
			/* A line ended the Macintosh way, or the DOS way. */
			out[k++] = '\n';
			i += i + 1 < n && in[i + 1] == '\n' ? 2 : 1;
		} else if ((c < 0x20 && c != '\t' && c != '\n') || c == 0x7F) {
			i++;
		} else if ((len = utf8_proper(in + i, n - i))) {
			memcpy(out + k, in + i, len);
			k += len;
			i += len;
		} else {
			k += utf8_put(out + k, ansi_code(c));
			i++;
		}
	}
	out[k] = 0;
	*out_n = k;
	return out;
}
