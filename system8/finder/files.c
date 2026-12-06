/* SPDX-License-Identifier: GPL-2.0 */
/* What is on a disk: reading folders; copying, moving and deleting. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include "finder.h"
#include "s8/macbin.h"


char trash_path[PATH_ROOM];
char file_made[320];

/* Programs that have icons of their own, by name. */
static const struct {
	const char *name;
	const char *icon;
} program_icons[] = {
	{ "Finder", "finder" },
	{ "SimpleText", "simpletext" },
	{ "Terminal", "terminal" },
	{ "Calculator", "calculator" },
	{ "Appearance", "appearance" },
	{ "Classic", "classic" },
	{ "Sound", "sound" },
	{ "Paint", "paint" },
	{ "Write", "write" },
	{ "Sheets", "sheets" },
};

/* At the top of the disk System 8 runs from: the folders of the Linux
 * underneath, which are nothing to do with anybody at a desktop. */
static const char *const plumbing[] = {
	"bin", "sbin", "usr", "etc", "dev", "proc", "sys", "tmp", "var",
	"root", "mnt", "lib", "www", "init", "Volumes", "lost+found",
};

const char *base_name(const char *path)
{
	const char *slash = strrchr(path, '/');

	return slash ? slash + 1 : path;
}

void join(char *out, int room, const char *dir, const char *name)
{
	snprintf(out, room, "%s%s%s", dir,
		 dir[0] && dir[strlen(dir) - 1] == '/' ? "" : "/", name);
}

void dir_of(const char *path, char *out, int room)
{
	const char *slash = strrchr(path, '/');
	int len = slash ? (int)(slash - path) : 0;

	if (len == 0)
		len = slash ? 1 : 0;	/* "/x" is in "/" */
	if (len >= room)
		len = room - 1;
	memcpy(out, path, len);
	out[len] = 0;
}

void volume_name(const char *path, char *out, int room)
{
	const char *name = base_name(path);

	snprintf(out, room, "%s", *name ? name : "Macintosh HD");
}

int is_container(const Item *item)
{
	return item->kind == K_FOLDER || item->kind == K_VOLUME ||
	       item->kind == K_TRASH;
}

const char *kind_name(const Item *item)
{
	if (item->alias)
		return "alias";
	switch (item->kind) {
	case K_FOLDER:
		return "folder";
	case K_VOLUME:
		return "disk";
	case K_TRASH:
		return "Trash";
	case K_APP:
		return "application program";
	case K_MAC_APP:
		return "Classic Mac OS application";
	case K_TEXT:
		return "SimpleText document";
	case K_PAINT:
		return "Paint document";
	case K_WRITE:
		return "Write document";
	case K_SHEETS:
		return "Sheets document";
	}
	return "document";
}

void format_size(long long bytes, char *out, int room)
{
	if (bytes <= 0)
		snprintf(out, room, "zero K");
	else if (bytes < 1024 * 1024)
		snprintf(out, room, "%lldK", (bytes + 1023) / 1024);
	else if (bytes < 1024LL * 1024 * 1024)
		snprintf(out, room, "%lld.%lld MB", bytes >> 20,
			 (bytes & 0xFFFFF) * 10 >> 20);
	else
		snprintf(out, room, "%lld.%lld GB", bytes >> 30,
			 (bytes & 0x3FFFFFFF) * 10 >> 30);
}

void format_date(time_t when, char *out, int room)
{
	static const char *const months[] = {
		"Jan", "Feb", "Mar", "Apr", "May", "Jun",
		"Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
	};
	struct tm *tm = localtime(&when);

	if (!tm) {
		snprintf(out, room, "-");
		return;
	}
	snprintf(out, room, "%s %d, %d, %d:%02d %s", months[tm->tm_mon],
		 tm->tm_mday, tm->tm_year + 1900,
		 tm->tm_hour % 12 ? tm->tm_hour % 12 : 12, tm->tm_min,
		 tm->tm_hour < 12 ? "AM" : "PM");
}

