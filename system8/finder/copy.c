/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copying, without the Finder standing still for it.
 *
 * A Finder that could copy and do something else at once was one of the
 * things Copland was to bring. Here it takes a fork(): each copy is the
 * work of a process of its own, which does nothing else and says how far
 * it is through a pipe, a line at a time:
 *
 *   of N        there are N bytes to copy
 *   at N        N of them are across
 *   done
 *   failed WHY
 *
 * The Finder shows a window with a bar that fills and a button to stop
 * it, once the copy has gone on long enough to be worth a window, and
 * meanwhile does whatever else it is asked.
 *
 * What is copied is made under a name the Finder does not show, and is
 * given its own when all of it is there: so nothing half made is ever in
 * a window, and what is left of a copy that failed or was stopped is
 * simply removed.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "finder.h"

#define LQ "\xE2\x80\x9C"
#define RQ "\xE2\x80\x9D"
#define MAX_JOBS	4	/* at once: any more the Finder does itself */
#define SHOW_AFTER_MS	300
#define WIDTH		300
#define HEIGHT		62
#define EDGE		12	/* between a window and the screen's edge */
#define BAR_FULL	1000	/* the bar counts in thousandths */

typedef struct Job Job;
struct Job {
	Job *next;
	int pid, fd;
	S8Window *win;
	S8Control *bar;
	int place;		/* which of the places for windows it has */
	char from[PATH_ROOM], to[PATH_ROOM], part[PATH_ROOM];
	int and_remove;		/* a move: the original goes afterwards */
	int stopped;
	long long total, done;
	uint32_t began;
	char line[160];		/* a line the process has not finished */
	int len;
};

static Job *jobs;

int copy_count(void)
{
	Job *job;
	int n = 0;

	for (job = jobs; job; job = job->next)
		n++;
	return n;
}

int copy_pending(const char *path)
{
	Job *job;

	for (job = jobs; job; job = job->next)
		if (!strcmp(job->to, path))
			return 1;
	return 0;
}

int copy_into(const char *dir)
{
	char to_dir[PATH_ROOM];
	Job *job;

	for (job = jobs; job; job = job->next) {
		dir_of(job->to, to_dir, sizeof(to_dir));
		if (!strcmp(to_dir, dir))
			return 1;
	}
	return 0;
}

/* ---- the process that copies ---- */

static void work(int out, const Job *job)
{
	struct stat st;
	char line[200];
	Job *other;
	int status, n;

	/* The Finder's line to the window server, and what the other
	 * copies have to say, are no business of this process. */
	s8_forked();
	for (other = jobs; other; other = other->next)
		close(other->fd);
	signal(SIGTERM, SIG_DFL);
	/* If the Finder goes, this process is to find that nobody hears
	 * it, and clear up: not to be stopped dead for speaking. */
	signal(SIGPIPE, SIG_IGN);
	/* Whatever else there is to do comes first, the Finder's own work
	 * not least: a copy has the processor when nothing else wants it. */
	setpriority(PRIO_PROCESS, 0, 10);
	status = file_copy_tree(job->from, job->part, out);
	/* It is all across. What is left is soon done, and is better done
	 * than half done: from here on there is no stopping it. */
	if (!status)
		signal(SIGTERM, SIG_IGN);
	if (!status && !lstat(job->to, &st)) {
		errno = EEXIST;
		status = -1;
	}
	if (!status)
		status = rename(job->part, job->to);
	if (!status && job->and_remove)
		status = file_delete_tree(job->from);
	if (status) {
		n = snprintf(line, sizeof(line), "failed %s.\n",
			     strerror(errno));
		file_delete_tree(job->part);
	} else {
		n = snprintf(line, sizeof(line), "done\n");
	}
	if (write(out, line, n) < 0) {
		/* Nobody is listening any more: nothing to tell. */
	}
	_exit(status ? 1 : 0);
}

/* ---- its window ---- */

static void stop(Job *job)
{
	if (job->stopped)
		return;
	job->stopped = 1;
	kill(job->pid, SIGTERM);
}

static void stop_clicked(S8Control *c, int part)
{
	stop(c->user);
}

static void draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();
	Job *job = w->user;
	char text[160];

	s8_fill(s, dirty, t->face);
	snprintf(text, sizeof(text), "%s " LQ "%s" RQ,
		 job->and_remove ? "Moving" : "Copying", base_name(job->from));
	s8_text_fit(s, 14, 20, WIDTH - 28, s8_font_system(), text, t->text, 0);
}

static int event(S8Window *w, S8Event *ev)
{
	if (ev->type == S8_EV_ACTIVE || ev->type == S8_EV_IDLE)
		menus_update();
	if (ev->type != S8_EV_CLOSE)
		return 0;
	/* Closing it is a way of saying stop. The window goes when the
	 * copy has. */
	stop(w->user);
	return 1;
}

/* The windows go up the left of the screen from the bottom, out of the
 * way of most of what is on it: this is the lowest place not taken. */
static int free_place(void)
{
	Job *job;
	int place;

	for (place = 0; place < MAX_JOBS - 1; place++) {
		for (job = jobs; job; job = job->next)
			if (job->win && job->place == place)
				break;
		if (!job)
			break;
	}
	return place;
}

/* Shows how far the copy has got: in a window, once it has gone on for
 * long enough that somebody might wonder. */
