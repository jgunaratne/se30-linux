// SPDX-License-Identifier: GPL-2.0
/*
 * Unit test for what a Write document is made of (system8/apps/write/
 * text.c) and for how it is kept on disk (rtf.c). Runs on the build
 * machine, with no window server:
 *
 *     test/unit.sh
 *
 * The document under test is changed at random, thousands of times, and
 * so is a second one kept the slow and obvious way: every character with
 * its own face beside it, every paragraph with its own format. After each
 * change the two have to say the same. Then documents are written out and
 * read back, files from other word processors are read, and the reader is
 * fed files with mistakes in them, which it has to survive.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../system8/apps/write/write.h"

#define MOST	3000		/* bytes in the documents made here */

static int failures;
static const char *doing = "";

static void fail(const char *format, ...)
{
	va_list args;

	if (++failures > 20)
		return;
	printf("FAIL write, %s: ", doing);
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
}

/* ---- random numbers, the same every time ---- */

static unsigned seed = 12345;

static int pick(int below)
{
	seed = seed * 1103515245u + 12345u;
	return (int)(seed >> 8) % below;
}

/* ---- the obvious document ---- */

typedef struct {
	char text[MOST + 64];
	Face face[MOST + 64];
	int len;
	Para para[MOST + 64];
	int nparas;
	Face empty_face;	/* of what is typed into it when it is empty */
} Model;

static int ends_in(const char *text, int n)
{
	int i, ends = 0;

	for (i = 0; i < n; i++)
		ends += text[i] == '\n';
	return ends;
}

static void model_init(Model *m)
{
	memset(m, 0, sizeof(*m));
	m->para[0] = plain_para;
	m->nparas = 1;
	m->empty_face = plain_face;
}

static void model_insert(Model *m, int at, const char *text, int n, Face face)
{
	int ends = ends_in(text, n), para = ends_in(m->text, at), i;

	memmove(m->text + at + n, m->text + at, m->len - at);
	memmove(m->face + at + n, m->face + at, (m->len - at) * sizeof(Face));
	memcpy(m->text + at, text, n);
	for (i = 0; i < n; i++)
		m->face[at + i] = face;
	m->len += n;
	memmove(m->para + para + 1 + ends, m->para + para + 1,
		(m->nparas - para - 1) * sizeof(Para));
	for (i = 1; i <= ends; i++)
		m->para[para + i] = m->para[para];
	m->nparas += ends;
}

static void model_delete(Model *m, int from, int to)
{
	int ends = ends_in(m->text + from, to - from);
	int para = ends_in(m->text, from);

	if (to <= from)
		return;
	if (to - from == m->len)
		m->empty_face = m->face[0];
	memmove(m->text + from, m->text + to, m->len - to);
	memmove(m->face + from, m->face + to, (m->len - to) * sizeof(Face));
	m->len -= to - from;
	memmove(m->para + para + 1, m->para + para + 1 + ends,
		(m->nparas - para - 1 - ends) * sizeof(Para));
	m->nparas -= ends;
}

/* ---- comparing ---- */

static int proper(const char *text, int len)
{
	int i = 0, n;

	while (i < len) {
		n = utf8_proper(text + i, len - i);
		if (!n)
			return 0;
		i += n;
	}
	return 1;
}

/* What has to be so of any document, whatever is in it. */
static void check_sound(const Content *c)
{
	int i;

	if (c->nruns < 1 || c->runs[0].start != 0)
		fail("the first run does not begin the text");
	for (i = 1; i < c->nruns; i++) {
		if (c->runs[i].start <= c->runs[i - 1].start ||
		    c->runs[i].start >= c->len)
			fail("run %d begins at %d, after one at %d, of %d "
			     "bytes", i, c->runs[i].start,
			     c->runs[i - 1].start, c->len);
		if (face_same(c->runs[i].face, c->runs[i - 1].face))
			fail("runs %d and %d are of one face", i - 1, i);
	}
	if (c->nparas != ends_in(c->text, c->len) + 1)
		fail("%d formats for %d paragraphs", c->nparas,
		     ends_in(c->text, c->len) + 1);
	if (!proper(c->text, c->len))
		fail("the text is not proper UTF-8");
}

