/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Write's documents on disk.
 *
 * They are kept as Rich Text, as much of it as says what a document here
 * has: so that other word processors open them, and theirs open here with
 * what there is a way to show of how they looked.
 *
 *   {\rtf1\ansi\deff0
 *   {\fonttbl{\f0\fswiss Small;}{\f1\fswiss System;}{\f2\fmodern Fixed Width;}}
 *   \pard\ql\li0\fi0\ri0\sl240\slmult1 \f0\fs18 Plain and \b bold\b0 .\par
 *   }
 *
 * Braces hold a group. A backslash begins a word about the text that
 * follows, as far as the end of its group; a number may end the word, and
 * one space after it is not text. \pard begins a paragraph's format: set
 * left, centered, right or to both margins (\ql \qc \qr \qj), with its
 * left, first-line and right indents (\li \fi \ri) in twentieths of a
 * point, of which a pixel here is one, and its lines 240, 360 or 480
 * to the single line (\sl, with \slmult1). \f chooses from the table of
 * fonts and \fs gives a size in half points; \b \i \ul \outl \shad are
 * the styles, each switched off again by a 0 after it (underlining by
 * \ulnone). \par ends a paragraph, \tab is a tab, and a character outside
 * ASCII is \u and its number, then a ? for whoever cannot read that.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "write.h"

#define TWIPS		20	/* twentieths of a point in a pixel */
#define DEPTH		64	/* groups within groups that are followed */
#define MAX_FONTS	128	/* of a document's own, by number */

static const struct {
	const char *family, *name;
	int size;		/* in half points, at its ordinary size */
} font_info[FONT_COUNT] = {
	{ "swiss", "Small", 18 },
	{ "swiss", "System", 24 },
	{ "modern", "Fixed Width", 18 },
};

static const struct {
	int bit;
	const char *on, *off;
} styles[] = {
	{ S8_BOLD, "\\b", "\\b0" },
	{ S8_ITALIC, "\\i", "\\i0" },
	{ S8_UNDERLINE, "\\ul", "\\ulnone" },
	{ S8_OUTLINE, "\\outl", "\\outl0" },
	{ S8_SHADOW, "\\shad", "\\shad0" },
};
#define STYLES	((int)(sizeof(styles) / sizeof(styles[0])))

/* ---- writing ---- */

static void put_para(FILE *f, const Para *p)
{
	static const char *const align[] = { "\\ql", "\\qc", "\\qr", "\\qj" };
	static const int lines[] = { 240, 360, 480 };

	fprintf(f, "\\pard%s\\li%d\\fi%d\\ri%d\\sl%d\\slmult1 ",
		align[p->align <= ALIGN_FULL ? p->align : ALIGN_LEFT],
		p->left * TWIPS, p->first * TWIPS, p->right * TWIPS,
		lines[p->spacing <= SPACE_DOUBLE ? p->spacing : SPACE_SINGLE]);
}

/* Says what is different about a face from the one before it; all there
 * is to say, if none came before. */
static void put_face(FILE *f, const Face *was, Face now)
{
	int font = now.font < FONT_COUNT ? now.font : FONT_SMALL;
	int said = 0, i;

	if (!was || was->font != now.font) {
		fprintf(f, "\\f%d", font);
		said = 1;
	}
	if (!was || was->font != now.font || was->scale != now.scale) {
		fprintf(f, "\\fs%d", font_info[font].size * now.scale);
		said = 1;
	}
	for (i = 0; i < STYLES; i++) {
		int before = was ? was->style & styles[i].bit : 0;
		int after = now.style & styles[i].bit;

		if (before != after) {
			fputs(after ? styles[i].on : styles[i].off, f);
			said = 1;
		}
	}
	if (said)
		fputc(' ', f);
}

/* One character, which *text is moved past. */
static void put_char(FILE *f, const char **text)
{
	const unsigned char *p = (const unsigned char *)*text;
	unsigned char c = p[0];
	int len = c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4, i;
	unsigned code;

	if (c < 0x80) {
		(*text)++;
		if (c == '\\' || c == '{' || c == '}') {
			fputc('\\', f);
			fputc(c, f);
		} else if (c == '\t') {
			fputs("\\tab ", f);
		} else if (c >= 0x20) {
			fputc(c, f);
		}
		return;
	}
	/* What is in a document is proper UTF-8: text.c sees to that. */
	code = c & (0xFF >> (len + 1));
	for (i = 1; i < len; i++)
		code = code << 6 | (p[i] & 0x3F);
	*text += len;
	if (code >= 0x10000) {
		/* Beyond what one such number holds: as a pair of them. */
		code -= 0x10000;
		fprintf(f, "\\u%d?", (int16_t)(0xD800 + (code >> 10)));
		code = 0xDC00 + (code & 0x3FF);
	}
	fprintf(f, "\\u%d?", (int16_t)code);
}

