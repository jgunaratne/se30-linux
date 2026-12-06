/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Paint's pictures on disk.
 *
 * The format is the one MacPaint gave its documents, so that either
 * program's files open in the other and in whatever else reads them:
 *
 *   512 bytes   a header: four bytes that say 2, the 38 patterns the
 *               picture was painted with, eight bytes each, and nothing
 *               in the rest
 *   720 rows    of 72 bytes, top to bottom, each squeezed by itself
 *
 * A row is squeezed into pieces. A piece begins with a count: n from 0 to
 * 127 has n + 1 bytes follow as they are; n from -1 to -127 has one byte
 * follow, which stands for 1 - n of itself. A file that came through a
 * modem may have 128 bytes of MacBinary in front, saying what the Mac
 * called it: those are skipped.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "bitmap.h"

#define HEADER		512
#define ROW		(PAGE_W / 8)
#define WRAPPER		128
#define MOST		(WRAPPER + HEADER + PAGE_H * 2 * ROW)

static int fail(char *err, const char *why)
{
	snprintf(err, 200, "%s", why ? why : strerror(errno));
	return -1;
}

/* Undoes the squeezing of one row. Returns how many bytes it was squeezed
 * into, or -1 if they do not make a row. */
static int unpack_row(const uint8_t *in, int avail, uint8_t *out)
{
	int used = 0, got = 0;

	while (got < ROW) {
		int n;

		if (used >= avail)
			return -1;
		n = (int8_t)in[used++];
		if (n >= 0) {
			n++;
			if (used + n > avail || got + n > ROW)
				return -1;
			memcpy(out + got, in + used, n);
			used += n;
			got += n;
		} else if (n != -128) {
			n = 1 - n;
			if (used >= avail || got + n > ROW)
				return -1;
			memset(out + got, in[used++], n);
			got += n;
		}
	}
	return used;
}

/* Squeezes a row; out has room for twice the row. Returns the bytes used.
 * Three bytes alike are worth a count of their own; two are not. */
static int pack_row(const uint8_t *in, uint8_t *out)
{
	int i = 0, used = 0;

	while (i < ROW) {
		int run = 1, n = 1;

		while (i + run < ROW && run < 128 && in[i + run] == in[i])
			run++;
		if (run >= 3) {
			out[used++] = (uint8_t)(1 - run);
			out[used++] = in[i];
			i += run;
			continue;
		}
		/* As they are, up to where three alike begin. */
		while (i + n < ROW && n < 128 &&
		       !(i + n + 2 < ROW && in[i + n] == in[i + n + 1] &&
			 in[i + n] == in[i + n + 2]))
			n++;
		out[used++] = n - 1;
		memcpy(out + used, in + i, n);
		used += n;
		i += n;
	}
	return used;
}

int paint_read(const char *path, Bitmap *page, char *err)
{
	uint8_t *data;
	int fd, size, at = 0, y;

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return fail(err, 0);
	data = malloc(MOST);
	size = data ? read(fd, data, MOST) : -1;
	close(fd);
	if (size < 0) {
		free(data);
		return fail(err, 0);
	}
	/* MacBinary: a name of 1 to 63 letters, noughts where it has to
	 * have them, and the kind of file, which is a painting. */
	if (size > WRAPPER + HEADER && !data[0] && data[1] >= 1 &&
	    data[1] <= 63 && !data[74] && !data[82] &&
	    !memcmp(data + 65, "PNTG", 4))
		at = WRAPPER;
	if (size < at + HEADER + 2 || data[at] || data[at + 1] ||
	    data[at + 2] || data[at + 3] > 3) {
		free(data);
		return fail(err, "it is not a picture that Paint can read");
	}
	at += HEADER;
	memset(page->bits, 0, (size_t)page->stride * page->h);
	for (y = 0; y < PAGE_H && y < page->h; y++) {
		uint8_t row[ROW];
		int used = unpack_row(data + at, size - at, row);

		/* A file cut short, as some have been: what there is of
		 * it, and white below. But not one with nothing in it. */
		if (used < 0) {
			if (y)
				break;
			free(data);
			return fail(err, "it is not a picture that Paint "
				    "can read");
		}
		memcpy(page->bits + y * page->stride, row,
		       ROW < page->stride ? ROW : page->stride);
		at += used;
	}
	free(data);
	return 0;
}

int paint_write(const char *path, const Bitmap *page, char *err)
{
	uint8_t header[HEADER] = { 0, 0, 0, 2 };
	uint8_t packed[2 * ROW], row[ROW];
	char part[600];
	const char *slash = strrchr(path, '/');
	int dir = slash ? (int)(slash - path) + 1 : 0;
	int fd, i, y, ok;

	/* Made beside where it is to go and given its name at the end:
	 * what was there before is there until all of this is. */
	snprintf(part, sizeof(part), "%.*s.paint-%d", dir, path,
		 (int)getpid());
	fd = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return fail(err, 0);
	for (i = 0; i < PATTERN_COUNT; i++)
		memcpy(header + 4 + 8 * i, patterns[i].rows, 8);
	ok = write(fd, header, HEADER) == HEADER;
	for (y = 0; ok && y < PAGE_H; y++) {
		int n;

		memset(row, 0, ROW);
		if (y < page->h)
			memcpy(row, page->bits + y * page->stride,
			       ROW < page->stride ? ROW : page->stride);
		n = pack_row(row, packed);
		ok = write(fd, packed, n) == n;
	}
	if (close(fd))
		ok = 0;
	if (ok && rename(part, path))
		ok = 0;
	if (!ok) {
		int saved = errno;

		unlink(part);
		errno = saved;
		return fail(err, 0);
	}
	return 0;
}