static void check_same(const Content *c, const Model *m)
{
	int i;

	check_sound(c);
	if (c->len != m->len || memcmp(c->text, m->text, m->len)) {
		fail("the text is not the same (%d bytes for %d)", c->len,
		     m->len);
		return;
	}
	for (i = 0; i < m->len; i++) {
		if (!face_same(content_face(c, i), m->face[i])) {
			fail("byte %d of %d has another face", i, m->len);
			break;
		}
	}
	if (!m->len && !face_same(content_face(c, 0), m->empty_face))
		fail("emptied, it has another face than its first byte had");
	if (c->nparas != m->nparas)
		return;		/* said already */
	for (i = 0; i < m->nparas; i++) {
		if (!para_same(&c->paras[i], &m->para[i])) {
			fail("paragraph %d of %d has another format", i,
			     m->nparas);
			break;
		}
	}
	if (m->len) {
		i = pick(m->len + 1);
		if (content_para_of(c, i) != ends_in(m->text, i))
			fail("byte %d is said to be in paragraph %d", i,
			     content_para_of(c, i));
	}
}

/* ---- things at random ---- */

static Face any_face(void)
{
	/* Few enough that neighbors often turn out alike. */
	Face face = { pick(FONT_COUNT), 1 + pick(2), 0 };

	if (!pick(3))
		face.style = 1 << pick(5);
	return face;
}

static Para any_para(void)
{
	Para para = { pick(4), pick(3), 9 * pick(8), 9 * (pick(9) - 4),
		      9 * pick(8) };

	para_fit(&para);
	return para;
}

/* Some text: letters, spaces, now and then a line end, a tab, a character
 * of more than one byte, or one that Rich Text has to say another way. */
static int any_text(char *text, int most)
{
	static const char *const odd[] = {
		"\n", "\t", "\xC3\xA9", "\xE2\x82\xAC", "\xF0\x9F\x99\x82",
		"\\", "{", "}", ";", "\xE2\x80\x94",
	};
	int n = 0, want = 1 + pick(most);

	while (n < want) {
		if (!pick(5)) {
			const char *s = odd[pick(10)];

			memcpy(text + n, s, strlen(s));
			n += strlen(s);
		} else {
			text[n++] = pick(6) ? 'a' + pick(26) : ' ';
		}
	}
	return n;
}

/* A place between two characters. */
static int any_place(const Model *m)
{
	int at = pick(m->len + 1);

	while (at < m->len && ((unsigned char)m->text[at] & 0xC0) == 0x80)
		at++;
	return at;
}

static void set_face(Face *face, int arg)
{
	face->font = arg & 3;
	face->scale = 1 + (arg >> 2 & 1);
	face->style = arg >> 3;
}

static void add_bold(Face *face, int arg)
{
	face->style |= arg;
}

/* ---- the tests ---- */

