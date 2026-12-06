/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Terminal: a window onto the Linux that System 8 runs on.
 *
 * It starts a shell on a pseudo-terminal and shows what the shell prints,
 * understanding as much of a VT100 as the programs on this system use:
 * moving the cursor, erasing, inserting and deleting lines, a scrolling
 * region, bold, inverse and the eight colors. What scrolls off the top
 * is kept, a couple of hundred lines of it, and the scroll bar brings it back.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/wait.h>

#include "s8/app.h"

#define CELL_W		6
#define CELL_H		11
#define PAD		3
#define HISTORY		200	/* lines kept after they scroll away */
#define HIST_COLS	132	/* ...and how much of each */
#define MAX_COLS	200
#define MAX_ROWS	100
#define MAX_ARGS	8

#define A_BOLD		1
#define A_INVERSE	2
#define A_UNDERLINE	4

#define USUAL		8	/* the color things are when none is asked for */
#define FG(c)		((c)->color & 15)
#define BG(c)		((c)->color >> 4)

typedef struct {
	uint16_t ch;
	uint8_t color;		/* text in the low half, ground in the high:
				 * 0..7, or USUAL */
	uint8_t attr;
} Cell;

enum { M_FILE = 1, M_EDIT };
enum { F_CLOSE = 1, F_QUIT, E_PASTE, E_CLEAR };

static S8Item file_items[] = {
	{ F_CLOSE, "Close Window", 'W' },
	{ 0, "" },
	{ F_QUIT, "Quit", 'Q' },
};

static S8Item edit_items[] = {
	{ 1000, "Undo", 'Z', S8_MI_DISABLED },
	{ 0, "" },
	{ 1001, "Cut", 'X', S8_MI_DISABLED },
	{ 1002, "Copy", 'C', S8_MI_DISABLED },
	{ E_PASTE, "Paste", 'V' },
	{ 0, "" },
	{ E_CLEAR, "Clear Scrollback", 'K' },
};

static S8Menu menus[] = {
	{ M_FILE, "File", file_items, 3 },
	{ M_EDIT, "Edit", edit_items, 7 },
};

static S8Window *win;
static S8Control *bar;
static int pty = -1;
static pid_t child;

static int cols = 80, rows = 24;
static Cell *screen;		/* rows * cols */
static Cell *history;		/* HISTORY lines of HIST_COLS, in a ring */
static int hist_first;		/* where in the ring the oldest line is */
static int kept;		/* lines of history in use */
static int back;		/* lines scrolled back into it */
static int cx, cy;		/* the cursor */
static int saved_x, saved_y;
static int top, bottom;		/* the region that scrolls, inclusive */
static Cell pen = { ' ', USUAL | USUAL << 4, 0 };
static int wrap_next;		/* the cursor is past the last column */
static int cursor_shown = 1;

/* The escape sequence being read. */
static int state;		/* 0 text, 1 after ESC, 2 in CSI, 3 in OSC */
static int args[MAX_ARGS], nargs;
static int private_mode;
static unsigned utf8_code;
static int utf8_left;

/* The eight colors, as palette entries; filled in when we start. */
static uint8_t ansi[8];

/* ---- the screen ---- */

static Cell *cell(int x, int y)
{
	return &screen[y * cols + x];
}

/* Line n of the history, the oldest being 0. */
static Cell *old_line(int n)
{
	return history + ((hist_first + n) % HISTORY) * HIST_COLS;
}

static void damage_rows(int from, int to)
{
	s8_invalidate(win, s8_rect(0, PAD + (from + back) * CELL_H,
				   win->w - 15, (to - from + 1) * CELL_H));
}

static void clear_cells(int x0, int y, int x1)
{
	Cell blank = pen;
	int x;

	blank.ch = ' ';
	blank.attr = 0;
	for (x = x0; x < x1 && x < cols; x++)
		*cell(x, y) = blank;
	damage_rows(y, y);
}

static void place_bar(void)
{
	s8_control_place(bar, s8_rect(win->w - 15, -1, 16, win->h - 14));
	s8_control_range(bar, kept, rows);
	s8_control_value(bar, kept - back);
}

/* Moves the lines from y0 to y1 up by one, the top one going into the
 * history if it is the top of the screen. */