void disk_space(const char *path, long long *total, long long *avail)
{
	struct statvfs vfs;

	*total = *avail = 0;
	if (statvfs(path, &vfs))
		return;
	*total = (long long)vfs.f_blocks * vfs.f_frsize;
	*avail = (long long)vfs.f_bavail * vfs.f_frsize;
}

/* ---- reading a folder ---- */

/*
 * What kind of document a file is. There is nothing on this disk that says
 * which program made a file, as there is on a Macintosh's own; so it is
 * told by its name, or failing that by how it begins:
 *
 *   Write's documents begin "{\rtf";
 *   Sheets's begin "ID;P" (SYLK), or end in .slk, .sylk or .csv;
 *   Paint's begin with four bytes that say 0, 2 or 3 and have nothing in
 *   the last 204 of their first 512, or have come through MacBinary and
 *   say PNTG where that keeps a file's type;
 *   anything else that a person could read is text.
 */
static int kind_of(const char *path, const char *name, long long size)
{
	static const char *const endings[] = {
		".txt", ".text", ".md", ".c", ".h", ".sh", ".conf", ".log",
		".html", ".py",
	};
	static const char *const sheet_endings[] = {
		".slk", ".sylk", ".csv",
	};
	const char *dot = strrchr(name, '.');
	unsigned char buf[512];
	unsigned i;
	int fd, n;

	if (dot) {
		for (i = 0; i < sizeof(sheet_endings) / sizeof(sheet_endings[0]); i++)
			if (!strcasecmp(dot, sheet_endings[i]))
				return K_SHEETS;
		for (i = 0; i < sizeof(endings) / sizeof(endings[0]); i++)
			if (!strcasecmp(dot, endings[i]))
				return K_TEXT;
	}
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return K_DOC;
	n = read(fd, buf, sizeof(buf));
	close(fd);
	if (n >= 5 && !memcmp(buf, "{\\rtf", 5))
		return K_WRITE;
	if (n >= 4 && !memcmp(buf, "ID;P", 4))
		return K_SHEETS;
	if (n == (int)sizeof(buf) && size >= 512 + 2 * 720 && !buf[0]) {
		if (buf[1] >= 1 && buf[1] <= 63 && !buf[74] && !buf[82] &&
		    !memcmp(buf + 65, "PNTG", 4))
			return K_PAINT;
		for (i = 308; i < sizeof(buf) && !buf[i]; i++)
			;
		if (i == sizeof(buf) && !buf[1] && !buf[2] && buf[3] <= 3)
			return K_PAINT;
	}
	if (n > 256)
		n = 256;
	for (i = 0; (int)i < n; i++)
		if (buf[i] < 9 || (buf[i] > 13 && buf[i] < 32 && buf[i] != 27))
			return K_DOC;
	return n >= 0 ? K_TEXT : K_DOC;
}