static void put_document(FILE *f, const Content *c)
{
	const char *p = c->text, *end = c->text + c->len;
	Face face = plain_face;
	int run = 0, para = 0, begun = 0, i;

	fputs("{\\rtf1\\ansi\\deff0\n{\\fonttbl", f);
	for (i = 0; i < FONT_COUNT; i++)
		fprintf(f, "{\\f%d\\f%s %s;}", i, font_info[i].family,
			font_info[i].name);
	fputs("}\n", f);
	put_para(f, &c->paras[0]);
	for (;;) {
		int at = p - c->text;

		while (run + 1 < c->nruns && c->runs[run + 1].start <= at)
			run++;
		if (!begun || !face_same(face, c->runs[run].face)) {
			put_face(f, begun ? &face : 0, c->runs[run].face);
			face = c->runs[run].face;
			begun = 1;
		}
		if (p >= end)
			break;
		if (*p == '\n') {
			fputs("\\par\n", f);
			p++;
			if (para + 1 < c->nparas)
				para++;
			put_para(f, &c->paras[para]);
		} else {
			put_char(f, &p);
		}
	}
	fputs("\\par\n}\n", f);
}

int rtf_write(const char *path, const Content *c)
{
	char part[600];
	const char *slash = strrchr(path, '/');
	int dir = slash ? (int)(slash - path) + 1 : 0;
	int ok;
	FILE *f;

	/* Made beside where it is to go and given its name at the end:
	 * what was there before is there until all of this is. */
	snprintf(part, sizeof(part), "%.*s.write-%d", dir, path,
		 (int)getpid());
	f = fopen(part, "we");
	if (!f)
		return -1;
	put_document(f, c);
	ok = !ferror(f);
	if (fclose(f))
		ok = 0;
	if (ok && rename(part, path))
		ok = 0;
	if (!ok) {
		int saved = errno;

		unlink(part);
		errno = saved;
		return -1;
	}
	return 0;
}

/* ---- reading ---- */

/* What is so of the text at some depth of groups. */
typedef struct {
	int font;		/* the document's number for it */
	int size;		/* half points */
	int style;
	Para para;
	int spread;		/* \sl, and whether it counts in lines */
	int in_lines;
	int skip;		/* in a group that is not the document's text */
	int table;		/* in the table of fonts */
	int stand_ins;		/* how many characters follow a \u for those
				 * who cannot read it */
} State;

typedef struct {
	const char *p, *end;
	Content out;
	State st[DEPTH];
	int depth;
	int deeper;		/* groups past the deepest that is followed */
	uint8_t fonts[MAX_FONTS];	/* which of ours each of its fonts is */
	int default_font;
	/* An entry of the font table as it is read. */
	int entry, entry_fixed, name_len;
	char name[48];
	/* Text waiting to be added, all of one face. */
	char held[256];
	int nheld;
	Face held_face;
	Para last_para;		/* how the paragraph of the last text is set */
	int ended;		/* the last thing added ended a paragraph */
	int to_skip;		/* stand-ins for a \u still to come */
	unsigned pair;		/* the first of a pair of \u, or 0 */
	int failed;
} Reader;

static Face face_of(const Reader *r, const State *s)
{
	Face face;

	face.font = s->font >= 0 && s->font < MAX_FONTS ? r->fonts[s->font] :
		    FONT_SMALL;
	/* Half as big again as the font is here or more: twice the size. */
	face.scale = s->size * 2 >= font_info[face.font].size * 3 ? 2 : 1;
	face.style = s->style;
	return face;
}

static Para para_of(const State *s)
{
	Para para = s->para;

	para.spacing = !s->in_lines || s->spread < 300 ? SPACE_SINGLE :
		       s->spread < 420 ? SPACE_HALF : SPACE_DOUBLE;
	para_fit(&para);
	return para;
}

