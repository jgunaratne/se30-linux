/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Mac Info 68k: a genuine Motorola 68000 Classic Mac OS diagnostic app.
 *
 * Queries Gestalt ('sysv', 'proc', 'ram ', 'qdrw'), FreeMem, TickCount, and
 * STR# resources through real 68000 Line-A traps, renders a QuickDraw bar
 * chart and Control Manager buttons, and copies its report to the shared
 * System 8 clipboard via ZeroScrap / PutScrap.
 */
#include "mac68k_traps.h"

enum { M_FILE = 129 };

static QDGlobals qd;
static WindowPtr win;
static ControlHandle btn_copy;
static ControlHandle btn_beep;

static void pstr_cat_c(unsigned char *p, const char *s)
{
	while (*s && p[0] < 248)
		p[++p[0]] = (unsigned char)*s++;
}

static void pstr_cat_p(unsigned char *dst, const unsigned char *src)
{
	int i;

	for (i = 1; i <= src[0] && dst[0] < 248; i++)
		dst[++dst[0]] = src[i];
}

static void format_hex4(uint16_t v, unsigned char *out)
{
	static const char hex[] = "0123456789abcdef";

	out[0] = 6;
	out[1] = '0';
	out[2] = 'x';
	out[3] = (unsigned char)hex[(v >> 12) & 15];
	out[4] = (unsigned char)hex[(v >> 8) & 15];
	out[5] = (unsigned char)hex[(v >> 4) & 15];
	out[6] = (unsigned char)hex[v & 15];
}

static void format_ver(int32_t ver, unsigned char *out)
{
	Str255 n;
	int32_t maj = (ver >> 8) & 0xFF;
	int32_t min = (ver >> 4) & 0x0F;
	int32_t pat = ver & 0x0F;

	out[0] = 0;
	pstr_cat_c(out, maj >= 8 ? "Mac OS " : "System ");
	NumToString(maj, n);
	pstr_cat_p(out, n);
	pstr_cat_c(out, ".");
	NumToString(min, n);
	pstr_cat_p(out, n);
	if (pat) {
		pstr_cat_c(out, ".");
		NumToString(pat, n);
		pstr_cat_p(out, n);
	}
}

