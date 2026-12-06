/* SPDX-License-Identifier: GPL-2.0 */
/* Text: bitmap fonts drawn a glyph at a time. Strings are UTF-8. */
#include <string.h>

#include "s8/gfx.h"

#define ELLIPSIS "\xE2\x80\xA6"

int s8_utf8_len(const char *text)
{
	unsigned char c = (unsigned char)text[0];
	int want = c < 0x80 ? 1 : c < 0xC0 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
	int n;

	/* A sequence that is cut short counts for what there is of it. */
	for (n = 1; n < want; n++)
		if (((unsigned char)text[n] & 0xC0) != 0x80)
			break;
	return n;
}

unsigned s8_utf8_next(const char **text)
{
	const unsigned char *p = (const unsigned char *)*text;
	unsigned code;
	int len, i;

	if (!*p)
		return 0;
	len = s8_utf8_len((const char *)p);
	if (*p < 0x80)
		code = *p;
	else if (*p < 0xC0)
		code = 0xFFFD;		/* a stray continuation byte */
	else if (*p < 0xE0)
		code = *p & 0x1F;
	else if (*p < 0xF0)
		code = *p & 0x0F;
	else
		code = *p & 0x07;
	for (i = 1; i < len; i++)
		code = code << 6 | (p[i] & 0x3F);
	*text += len;
	return code;
}

static const S8Glyph *find(const S8Font *font, unsigned code)
{
	int lo = 0, hi = font->nglyphs - 1;

	if (code >= 0x20 && code < 0x80) {
		unsigned n = font->ascii[code - 0x20];

		return n == 0xFFFF ? 0 : &font->glyphs[n];
	}
	while (lo <= hi) {
		int mid = (lo + hi) / 2;

		if (font->glyphs[mid].code == code)
			return &font->glyphs[mid];
		if (font->glyphs[mid].code < code)
			lo = mid + 1;
		else
			hi = mid - 1;
	}
	return 0;
}

/* The glyph to show for code: its own, or failing that the font's sign for
 * "no such character", or failing that a question mark. */
static const S8Glyph *glyph_for(const S8Font *font, unsigned code)
{
	const S8Glyph *g = find(font, code);

	if (!g && code != ' ')
		g = find(font, 0xFFFD);
	if (!g && code != ' ')
		g = find(font, '?');
	return g;
}

static int advance_of(const S8Font *font, unsigned code, int style)
{
	const S8Glyph *g = glyph_for(font, code);

	if (!g)
		return font->space;
	return g->advance + ((style & S8_BOLD) ? 1 : 0);
}

/* The glyph of a plain ASCII character, without the looking: nearly every
 * character there is, and on a slow machine they add up. 0 for one that
 * has to be found the long way. */
static inline const S8Glyph *quick(const S8Font *font, unsigned char c)
{
	unsigned n;

	if (c < 0x20 || c >= 0x80)
		return 0;
	n = font->ascii[c - 0x20];
	return n == 0xFFFF ? 0 : &font->glyphs[n];
}

int s8_text_width_n(const S8Font *font, const char *text, int bytes,
		    int style)
{
	const char *end = text + bytes;
	int bold = (style & S8_BOLD) ? 1 : 0;
	int width = 0;

	while (text < end && *text) {
		const S8Glyph *g = quick(font, (unsigned char)*text);

		if (g) {
			width += g->advance + bold;
			text++;
		} else {
			width += advance_of(font, s8_utf8_next(&text), style);
		}
	}
	return width;
}

int s8_text_width(const S8Font *font, const char *text, int style)
{
	return s8_text_width_n(font, text, strlen(text), style);
}

