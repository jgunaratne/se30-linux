/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Freestanding Motorola 68000 Classic Mac OS Line-A Trap bindings.
 *
 * Uses register-only input constraints ("r"/"d"/"a") — or a single struct
 * pointer in an address register for wide traps — so pushing arguments onto
 * %sp inside inline asm never shifts GCC's %sp-relative addressing.
 */
#ifndef MAC68K_TRAPS_H
#define MAC68K_TRAPS_H

#include <stdint.h>

typedef uint8_t Boolean;
typedef int16_t OSErr;
typedef uint32_t OSType;
typedef uint32_t ResType;
typedef void *Ptr;
typedef Ptr *Handle;
typedef void *GrafPtr;
typedef void *WindowPtr;
typedef void *MenuHandle;
typedef void *ControlHandle;
typedef void *RgnHandle;
typedef unsigned char Str255[256];

#define nil ((void *)0)
#define true 1
#define false 0

typedef struct { int16_t v, h; } Point;
typedef struct { int16_t top, left, bottom, right; } Rect;
typedef struct { uint8_t pat[8]; } Pattern;

typedef struct __attribute__((packed)) {
	uint16_t what;
	uint32_t message;
	uint32_t when;
	Point where;
	uint16_t modifiers;
} EventRecord;

typedef struct __attribute__((packed)) {
	uint8_t privates[76];
	int32_t randSeed;
	uint8_t screenBits[14];
	uint8_t arrow[68];
	Pattern dkGray;
	Pattern ltGray;
	Pattern gray;
	Pattern black;
	Pattern white;
	GrafPtr thePort;
} QDGlobals;

typedef struct __attribute__((packed)) {
	int16_t year, month, day, hour, minute, second, dayOfWeek;
} DateTimeRec;

enum {
	nullEvent = 0, mouseDown = 1, mouseUp = 2, keyDown = 3,
	autoKey = 5, updateEvt = 6, activateEvt = 8, everyEvent = 0xFFFF,
};
enum { cmdKey = 0x0100, shiftKey = 0x0200 };
enum {
	inDesk = 0, inMenuBar = 1, inSysWindow = 2, inContent = 3,
	inDrag = 4, inGrow = 5, inGoAway = 6,
};
enum {
	blackColor = 33, whiteColor = 30, redColor = 205, greenColor = 341,
	blueColor = 409, cyanColor = 273, magentaColor = 137, yellowColor = 69,
};
enum { normal = 0, bold = 1, italic = 2, underline = 4 };
enum { systemFont = 0, geneva = 3, monaco = 4 };
enum { pushButProc = 0, checkBoxProc = 1, radioButProc = 2 };