static void set_icons(Item *item)
{
	char small[48];
	unsigned i;

	item->icon = &s8_icon_document;
	item->small = &s8_icon_document_small;
	switch (item->kind) {
	case K_FOLDER:
		if (!strcmp(item->name, "System Folder")) {
			item->icon = &s8_icon_folder_system;
			item->small = &s8_icon_folder_system_small;
		} else if (!strcmp(item->name, "Applications")) {
			item->icon = &s8_icon_folder_apps;
			item->small = &s8_icon_folder_apps_small;
		} else {
			item->icon = &s8_icon_folder;
			item->small = &s8_icon_folder_small;
		}
		break;
	case K_VOLUME:
		item->icon = &s8_icon_disk;
		item->small = &s8_icon_disk_small;
		break;
	case K_TRASH:
		if (trash_count()) {
			item->icon = &s8_icon_trash_full;
			item->small = &s8_icon_trash_full_small;
		} else {
			item->icon = &s8_icon_trash;
			item->small = &s8_icon_trash_small;
		}
		break;
	case K_APP:
		item->icon = &s8_icon_app;
		item->small = &s8_icon_app_small;
		for (i = 0;
		     i < sizeof(program_icons) / sizeof(program_icons[0]);
		     i++) {
			const S8Icon *icon;

			if (strcmp(item->name, program_icons[i].name))
				continue;
			icon = s8_icon_named(program_icons[i].icon);
			if (icon)
				item->icon = icon;
			snprintf(small, sizeof(small), "%s_small",
				 program_icons[i].icon);
			icon = s8_icon_named(small);
			if (icon)
				item->small = icon;
		}
		break;
	case K_MAC_APP:
		item->icon = &s8_icon_classic_app;
		item->small = &s8_icon_classic_app_small;
		break;
	case K_TEXT:
		item->icon = &s8_icon_text;
		item->small = &s8_icon_text_small;
		break;
	case K_PAINT:
		item->icon = &s8_icon_paint_doc;
		item->small = &s8_icon_paint_doc_small;
		break;
	case K_WRITE:
		item->icon = &s8_icon_write_doc;
		item->small = &s8_icon_write_doc_small;
		break;
	case K_SHEETS:
		item->icon = &s8_icon_sheets_doc;
		item->small = &s8_icon_sheets_doc_small;
		break;
	}
	if ((item->kind == K_MAC_APP || item->kind == K_DOC) &&
	    item->path && item->path[0]) {
		S8MacIcon *mi = malloc(sizeof(*mi));

		if (mi) {
			if (!s8_mac_load_icon(item->path, mi)) {
				item->mac_icon = mi;
				item->icon = &mi->large;
				item->small = &mi->small;
			} else {
				free(mi);
			}
		}
	}
}

static Item *add_item(View *v, const char *name, const char *path, int kind)
{
	Item *items = realloc(v->items, (v->count + 1) * sizeof(*items));
	Item *item;

	if (!items)
		return 0;
	v->items = items;
	item = &items[v->count++];
	memset(item, 0, sizeof(*item));
	item->name = strdup(name);
	item->path = strdup(path);
	item->kind = kind;
	return item;
}

static int by_name(const void *a, const void *b)
{
	return strcasecmp(((const Item *)a)->name, ((const Item *)b)->name);
}

/* The desktop holds the disks, and the Trash. */
static void load_desktop(View *v)
{
	char parent[PATH_ROOM], path[PATH_ROOM], name[80];
	const char *root = s8_root();
	struct dirent *entry;
	Item *item;
	DIR *d;

	volume_name(root, name, sizeof(name));
	item = add_item(v, name, root, K_VOLUME);
	if (item)
		set_icons(item);
	/* Other disks are mounted in "Volumes": at the top of this disk when
	 * the system runs from it, or else beside it. */
	if (!strcmp(root, "/"))
		strcpy(parent, "/Volumes");
	else
		dir_of(root, parent, sizeof(parent));
	if (!strcmp(base_name(parent), "Volumes") && (d = opendir(parent))) {
		while ((entry = readdir(d))) {
			struct stat st;

			if (entry->d_name[0] == '.')
				continue;
			join(path, sizeof(path), parent, entry->d_name);
			if (!strcmp(path, root) || stat(path, &st) ||
			    !S_ISDIR(st.st_mode))
				continue;
			item = add_item(v, entry->d_name, path, K_VOLUME);
			if (item)
				set_icons(item);
		}
		closedir(d);
	}
	item = add_item(v, "Trash", trash_path, K_TRASH);
	if (item)
		set_icons(item);
}

void items_free(View *v)
{
	int i;

	for (i = 0; i < v->count; i++) {
		free(v->items[i].name);
		free(v->items[i].path);
		free(v->items[i].mac_icon);
	}
	free(v->items);
	v->items = 0;
	v->count = 0;
}

