/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Clean shutdown and restart for System 8.
 *
 * A Macintosh SE/30 has a mechanical power switch: Linux cannot cut its
 * power, and with console=ttyS0,9600 quiet the kernel's halt message never
 * reaches the built-in CRT. To prevent SD card (BlueSCSI/ZuluSCSI) ext2
 * corruption, shutdown stops remaining processes, unmounts extra volumes,
 * remounts the root filesystem read-only (writing the clean EXT2_VALID_FS
 * superblock), and issues synchronous SCSI cache flushes (blkdev fsync)
 * BEFORE showing "It's now safe to turn off this Macintosh." on /dev/fb0
 * and invoking reboot(RB_POWER_OFF).
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mount.h>
#include <sys/reboot.h>

#include "server.h"

#define MAX_MOUNTS	64

struct mount_entry {
	char dev[128];
	char mp[256];
	int ro;
};

static void kmsg(const char *fmt, ...)
{
	char line[256];
	va_list ap;
	int fd, n;

	n = snprintf(line, sizeof(line), "System 8: ");
	va_start(ap, fmt);
	n += vsnprintf(line + n, sizeof(line) - (size_t)n - 1, fmt, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 2)
		n = (int)sizeof(line) - 2;
	line[n++] = '\n';
	fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
	if (fd >= 0) {
		if (write(fd, line, (size_t)n) < 0) {
			/* best effort */
		}
		close(fd);
	} else {
		fwrite(line, 1, (size_t)n, stderr);
	}
}

static int mount_opts_has_ro(const char *opts)
{
	const char *p = opts;

	while (*p) {
		const char *end = strchr(p, ',');
		size_t len = end ? (size_t)(end - p) : strlen(p);

		if (len == 2 && p[0] == 'r' && p[1] == 'o')
			return 1;
		if (!end)
			break;
		p = end + 1;
	}
	return 0;
}

/* Unescapes Linux /proc/mounts octal escapes (e.g. \040 for space). */
static void unescape_mount_path(const char *src, char *dst, size_t size)
{
	size_t out = 0;

	if (!size)
		return;
	while (*src && out + 1 < size) {
		if (src[0] == '\\' &&
		    src[1] >= '0' && src[1] <= '7' &&
		    src[2] >= '0' && src[2] <= '7' &&
		    src[3] >= '0' && src[3] <= '7') {
			dst[out++] = (char)(((src[1] - '0') << 6) |
					    ((src[2] - '0') << 3) |
					    (src[3] - '0'));
			src += 4;
		} else {
			dst[out++] = *src++;
		}
	}
	dst[out] = 0;
}

static int read_mounts(struct mount_entry *list, int max)
{
	FILE *f = fopen("/proc/mounts", "r");
	char line[768];
	int n = 0;

	if (!f)
		return 0;
	while (n < max && fgets(line, sizeof(line), f)) {
		char dev[128], raw_mp[256], fstype[64], opts[256];

		if (sscanf(line, "%127s %255s %63s %255s",
			   dev, raw_mp, fstype, opts) != 4)
			continue;
		snprintf(list[n].dev, sizeof(list[n].dev), "%s", dev);
		unescape_mount_path(raw_mp, list[n].mp, sizeof(list[n].mp));
		list[n].ro = mount_opts_has_ro(opts);
		n++;
	}
	fclose(f);
	return n;
}

static int root_is_ro(void)
{
	struct mount_entry mounts[MAX_MOUNTS];
	int n = read_mounts(mounts, MAX_MOUNTS);
	int i, found = 0, ro = 1;

	for (i = 0; i < n; i++) {
		if (!strcmp(mounts[i].mp, "/") &&
		    !strncmp(mounts[i].dev, "/dev/", 5)) {
			found = 1;
			ro = mounts[i].ro;
		}
	}
	return found ? ro : 1;
}

/*
 * Unmounts all mounted block volumes other than / (falling back to read-only
 * remount if busy) and remounts / itself read-only. Returns 0 when every
 * block-backed filesystem is unmounted or read-only.
 */