static void draw_glyph(S8Surface *s, int x, int y, const S8Font *font,
		       const S8Glyph *g, int color, int style)
{
	const uint16_t *rows = font->rows + g->offset;
	int height = font->ascent + font->descent;
	int top = y - font->ascent + 1;
	/* A glyph is at most 16 wide, 17 when bold, and leans by a few
	 * when italic: is all of that inside what may be drawn on? */
	int inside = x >= s->clip.x && x + 24 <= s->clip.x + s->clip.w;
	int row;

	for (row = 0; row < height; row++) {
		unsigned bits = rows[row];
		int py = top + row;
		int px = x;
		uint8_t *dst;

		if (!bits || py < s->clip.y || py >= s->clip.y + s->clip.h)
			continue;
		if (style & S8_BOLD)
			bits |= bits >> 1;
		if (style & S8_ITALIC)
			px += (height - 1 - row) / 3;
		dst = s->pixels + py * s->stride + px;
		/* The leftmost column is bit 15; bold adds one below. */
		bits <<= 15;
		if (inside) {
			for (; bits; bits <<= 1, dst++)
				if (bits & 0x40000000u)
					*dst = color;
			continue;
		}
		for (; bits; bits <<= 1, px++, dst++) {
			if (!(bits & 0x40000000u))
				continue;
			if (px >= s->clip.x && px < s->clip.x + s->clip.w)
				*dst = color;
		}
	}
}

int s8_text_n(S8Surface *s, int x, int y, const S8Font *font,
	      const char *text, int bytes, int color, int style)
{
	const char *end = text + bytes;
	int bold = (style & S8_BOLD) ? 1 : 0;
	/* Text above or below what may be drawn on is only measured. */
	int shows = y - font->ascent + 1 < s->clip.y + s->clip.h &&
		    y + font->descent >= s->clip.y;
	int start = x;

	while (text < end && *text) {
		const S8Glyph *g = quick(font, (unsigned char)*text);
		int advance;

		if (g) {
			text++;
			advance = g->advance + bold;
		} else {
			g = glyph_for(font, s8_utf8_next(&text));
			advance = g ? g->advance + bold : font->space;
		}
		if (g && shows && x < s->clip.x + s->clip.w &&
		    x + 24 > s->clip.x)
			draw_glyph(s, x, y, font, g, color, style);
		x += advance;
	}
	if (style & S8_UNDERLINE)
		s8_hline(s, start, y + 2, x - start, color);
	return x;
}

int s8_text(S8Surface *s, int x, int y, const S8Font *font, const char *text,
	    int color, int style)
{
	return s8_text_n(s, x, y, font, text, strlen(text), color, style);
}

/* ---- type for documents: bigger, and in styles that take more than a
 * smear ---- */

#define MASK_ROWS	40	/* the tallest font, and room around it */

/* What its style adds to the width of a glyph, before any scaling. */
static int style_extra(int style)
{
	int extra = (style & S8_BOLD) ? 1 : 0;

	if (style & S8_SHADOW)
		extra += 3;
	else if (style & S8_OUTLINE)
		extra += 2;
	return extra;
}

int s8_char_advance(const S8Font *font, unsigned code, int style, int scale)
{
	const S8Glyph *g = glyph_for(font, code);

	return (g ? g->advance + style_extra(style) : font->space) * scale;
}

int s8_text_scaled_width(const S8Font *font, const char *text, int bytes,
			 int style, int scale)
{
	const char *end = text + bytes;
	int extra = style_extra(style);
	int width = 0;

	while (text < end && *text) {
		const S8Glyph *g = quick(font, (unsigned char)*text);

		if (g)
			text++;
		else
			g = glyph_for(font, s8_utf8_next(&text));
		width += g ? g->advance + extra : font->space;
	}
	return width * scale;
}

/*
 * One glyph, the general way. It is first made as a picture of its own, a
 * row of bits for each row of the glyph with the leftmost column in the top
 * bit; an outline is every place next to its ink that is not ink, and a
 * shadow is the outline with two more of itself, each a step further down
 * and to the right. Then every bit becomes a square.
 */