static void scroll_up(int y0, int y1)
{
	if (y0 == 0) {
		Cell *line;

		/* When the history is full the oldest line makes way. */
		if (kept == HISTORY)
			hist_first = (hist_first + 1) % HISTORY;
		else
			kept++;
		line = old_line(kept - 1);
		memset(line, 0, HIST_COLS * sizeof(Cell));
		memcpy(line, cell(0, 0),
		       (cols < HIST_COLS ? cols : HIST_COLS) * sizeof(Cell));
		place_bar();
	}
	memmove(cell(0, y0), cell(0, y0 + 1), (y1 - y0) * cols * sizeof(Cell));
	clear_cells(0, y1, cols);
	damage_rows(y0, y1);
}

static void scroll_down(int y0, int y1)
{
	memmove(cell(0, y0 + 1), cell(0, y0), (y1 - y0) * cols * sizeof(Cell));
	clear_cells(0, y0, cols);
	damage_rows(y0, y1);
}

static void move_to(int x, int y)
{
	damage_rows(cy, cy);
	cx = x < 0 ? 0 : x >= cols ? cols - 1 : x;
	cy = y < 0 ? 0 : y >= rows ? rows - 1 : y;
	wrap_next = 0;
	damage_rows(cy, cy);
}

static void line_feed(void)
{
	if (cy == bottom)
		scroll_up(top, bottom);
	else
		move_to(cx, cy + 1);
	wrap_next = 0;
}

static void put_char(unsigned code)
{
	Cell *c;

	if (wrap_next) {
		cx = 0;
		line_feed();
	}
	c = cell(cx, cy);
	*c = pen;
	c->ch = code > 0xFFFF ? 0xFFFD : code;
	damage_rows(cy, cy);
	if (cx == cols - 1)
		wrap_next = 1;
	else
		cx++;
}

static void reset_screen(void)
{
	int y;

	pen.color = USUAL | USUAL << 4;
	pen.attr = 0;
	top = 0;
	bottom = rows - 1;
	for (y = 0; y < rows; y++)
		clear_cells(0, y, cols);
	move_to(0, 0);
}

/* ---- what the shell prints ---- */

static int arg(int n, int otherwise)
{
	return n < nargs && args[n] ? args[n] : otherwise;
}

static void answer(const char *text)
{
	if (write(pty, text, strlen(text)) < 0) {
		/* The shell has gone; the read side will notice. */
	}
}

static void set_colors(void)
{
	int i;

	if (!nargs)
		args[nargs++] = 0;
	for (i = 0; i < nargs; i++) {
		int a = args[i];

		if (a == 0) {
			pen.attr = 0;
			pen.color = USUAL | USUAL << 4;
		} else if (a == 1) {
			pen.attr |= A_BOLD;
		} else if (a == 4) {
			pen.attr |= A_UNDERLINE;
		} else if (a == 7) {
			pen.attr |= A_INVERSE;
		} else if (a == 22) {
			pen.attr &= ~A_BOLD;
		} else if (a == 24) {
			pen.attr &= ~A_UNDERLINE;
		} else if (a == 27) {
			pen.attr &= ~A_INVERSE;
		} else if (a >= 30 && a <= 37) {
			pen.color = (pen.color & 0xF0) | (a - 30);
		} else if (a == 39) {
			pen.color = (pen.color & 0xF0) | USUAL;
		} else if (a >= 40 && a <= 47) {
			pen.color = (pen.color & 0x0F) | (a - 40) << 4;
		} else if (a == 49) {
			pen.color = (pen.color & 0x0F) | USUAL << 4;
		} else if (a >= 90 && a <= 97) {
			pen.color = (pen.color & 0xF0) | (a - 90);
		}
	}
}