static int unmount_disks_once(void)
{
	struct mount_entry mounts[MAX_MOUNTS];
	int n, i, root_idx = -1, all_clean = 1;

	sync();
	n = read_mounts(mounts, MAX_MOUNTS);

	for (i = n - 1; i >= 0; i--) {
		if (strncmp(mounts[i].dev, "/dev/", 5))
			continue;
		if (!strcmp(mounts[i].mp, "/")) {
			if (root_idx < 0)
				root_idx = i;
			continue;
		}
		if (!strcmp(mounts[i].mp, "/dev"))
			continue;
		if (umount2(mounts[i].mp, 0) == 0)
			continue;
		if (mounts[i].ro)
			continue;
		if (mount(0, mounts[i].mp, 0, MS_REMOUNT | MS_RDONLY, 0) != 0)
			all_clean = 0;
	}

	if (root_idx >= 0 && !mounts[root_idx].ro) {
		sync();
		if (mount(0, "/", 0, MS_REMOUNT | MS_RDONLY, 0) != 0)
			all_clean = 0;
	}
	return all_clean ? 0 : -1;
}

/* Issues blkdev_fsync (SCSI SYNCHRONIZE CACHE) on every whole SCSI disk. */
static void flush_scsi_disks(void)
{
	DIR *d;
	struct dirent *de;

	sync();
	d = opendir("/sys/block");
	if (d) {
		while ((de = readdir(d))) {
			char path[128];
			int fd;

			if (strncmp(de->d_name, "sd", 2))
				continue;
			snprintf(path, sizeof(path), "/dev/%.100s", de->d_name);
			fd = open(path, O_RDONLY | O_CLOEXEC);
			if (fd >= 0) {
				fsync(fd);
				close(fd);
			}
		}
		closedir(d);
	}
	sync();
}

static int prepare_disks(void)
{
	int tries, clean;

	signal(SIGTERM, SIG_IGN);
	signal(SIGHUP, SIG_IGN);
	signal(SIGINT, SIG_IGN);

	/* Stop remaining user processes (except PID 1 and ourselves) cleanly. */
	kill(-1, SIGTERM);
	clean = 0;
	for (tries = 0; tries < 15; tries++) {
		if (unmount_disks_once() == 0) {
			clean = 1;
			break;
		}
		usleep(100000);
	}
	if (!clean) {
		kill(-1, SIGKILL);
		for (tries = 0; tries < 10; tries++) {
			usleep(100000);
			if (unmount_disks_once() == 0) {
				clean = 1;
				break;
			}
		}
	}
	flush_scsi_disks();
	clean = clean && root_is_ro();
	if (clean)
		kmsg("all disks unmounted, root is read-only");
	else
		kmsg("warning: root filesystem could not be remounted read-only");
	return clean ? 0 : -1;
}

static int paint_and_keep(int wm_mode, const char *fb_spec,
			  const char *shot_path)
{
	int rc = 0;

	if (screen_open(fb_spec))
		return -1;
	s8_theme_make(&theme, 0, 0, 0, screen_depth == 1);
	wm_init();
	wm_shutdown_screen(wm_mode);
	wm_paint();
	screen_flush();
	if (shot_path && screen_shot(shot_path))
		rc = -1;
	screen_close_keep();
	return rc;
}

int shutdown_run(int mode, const char *fb_spec, const char *shot_path)
{
	switch (mode) {
	case SHUT_MODE_SAFE_OFF:
		return paint_and_keep(WM_SHUT_SAFE_OFF, fb_spec,
				      shot_path) ? 1 : 0;
	case SHUT_MODE_SHUTTING_DOWN:
		return paint_and_keep(WM_SHUT_DOWN, fb_spec,
				      shot_path) ? 1 : 0;
	case SHUT_MODE_UNMOUNT:
		prepare_disks();
		return 0;
	case SHUT_MODE_POWEROFF:
		prepare_disks();
		paint_and_keep(WM_SHUT_SAFE_OFF, fb_spec, shot_path);
		kmsg("It's now safe to turn off this Macintosh.");
		sync();
		reboot(RB_POWER_OFF);
		kmsg("poweroff failed: %s", strerror(errno));
		return 1;
	case SHUT_MODE_RESTART:
		prepare_disks();
		kmsg("restarting Macintosh");
		sync();
		reboot(RB_AUTOBOOT);
		kmsg("restart failed: %s", strerror(errno));
		return 1;
	default:
		return 2;
	}
}