void items_load(View *v)
{
	char path[PATH_ROOM];
	struct dirent *entry;
	struct stat st, link;
	int top = !strcmp(v->path, s8_root());
	unsigned i;
	DIR *d;

	items_free(v);
	if (v->desktop) {
		load_desktop(v);
		return;
	}
	v->stamp = stat(v->path, &st) ? 0 : st.st_mtime;
	d = opendir(v->path);
	if (!d)
		return;
	while ((entry = readdir(d))) {
		const char *name = entry->d_name;
		Item *item;
		int kind = K_DOC;

		/* Names that start with a dot are the system's own business,
		 * as is what a disk check leaves behind. */
		if (name[0] == '.' || !strcmp(name, "lost+found"))
			continue;
		for (i = 0; top && i < sizeof(plumbing) / sizeof(plumbing[0]);
		     i++)
			if (!strcmp(name, plumbing[i]))
				break;
		if (top && i < sizeof(plumbing) / sizeof(plumbing[0]))
			continue;
		join(path, sizeof(path), v->path, name);
		if (lstat(path, &link))
			continue;
		if (stat(path, &st))
			st = link;	/* an alias to nothing */
		if (S_ISDIR(st.st_mode))
			kind = K_FOLDER;
		else if (S_ISREG(st.st_mode) && (st.st_mode & 0111))
			kind = K_APP;
		else if (S_ISREG(st.st_mode) && s8_mac_is_app(path))
			kind = K_MAC_APP;
		else if (S_ISREG(st.st_mode))
			kind = kind_of(path, name, st.st_size);
		item = add_item(v, name, path, kind);
		if (!item)
			break;
		item->alias = S_ISLNK(link.st_mode);
		item->size = S_ISREG(st.st_mode) ? st.st_size : 0;
		item->mtime = st.st_mtime;
		set_icons(item);
	}
	closedir(d);
	if (v->count)
		qsort(v->items, v->count, sizeof(*v->items), by_name);
}

long long tree_size(const char *path, int *count)
{
	char child[PATH_ROOM];
	struct dirent *entry;
	long long total = 0;
	struct stat st;
	DIR *d;

	if (lstat(path, &st))
		return 0;
	if (!S_ISDIR(st.st_mode))
		return st.st_size;
	d = opendir(path);
	if (!d)
		return 0;
	while ((entry = readdir(d))) {
		if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
			continue;
		join(child, sizeof(child), path, entry->d_name);
		if (count)
			(*count)++;
		total += tree_size(child, count);
	}
	closedir(d);
	return total;
}

/* What is in the Trash to be seen: not a copy still on its way there. */
static int in_trash(const char *name)
{
	return strcmp(name, ".") && strcmp(name, "..") &&
	       strncmp(name, PART_NAME, strlen(PART_NAME));
}

int trash_count(void)
{
	struct dirent *entry;
	DIR *d = opendir(trash_path);
	int n = 0;

	if (!d)
		return 0;
	while ((entry = readdir(d)))
		if (in_trash(entry->d_name))
			n++;
	closedir(d);
	return n;
}

/* ---- changing what is on the disk ---- */

static int exists(const char *path)
{
	struct stat st;

	return lstat(path, &st) == 0;
}

/* Whether a name is spoken for: by what is there, or by a copy that will
 * be there when it is done. */
static int taken(const char *path)
{
	return exists(path) || copy_pending(path);
}

static int fail(char *err, const char *fmt, const char *name)
{
	char reason[80];

	snprintf(reason, sizeof(reason), "%s", strerror(errno));
	if (fmt)
		snprintf(err, ERR_ROOM, fmt, name);
	else
		snprintf(err, ERR_ROOM, "%s.", reason);
	return -1;
}

/* A name in dir that is not taken: base, or base with a number after. */
static void free_name(const char *dir, const char *base, char *out, int room)
{
	char path[PATH_ROOM];
	int n;

	snprintf(out, room, "%s", base);
	for (n = 2; n < 1000; n++) {
		join(path, sizeof(path), dir, out);
		if (!taken(path))
			return;
		snprintf(out, room, "%s %d", base, n);
	}
}

