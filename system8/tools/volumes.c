/* SPDX-License-Identifier: GPL-2.0 */
/*
 * volumes: mounts the other disks under /Volumes, each by its name, so that
 * the Finder can show them on the desktop.
 *
 *   volumes
 *
 * The disk System 8 itself is on is the root filesystem by now (ontodisk
 * saw to that). Of the rest, Linux (ext2) disks are mounted to be read and
 * written, and Macintosh (HFS) ones to be read only: enough to copy files
 * from them. A disk with no name, or with one that is taken, is "Disk
 * sda4" and the like.
 */
#define _GNU_SOURCE
#include <sys/mount.h>

#include "bootsplash.h"
#include "disks.h"

#define WHERE "/Volumes"

/* Whether /dev/NAME is mounted somewhere already. */
static int mounted(const char *name)
{
	char line[512], dev[DISK_NAME + 8];
	FILE *f = fopen("/proc/mounts", "r");
	int len, found = 0;

	if (!f)
		return 0;
	len = snprintf(dev, sizeof(dev), "/dev/%s ", name);
	while (!found && fgets(line, sizeof(line), f))
		found = !strncmp(line, dev, len);
	fclose(f);
	return found;
}

int main(void)
{
	char names[32][DISK_NAME], label[DISK_LABEL], dev[DISK_NAME + 8];
	char path[sizeof(WHERE) + DISK_LABEL + 8];
	int n = disks(names, 32), i, hfs;
	struct stat st;

	mkdir(WHERE, 0755);
	for (i = 0; i < n; i++) {
		if (mounted(names[i]))
			continue;
		if (is_ext2(names[i]))
			hfs = 0;
		else if (is_hfs(names[i]))
			hfs = 1;
		else
			continue;
		disk_label(names[i], hfs, label);
		snprintf(path, sizeof(path), WHERE "/%s", label);
		if (!label[0] || label[0] == '.' || !lstat(path, &st))
			snprintf(path, sizeof(path), WHERE "/Disk %s",
				 names[i]);
		snprintf(dev, sizeof(dev), "/dev/%s", names[i]);
		mkdir(path, 0755);
		if (mount(dev, path, hfs ? "hfs" : "ext2",
			  hfs ? MS_RDONLY : MS_NOATIME, 0)) {
			rmdir(path);
			continue;
		}
		printf("volumes: %s is \"%s\"\n", dev, path + sizeof(WHERE));
	}
	if (!access("/System Folder/System", X_OK))
		bootsplash_update(82, "Starting System 8\xE2\x80\xA6");
	return 0;
}