/* The end of a sequence that began with ESC [. */
static void control(int final)
{
	char reply[32];
	int n = arg(0, 1), y;

	switch (final) {
	case 'A':
		move_to(cx, cy - n);
		break;
	case 'B':
	case 'e':
		move_to(cx, cy + n);
		break;
	case 'C':
	case 'a':
		move_to(cx + n, cy);
		break;
	case 'D':
		move_to(cx - n, cy);
		break;
	case 'G':
	case '`':
		move_to(n - 1, cy);
		break;
	case 'd':
		move_to(cx, n - 1);
		break;
	case 'H':
	case 'f':
		move_to(arg(1, 1) - 1, n - 1);
		break;
	case 'J':
		n = arg(0, 0);
		if (n == 0) {
			clear_cells(cx, cy, cols);
			for (y = cy + 1; y < rows; y++)
				clear_cells(0, y, cols);
		} else if (n == 1) {
			for (y = 0; y < cy; y++)
				clear_cells(0, y, cols);
			clear_cells(0, cy, cx + 1);
		} else {
			for (y = 0; y < rows; y++)
				clear_cells(0, y, cols);
		}
		break;
	case 'K':
		n = arg(0, 0);
		if (n == 0)
			clear_cells(cx, cy, cols);
		else if (n == 1)
			clear_cells(0, cy, cx + 1);
		else
			clear_cells(0, cy, cols);
		break;
	case 'L':
		if (cy >= top && cy <= bottom)
			while (n-- > 0)
				scroll_down(cy, bottom);
		break;
	case 'M':
		if (cy >= top && cy <= bottom) {
			while (n-- > 0) {
				/* Not into the history: nothing left the
				 * top of the screen. */
				memmove(cell(0, cy), cell(0, cy + 1),
					(bottom - cy) * cols * sizeof(Cell));
				clear_cells(0, bottom, cols);
			}
			damage_rows(cy, bottom);
		}
		break;
	case 'P':
		if (n > cols - cx)
			n = cols - cx;
		memmove(cell(cx, cy), cell(cx + n, cy),
			(cols - cx - n) * sizeof(Cell));
		clear_cells(cols - n, cy, cols);
		break;
	case '@':
		if (n > cols - cx)
			n = cols - cx;
		memmove(cell(cx + n, cy), cell(cx, cy),
			(cols - cx - n) * sizeof(Cell));
		clear_cells(cx, cy, cx + n);
		break;
	case 'X':
		clear_cells(cx, cy, cx + n);
		break;
	case 'S':
		while (n-- > 0)
			scroll_up(top, bottom);
		break;
	case 'T':
		while (n-- > 0)
			scroll_down(top, bottom);
		break;
	case 'm':
		set_colors();
		break;
	case 'r':
		top = arg(0, 1) - 1;
		bottom = arg(1, rows) - 1;
		if (top < 0 || bottom >= rows || top >= bottom) {
			top = 0;
			bottom = rows - 1;
		}
		move_to(0, 0);
		break;
	case 's':
		saved_x = cx;
		saved_y = cy;
		break;
	case 'u':
		move_to(saved_x, saved_y);
		break;
	case 'h':
	case 'l':
		if (private_mode && arg(0, 0) == 25) {
			cursor_shown = final == 'h';
			damage_rows(cy, cy);
		}
		break;
	case 'n':
		if (arg(0, 0) == 6) {
			snprintf(reply, sizeof(reply), "\033[%d;%dR", cy + 1,
				 cx + 1);
			answer(reply);
		} else if (arg(0, 0) == 5) {
			answer("\033[0n");
		}
		break;
	case 'c':
		answer("\033[?6c");	/* a VT102 */
		break;
	}
}

static void feed(const unsigned char *data, int n)
{
	int i;

	for (i = 0; i < n; i++) {
		unsigned char c = data[i];

		if (state == 3) {
			/* A title or the like: skipped to its end. */
			if (c == 7 || c == 0x9C)
				state = 0;
			else if (c == 0x1B)
				state = 1;
			continue;
		}
		if (c == 0x1B) {
			state = 1;
			utf8_left = 0;
			continue;
		}
		if (c < 0x20 || c == 0x7F) {
			/* These work even in the middle of a sequence. */
			switch (c) {
			case '\r':
				move_to(0, cy);
				break;
			case '\n':
			case 0x0B:
			case 0x0C:
				line_feed();
				break;
			case '\b':
				move_to(cx - 1, cy);
				break;
			case '\t':
				move_to((cx + 8) & ~7, cy);
				break;
			case 7:
				s8_beep();
				break;
			}
			continue;
		}
		switch (state) {
		case 1:
			state = 0;
			switch (c) {
			case '[':
				state = 2;
				nargs = 0;
				private_mode = 0;
				memset(args, 0, sizeof(args));
				break;
			case ']':
				state = 3;
				break;
			case '7':
				saved_x = cx;
				saved_y = cy;
				break;
			case '8':
				move_to(saved_x, saved_y);
				break;
			case 'D':
				line_feed();
				break;
			case 'E':
				move_to(0, cy);
				line_feed();
				break;
			case 'M':
				if (cy == top)
					scroll_down(top, bottom);
				else
					move_to(cx, cy - 1);
				break;
			case 'c':
				reset_screen();
				break;
			case '(':
			case ')':
				state = 4;	/* a character set: one more */
				break;
			}
			break;
		case 2:
			if (c >= '0' && c <= '9') {
				if (!nargs)
					nargs = 1;
				if (args[nargs - 1] < 10000)
					args[nargs - 1] =
						args[nargs - 1] * 10 + c - '0';
			} else if (c == ';') {
				if (!nargs)
					nargs = 1;
				if (nargs < MAX_ARGS)
					nargs++;
			} else if (c == '?' || c == '>' || c == '=') {
				private_mode = 1;
			} else if (c >= 0x40) {
				state = 0;
				control(c);
			}
			break;
		case 4:
			state = 0;
			break;
		default:
			/* Text, as UTF-8. */
			if (c < 0x80) {
				utf8_left = 0;
				put_char(c);
			} else if (c >= 0xC0) {
				utf8_left = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
				utf8_code = c & (0x3F >> utf8_left);
			} else if (utf8_left) {
				utf8_code = utf8_code << 6 | (c & 0x3F);
				if (!--utf8_left)
					put_char(utf8_code);
			}
			break;
		}
	}
}

