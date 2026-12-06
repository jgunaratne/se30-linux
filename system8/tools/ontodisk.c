/* SPDX-License-Identifier: GPL-2.0 */
/*
 * ontodisk: the first program the kernel runs, for System 8. It moves the
 * whole system from memory onto its disk.
 *
 *   /init                                as the kernel starts it
 *   ontodisk NEWROOT INIT [ARGUMENT...]  the second half only
 *
 * The kernel starts from a small root filesystem that it carries inside
 * itself and unpacks into memory. That is all the plain system ever uses;
 * but it is most of a megabyte that an 8 MB Macintosh can ill afford once
 * there are windows to draw. System 8 lives on a disk, and its disk holds
 * those same files as well. So this
 *
 *   - looks for a Linux (ext2) disk with a System Folder and an init on
 *     it, and mounts it;
 *   - moves /dev, /proc and /sys across to it,
 *   - deletes everything in the filesystem in memory, giving the memory
 *     back,
 *   - makes the disk the root, and
 *   - becomes its /sbin/init, which carries on as if it had been there all
 *     along.
 *
 * If there is no such disk it becomes the init of the filesystem in memory
 * instead: the plain system, with a shell on the screen. The same if
 * anything goes wrong before the point of no return; after that point
 * there is nothing to go back to.
 *
 * It has to be process 1 to do any of this.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <sys/mount.h>

#include "bootsplash.h"
#include "disks.h"

#define OWN_INIT	"/sbin/init"
#define MOUNT_POINT	"/mnt"
#define TRIES		8	/* seconds to give a disk to answer */

static const char *const carried[] = { "/dev", "/proc", "/sys" };

/* Says something in the kernel's log, which reaches every console. */
static void say(const char *fmt, ...)
{
	char line[200];
	va_list ap;
	int fd, n;

	n = snprintf(line, sizeof(line), "init: ");
	va_start(ap, fmt);
	n += vsnprintf(line + n, sizeof(line) - n - 1, fmt, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 2)
		n = sizeof(line) - 2;
	line[n++] = '\n';
	fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
	if (fd < 0 || write(fd, line, n) < 0)
		fwrite(line, 1, n, stderr);
	if (fd >= 0)
		close(fd);
}

/*
 * What the start-up script would otherwise run a program apiece for: the
 * place terminals are made in, and, on a disk, memory for what is only good
 * until the power goes off.
 */
static void settle(int on_disk)
{
	char name[64];
	int fd, n;

	mkdir("/dev/pts", 0755);
	mount("devpts", "/dev/pts", "devpts", 0, 0);
	if (on_disk) {
		mount("tmpfs", "/tmp", "tmpfs", 0, "size=2m");
		mount("tmpfs", "/var", "tmpfs", 0, "size=512k");
	}
	mkdir("/var/run", 0755);
	mkdir("/var/log", 0755);
	fd = open("/etc/hostname", O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		n = read(fd, name, sizeof(name) - 1);
		while (n > 0 && (name[n - 1] == '\n' || name[n - 1] == ' '))
			n--;
		if (n > 0)
			sethostname(name, n);
		close(fd);
	}
}

/* Not to be: stay where we are, as the init that is here. */
static int stay(const char *why, const char *what)
{
	say("%s%s: staying in memory", why, what);
	settle(0);
	execl(OWN_INIT, "init", (char *)0);
	return 1;
}

/* Deletes what is in the directory open as fd, staying on one device. */
static void empty(int fd, dev_t dev)
{
	DIR *d = fdopendir(fd);
	struct dirent *entry;

	if (!d) {
		close(fd);
		return;
	}
	while ((entry = readdir(d))) {
		struct stat st;

		if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
			continue;
		if (fstatat(fd, entry->d_name, &st, AT_SYMLINK_NOFOLLOW) ||
		    st.st_dev != dev)
			continue;	/* something mounted here: not ours */
		if (S_ISDIR(st.st_mode)) {
			int sub = openat(fd, entry->d_name,
					 O_RDONLY | O_DIRECTORY | O_NOFOLLOW);

			if (sub >= 0)
				empty(sub, dev);
			unlinkat(fd, entry->d_name, AT_REMOVEDIR);
		} else {
			unlinkat(fd, entry->d_name, 0);
		}
	}
	closedir(d);
}

