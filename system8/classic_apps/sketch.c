/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Classic Sketch: a genuine Motorola 68000 Classic Mac OS application.
 *
 * Compiled to 68000 CODE 1 machine code inside a MacBinary II APPL file with
 * WIND, MBAR, MENU, ALRT, DITL, and vers resources. Exercises QuickDraw,
 * Window Manager, Menu Manager, Event Manager, Dialog Manager, and Gestalt.
 */
#include "mac68k_traps.h"

#define MAX_SHAPES	48

enum { TOOL_LINE = 1, TOOL_RECT, TOOL_OVAL, TOOL_RRECT };
enum { M_FILE = 129, M_TOOLS = 130, M_COLOR = 131 };

typedef struct {
	int16_t tool;
	int32_t color;
	int16_t x0, y0, x1, y1;
} Shape;

static QDGlobals qd;
static WindowPtr win;
static int16_t cur_tool = TOOL_OVAL;
static int32_t cur_color = blueColor;
static Shape shapes[MAX_SHAPES];
static int16_t nshapes = 0;

static void pstr_cat_c(unsigned char *p, const char *s)
{
	while (*s && p[0] < 250)
		p[++p[0]] = (unsigned char)*s++;
}

static void pstr_cat_p(unsigned char *dst, const unsigned char *src)
{
	int i;

	for (i = 1; i <= src[0] && dst[0] < 250; i++)
		dst[++dst[0]] = src[i];
}

static void draw_shape(const Shape *sh)
{
	Rect r;
	int16_t l = sh->x0 < sh->x1 ? sh->x0 : sh->x1;
	int16_t t = sh->y0 < sh->y1 ? sh->y0 : sh->y1;
	int16_t ri = sh->x0 > sh->x1 ? sh->x0 : sh->x1;
	int16_t b = sh->y0 > sh->y1 ? sh->y0 : sh->y1;

	ForeColor(sh->color);
	PenSize(2, 2);
	SetRect(&r, l, t, ri, b);
	if (sh->tool == TOOL_LINE) {
		MoveTo(sh->x0, sh->y0);
		LineTo(sh->x1, sh->y1);
	} else if (sh->tool == TOOL_RECT) {
		FrameRect(&r);
	} else if (sh->tool == TOOL_OVAL) {
		FrameOval(&r);
	} else {
		FrameRoundRect(&r, 14, 14);
	}
	PenNormal();
}

static void draw_window(void)
{
	Rect r;
	int i;
	static const unsigned char title[] = "\x15" "Classic 68k QuickDraw";
	static const unsigned char hint[] = "\x22" "Click in canvas to add shapes (68k)";

	SetPort(win);
	SetRect(&r, 0, 0, 320, 220);
	EraseRect(&r);

	/* Header bar in classic gray pattern with a clean label box. */
	SetRect(&r, 0, 0, 320, 24);
	FillRect(&r, &qd.ltGray);
	SetRect(&r, 6, 3, 174, 21);
	EraseRect(&r);
	ForeColor(blackColor);
	MoveTo(0, 24);
	LineTo(320, 24);
	TextFont(systemFont);
	TextSize(12);
	TextFace(bold);
	MoveTo(10, 17);
	DrawString(title);

	/* Sample welcome geometric composition. */
	SetRect(&r, 18, 40, 108, 120);
	ForeColor(blueColor);
	PaintOval(&r);
	ForeColor(blackColor);
	FrameOval(&r);

	SetRect(&r, 126, 44, 298, 118);
	FillRect(&r, &qd.ltGray);
	ForeColor(redColor);
	PenSize(2, 2);
	FrameRoundRect(&r, 16, 16);
	PenNormal();

	ForeColor(greenColor);
	MoveTo(140, 102);
	LineTo(284, 58);

	for (i = 0; i < nshapes; i++)
		draw_shape(&shapes[i]);

	ForeColor(blackColor);
	TextFont(geneva);
	TextSize(9);
	TextFace(normal);
	MoveTo(12, 208);
	DrawString(hint);
}

static void sync_menu_checks(void)
{
	MenuHandle mt = GetMenuHandle(M_TOOLS);
	MenuHandle mc = GetMenuHandle(M_COLOR);
	int16_t i;

	for (i = 1; i <= 4; i++)
		CheckItem(mt, i, i == cur_tool);
	CheckItem(mc, 1, cur_color == blackColor);
	CheckItem(mc, 2, cur_color == blueColor);
	CheckItem(mc, 3, cur_color == redColor);
	CheckItem(mc, 4, cur_color == greenColor);
}