static void draw_scaled_glyph(S8Surface *s, int x, int y, const S8Font *font,
			      const S8Glyph *g, int color, int style,
			      int scale)
{
	uint32_t ink[MASK_ROWS], edge[MASK_ROWS];
	const uint16_t *rows = font->rows + g->offset;
	int height = font->ascent + font->descent;
	int outlined = style & (S8_OUTLINE | S8_SHADOW);
	int margin = outlined ? 1 : 0;
	int count = height + (style & S8_SHADOW ? 4 : outlined ? 2 : 0);
	int top = y - font->ascent * scale + 1 - margin * scale;
	int r, k;

	if (count > MASK_ROWS)
		return;
	memset(ink, 0, sizeof(ink));
	for (r = 0; r < height; r++) {
		uint32_t bits = (uint32_t)rows[r] << 16;

		if (style & S8_BOLD)
			bits |= bits >> 1;
		ink[r + margin] = bits >> margin;
	}
	if (outlined) {
		for (r = 0; r < count; r++) {
			uint32_t near = ink[r] | (r ? ink[r - 1] : 0) |
					(r + 1 < count ? ink[r + 1] : 0);

			edge[r] = near | near << 1 | near >> 1;
		}
		/* From the bottom up, so that what is added to a row is
		 * made of rows that have had nothing added yet. */
		for (r = count - 1; (style & S8_SHADOW) && r > 0; r--)
			edge[r] |= edge[r - 1] >> 1 |
				   (r > 1 ? edge[r - 2] >> 2 : 0);
		for (r = 0; r < count; r++)
			ink[r] = edge[r] & ~ink[r];
	}
	for (r = 0; r < count; r++) {
		for (k = 0; ink[r] && k < scale; k++) {
			uint32_t bits = ink[r];
			int py = top + r * scale + k;
			int lean = (style & S8_ITALIC) ?
				   (count * scale - 1 - r * scale - k) / 3 : 0;
			int column = 0;

			while (bits) {
				int run = 0;

				while (!(bits & 0x80000000u)) {
					bits <<= 1;
					column++;
				}
				while (bits & 0x80000000u) {
					bits <<= 1;
					run++;
				}
				/* Upright, the rows of a square are all
				 * alike: one piece does for them. */
				s8_fill(s, s8_rect(x + lean + column * scale,
						   py, run * scale,
						   (style & S8_ITALIC) ? 1 :
						   scale), color);
				column += run;
			}
			if (!(style & S8_ITALIC))
				break;
		}
	}
}

int s8_text_scaled(S8Surface *s, int x, int y, const S8Font *font,
		   const char *text, int bytes, int color, int style,
		   int scale)
{
	const char *end = text + bytes;
	int extra = style_extra(style);
	int height, shows, start = x;

	if (scale < 1)
		scale = 1;
	if (scale == 1 && !(style & (S8_OUTLINE | S8_SHADOW)))
		return s8_text_n(s, x, y, font, text, bytes, color, style);
	height = (font->ascent + font->descent + 4) * scale;
	shows = y - height < s->clip.y + s->clip.h && y + height >= s->clip.y;
	while (text < end && *text) {
		const S8Glyph *g = quick(font, (unsigned char)*text);

		if (g)
			text++;
		else
			g = glyph_for(font, s8_utf8_next(&text));
		if (!g) {
			x += font->space * scale;
			continue;
		}
		if (shows && x < s->clip.x + s->clip.w &&
		    x + 32 * scale > s->clip.x)
			draw_scaled_glyph(s, x, y, font, g, color, style,
					  scale);
		x += (g->advance + extra) * scale;
	}
	if (style & S8_UNDERLINE)
		s8_fill(s, s8_rect(start, y + 2 * scale, x - start, scale),
			color);
	return x;
}

void s8_text_fit(S8Surface *s, int x, int y, int width, const S8Font *font,
		 const char *text, int color, int style)
{
	const char *p = text, *cut = text;
	int used = 0, dots;

	if (s8_text_width(font, text, style) <= width) {
		s8_text(s, x, y, font, text, color, style);
		return;
	}
	/* As much as fits with the dots after it. */
	dots = s8_text_width(font, ELLIPSIS, style);
	while (*p) {
		const char *next = p;
		int w = advance_of(font, s8_utf8_next(&next), style);

		if (used + w + dots > width)
			break;
		used += w;
		p = cut = next;
	}
	x = s8_text_n(s, x, y, font, text, cut - text, color, style);
	if (dots <= width)
		s8_text(s, x, y, font, ELLIPSIS, color, style);
}

void s8_text_center(S8Surface *s, int x, int y, int width, const S8Font *font,
		    const char *text, int color, int style)
{
	int w = s8_text_width(font, text, style);

	if (w >= width)
		s8_text_fit(s, x, y, width, font, text, color, style);
	else
		s8_text(s, x + (width - w) / 2, y, font, text, color, style);
}