/* Makes what is mounted at new_root the root, and becomes init there.
 * Returns only if that could not be done. */
static int onto(const char *new_root, char **init)
{
	struct stat old, new;
	char to[256];
	unsigned i;
	int fd;

	if (stat("/", &old) || stat(new_root, &new) || old.st_dev == new.st_dev)
		return stay("nothing is mounted at ", new_root);
	snprintf(to, sizeof(to), "%s%s", new_root, init[0]);
	if (access(to, X_OK))
		return stay("the disk has no ", init[0]);
	if (chdir(new_root))
		return stay("cannot go to ", new_root);
	/* The kernel's own filesystems go along; one that will not move is
	 * let go of, and whoever needs it mounts it again. */
	for (i = 0; i < sizeof(carried) / sizeof(carried[0]); i++) {
		snprintf(to, sizeof(to), "%s%s", new_root, carried[i]);
		mkdir(to, 0755);
		if (mount(carried[i], to, 0, MS_MOVE, 0))
			umount2(carried[i], MNT_DETACH);
	}
	fd = open("/", O_RDONLY | O_DIRECTORY);
	if (fd >= 0)
		empty(fd, old.st_dev);
	/* From here on the old root is gone. */
	if (mount(".", "/", 0, MS_MOVE, 0) || chroot(".") || chdir("/")) {
		fprintf(stderr, "ontodisk: could not make %s the root: %s\n",
			new_root, strerror(errno));
		return 1;
	}
	fd = open("/dev/console", O_RDWR);
	if (fd >= 0) {
		dup2(fd, 0);
		dup2(fd, 1);
		dup2(fd, 2);
		if (fd > 2)
			close(fd);
	}
	settle(1);
	bootsplash_update(72, "Starting System 8\xE2\x80\xA6");
	execv(init[0], init);
	fprintf(stderr, "ontodisk: could not run %s: %s\n", init[0],
		strerror(errno));
	return 1;
}

/* Looks for System 8's disk and moves onto it. Returns if there is none. */
static void find_disk(void)
{
	static char *init[] = { OWN_INIT, 0 };
	char names[32][DISK_NAME], dev[DISK_NAME + 8];
	int try, n = 0, i;

	/* A disk may take a moment to answer: while there is none at all,
	 * look again for a few seconds. */
	for (try = 1; try <= TRIES; try++) {
		n = disks(names, 32);
		for (i = 0; i < n; i++) {
			if (!is_ext2(names[i]))
				continue;
			snprintf(dev, sizeof(dev), "/dev/%s", names[i]);
			if (mount(dev, MOUNT_POINT, "ext2", MS_NOATIME, 0))
				continue;
			if (!access(MOUNT_POINT "/System Folder/System",
				    X_OK) &&
			    !access(MOUNT_POINT OWN_INIT, X_OK)) {
				say("System 8 is on %s: carrying on from "
				    "there", dev);
				bootsplash_update(60,
					"Starting System 8\xE2\x80\xA6");
				onto(MOUNT_POINT, init);
				return;		/* it said why not */
			}
			umount(MOUNT_POINT);
		}
		if (n && try >= 2)
			break;
		sleep(1);
	}
}

int main(int argc, char **argv)
{
	if (getpid() != 1) {
		fprintf(stderr, "ontodisk: only the first process can do "
			"this\n");
		return 1;
	}
	if (argc >= 3)
		return onto(argv[1], argv + 2);
	mount("proc", "/proc", "proc", 0, 0);
	mount("sysfs", "/sys", "sysfs", 0, 0);
	mount("devtmpfs", "/dev", "devtmpfs", 0, 0);
	find_disk();
	return stay("no disk with System 8 on it", "");
}