static void shell_gone(void)
{
	s8_unwatch(pty);
	s8_quit();
}

static void readable(int fd)
{
	unsigned char buf[2048];
	int n = read(fd, buf, sizeof(buf));

	if (n <= 0) {
		if (n < 0 && (errno == EAGAIN || errno == EINTR))
			return;
		shell_gone();
		return;
	}
	if (back) {
		/* Something new: back to the present. */
		back = 0;
		s8_invalidate_all(win);
	}
	feed(buf, n);
	place_bar();
}

/* ---- drawing ---- */

static void draw_row(S8Surface *s, const Cell *line, int count, int y,
		     int cursor_x)
{
	const S8Theme *t = s8_theme();
	const S8Font *font = s8_font_mono();
	int x;

	for (x = 0; x < count; x++) {
		const Cell *c = &line[x];
		int fg = FG(c) < 8 ? ansi[FG(c)] : t->window_text;
		int bg = BG(c) < 8 ? ansi[BG(c)] : t->window;
		int px = PAD + x * CELL_W;
		char utf8[4];
		int n = 0;

		if ((c->attr & A_INVERSE) != 0) {
			int swap = fg;

			fg = bg;
			bg = swap;
		}
		if (x == cursor_x && win->active) {
			/* The cursor: the cell's colors turned around. */
			int swap = fg;

			fg = bg;
			bg = swap;
		}
		if (bg != t->window)
			s8_fill(s, s8_rect(px, y, CELL_W, CELL_H), bg);
		if (x == cursor_x && !win->active)
			s8_frame(s, s8_rect(px, y, CELL_W, CELL_H), fg);
		if (c->ch <= ' ')
			continue;
		if (c->ch < 0x80) {
			utf8[n++] = c->ch;
		} else if (c->ch < 0x800) {
			utf8[n++] = 0xC0 | c->ch >> 6;
			utf8[n++] = 0x80 | (c->ch & 0x3F);
		} else {
			utf8[n++] = 0xE0 | c->ch >> 12;
			utf8[n++] = 0x80 | (c->ch >> 6 & 0x3F);
			utf8[n++] = 0x80 | (c->ch & 0x3F);
		}
		s8_text_n(s, px, y + font->ascent - 1, font, utf8, n, fg,
			  ((c->attr & A_BOLD) ? S8_BOLD : 0) |
			  ((c->attr & A_UNDERLINE) ? S8_UNDERLINE : 0));
	}
}

static void draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();
	int first = (dirty.y - PAD) / CELL_H;
	int last = (dirty.y + dirty.h - PAD) / CELL_H;
	int row;

	s8_fill(s, dirty, t->window);
	s8_fill(s, s8_rect(w->w - 15, w->h - 15, 15, 15), t->face);
	s8_clip(s, s8_rect_intersect(dirty, s8_rect(0, 0, w->w - 15, w->h)));
	if (first < 0)
		first = 0;
	for (row = first; row <= last && row < rows; row++) {
		/* Row of the window: history first when scrolled back. */
		int line = row - back;
		int y = PAD + row * CELL_H;

		if (line < 0)
			draw_row(s, old_line(kept + line),
				 cols < HIST_COLS ? cols : HIST_COLS, y, -1);
		else
			draw_row(s, cell(0, line), cols, y,
				 line == cy && cursor_shown ? cx : -1);
	}
	s8_clip(s, dirty);
}

