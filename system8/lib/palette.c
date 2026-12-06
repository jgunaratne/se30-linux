/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The palette: the 256 colors every pixel is one of.
 *
 * It is the classic Macintosh 8-bit palette, in the classic order. White is
 * 0 and black is 255. The first 215 are a color cube, six levels each of
 * red, green and blue, brightest first (without the black corner, which is
 * last of all); then come ten more shades each of red, green, blue and gray
 * that the cube skips. A Mac's ROM loads the same table into an 8-bit
 * screen, so the colors come out right even on a video card whose palette
 * Linux does not know how to set.
 *
 * tools/mkassets.py has the same table, to match icon colors against.
 */
#include "s8/gfx.h"

#define B6(r, g) \
	{ r, g, 0xFF }, { r, g, 0xCC }, { r, g, 0x99 }, \
	{ r, g, 0x66 }, { r, g, 0x33 }, { r, g, 0x00 }
#define G6(r) \
	B6(r, 0xFF), B6(r, 0xCC), B6(r, 0x99), \
	B6(r, 0x66), B6(r, 0x33), B6(r, 0x00)
#define RAMP(c) \
	c(0xEE), c(0xDD), c(0xBB), c(0xAA), c(0x88), \
	c(0x77), c(0x55), c(0x44), c(0x22), c(0x11)
#define RED(v)   { v, 0, 0 }
#define GREEN(v) { 0, v, 0 }
#define BLUE(v)  { 0, 0, v }
#define GRAY(v)  { v, v, v }

const uint8_t s8_palette[256][3] = {
	G6(0xFF), G6(0xCC), G6(0x99), G6(0x66), G6(0x33),
	B6(0x00, 0xFF), B6(0x00, 0xCC), B6(0x00, 0x99),
	B6(0x00, 0x66), B6(0x00, 0x33),
	{ 0, 0, 0xFF }, { 0, 0, 0xCC }, { 0, 0, 0x99 },
	{ 0, 0, 0x66 }, { 0, 0, 0x33 },
	RAMP(RED), RAMP(GREEN), RAMP(BLUE), RAMP(GRAY),
	{ 0, 0, 0 },
};

/* How far apart two colors are, weighted the way the eye is: most for
 * green. */
static long apart(int r, int g, int b, const uint8_t *c)
{
	long dr = r - c[0], dg = g - c[1], db = b - c[2];

	return 3 * dr * dr + 6 * dg * dg + db * db;
}

/*
 * The nearest of the 256, and of several equally near the first in the
 * table. In the cube that is found without looking: each of red, green and
 * blue goes to the nearest of its six levels, and no value lies half way
 * between two of them. Only the forty in-between shades, and black, are
 * left to compare with. (A table of grays for every icon wants 256 answers
 * when a program starts, and a slow Mac notices 65536 comparisons.)
 */
int s8_rgb(int r, int g, int b)
{
	int ri, gi, bi, best, i;
	long best_d, d;

	r = r < 0 ? 0 : r > 255 ? 255 : r;
	g = g < 0 ? 0 : g > 255 ? 255 : g;
	b = b < 0 ? 0 : b > 255 ? 255 : b;
	ri = (255 - r + 25) / 51;
	gi = (255 - g + 25) / 51;
	bi = (255 - b + 25) / 51;
	/* The cube's darkest corner is black, which is kept at the end. */
	best = ri + gi + bi == 15 ? 255 : 36 * ri + 6 * gi + bi;
	best_d = apart(r, g, b, s8_palette[best]);
	for (i = 215; i < 255; i++) {
		d = apart(r, g, b, s8_palette[i]);
		/* A shade as near as black comes before it in the table. */
		if (d < best_d || (d == best_d && best == 255)) {
			best_d = d;
			best = i;
		}
	}
	return best;
}

int s8_gray(int level)
{
	return s8_rgb(level, level, level);
}

int s8_luminance(int index)
{
	const uint8_t *c = s8_palette[index & 255];

	return (c[0] * 77 + c[1] * 150 + c[2] * 29) >> 8;
}

void s8_darken_table(uint8_t table[256], int percent)
{
	int i;

	for (i = 0; i < 256; i++)
		table[i] = s8_rgb(s8_palette[i][0] * percent / 100,
				  s8_palette[i][1] * percent / 100,
				  s8_palette[i][2] * percent / 100);
}