static void changes(void)
{
	static Model m, piece_m;
	Content c, piece = { 0 };
	char text[64];
	int round, i;

	doing = "changes at random";
	model_init(&m);
	if (content_init(&c)) {
		fail("no memory");
		return;
	}
	for (round = 0; round < 20000 && failures < 10; round++) {
		int what = pick(10);
		int from = any_place(&m), to = any_place(&m);

		if (from > to) {
			i = from;
			from = to;
			to = i;
		}
		if (what < 4 && m.len < MOST - 40) {
			Face face = any_face();
			int n = any_text(text, 12);

			if (content_insert(&c, from, text, n, face))
				fail("insert failed");
			model_insert(&m, from, text, n, face);
		} else if (what < 6) {
			/* Mostly a little; sometimes a lot, or all. */
			if (pick(8) && to - from > 20)
				to = from + pick(20);
			while (to < m.len &&
			       ((unsigned char)m.text[to] & 0xC0) == 0x80)
				to++;
			if (!pick(60)) {
				from = 0;
				to = m.len;
			}
			content_delete(&c, from, to);
			model_delete(&m, from, to);
		} else if (what < 8) {
			int arg = pick(4) << 3 | pick(2) << 2 | pick(3);

			if (pick(2)) {
				content_restyle(&c, from, to, set_face, arg);
				for (i = from; i < to; i++)
					set_face(&m.face[i], arg);
			} else {
				content_restyle(&c, from, to, add_bold, 1);
				for (i = from; i < to; i++)
					add_bold(&m.face[i], 1);
			}
		} else if (what < 9) {
			i = pick(m.nparas);
			c.paras[i] = m.para[i] = any_para();
		} else if (m.len < MOST / 2) {
			/* A piece cut out and put in somewhere. */
			int at = any_place(&m);
			int para = ends_in(m.text, from);
			int ends = ends_in(m.text + from, to - from);
			int into;

			if (content_slice(&piece, &c, from, to))
				fail("slice failed");
			model_init(&piece_m);
			memcpy(piece_m.text, m.text + from, to - from);
			memcpy(piece_m.face, m.face + from,
			       (to - from) * sizeof(Face));
			piece_m.len = to - from;
			memcpy(piece_m.para, m.para + para,
			       (ends + 1) * sizeof(Para));
			piece_m.nparas = ends + 1;
			if (piece_m.len) {
				piece_m.empty_face = piece_m.face[0];
				check_same(&piece, &piece_m);
			}
			if (content_paste(&c, at, &piece))
				fail("paste failed");
			into = ends_in(m.text, at);
			for (i = 0; i < piece_m.len; i++)
				model_insert(&m, at + i, piece_m.text + i, 1,
					     piece_m.face[i]);
			for (i = 0; i < ends; i++)
				m.para[into + i] = piece_m.para[i];
		}
		check_same(&c, &m);
	}
	content_free(&c);
	content_free(&piece);
}

/* A document of about so many bytes, made by adding to its end. */
static void make(Content *c, Model *m, int bytes)
{
	char text[64];

	model_init(m);
	content_init(c);
	while (m->len < bytes) {
		Face face = any_face();
		Para para = any_para();
		int n = any_text(text, 30), at = m->len, i;
		int first = m->nparas - 1;

		if (content_append(c, text, n, face, para))
			fail("append failed");
		model_insert(m, at, text, n, face);
		/* Every paragraph it ended is set so, and the one begun. */
		for (i = first; m->nparas - 1 > first && i < m->nparas; i++)
			m->para[i] = para;
	}
}

static char file[256];

#define FILE_MOST	(32 * MOST)	/* Rich Text is wordier than text */

static int read_back(Content *back)
{
	static char data[FILE_MOST];
	FILE *f = fopen(file, "r");
	int n;

	if (!f)
		return -1;
	n = fread(data, 1, sizeof(data), f);
	fclose(f);
	return rtf_read(data, n, back);
}

static void round_trips(void)
{
	static Model m;
	Content c, back = { 0 };
	int round;

	doing = "written out and read back";
	for (round = 0; round < 300 && failures < 10; round++) {
		make(&c, &m, round < 4 ? round : pick(MOST - 100));
		check_same(&c, &m);
		if (rtf_write(file, &c)) {
			fail("could not write %s", file);
		} else if (read_back(&back)) {
			fail("could not read it back");
		} else {
			/* An empty document has no character to carry a
			 * face: it comes back plain. */
			if (!m.len)
				m.empty_face = plain_face;
			check_same(&back, &m);
		}
		content_free(&c);
	}
	content_free(&back);
}

/* Reads a document given as a string; returns it, or 0. */
static Content *reads(const char *rtf)
{
	static Content c;

	content_free(&c);
	if (rtf_read(rtf, strlen(rtf), &c)) {
		fail("could not read: %.40s", rtf);
		return 0;
	}
	check_sound(&c);
	return &c;
}

static void expect_text(const Content *c, const char *text)
{
	if (c && (c->len != (int)strlen(text) || memcmp(c->text, text, c->len)))
		fail("read \"%.*s\", expected \"%s\"", c->len, c->text, text);
}