static void flush(Reader *r)
{
	if (r->nheld && content_append(&r->out, r->held, r->nheld,
				       r->held_face, plain_para))
		r->failed = 1;
	r->nheld = 0;
}

/* Adds bytes that are a whole character, or several. */
static void add(Reader *r, const char *text, int n)
{
	State *s = &r->st[r->depth];
	Face face;

	if (s->skip || s->table)
		return;
	face = face_of(r, s);
	if (r->nheld + n > (int)sizeof(r->held) ||
	    (r->nheld && !face_same(face, r->held_face)))
		flush(r);
	r->held_face = face;
	memcpy(r->held + r->nheld, text, n);
	r->nheld += n;
	r->last_para = para_of(s);
	r->ended = 0;
}

static void add_code(Reader *r, unsigned code)
{
	char utf8[4];

	/* A file may give any number for a character: only those that are
	 * characters, and can be seen, become text. */
	if (code > 0x10FFFF || (code >= 0xD800 && code < 0xE000))
		return;
	if (code == '\t' || (code >= 0x20 && code != 0x7F))
		add(r, utf8, utf8_put(utf8, code));
}

static void end_para(Reader *r)
{
	State *s = &r->st[r->depth];

	if (s->skip || s->table)
		return;
	flush(r);
	if (content_append(&r->out, "\n", 1, face_of(r, s), para_of(s)))
		r->failed = 1;
	r->last_para = para_of(s);
	r->ended = 1;
}

/* A character of the font table: part of a font's name, or the end of
 * one, at which what was said of it is taken down. */
static void table_char(Reader *r, char c)
{
	if (c != ';') {
		if (r->name_len + 1 < (int)sizeof(r->name))
			r->name[r->name_len++] = c;
		return;
	}
	r->name[r->name_len] = 0;
	if (r->entry >= 0 && r->entry < MAX_FONTS) {
		const char *name = r->name;
		int ours = FONT_SMALL;

		while (*name == ' ')
			name++;
		if (!strcmp(name, font_info[FONT_SYSTEM].name) ||
		    strstr(name, "Chicago"))
			ours = FONT_SYSTEM;
		else if (r->entry_fixed || strstr(name, "Courier") ||
			 strstr(name, "Mono") || strstr(name, "Fixed"))
			ours = FONT_FIXED;
		r->fonts[r->entry] = ours;
	}
	r->name_len = 0;
	r->entry_fixed = 0;
}

static int in_list(const char *word, const char *const *list)
{
	for (; *list; list++)
		if (!strcmp(word, *list))
			return 1;
	return 0;
}

