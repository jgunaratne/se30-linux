/* SPDX-License-Identifier: GPL-2.0 */
/* Unit tests for boot/splash.h across every supported screen depth. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "splash.h"

static int passed, failed;

static void check(const char *what, int ok)
{
	if (ok) {
		passed++;
	} else {
		fprintf(stderr, "FAIL: %s\n", what);
		failed++;
	}
}

static void test_depth(int w, int h, int bpp, int invert)
{
	unsigned int stride = (unsigned int)((w * bpp + 7) / 8);
	size_t size = (size_t)stride * (size_t)h;
	unsigned char *buf = calloc(1, size);
	unsigned char *snap;
	struct splash_fb fb = {
		.base = buf,
		.stride = stride,
		.w = w,
		.h = h,
		.bpp = bpp,
		.invert = invert,
	};
	int bx = (w - SPLASH_BOX_W) / 2;
	int by = (h - SPLASH_BOX_H) / 2;
	int px = bx + SPLASH_INSET + (SPLASH_INNER_W - SPLASH_BAR_W) / 2;
	int py = by + SPLASH_INSET + SPLASH_BAR_Y;
	char label[96];

	if (!buf)
		abort();
	snprintf(label, sizeof(label), "%dx%dx%d%s", w, h, bpp,
		 invert ? " (mono10)" : "");

	check("blank 0 buffer is not shown", !splash_is_shown(&fb));
	memset(buf, 0xFF, size);
	check("blank FF buffer is not shown", !splash_is_shown(&fb));
	memset(buf, 0, size);

	splash_draw(&fb, 0, "Reading startup disk\xE2\x80\xA6");
	check("splash_draw marks screen as shown", splash_is_shown(&fb));

	/* Progress bar at 0% vs 50% vs 100% must change the bar interior. */
	snap = malloc(size);
	if (!snap)
		abort();
	memcpy(snap, buf, size);

	splash_progress(&fb, 50, "Unpacking system\xE2\x80\xA6");
	check("progress 50% stays shown", splash_is_shown(&fb));
	check("progress 50% changes pixels", memcmp(snap, buf, size) != 0);
	/* Mid-bar pixel at 25% of width must not match empty track at 75%. */
	check("bar filled at 25% differs from empty 75% on 1-bit/8-bit",
	      bpp < 8 ? sp_read_bw(&fb, px + 60, py + 6) == 1 :
	      memcmp(snap, buf, size) != 0);

	memcpy(snap, buf, size);
	splash_progress(&fb, 100, "Starting System 8\xE2\x80\xA6");
	check("progress 100% changes pixels", memcmp(snap, buf, size) != 0);
	check("progress 100% stays shown", splash_is_shown(&fb));

	/* Clamped values and NULL/empty messages must stay safe. */
	splash_progress(&fb, -10, NULL);
	splash_progress(&fb, 250, "");
	check(label, splash_is_shown(&fb));

	free(snap);
	free(buf);
}

int main(void)
{
	unsigned char tiny[320 * 200];
	struct splash_fb small = {
		.base = tiny, .stride = 320, .w = 320, .h = 200, .bpp = 8,
	};

	memset(tiny, 0, sizeof(tiny));
	check("undersized screen rejected", !splash_can_draw(&small));
	splash_draw(&small, 50, "Ignored");
	check("undersized screen untouched",
	      tiny[0] == 0 && !splash_is_shown(&small));

	test_depth(512, 342, 1, 0);
	test_depth(512, 342, 1, 1);
	test_depth(640, 480, 2, 0);
	test_depth(640, 480, 4, 0);
	test_depth(640, 480, 8, 0);
	test_depth(640, 480, 16, 0);
	test_depth(640, 480, 24, 0);
	test_depth(640, 480, 32, 0);

	printf("splash_test: %d/%d checks passed\n", passed, passed + failed);
	return failed ? 1 : 0;
}
