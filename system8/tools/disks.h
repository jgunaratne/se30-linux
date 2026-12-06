/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Telling disks apart, for ontodisk and volumes: which there are, and what
 * kind of filesystem is on one, by what each kind keeps at a fixed place
 * near its start.
 *
 * This was a few lines of shell once. A shell starts a program for nearly
 * every one of them, and at the pace of a 16 MHz Macintosh, as near as
 * test/system8_speed.py can tell it, each start is a tenth of a second and
 * more: looking at six partitions that way was a third of the time from
 * the kernel starting to the desktop.
 */
#ifndef S8_TOOLS_DISKS_H
#define S8_TOOLS_DISKS_H

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#define DISK_NAME	32
#define DISK_LABEL	32

static inline int by_name(const void *a, const void *b)
{
	return strcmp(a, b);
}

/* Every disk and partition there is, by its name in /dev ("sda5"), in
 * order. Returns how many. */
static inline int disks(char names[][DISK_NAME], int room)
{
	DIR *d = opendir("/sys/class/block");
	struct dirent *entry;
	int n = 0;

	if (!d)
		return 0;
	while (n < room && (entry = readdir(d))) {
		char path[DISK_NAME + 8];
		struct stat st;

		if (entry->d_name[0] == '.' ||
		    !strncmp(entry->d_name, "ram", 3) ||
		    !strncmp(entry->d_name, "loop", 4) ||
		    strlen(entry->d_name) >= DISK_NAME)
			continue;
		snprintf(path, sizeof(path), "/dev/%s", entry->d_name);
		if (stat(path, &st) || !S_ISBLK(st.st_mode))
			continue;
		strcpy(names[n++], entry->d_name);
	}
	closedir(d);
	qsort(names, n, DISK_NAME, by_name);
	return n;
}

/* Reads count bytes at a place on a disk. Returns 0 if it got them all. */
static inline int disk_bytes(const char *name, long at, unsigned char *buf,
			     int count)
{
	char path[DISK_NAME + 8];
	int fd, got;

	snprintf(path, sizeof(path), "/dev/%s", name);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	got = pread(fd, buf, count, at);
	close(fd);
	return got == count ? 0 : -1;
}

/* Linux's ext2: a number in its superblock, low byte first. */
static inline int is_ext2(const char *name)
{
	unsigned char magic[2];

	return !disk_bytes(name, 1080, magic, 2) && magic[0] == 0x53 &&
	       magic[1] == 0xEF;
}

/* A Macintosh's HFS: "BD" at the start of its master directory block. */
static inline int is_hfs(const char *name)
{
	unsigned char magic[2];

	return !disk_bytes(name, 1024, magic, 2) && magic[0] == 'B' &&
	       magic[1] == 'D';
}

/* The name a disk was given, less what a file's name cannot have in it:
 * nothing if it was given none. */
static inline void disk_label(const char *name, int hfs, char *out)
{
	unsigned char raw[DISK_LABEL], len = 16;
	int i, n = 0;

	out[0] = 0;
	if (hfs) {
		/* A length, then that many characters: 27 at the most. */
		if (disk_bytes(name, 1060, &len, 1) || len > 27)
			return;
		if (len && disk_bytes(name, 1061, raw, len))
			return;
	} else if (disk_bytes(name, 1144, raw, len)) {
		return;
	}
	for (i = 0; i < len; i++)
		if (raw[i] && raw[i] != '/')
			out[n++] = raw[i];
	out[n] = 0;
}

#endif