/* A word, with the number after it if has is set. */
static void word(Reader *r, const char *w, int has, int n)
{
	/* Groups that begin with one of these hold something other than
	 * the text: none of it is. */
	static const char *const not_text[] = {
		"colortbl", "stylesheet", "info", "pict", "object", "header",
		"headerl", "headerr", "headerf", "footer", "footerl",
		"footerr", "footerf", "footnote", "fldinst", "xe", "tc",
		"filetbl", "revtbl", "listtable", "listoverridetable",
		"themedata", "colorschememapping", "datastore", "latentstyles",
		"generator", "template", "annotation", "atnid", "atnauthor",
		"bkmkstart", "bkmkend", 0,
	};
	static const struct {
		const char *word;
		unsigned code;
	} named[] = {
		{ "tab", '\t' }, { "cell", '\t' }, { "emdash", 0x2014 },
		{ "endash", 0x2013 }, { "lquote", 0x2018 },
		{ "rquote", 0x2019 }, { "ldblquote", 0x201C },
		{ "rdblquote", 0x201D }, { "bullet", 0x2022 },
		{ "emspace", ' ' }, { "enspace", ' ' }, { "qmspace", ' ' },
	};
	State *s = &r->st[r->depth];
	int on = !has || n != 0;
	int px = n / TWIPS;
	unsigned i;

	r->to_skip = 0;
	if (!strcmp(w, "bin")) {
		/* So many bytes that are not text at all: stepped over. */
		if (has && n > 0)
			r->p += n < r->end - r->p ? n : r->end - r->p;
		return;
	}
	if (!strcmp(w, "u")) {
		unsigned code = n < 0 ? n + 65536 : n;

		r->to_skip = s->stand_ins;
		if (code >= 0xD800 && code < 0xDC00) {
			r->pair = code;
		} else if (code >= 0xDC00 && code < 0xE000) {
			if (r->pair)
				add_code(r, 0x10000 +
					 ((r->pair - 0xD800) << 10) +
					 (code - 0xDC00));
			r->pair = 0;
		} else {
			r->pair = 0;
			add_code(r, code);
		}
		return;
	}
	r->pair = 0;
	if (s->table) {
		if (!strcmp(w, "f")) {
			r->entry = n;
			r->entry_fixed = 0;
			r->name_len = 0;
		} else if (!strcmp(w, "fmodern")) {
			r->entry_fixed = 1;
		}
		return;
	}
	if (!strcmp(w, "fonttbl")) {
		s->table = 1;
		r->entry = -1;
		r->name_len = 0;
	} else if (in_list(w, not_text)) {
		s->skip = 1;
	} else if (!strcmp(w, "par") || !strcmp(w, "line") ||
		   !strcmp(w, "sect") || !strcmp(w, "row")) {
		end_para(r);
	} else if (!strcmp(w, "pard")) {
		s->para = plain_para;
		s->spread = 0;
		s->in_lines = 0;
	} else if (!strcmp(w, "ql")) {
		s->para.align = ALIGN_LEFT;
	} else if (!strcmp(w, "qc")) {
		s->para.align = ALIGN_CENTER;
	} else if (!strcmp(w, "qr")) {
		s->para.align = ALIGN_RIGHT;
	} else if (!strcmp(w, "qj")) {
		s->para.align = ALIGN_FULL;
	} else if (!strcmp(w, "li")) {
		s->para.left = px < -COL_W ? -COL_W : px > COL_W ? COL_W : px;
	} else if (!strcmp(w, "fi")) {
		s->para.first = px < -COL_W ? -COL_W : px > COL_W ? COL_W : px;
	} else if (!strcmp(w, "ri")) {
		s->para.right = px < -COL_W ? -COL_W : px > COL_W ? COL_W : px;
	} else if (!strcmp(w, "sl")) {
		s->spread = n < 0 ? -n : n;
	} else if (!strcmp(w, "slmult")) {
		s->in_lines = n == 1;
	} else if (!strcmp(w, "plain")) {
		s->font = r->default_font;
		s->size = 24;
		s->style = 0;
	} else if (!strcmp(w, "deff")) {
		r->default_font = s->font = n;
	} else if (!strcmp(w, "f")) {
		s->font = n;
	} else if (!strcmp(w, "fs")) {
		s->size = n;
	} else if (!strcmp(w, "b")) {
		s->style = on ? s->style | S8_BOLD : s->style & ~S8_BOLD;
	} else if (!strcmp(w, "i")) {
		s->style = on ? s->style | S8_ITALIC : s->style & ~S8_ITALIC;
	} else if (!strcmp(w, "ul") || !strcmp(w, "uld") ||
		   !strcmp(w, "uldb") || !strcmp(w, "ulw")) {
		s->style = on ? s->style | S8_UNDERLINE :
				s->style & ~S8_UNDERLINE;
	} else if (!strcmp(w, "ulnone")) {
		s->style &= ~S8_UNDERLINE;
	} else if (!strcmp(w, "outl")) {
		s->style = on ? (s->style | S8_OUTLINE) & ~S8_SHADOW :
				s->style & ~S8_OUTLINE;
	} else if (!strcmp(w, "shad")) {
		s->style = on ? (s->style | S8_SHADOW) & ~S8_OUTLINE :
				s->style & ~S8_SHADOW;
	} else if (!strcmp(w, "uc")) {
		s->stand_ins = n < 0 ? 0 : n;
	} else {
		for (i = 0; i < sizeof(named) / sizeof(named[0]); i++)
			if (!strcmp(w, named[i].word))
				add_code(r, named[i].code);
	}
}