#define FOURCC(a, b, c, d) \
	(((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
	 ((uint32_t)(c) << 8) | (uint32_t)(d))

/* ---- Core 0-arg / simple traps ---- */

static inline void InitGraf(void *globalPtr)
{
	__asm__ volatile(
		"move.l %0, -(%%sp)\n\t"
		".short 0xA86E"
		: : "r"(globalPtr) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void InitFonts(void)
{
	__asm__ volatile(".short 0xA8FE" : : : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void InitWindows(void)
{
	__asm__ volatile(".short 0xA912" : : : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void InitMenus(void)
{
	__asm__ volatile(".short 0xA930" : : : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void TEInit(void)
{
	__asm__ volatile(".short 0xA9CC" : : : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void InitDialogs(void *resume)
{
	__asm__ volatile(
		"move.l %0, -(%%sp)\n\t"
		".short 0xA97B"
		: : "r"(resume) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void InitCursor(void)
{
	__asm__ volatile(".short 0xA850" : : : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void ExitToShell(void)
{
	__asm__ volatile(".short 0xA9F4" : : : "memory");
	for (;;) {}
}

/* ---- QuickDraw ---- */

static inline void SetPort(GrafPtr p)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA873"
			 : : "r"(p) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void PenNormal(void)
{
	__asm__ volatile(".short 0xA89E" : : : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void PenSize(int16_t w, int16_t h)
{
	__asm__ volatile(
		"move.w %0, -(%%sp)\n\t"
		"move.w %1, -(%%sp)\n\t"
		".short 0xA89B"
		: : "d"(w), "d"(h) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void PenPat(const Pattern *p)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA89D"
			 : : "r"(p) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void MoveTo(int16_t h, int16_t v)
{
	__asm__ volatile(
		"move.w %0, -(%%sp)\n\t"
		"move.w %1, -(%%sp)\n\t"
		".short 0xA893"
		: : "d"(h), "d"(v) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void LineTo(int16_t h, int16_t v)
{
	__asm__ volatile(
		"move.w %0, -(%%sp)\n\t"
		"move.w %1, -(%%sp)\n\t"
		".short 0xA891"
		: : "d"(h), "d"(v) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void SetRect(Rect *r, int16_t l, int16_t t, int16_t ri, int16_t b)
{
	__asm__ volatile(
		"move.l %0, -(%%sp)\n\t"
		"move.w %1, -(%%sp)\n\t"
		"move.w %2, -(%%sp)\n\t"
		"move.w %3, -(%%sp)\n\t"
		"move.w %4, -(%%sp)\n\t"
		".short 0xA8A7"
		: : "a"(r), "d"(l), "d"(t), "d"(ri), "d"(b)
		: "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void InsetRect(Rect *r, int16_t dh, int16_t dv)
{
	__asm__ volatile(
		"move.l %0, -(%%sp)\n\t"
		"move.w %1, -(%%sp)\n\t"
		"move.w %2, -(%%sp)\n\t"
		".short 0xA8A9"
		: : "a"(r), "d"(dh), "d"(dv)
		: "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void FrameRect(const Rect *r)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA8A1"
			 : : "r"(r) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void PaintRect(const Rect *r)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA8A2"
			 : : "r"(r) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void EraseRect(const Rect *r)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA8A3"
			 : : "r"(r) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void FillRect(const Rect *r, const Pattern *p)
{
	__asm__ volatile(
		"move.l %0, -(%%sp)\n\t"
		"move.l %1, -(%%sp)\n\t"
		".short 0xA8A5"
		: : "r"(r), "r"(p) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void FrameRoundRect(const Rect *r, int16_t ow, int16_t oh)
{
	__asm__ volatile(
		"move.l %0, -(%%sp)\n\t"
		"move.w %1, -(%%sp)\n\t"
		"move.w %2, -(%%sp)\n\t"
		".short 0xA8B0"
		: : "a"(r), "d"(ow), "d"(oh)
		: "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void FrameOval(const Rect *r)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA8B7"
			 : : "r"(r) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void PaintOval(const Rect *r)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA8B8"
			 : : "r"(r) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void TextFont(int16_t f)
{
	__asm__ volatile("move.w %0, -(%%sp)\n\t.short 0xA887"
			 : : "d"(f) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void TextFace(int16_t f)
{
	__asm__ volatile("move.w %0, -(%%sp)\n\t.short 0xA888"
			 : : "d"(f) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void TextSize(int16_t s)
{
	__asm__ volatile("move.w %0, -(%%sp)\n\t.short 0xA88A"
			 : : "d"(s) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void DrawString(const unsigned char *pstr)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA884"
			 : : "r"(pstr) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void DrawText(const void *buf, int16_t first, int16_t cnt)
{
	__asm__ volatile(
		"move.l %0, -(%%sp)\n\t"
		"move.w %1, -(%%sp)\n\t"
		"move.w %2, -(%%sp)\n\t"
		".short 0xA885"
		: : "a"(buf), "d"(first), "d"(cnt)
		: "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void ForeColor(int32_t c)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA862"
			 : : "d"(c) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void BackColor(int32_t c)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA863"
			 : : "d"(c) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void GlobalToLocal(Point *pt)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA871"
			 : : "r"(pt) : "d0", "d1", "d2", "a0", "a1", "memory");
}

/* ---- Windows ---- */

static inline WindowPtr GetNewWindow(int16_t id, void *storage, WindowPtr behind)
{
	WindowPtr res;

	__asm__ volatile(
		"clr.l -(%%sp)\n\t"
		"move.w %1, -(%%sp)\n\t"
		"move.l %2, -(%%sp)\n\t"
		"move.l %3, -(%%sp)\n\t"
		".short 0xA9BD\n\t"
		"move.l (%%sp)+, %0"
		: "=r"(res) : "d"(id), "r"(storage), "r"(behind)
		: "d0", "d1", "d2", "a0", "a1", "memory");
	return res;
}

static inline void DisposeWindow(WindowPtr w)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA914"
			 : : "r"(w) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void SelectWindow(WindowPtr w)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA91F"
			 : : "r"(w) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void BeginUpdate(WindowPtr w)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA922"
			 : : "r"(w) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void EndUpdate(WindowPtr w)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA923"
			 : : "r"(w) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void InvalRect(const Rect *r)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA928"
			 : : "r"(r) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline int16_t FindWindow(Point pt, WindowPtr *which)
{
	uint32_t p32 = ((uint32_t)(uint16_t)pt.v << 16) | (uint16_t)pt.h;
	int16_t res;

	__asm__ volatile(
		"clr.w -(%%sp)\n\t"
		"move.l %1, -(%%sp)\n\t"
		"move.l %2, -(%%sp)\n\t"
		".short 0xA92C\n\t"
		"move.w (%%sp)+, %0"
		: "=d"(res) : "d"(p32), "a"(which)
		: "d1", "d2", "a0", "a1", "memory");
	return res;
}

static inline Boolean TrackGoAway(WindowPtr w, Point pt)
{
	uint32_t p32 = ((uint32_t)(uint16_t)pt.v << 16) | (uint16_t)pt.h;
	uint8_t res;

	__asm__ volatile(
		"clr.w -(%%sp)\n\t"
		"move.l %1, -(%%sp)\n\t"
		"move.l %2, -(%%sp)\n\t"
		".short 0xA91E\n\t"
		"move.b (%%sp)+, %0"
		: "=d"(res) : "a"(w), "d"(p32)
		: "d1", "d2", "a0", "a1", "memory");
	return res != 0;
}

/* ---- Events ---- */

static inline Boolean WaitNextEvent(uint16_t mask, EventRecord *ev,
				    uint32_t sleep, RgnHandle rgn)
{
	uint8_t res;

	__asm__ volatile(
		"clr.w -(%%sp)\n\t"
		"move.w %1, -(%%sp)\n\t"
		"move.l %2, -(%%sp)\n\t"
		"move.l %3, -(%%sp)\n\t"
		"move.l %4, -(%%sp)\n\t"
		".short 0xA860\n\t"
		"move.b (%%sp)+, %0"
		: "=d"(res) : "d"(mask), "a"(ev), "d"(sleep), "a"(rgn)
		: "d1", "d2", "a0", "a1", "memory");
	return res != 0;
}

static inline void GetMouse(Point *pt)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA972"
			 : : "r"(pt) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline Boolean StillDown(void)
{
	uint8_t res;

	__asm__ volatile(
		"clr.w -(%%sp)\n\t"
		".short 0xA973\n\t"
		"move.b (%%sp)+, %0"
		: "=d"(res) : : "d1", "d2", "a0", "a1", "memory");
	return res != 0;
}

static inline uint32_t TickCount(void)
{
	uint32_t res;

	__asm__ volatile(
		"clr.l -(%%sp)\n\t"
		".short 0xA975\n\t"
		"move.l (%%sp)+, %0"
		: "=d"(res) : : "d1", "d2", "a0", "a1", "memory");
	return res;
}

static inline void SysBeep(int16_t dur)
{
	__asm__ volatile("move.w %0, -(%%sp)\n\t.short 0xA9C8"
			 : : "d"(dur) : "d0", "d1", "d2", "a0", "a1", "memory");
}

/* ---- Menus ---- */

static inline Handle GetNewMBar(int16_t id)
{
	Handle res;

	__asm__ volatile(
		"clr.l -(%%sp)\n\t"
		"move.w %1, -(%%sp)\n\t"
		".short 0xA9C0\n\t"
		"move.l (%%sp)+, %0"
		: "=r"(res) : "d"(id) : "d0", "d1", "d2", "a0", "a1", "memory");
	return res;
}

static inline void SetMenuBar(Handle h)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA93C"
			 : : "r"(h) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline void DrawMenuBar(void)
{
	__asm__ volatile(".short 0xA937" : : : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline uint32_t MenuSelect(Point pt)
{
	uint32_t p32 = ((uint32_t)(uint16_t)pt.v << 16) | (uint16_t)pt.h;
	uint32_t res;

	__asm__ volatile(
		"clr.l -(%%sp)\n\t"
		"move.l %1, -(%%sp)\n\t"
		".short 0xA93D\n\t"
		"move.l (%%sp)+, %0"
		: "=d"(res) : "d"(p32) : "d1", "d2", "a0", "a1", "memory");
	return res;
}

static inline uint32_t MenuKey(int16_t ch)
{
	uint32_t res;

	__asm__ volatile(
		"clr.l -(%%sp)\n\t"
		"move.w %1, -(%%sp)\n\t"
		".short 0xA93E\n\t"
		"move.l (%%sp)+, %0"
		: "=d"(res) : "d"(ch) : "d1", "d2", "a0", "a1", "memory");
	return res;
}

static inline void HiliteMenu(int16_t id)
{
	__asm__ volatile("move.w %0, -(%%sp)\n\t.short 0xA938"
			 : : "d"(id) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline MenuHandle GetMenuHandle(int16_t id)
{
	MenuHandle res;

	__asm__ volatile(
		"clr.l -(%%sp)\n\t"
		"move.w %1, -(%%sp)\n\t"
		".short 0xA949\n\t"
		"move.l (%%sp)+, %0"
		: "=r"(res) : "d"(id) : "d0", "d1", "d2", "a0", "a1", "memory");
	return res;
}

static inline void CheckItem(MenuHandle mh, int16_t item, Boolean chk)
{
	uint16_t c16 = chk ? 0x0100u : 0u;

	__asm__ volatile(
		"move.l %0, -(%%sp)\n\t"
		"move.w %1, -(%%sp)\n\t"
		"move.w %2, -(%%sp)\n\t"
		".short 0xA945"
		: : "a"(mh), "d"(item), "d"(c16)
		: "d0", "d1", "d2", "a0", "a1", "memory");
}

/* ---- Controls ---- */

static inline ControlHandle NewControl(WindowPtr w, const Rect *r,
				       const unsigned char *title,
				       Boolean vis, int16_t val, int16_t min,
				       int16_t max, int16_t proc, int32_t ref)
{
	struct __attribute__((packed)) {
		WindowPtr w;
		const Rect *r;
		const unsigned char *title;
		uint16_t vis;
		int16_t val, min, max, proc;
		int32_t ref;
	} args = { w, r, title, vis ? 0x0100u : 0u, val, min, max, proc, ref };
	ControlHandle res;

	__asm__ volatile(
		"clr.l -(%%sp)\n\t"
		"move.l 0(%1), -(%%sp)\n\t"
		"move.l 4(%1), -(%%sp)\n\t"
		"move.l 8(%1), -(%%sp)\n\t"
		"move.w 12(%1), -(%%sp)\n\t"
		"move.w 14(%1), -(%%sp)\n\t"
		"move.w 16(%1), -(%%sp)\n\t"
		"move.w 18(%1), -(%%sp)\n\t"
		"move.w 20(%1), -(%%sp)\n\t"
		"move.l 22(%1), -(%%sp)\n\t"
		".short 0xA954\n\t"
		"move.l (%%sp)+, %0"
		: "=r"(res) : "a"(&args)
		: "d0", "d1", "d2", "a0", "a1", "memory");
	return res;
}

static inline void DrawControls(WindowPtr w)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA969"
			 : : "r"(w) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline int16_t FindControl(Point pt, WindowPtr w, ControlHandle *out)
{
	uint32_t p32 = ((uint32_t)(uint16_t)pt.v << 16) | (uint16_t)pt.h;
	int16_t res;

	__asm__ volatile(
		"clr.w -(%%sp)\n\t"
		"move.l %1, -(%%sp)\n\t"
		"move.l %2, -(%%sp)\n\t"
		"move.l %3, -(%%sp)\n\t"
		".short 0xA96C\n\t"
		"move.w (%%sp)+, %0"
		: "=d"(res) : "d"(p32), "a"(w), "a"(out)
		: "d1", "d2", "a0", "a1", "memory");
	return res;
}

static inline int16_t TrackControl(ControlHandle c, Point pt, void *action)
{
	uint32_t p32 = ((uint32_t)(uint16_t)pt.v << 16) | (uint16_t)pt.h;
	int16_t res;

	__asm__ volatile(
		"clr.w -(%%sp)\n\t"
		"move.l %1, -(%%sp)\n\t"
		"move.l %2, -(%%sp)\n\t"
		"move.l %3, -(%%sp)\n\t"
		".short 0xA968\n\t"
		"move.w (%%sp)+, %0"
		: "=d"(res) : "a"(c), "d"(p32), "a"(action)
		: "d1", "d2", "a0", "a1", "memory");
	return res;
}

/* ---- Dialogs, Scrap, OS & Resources ---- */

static inline void ParamText(const unsigned char *p0, const unsigned char *p1,
			     const unsigned char *p2, const unsigned char *p3)
{
	struct {
		const unsigned char *p0, *p1, *p2, *p3;
	} args = { p0, p1, p2, p3 };

	__asm__ volatile(
		"move.l 0(%0), -(%%sp)\n\t"
		"move.l 4(%0), -(%%sp)\n\t"
		"move.l 8(%0), -(%%sp)\n\t"
		"move.l 12(%0), -(%%sp)\n\t"
		".short 0xA98B"
		: : "a"(&args)
		: "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline int16_t NoteAlert(int16_t id, void *filter)
{
	int16_t res;

	__asm__ volatile(
		"clr.w -(%%sp)\n\t"
		"move.w %1, -(%%sp)\n\t"
		"move.l %2, -(%%sp)\n\t"
		".short 0xA987\n\t"
		"move.w (%%sp)+, %0"
		: "=d"(res) : "d"(id), "a"(filter)
		: "d1", "d2", "a0", "a1", "memory");
	return res;
}

static inline int32_t ZeroScrap(void)
{
	int32_t res;

	__asm__ volatile(
		"clr.l -(%%sp)\n\t"
		".short 0xA9FC\n\t"
		"move.l (%%sp)+, %0"
		: "=d"(res) : : "d1", "d2", "a0", "a1", "memory");
	return res;
}

static inline int32_t PutScrap(int32_t len, ResType type, const void *src)
{
	int32_t res;

	__asm__ volatile(
		"clr.l -(%%sp)\n\t"
		"move.l %1, -(%%sp)\n\t"
		"move.l %2, -(%%sp)\n\t"
		"move.l %3, -(%%sp)\n\t"
		".short 0xA9FE\n\t"
		"move.l (%%sp)+, %0"
		: "=d"(res) : "d"(len), "d"(type), "a"(src)
		: "d1", "d2", "a0", "a1", "memory");
	return res;
}

static inline Handle GetResource(ResType type, int16_t id)
{
	Handle res;

	__asm__ volatile(
		"clr.l -(%%sp)\n\t"
		"move.l %1, -(%%sp)\n\t"
		"move.w %2, -(%%sp)\n\t"
		".short 0xA9A0\n\t"
		"move.l (%%sp)+, %0"
		: "=r"(res) : "d"(type), "d"(id)
		: "d0", "d1", "d2", "a0", "a1", "memory");
	return res;
}

static inline void ReleaseResource(Handle h)
{
	__asm__ volatile("move.l %0, -(%%sp)\n\t.short 0xA9A3"
			 : : "r"(h) : "d0", "d1", "d2", "a0", "a1", "memory");
}

static inline int32_t FreeMem(void)
{
	register int32_t d0 __asm__("d0");

	__asm__ volatile(".short 0xA01C" : "=d"(d0) : : "d1", "a0", "a1", "memory");
	return d0;
}

static inline OSErr Gestalt(OSType sel, int32_t *resp)
{
	register uint32_t d0 __asm__("d0") = sel;
	register uint32_t a0 __asm__("a0");

	__asm__ volatile(".short 0xA1AD"
			 : "+d"(d0), "=a"(a0) : : "d1", "a1", "memory");
	if (resp)
		*resp = (int32_t)a0;
	return (OSErr)d0;
}

static inline void NumToString(int32_t num, unsigned char *pstr)
{
	register int32_t d0 __asm__("d0") = num;
	register unsigned char *a0 __asm__("a0") = pstr;

	__asm__ volatile(
		"clr.w -(%%sp)\n\t"
		".short 0xA9EE"
		: "+d"(d0), "+a"(a0) : : "d1", "a1", "memory");
}

static inline void GetDateTime(uint32_t *secs)
{
	register uint32_t *a0 __asm__("a0") = secs;

	__asm__ volatile(".short 0xA039" : "+a"(a0) : : "d0", "d1", "a1", "memory");
}

static inline void SecondsToDate(uint32_t secs, DateTimeRec *dt)
{
	register uint32_t d0 __asm__("d0") = secs;
	register DateTimeRec *a0 __asm__("a0") = dt;

	__asm__ volatile(".short 0xA9C6"
			 : "+d"(d0), "+a"(a0) : : "d1", "a1", "memory");
}

#endif