static void show_about(void)
{
	int32_t ver = 0;
	Str255 vstr, mstr, num;
	static const unsigned char empty[] = "\x00";
	int32_t maj, min, patch;

	Gestalt(FOURCC('s', 'y', 's', 'v'), &ver);
	maj = (ver >> 8) & 0xFF;
	min = (ver >> 4) & 0x0F;
	patch = ver & 0x0F;
	vstr[0] = 0;
	pstr_cat_c(vstr, "Mac OS ");
	NumToString(maj, num);
	pstr_cat_p(vstr, num);
	pstr_cat_c(vstr, ".");
	NumToString(min, num);
	pstr_cat_p(vstr, num);
	if (patch) {
		pstr_cat_c(vstr, ".");
		NumToString(patch, num);
		pstr_cat_p(vstr, num);
	}
	mstr[0] = 0;
	NumToString(FreeMem() >> 10, num);
	pstr_cat_p(mstr, num);
	pstr_cat_c(mstr, "K");
	ParamText(vstr, mstr, empty, empty);
	NoteAlert(128, nil);
}

static int handle_menu(uint32_t choice)
{
	int16_t mid = (int16_t)(choice >> 16);
	int16_t item = (int16_t)(choice & 0xFFFFu);
	Rect r;

	HiliteMenu(0);
	if (mid == M_FILE) {
		if (item == 1) {
			nshapes = 0;
			SetRect(&r, 0, 0, 320, 220);
			SetPort(win);
			InvalRect(&r);
		} else if (item == 3) {
			show_about();
		} else if (item == 5) {
			return 1;
		}
	} else if (mid == M_TOOLS && item >= 1 && item <= 4) {
		cur_tool = item;
		sync_menu_checks();
	} else if (mid == M_COLOR) {
		if (item == 1) cur_color = blackColor;
		else if (item == 2) cur_color = blueColor;
		else if (item == 3) cur_color = redColor;
		else if (item == 4) cur_color = greenColor;
		sync_menu_checks();
	}
	return 0;
}

__attribute__((section(".text.start")))
void _start(void)
{
	EventRecord ev;
	Handle mbar;
	int done = 0;

	InitGraf(&qd.thePort);
	InitFonts();
	InitWindows();
	InitMenus();
	TEInit();
	InitDialogs(nil);
	InitCursor();

	mbar = GetNewMBar(128);
	if (mbar) {
		SetMenuBar(mbar);
		sync_menu_checks();
		DrawMenuBar();
	}
	win = GetNewWindow(128, nil, (WindowPtr)-1);
	if (!win)
		ExitToShell();
	SetPort(win);

	while (!done) {
		if (!WaitNextEvent(everyEvent, &ev, 20, nil))
			continue;
		if (ev.what == updateEvt) {
			BeginUpdate(win);
			draw_window();
			EndUpdate(win);
		} else if (ev.what == mouseDown) {
			WindowPtr hit = nil;
			int16_t part = FindWindow(ev.where, &hit);

			if (part == inMenuBar) {
				done = handle_menu(MenuSelect(ev.where));
			} else if (part == inGoAway) {
				if (TrackGoAway(hit, ev.where))
					done = 1;
			} else if (part == inContent && hit == win) {
				Point pt = ev.where;
				Shape *sh;

				SelectWindow(win);
				SetPort(win);
				GlobalToLocal(&pt);
				if (pt.v > 26 && nshapes < MAX_SHAPES) {
					sh = &shapes[nshapes++];
					sh->tool = cur_tool;
					sh->color = cur_color;
					sh->x0 = (int16_t)(pt.h - 22);
					sh->y0 = (int16_t)(pt.v - 16);
					sh->x1 = (int16_t)(pt.h + 22);
					sh->y1 = (int16_t)(pt.v + 16);
					draw_shape(sh);
				}
			}
		} else if (ev.what == keyDown) {
			char ch = (char)(ev.message & 0xFFu);

			if (ev.modifiers & cmdKey)
				done = handle_menu(MenuKey(ch));
		}
	}
	DisposeWindow(win);
	ExitToShell();
}