/* The files the system is running from are not to be thrown away. */
static int is_vital(const char *path)
{
	char folder[PATH_ROOM];
	int len;

	snprintf(folder, sizeof(folder), "%s%sSystem Folder", s8_root(),
		 strcmp(s8_root(), "/") ? "/" : "");
	len = strlen(folder);
	if (!strcmp(path, s8_root()) || !strcmp(path, trash_path))
		return 1;
	if (strncmp(path, folder, len))
		return 0;
	return !path[len] || !strcmp(path + len, "/System") ||
	       !strcmp(path + len, "/Finder") ||
	       !strcmp(path + len, "/Classic");
}

int file_new_folder(const char *dir, char *made, int room, char *err)
{
	char path[PATH_ROOM];

	free_name(dir, "untitled folder", made, room);
	join(path, sizeof(path), dir, made);
	if (mkdir(path, 0755))
		return fail(err, 0, 0);
	snprintf(file_made, sizeof(file_made), "%s", made);
	return 0;
}

int file_rename(const char *path, const char *new_name, char *err)
{
	char dir[PATH_ROOM], to[PATH_ROOM];

	if (!*new_name || strchr(new_name, '/') || new_name[0] == '.' ||
	    strlen(new_name) > 63) {
		errno = EINVAL;
		return fail(err, "The name \xE2\x80\x9C%s\xE2\x80\x9D cannot "
			    "be used: names are 1 to 63 characters, without "
			    "a slash and not starting with a period.",
			    new_name);
	}
	if (is_vital(path)) {
		errno = EPERM;
		return fail(err, "That cannot be renamed: the system is "
			    "using it.%s", "");
	}
	dir_of(path, dir, sizeof(dir));
	join(to, sizeof(to), dir, new_name);
	if (!strcmp(to, path))
		return 0;
	if (exists(to) && strcasecmp(base_name(path), new_name)) {
		errno = EEXIST;
		return fail(err, "The name \xE2\x80\x9C%s\xE2\x80\x9D is "
			    "already taken. Please use a different name.",
			    new_name);
	}
	if (rename(path, to))
		return fail(err, 0, 0);
	return 0;
}

/*
 * Where a copy says how far it has got, when it is one that somebody is
 * watching (copy.c), and how far that is. It says so a few times a second
 * and no more, however fast it goes: every word of it is work for the
 * Finder and the window server, on the one processor the copy has too.
 *
 * S8_COPY_PACE, in ms, has every piece of a copy take that much longer. It
 * is for the test, which has to see a copy going on to say that it does.
 */
#define TELL_MS		200

static int tell_fd = -1;
static long long copied;
static uint32_t told_at;
static int pace_ms;

/* Returns -1 if there was somebody to tell and no longer is. */
static int tell(int whatever)
{
	uint32_t now;
	char line[40];
	int n;

	if (tell_fd < 0)
		return 0;
	now = ticks();
	if (!whatever && now - told_at < TELL_MS)
		return 0;
	n = snprintf(line, sizeof(line), "at %lld\n", copied);
	told_at = now;
	return write(tell_fd, line, n) < 0 ? -1 : 0;
}

static int copy_file(const char *from, const char *to, const struct stat *st)
{
	char buf[16384];
	struct timespec times[2];
	int in = open(from, O_RDONLY | O_CLOEXEC);
	int out, n = 0, saved = 0;

	if (in < 0)
		return -1;
	out = open(to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC,
		   st->st_mode & 0777);
	if (out < 0) {
		close(in);
		return -1;
	}
	while ((n = read(in, buf, sizeof(buf))) > 0) {
		char *p = buf;

		copied += n;
		while (n > 0) {
			int wrote = write(out, p, n);

			if (wrote < 0) {
				n = -1;
				break;
			}
			p += wrote;
			n -= wrote;
		}
		if (n < 0)
			break;
		if (pace_ms)
			usleep(pace_ms * 1000);
		if (tell(0)) {
			/* Whoever wanted this is gone: so is the point. */
			errno = EPIPE;
			n = -1;
			break;
		}
	}
	if (n < 0)
		saved = errno;
	times[0] = st->st_atim;
	times[1] = st->st_mtim;
	futimens(out, times);
	close(in);
	if (close(out) && n >= 0) {
		saved = errno;
		n = -1;
	}
	if (n < 0) {
		unlink(to);
		errno = saved;
		return -1;
	}
	return 0;
}