static int hex(char c)
{
	return c >= '0' && c <= '9' ? c - '0' :
	       c >= 'a' && c <= 'f' ? c - 'a' + 10 :
	       c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* What follows a backslash. */
static void control(Reader *r)
{
	State *s = &r->st[r->depth];
	char w[32];
	int len = 0, has = 0, n = 0, minus = 0;
	char c;

	if (r->p >= r->end)
		return;
	c = *r->p;
	if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
		while (r->p < r->end && ((*r->p >= 'a' && *r->p <= 'z') ||
					 (*r->p >= 'A' && *r->p <= 'Z'))) {
			if (len + 1 < (int)sizeof(w))
				w[len++] = *r->p;
			r->p++;
		}
		w[len] = 0;
		if (r->p < r->end && *r->p == '-' && r->p + 1 < r->end &&
		    r->p[1] >= '0' && r->p[1] <= '9') {
			minus = 1;
			r->p++;
		}
		while (r->p < r->end && *r->p >= '0' && *r->p <= '9') {
			if (n < 100000000)
				n = n * 10 + (*r->p - '0');
			has = 1;
			r->p++;
		}
		if (r->p < r->end && *r->p == ' ')
			r->p++;
		word(r, w, has, minus ? -n : n);
		return;
	}
	r->p++;
	switch (c) {
	case '\\':
	case '{':
	case '}':
		if (r->to_skip)
			r->to_skip--;
		else if (s->table)
			table_char(r, c);
		else
			add(r, &c, 1);
		break;
	case '\'':
		if (r->end - r->p >= 2 && hex(r->p[0]) >= 0 &&
		    hex(r->p[1]) >= 0) {
			unsigned byte = hex(r->p[0]) << 4 | hex(r->p[1]);

			r->p += 2;
			if (r->to_skip)
				r->to_skip--;
			else if (!s->table)
				add_code(r, ansi_code(byte));
		}
		break;
	case '*':
		/* "What follows may be left out by those who do not know
		 * it": nothing that is known here is marked so. */
		s->skip = 1;
		break;
	case '~':
		add(r, " ", 1);
		break;
	case '_':
		add(r, "-", 1);
		break;
	case '\n':
	case '\r':
		end_para(r);
		break;
	}
}

int rtf_read(const char *data, int len, Content *out)
{
	Reader *r = calloc(1, sizeof(*r));
	State *s;
	int ok;

	if (!r || content_init(&r->out)) {
		free(r);
		return -1;
	}
	r->p = data;
	r->end = data + len;
	s = &r->st[0];
	s->size = 24;
	s->para = plain_para;
	s->stand_ins = 1;
	r->last_para = plain_para;
	while (r->p < r->end && !r->failed) {
		char c = *r->p++;

		s = &r->st[r->depth];
		if (c == '{') {
			r->to_skip = 0;
			if (r->depth + 1 < DEPTH) {
				r->st[r->depth + 1] = *s;
				r->depth++;
			} else {
				r->deeper++;
			}
		} else if (c == '}') {
			r->to_skip = 0;
			if (r->deeper)
				r->deeper--;
			else if (r->depth)
				r->depth--;
			if (!r->depth && !r->deeper)
				break;		/* the end of the document */
		} else if (c == '\\') {
			control(r);
		} else if (c == '\n' || c == '\r' || !c) {
			/* How the file is broken into lines says nothing. */
		} else if (r->to_skip) {
			r->to_skip--;
		} else if (s->table) {
			if (!s->skip)
				table_char(r, c);
		} else if ((unsigned char)c < 0x80) {
			add_code(r, (unsigned char)c);
		} else {
			/* Not what the format allows, but some write it:
			 * UTF-8 as it stands, or a byte of Windows' Latin. */
			int n = utf8_proper(r->p - 1, r->end - (r->p - 1));

			if (n) {
				add(r, r->p - 1, n);
				r->p += n - 1;
			} else {
				add_code(r, ansi_code(c));
			}
		}
	}
	flush(r);
	ok = !r->failed;
	if (ok && r->ended) {
		/* A paragraph's end ends it: after the last there is not
		 * one more paragraph, with nothing in it. */
		r->out.len--;
		r->out.nparas--;
		if (r->out.nruns > 1 &&
		    r->out.runs[r->out.nruns - 1].start >= r->out.len)
			r->out.nruns--;
	} else if (ok) {
		r->out.paras[r->out.nparas - 1] = r->last_para;
	}
	if (ok) {
		content_free(out);
		*out = r->out;
	} else {
		content_free(&r->out);
	}
	free(r);
	return ok ? 0 : -1;
}

int plain_read(const char *data, int len, Content *out)
{
	Content fresh;
	int n;
	char *text = utf8_clean(data, len, &n);

	if (!text || content_init(&fresh)) {
		free(text);
		return -1;
	}
	if (content_append(&fresh, text, n, plain_face, plain_para)) {
		content_free(&fresh);
		free(text);
		return -1;
	}
	free(text);
	content_free(out);
	*out = fresh;
	return 0;
}