static void show(Job *job)
{
	S8Control *button;

	if (!job->win) {
		if (job->done >= job->total ||
		    ticks() - job->began < SHOW_AFTER_MS)
			return;
		job->place = free_place();
		job->win = s8_window_new(S8_WIN_DOCUMENT,
					 S8_WF_CLOSE | S8_WF_COLLAPSE, EDGE,
					 s8_screen_h() - EDGE - HEIGHT -
					 job->place *
					 (HEIGHT + S8_TITLE_H + EDGE),
					 WIDTH, HEIGHT,
					 job->and_remove ? "Move" : "Copy");
		if (!job->win)
			return;
		job->win->user = job;
		job->win->draw = draw;
		job->win->event = event;
		job->bar = s8_progress(job->win,
				       s8_rect(14, 34, WIDTH - 28 - 68, 12));
		if (job->bar)
			s8_control_range(job->bar, BAR_FULL, 0);
		button = s8_button(job->win,
				   s8_rect(WIDTH - 14 - 58, 30, 58, 20),
				   "Stop", stop_clicked);
		if (button)
			button->user = job;
		s8_window_show(job->win, 1);
	}
	if (job->bar && job->total > 0)
		s8_control_value(job->bar, job->done * BAR_FULL / job->total);
}

/* ---- the Finder's end of it ---- */

/* Has the window onto a folder read again; but not from under somebody
 * typing a name in it. That one finds out when the name is typed, as it
 * would of a change that was none of the Finder's doing (views_check). */
static void read_again(const char *dir)
{
	View *v = view_for(dir);

	if (v && v->renaming >= 0)
		return;
	view_reload_path(dir);
}

/* The copy is over, one way or another. */
static void finish(Job *job, const char *problem)
{
	char dir[PATH_ROOM], text[400] = "";
	Job **link;

	s8_unwatch(job->fd);
	close(job->fd);
	waitpid(job->pid, 0, 0);
	if (job->stopped || problem)
		file_delete_tree(job->part);
	if (job->win)
		s8_window_free(job->win);
	for (link = &jobs; *link; link = &(*link)->next) {
		if (*link == job) {
			*link = job->next;
			break;
		}
	}
	dir_of(job->to, dir, sizeof(dir));
	read_again(dir);
	if (job->and_remove) {
		dir_of(job->from, dir, sizeof(dir));
		read_again(dir);
	}
	menus_update();
	if (problem && !job->stopped)
		snprintf(text, sizeof(text), LQ "%s" RQ " could not be %s. %s",
			 base_name(job->from),
			 job->and_remove ? "moved" : "copied", problem);
	free(job);
	s8_busy(-1);
	if (text[0])
		complain(text, 0);
}

/* What the process has to say. Returns nonzero when it was its last
 * word, and the job is no more. */
static int heard(Job *job, const char *line)
{
	if (!strncmp(line, "of ", 3)) {
		job->total = atoll(line + 3);
	} else if (!strncmp(line, "at ", 3)) {
		job->done = atoll(line + 3);
		show(job);
	} else if (!strcmp(line, "done")) {
		finish(job, 0);
		return 1;
	} else if (!strncmp(line, "failed ", 7)) {
		finish(job, line + 7);
		return 1;
	}
	return 0;
}

static void readable(int fd)
{
	char buf[256];
	Job *job;
	int n, i;

	for (job = jobs; job && job->fd != fd; job = job->next)
		;
	if (!job)
		return;
	n = read(fd, buf, sizeof(buf));
	if (n <= 0) {
		if (n < 0 && (errno == EAGAIN || errno == EINTR))
			return;
		/* Gone without a last word: stopped, or worse. */
		finish(job, "The copying stopped before it was done.");
		return;
	}
	for (i = 0; i < n; i++) {
		if (buf[i] != '\n') {
			if (job->len < (int)sizeof(job->line) - 1)
				job->line[job->len++] = buf[i];
			continue;
		}
		job->line[job->len] = 0;
		job->len = 0;
		if (heard(job, job->line))
			return;
	}
}

int copy_start(const char *from, const char *to, int and_remove, char *err)
{
	static int serial;
	char dir[PATH_ROOM], name[48];
	int fds[2];
	Job *job;

	/* With as many going as there is room to watch, this one is done
	 * the old way: the Finder waits for it. */
	if (copy_count() >= MAX_JOBS)
		return file_copy_now(from, to, and_remove, err);
	job = calloc(1, sizeof(*job));
	if (!job || pipe(fds)) {
		snprintf(err, ERR_ROOM, "%s.", strerror(errno));
		free(job);
		return -1;
	}
	snprintf(job->from, sizeof(job->from), "%s", from);
	snprintf(job->to, sizeof(job->to), "%s", to);
	dir_of(to, dir, sizeof(dir));
	snprintf(name, sizeof(name), PART_NAME "%d-%d", (int)getpid(),
		 ++serial);
	join(job->part, sizeof(job->part), dir, name);
	job->and_remove = and_remove;
	job->pid = fork();
	if (job->pid < 0) {
		snprintf(err, ERR_ROOM, "%s.", strerror(errno));
		close(fds[0]);
		close(fds[1]);
		free(job);
		return -1;
	}
	if (job->pid == 0) {
		close(fds[0]);
		work(fds[1], job);
	}
	close(fds[1]);
	job->fd = fds[0];
	fcntl(job->fd, F_SETFD, FD_CLOEXEC);
	fcntl(job->fd, F_SETFL, O_NONBLOCK);
	job->began = ticks();
	job->next = jobs;
	jobs = job;
	s8_watch(job->fd, readable);
	/* Not caught up with what it was asked until the copy is there. */
	s8_busy(1);
	return 1;
}

void copy_stop_all(void)
{
	Job *job;

	for (job = jobs; job; job = job->next) {
		kill(job->pid, SIGTERM);
		waitpid(job->pid, 0, 0);
		file_delete_tree(job->part);
	}
}