static int copy_tree(const char *from, const char *to)
{
	char a[PATH_ROOM], b[PATH_ROOM], target[PATH_ROOM];
	struct dirent *entry;
	struct stat st;
	int status = 0, n;
	DIR *d;

	if (lstat(from, &st))
		return -1;
	if (S_ISLNK(st.st_mode)) {
		n = readlink(from, target, sizeof(target) - 1);
		if (n < 0)
			return -1;
		target[n] = 0;
		return symlink(target, to);
	}
	if (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)) {
		/* A device, or a pipe: nothing that can be read to its end
		 * and written down. */
		errno = ENOTSUP;
		return -1;
	}
	if (!S_ISDIR(st.st_mode))
		return copy_file(from, to, &st);
	if (mkdir(to, st.st_mode & 0777))
		return -1;
	d = opendir(from);
	if (!d)
		return -1;
	while (!status && (entry = readdir(d))) {
		if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
			continue;
		/* Nor what another copy is half way through making. */
		if (!strncmp(entry->d_name, PART_NAME, strlen(PART_NAME)))
			continue;
		join(a, sizeof(a), from, entry->d_name);
		join(b, sizeof(b), to, entry->d_name);
		status = copy_tree(a, b);
	}
	closedir(d);
	return status;
}

static int delete_tree(const char *path)
{
	char child[PATH_ROOM];
	struct dirent *entry;
	struct stat st;
	int status = 0;
	DIR *d;

	if (lstat(path, &st))
		return -1;
	if (!S_ISDIR(st.st_mode))
		return unlink(path);
	d = opendir(path);
	if (!d)
		return -1;
	while ((entry = readdir(d))) {
		if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
			continue;
		join(child, sizeof(child), path, entry->d_name);
		if (delete_tree(child))
			status = -1;
	}
	closedir(d);
	return rmdir(path) ? -1 : status;
}

int file_delete(const char *path, char *err)
{
	if (delete_tree(path))
		return fail(err, 0, 0);
	return 0;
}

int file_delete_tree(const char *path)
{
	return delete_tree(path);
}

/* A copy by the process that does nothing else (copy.c): it says on
 * report how much there is, and how far it has got. Returns 0, or -1 with
 * the reason in errno. */
int file_copy_tree(const char *from, const char *to, int report)
{
	const char *pace = getenv("S8_COPY_PACE");
	char line[48];
	int n;

	tell_fd = report;
	copied = 0;
	told_at = ticks();
	pace_ms = pace ? atoi(pace) : 0;
	n = snprintf(line, sizeof(line), "of %lld\n", tree_size(from, 0));
	if (write(report, line, n) < 0)
		return -1;
	if (copy_tree(from, to))
		return -1;
	tell(1);
	return 0;
}

/* A copy while the Finder waits, as all of them once were. */
int file_copy_now(const char *from, const char *to, int and_remove, char *err)
{
	tell_fd = -1;
	pace_ms = 0;
	if (copy_tree(from, to)) {
		int saved = errno;

		delete_tree(to);
		errno = saved;
		return fail(err, 0, 0);
	}
	if (and_remove && delete_tree(from))
		return fail(err, 0, 0);
	return 0;
}

/*
 * Copies from to the new name to, and with and_remove takes the original
 * away afterwards. A small file is copied there and then: that is sooner
 * done than a process to do it is started. Anything else is started, and
 * goes on while the Finder does other things (copy.c).
 *
 * Returns 0 if the copy is there, 1 if it is on its way, or -1 with the
 * reason in err.
 */