static void foreign(void)
{
	static const Face bold = { FONT_SMALL, 1, S8_BOLD };
	static const Face big = { FONT_SMALL, 2, 0 };
	static const Face fixed = { FONT_FIXED, 1, S8_ITALIC };
	const Content *c;

	doing = "a file as another word processor writes one";
	c = reads("{\\rtf1\\ansi\\ansicpg1252\\deff0\\uc1\r\n"
		  "{\\fonttbl{\\f0\\froman\\fcharset0 Times New Roman;}"
		  "{\\f1\\fmodern\\fprq1{\\*\\panose 02070309}Courier New;}}"
		  "\r\n"
		  "{\\colortbl;\\red0\\green0\\blue0;}\r\n"
		  "{\\stylesheet{\\s0 Normal;}{\\s1 heading 1;}}\r\n"
		  "{\\info{\\title Not the text}{\\author Nobody}}\r\n"
		  "{\\*\\generator Something 1.0;}\r\n"
		  "\\pard\\plain\\qc\\f0\\fs48 Title\\par\r\n"
		  "\\pard\\plain\\f0\\fs24 Caf\\'e9 \\u8364?5 {\\b bold} and "
		  "{\\f1\\i code}\\tab x\\par\r\n"
		  "\\pard\\qj\\li720\\fi-360\\ri1440\\sl480\\slmult1 "
		  "{\\pict\\wmetafile8 0102030405}Last\\{\\}\\\\\\par\r\n}");
	expect_text(c, "Title\nCaf\xC3\xA9 \xE2\x82\xAC" "5 bold and code\tx\n"
		    "Last{}\\");
	if (c && c->len > 40) {
		if (!face_same(content_face(c, 0), big))
			fail("a title of 24 points is not at twice the size");
		if (!face_same(content_face(c, 6), plain_face))
			fail("text of 12 points is not plain");
		if (!face_same(content_face(c, 17), bold))
			fail("bold in a group is not bold");
		if (!face_same(content_face(c, 22), plain_face))
			fail("bold has not ended with its group");
		if (!face_same(content_face(c, 26), fixed))
			fail("a font of the \"modern\" family is not the fixed "
			     "width one, in italics");
		if (c->nparas != 3 || c->paras[0].align != ALIGN_CENTER ||
		    c->paras[1].align != ALIGN_LEFT ||
		    c->paras[2].align != ALIGN_FULL ||
		    c->paras[2].left != 36 || c->paras[2].first != -18 ||
		    c->paras[2].right != 72 ||
		    c->paras[2].spacing != SPACE_DOUBLE)
			fail("the paragraphs are not set as the file says");
	}

	doing = "a paragraph with no end";
	c = reads("{\\rtf1 one\\par two}");
	expect_text(c, "one\ntwo");
	c = reads("{\\rtf1 one\\par two\\par}");
	expect_text(c, "one\ntwo");
	c = reads("{\\rtf1 one\\par\\par}");
	expect_text(c, "one\n");
	c = reads("{\\rtf1}");
	expect_text(c, "");

	doing = "characters said in other ways";
	c = reads("{\\rtf1\\uc2 a\\u233 ??b\\uc0\\u8212 c\\u-10179\\u-8638 d"
		  "\\'93q\\'94\\emdash\\~\\_\\bullet}");
	expect_text(c, "a\xC3\xA9" "b\xE2\x80\x94" "c\xF0\x9F\x99\x82" "d"
		    "\xE2\x80\x9Cq\xE2\x80\x9D\xE2\x80\x94 -\xE2\x80\xA2");
	c = reads("{\\rtf1 raw \xC3\xA9 and \xE9 and \x93}");
	expect_text(c, "raw \xC3\xA9 and \xC3\xA9 and \xE2\x80\x9C");
	/* What stands in for a \u may itself be a byte said in hexadecimal:
	 * it is one character to leave out, not two more to read. */
	c = reads("{\\rtf1 caf\\u233\\'e9 \\u8364\\'80.}");
	expect_text(c, "caf\xC3\xA9 \xE2\x82\xAC.");

	doing = "bytes that are not text";
	c = reads("{\\rtf1 a{\\pict\\bin5 }}}{{b}c}");
	expect_text(c, "ac");
	c = reads("{\\rtf1 a{\\*\\unknown{\\deeper x}y}b{\\footnote z}c}");
	expect_text(c, "abc");
}