/* ---- the size of things ---- */

static void resize(void)
{
	struct winsize ws = { 0 };
	int new_cols = (win->w - 15 - 2 * PAD) / CELL_W;
	int new_rows = (win->h - 2 * PAD) / CELL_H;
	Cell *grid;
	int y, keep;

	if (new_cols < 20)
		new_cols = 20;
	if (new_cols > MAX_COLS)
		new_cols = MAX_COLS;
	if (new_rows < 4)
		new_rows = 4;
	if (new_rows > MAX_ROWS)
		new_rows = MAX_ROWS;
	if (new_cols != cols || new_rows != rows || !screen) {
		grid = calloc(new_cols * new_rows, sizeof(Cell));
		if (!grid)
			return;
		/* What was on the screen stays, from the top left. */
		keep = new_cols < cols ? new_cols : cols;
		for (y = 0; screen && y < rows && y < new_rows; y++)
			memcpy(grid + y * new_cols, cell(0, y),
			       keep * sizeof(Cell));
		free(screen);
		screen = grid;
		cols = new_cols;
		rows = new_rows;
		top = 0;
		bottom = rows - 1;
		if (cx >= cols)
			cx = cols - 1;
		if (cy >= rows)
			cy = rows - 1;
		ws.ws_col = cols;
		ws.ws_row = rows;
		if (pty >= 0)
			ioctl(pty, TIOCSWINSZ, &ws);
	}
	back = 0;
	place_bar();
	s8_invalidate_all(win);
}

static void scrolled(S8Control *c, int part)
{
	long value = c->value;

	switch (part) {
	case S8_SB_UP:
		value--;
		break;
	case S8_SB_DOWN:
		value++;
		break;
	case S8_SB_PAGE_UP:
		value -= rows - 1;
		break;
	case S8_SB_PAGE_DOWN:
		value += rows - 1;
		break;
	}
	s8_control_value(c, value);
	back = kept - c->value;
	s8_invalidate_all(win);
}

/* ---- typing ---- */

static void send(const char *bytes, int n)
{
	if (back) {
		back = 0;
		place_bar();
		s8_invalidate_all(win);
	}
	while (n > 0) {
		int wrote = write(pty, bytes, n);

		if (wrote <= 0)
			return;
		bytes += wrote;
		n -= wrote;
	}
}

static int key(const S8Event *ev)
{
	static const struct {
		int key;
		const char *bytes;
	} special[] = {
		{ S8_KEY_RETURN, "\r" }, { S8_KEY_ENTER, "\r" },
		{ S8_KEY_TAB, "\t" }, { S8_KEY_ESCAPE, "\033" },
		{ S8_KEY_BACKSPACE, "\177" }, { S8_KEY_DELETE, "\033[3~" },
		{ S8_KEY_UP, "\033[A" }, { S8_KEY_DOWN, "\033[B" },
		{ S8_KEY_RIGHT, "\033[C" }, { S8_KEY_LEFT, "\033[D" },
		{ S8_KEY_HOME, "\033[H" }, { S8_KEY_END, "\033[F" },
		{ S8_KEY_PAGE_UP, "\033[5~" }, { S8_KEY_PAGE_DOWN, "\033[6~" },
	};
	char utf8[4];
	unsigned i, ch = ev->ch;
	int n = 0;

	if (ev->mods & S8_MOD_CMD)
		return 0;
	for (i = 0; i < sizeof(special) / sizeof(special[0]); i++) {
		if (special[i].key == ev->key) {
			send(special[i].bytes, strlen(special[i].bytes));
			return 1;
		}
	}
	if (!ch)
		return 0;
	if (ev->mods & S8_MOD_CTRL) {
		/* Control-C is 3, and so on down the alphabet. */
		if (ch >= '@' && ch < 0x80)
			ch &= 0x1F;
		else if (ch == ' ')
			ch = 0;
	}
	if (ch < 0x80) {
		utf8[n++] = ch;
	} else if (ch < 0x800) {
		utf8[n++] = 0xC0 | ch >> 6;
		utf8[n++] = 0x80 | (ch & 0x3F);
	} else {
		utf8[n++] = 0xE0 | ch >> 12;
		utf8[n++] = 0x80 | (ch >> 6 & 0x3F);
		utf8[n++] = 0x80 | (ch & 0x3F);
	}
	send(utf8, n);
	return 1;
}