static void get_str_item(int16_t idx, unsigned char *out)
{
	Handle h = GetResource(FOURCC('S', 'T', 'R', '#'), 128);
	const uint8_t *p;
	uint16_t cnt, i;

	out[0] = 0;
	if (!h || !*h)
		return;
	p = (const uint8_t *)*h;
	cnt = (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
	p += 2;
	for (i = 1; i <= cnt; i++) {
		uint8_t len = *p++;

		if (i == idx) {
			out[0] = len;
			for (int j = 0; j < len; j++)
				out[1 + j] = p[j];
			break;
		}
		p += len;
	}
	ReleaseResource(h);
}

static void copy_report(void)
{
	int32_t ver = 0, ram = 0;
	Str255 line, hex, num;

	Gestalt(FOURCC('s', 'y', 's', 'v'), &ver);
	Gestalt(FOURCC('r', 'a', 'm', ' '), &ram);
	line[0] = 0;
	pstr_cat_c(line, "MacInfo68k sysv=");
	format_hex4((uint16_t)ver, hex);
	pstr_cat_p(line, hex);
	pstr_cat_c(line, " ram=");
	NumToString(ram >> 10, num);
	pstr_cat_p(line, num);
	pstr_cat_c(line, "K free=");
	NumToString(FreeMem() >> 10, num);
	pstr_cat_p(line, num);
	pstr_cat_c(line, "K");

	ZeroScrap();
	PutScrap(line[0], FOURCC('T', 'E', 'X', 'T'), line + 1);
}

static void draw_window(void)
{
	Rect r;
	Str255 s, val, num;
	int32_t ver = 0, proc = 0, ram = 0, free_b, used_w;

	Gestalt(FOURCC('s', 'y', 's', 'v'), &ver);
	Gestalt(FOURCC('p', 'r', 'o', 'c'), &proc);
	Gestalt(FOURCC('r', 'a', 'm', ' '), &ram);
	free_b = FreeMem();

	SetPort(win);
	SetRect(&r, 0, 0, 300, 196);
	EraseRect(&r);

	SetRect(&r, 0, 0, 300, 26);
	FillRect(&r, &qd.ltGray);
	SetRect(&r, 8, 4, 218, 22);
	EraseRect(&r);
	ForeColor(blackColor);
	MoveTo(0, 26);
	LineTo(300, 26);

	get_str_item(1, s);
	TextFont(systemFont);
	TextSize(12);
	TextFace(bold);
	MoveTo(12, 18);
	DrawString(s);

	TextFont(geneva);
	TextSize(9);

	/* Row 1: System Version */
	TextFace(bold);
	get_str_item(2, s);
	MoveTo(14, 46);
	DrawString(s);
	TextFace(normal);
	format_ver(ver, val);
	MoveTo(116, 46);
	DrawString(val);

	/* Row 2: Processor */
	TextFace(bold);
	get_str_item(3, s);
	MoveTo(14, 64);
	DrawString(s);
	TextFace(normal);
	val[0] = 0;
	pstr_cat_c(val, proc == 4 ? "Motorola 68030 (Classic 68k)" : "Motorola 68000");
	MoveTo(116, 64);
	DrawString(val);

	/* Row 3: Guest RAM */
	TextFace(bold);
	get_str_item(4, s);
	MoveTo(14, 82);
	DrawString(s);
	TextFace(normal);
	val[0] = 0;
	NumToString(ram >> 10, num);
	pstr_cat_p(val, num);
	pstr_cat_c(val, " KB");
	MoveTo(116, 82);
	DrawString(val);

	/* Row 4: Free Heap */
	TextFace(bold);
	get_str_item(5, s);
	MoveTo(14, 100);
	DrawString(s);
	TextFace(normal);
	val[0] = 0;
	NumToString(free_b >> 10, num);
	pstr_cat_p(val, num);
	pstr_cat_c(val, " KB");
	MoveTo(116, 100);
	DrawString(val);

	/* QuickDraw memory bar (16-bit DIVU.W on 68000) */
	SetRect(&r, 14, 114, 286, 130);
	FillRect(&r, &qd.ltGray);
	{
		uint16_t ram_kb = (uint16_t)(ram >> 10);
		uint16_t used_kb = (uint16_t)((ram - free_b) >> 10);
		uint32_t scaled = (uint32_t)used_kb * 270u;

		used_w = 0;
		if (ram_kb) {
			__asm__("divu.w %1, %0" : "+d"(scaled) : "d"(ram_kb));
			used_w = (int32_t)(uint16_t)scaled;
		}
	}
	if (used_w < 8) used_w = 8;
	if (used_w > 270) used_w = 270;
	SetRect(&r, 15, 115, (int16_t)(15 + used_w), 129);
	ForeColor(blueColor);
	PaintRect(&r);
	ForeColor(blackColor);
	SetRect(&r, 14, 114, 286, 130);
	FrameRect(&r);

	DrawControls(win);
}

static int handle_menu(uint32_t choice)
{
	int16_t mid = (int16_t)(choice >> 16);
	int16_t item = (int16_t)(choice & 0xFFFFu);
	Rect r;

	HiliteMenu(0);
	if (mid == M_FILE) {
		if (item == 1) {
			copy_report();
		} else if (item == 2) {
			SetRect(&r, 0, 0, 300, 196);
			SetPort(win);
			InvalRect(&r);
		} else if (item == 4) {
			return 1;
		}
	}
	return 0;
}

__attribute__((section(".text.start")))
void _start(void)
{
	EventRecord ev;
	Handle mbar;
	Rect br;
	static const unsigned char copy_lbl[] = "\x11" "Copy to Clipboard";
	static const unsigned char beep_lbl[] = "\x04" "Beep";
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
		DrawMenuBar();
	}
	win = GetNewWindow(128, nil, (WindowPtr)-1);
	if (!win)
		ExitToShell();
	SetPort(win);

	SetRect(&br, 14, 154, 162, 176);
	btn_copy = NewControl(win, &br, copy_lbl, true, 0, 0, 1, pushButProc, 1);
	SetRect(&br, 178, 154, 286, 176);
	btn_beep = NewControl(win, &br, beep_lbl, true, 0, 0, 1, pushButProc, 2);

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
				ControlHandle ch = nil;

				SelectWindow(win);
				SetPort(win);
				GlobalToLocal(&pt);
				if (FindControl(pt, win, &ch) &&
				    TrackControl(ch, pt, nil)) {
					if (ch == btn_copy)
						copy_report();
					else if (ch == btn_beep)
						SysBeep(10);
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