static void cleaning(void)
{
	static const struct {
		const char *in, *out;
	} cases[] = {
		{ "plain", "plain" },
		{ "a\r\nb\rc\n", "a\nb\nc\n" },
		{ "tab\tstays, bell\a and \x7F go",
		  "tab\tstays, bell and  go" },
		{ "caf\xC3\xA9 \xE2\x82\xAC", "caf\xC3\xA9 \xE2\x82\xAC" },
		{ "caf\xE9 \x80 \x93x\x94", "caf\xC3\xA9 \xE2\x82\xAC "
		  "\xE2\x80\x9Cx\xE2\x80\x9D" },
		{ "cut \xE2\x82", "cut \xC3\xA2\xE2\x80\x9A" },
		{ "long \xC0\xAF way", "long \xC3\x80\xC2\xAF way" },
		{ "half \xED\xA0\x80", "half \xC3\xAD\xC2\xA0\xE2\x82\xAC" },
	};
	unsigned i;

	doing = "text from outside";
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		int n = -1;
		char *out = utf8_clean(cases[i].in, strlen(cases[i].in), &n);

		if (!out || n != (int)strlen(cases[i].out) ||
		    memcmp(out, cases[i].out, n))
			fail("case %u came out as \"%s\"", i, out ? out : "");
		if (out && !proper(out, n))
			fail("case %u came out improper", i);
		free(out);
	}
}

/* Files with something wrong in them: read without harm, and what is
 * made of them is still a sound document. */
static void damaged(void)
{
	static char data[FILE_MOST];
	static Model m;
	Content c, back = { 0 };
	FILE *f;
	int round, n = 0, i;

	doing = "a damaged file";
	make(&c, &m, 600);
	if (rtf_write(file, &c) || !(f = fopen(file, "r"))) {
		fail("could not write %s", file);
		return;
	}
	n = fread(data, 1, sizeof(data), f);
	fclose(f);
	content_free(&c);
	for (round = 0; round < 3000 && failures < 10; round++) {
		static char bad[sizeof(data)];
		static const char *const spice[] = {
			"{", "}", "\\", "\\'", "\\u", "\\bin9999", "\\*",
			"\\par", "\\fonttbl", "\\u-1", "\\uc9",
			"\\f999999999", "\\li-99999", "\\fs99999", "\\pict",
			"\\'zz", ";", "\\u55357", "\\sl-1",
		};
		int len = n;

		memcpy(bad, data, n);
		for (i = pick(6); i >= 0 && len > 1; i--) {
			int at = pick(len), kind = pick(4);

			if (kind == 0) {
				bad[at] = pick(256);
			} else if (kind == 1) {
				len = at + 1;	/* cut short */
			} else if (kind == 2) {
				const char *s = spice[pick(19)];
				int k = strlen(s);

				if (at + k < len)
					memcpy(bad + at, s, k);
			} else {
				memmove(bad + at, bad + at + 1, len - at - 1);
				len--;
			}
		}
		if (!rtf_read(bad, len, &back))
			check_sound(&back);
	}
	content_free(&back);
}

int main(void)
{
	const char *tmp = getenv("TMPDIR");
	int fd;

	snprintf(file, sizeof(file), "%s/write-test-XXXXXX",
		 tmp ? tmp : "/tmp");
	fd = mkstemp(file);
	if (fd < 0) {
		printf("FAIL write: no temporary file\n");
		return 1;
	}
	close(fd);
	changes();
	round_trips();
	foreign();
	cleaning();
	damaged();
	unlink(file);
	if (failures) {
		printf("%d check(s) failed\n", failures);
		return 1;
	}
	printf("unit: all checks passed (write: text, rtf)\n");
	return 0;
}