static int window_event(S8Window *w, S8Event *ev)
{
	switch (ev->type) {
	case S8_EV_KEY:
		return key(ev);
	case S8_EV_CLOSE:
		s8_quit();
		return 1;
	case S8_EV_SIZED:
		resize();
		return 1;
	case S8_EV_ACTIVE:
	case S8_EV_IDLE:
		damage_rows(cy, cy);
		return 1;
	}
	return 0;
}

static int app_event(S8Event *ev)
{
	char *text;
	int n = 0, i;

	if (ev->type != S8_EV_MENU)
		return 0;
	switch (ev->item) {
	case F_CLOSE:
	case F_QUIT:
		s8_quit();
		break;
	case E_PASTE:
		text = s8_scrap_get(&n);
		/* A line end is the Return key to a shell. */
		for (i = 0; text && i < n; i++)
			if (text[i] == '\n')
				text[i] = '\r';
		if (text)
			send(text, n);
		free(text);
		break;
	case E_CLEAR:
		kept = back = hist_first = 0;
		place_bar();
		s8_invalidate_all(win);
		break;
	}
	return 1;
}

static void start_shell(void)
{
	struct winsize ws = { rows, cols, 0, 0 };
	const char *shell = access("/bin/sh", X_OK) ? "/bin/bash" : "/bin/sh";

	child = forkpty(&pty, 0, 0, &ws);
	if (child == 0) {
		setenv("TERM", "vt102", 1);
		if (chdir(s8_root())) {
			/* Then it starts where we are. */
		}
		execl(shell, shell, "-l", (char *)0);
		_exit(127);
	}
	if (child < 0) {
		pty = -1;
		return;
	}
	fcntl(pty, F_SETFL, fcntl(pty, F_GETFL) | O_NONBLOCK);
	fcntl(pty, F_SETFD, FD_CLOEXEC);
	s8_watch(pty, readable);
}

int main(void)
{
	static const uint8_t rgb[8][3] = {
		{ 0x00, 0x00, 0x00 }, { 0xCC, 0x00, 0x00 },
		{ 0x00, 0x99, 0x00 }, { 0x99, 0x66, 0x00 },
		{ 0x00, 0x00, 0xCC }, { 0x99, 0x00, 0x99 },
		{ 0x00, 0x99, 0x99 }, { 0xBB, 0xBB, 0xBB },
	};
	int small, i;

	if (s8_init("Terminal", "terminal", S8_APP_RAW_CTRL)) {
		fprintf(stderr, "Terminal: the window server is not running\n");
		return 1;
	}
	for (i = 0; i < 8; i++)
		ansi[i] = s8_rgb(rgb[i][0], rgb[i][1], rgb[i][2]);
	history = calloc(HISTORY * HIST_COLS, sizeof(Cell));
	if (!history)
		return 1;
	s8_on_event(app_event);
	s8_menus(menus, 2);
	/* Eighty columns by twenty-four lines where the screen allows. */
	small = s8_screen_h() < 400;
	win = s8_window_new(S8_WIN_DOCUMENT,
			    S8_WF_CLOSE | S8_WF_ZOOM | S8_WF_COLLAPSE |
			    S8_WF_GROW,
			    small ? 6 : 40, S8_MENUBAR_H + S8_TITLE_H +
			    (small ? 6 : 30),
			    80 * CELL_W + 2 * PAD + 15,
			    24 * CELL_H + 2 * PAD, "Terminal");
	if (!win)
		return 1;
	win->draw = draw;
	win->event = window_event;
	bar = s8_scrollbar(win, s8_rect(0, 0, 16, 16), 1, scrolled);
	s8_window_limits(win, 20 * CELL_W + 2 * PAD + 15,
			 4 * CELL_H + 2 * PAD, MAX_COLS * CELL_W + 2 * PAD + 15,
			 MAX_ROWS * CELL_H + 2 * PAD);
	resize();
	reset_screen();
	start_shell();
	if (pty < 0) {
		s8_alert("alert_stop", "A shell could not be started: the "
			 "system has no terminals to spare.", "Quit", 0, 0);
		return 1;
	}
	s8_window_show(win, 1);
	s8_run();
	if (child > 0) {
		kill(child, SIGHUP);
		waitpid(child, 0, WNOHANG);
	}
	return 0;
}