#define SMALL	65536

static int copy_item(const char *from, const char *to, int and_remove,
		     char *err)
{
	struct stat st;

	if (!lstat(from, &st) && !S_ISDIR(st.st_mode) && st.st_size <= SMALL)
		return file_copy_now(from, to, and_remove, err);
	return copy_start(from, to, and_remove, err);
}

int file_move(const char *path, const char *to_dir, int copy, char *err)
{
	char to[PATH_ROOM], from_dir[PATH_ROOM];
	const char *name = base_name(path);
	int len = strlen(path);

	dir_of(path, from_dir, sizeof(from_dir));
	if (!copy && !strcmp(from_dir, to_dir))
		return 0;		/* it is there already */
	if (!strncmp(to_dir, path, len) &&
	    (!to_dir[len] || to_dir[len] == '/')) {
		errno = EINVAL;
		return fail(err, "\xE2\x80\x9C%s\xE2\x80\x9D cannot be put "
			    "inside itself.", name);
	}
	if (!copy && is_vital(path)) {
		errno = EPERM;
		return fail(err, "\xE2\x80\x9C%s\xE2\x80\x9D cannot be moved: "
			    "the system is using it.", name);
	}
	join(to, sizeof(to), to_dir, name);
	if (taken(to)) {
		errno = EEXIST;
		return fail(err, "An item named \xE2\x80\x9C%s\xE2\x80\x9D "
			    "already exists in this location.", name);
	}
	if (!copy) {
		if (!rename(path, to))
			return 0;
		if (errno != EXDEV)
			return fail(err, 0, 0);
		/* Onto another disk: a copy goes, the original stays. */
	}
	return copy_item(path, to, 0, err) < 0 ? -1 : 0;
}

int file_duplicate(const char *path, char *err)
{
	char dir[PATH_ROOM], base[300], name[320], to[PATH_ROOM];
	int status;

	dir_of(path, dir, sizeof(dir));
	snprintf(base, sizeof(base), "%s copy", base_name(path));
	free_name(dir, base, name, sizeof(name));
	join(to, sizeof(to), dir, name);
	status = copy_item(path, to, 0, err);
	if (status < 0)
		return -1;
	/* Made, if it is there to be shown: one still on its way is not. */
	if (!status)
		snprintf(file_made, sizeof(file_made), "%s", name);
	return 0;
}

int file_trash(const char *path, char *err)
{
	char name[320], to[PATH_ROOM], dir[PATH_ROOM];

	if (is_vital(path)) {
		errno = EPERM;
		return fail(err, "\xE2\x80\x9C%s\xE2\x80\x9D cannot be put in "
			    "the Trash, because the system is using it.",
			    base_name(path));
	}
	mkdir(trash_path, 0755);
	free_name(trash_path, base_name(path), name, sizeof(name));
	join(to, sizeof(to), trash_path, name);
	if (!rename(path, to))
		return 0;
	if (errno != EXDEV)
		return fail(err, 0, 0);
	/* From another disk: copied here, then removed there. If it cannot
	 * be removed there, that is better found out before than after. */
	dir_of(path, dir, sizeof(dir));
	if (access(dir, W_OK))
		return fail(err, "\xE2\x80\x9C%s\xE2\x80\x9D cannot be put in "
			    "the Trash: the disk it is on cannot be changed.",
			    base_name(path));
	return copy_item(path, to, 1, err) < 0 ? -1 : 0;
}

int trash_empty(char *err)
{
	char path[PATH_ROOM];
	struct dirent *entry;
	DIR *d = opendir(trash_path);
	int status = 0;

	if (!d)
		return 0;
	while ((entry = readdir(d))) {
		if (!in_trash(entry->d_name))
			continue;
		join(path, sizeof(path), trash_path, entry->d_name);
		if (delete_tree(path))
			status = fail(err, 0, 0);
	}
	closedir(d);
	return status;
}
