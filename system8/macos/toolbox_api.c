/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Classic Mac OS Toolbox C API (libmacos.a).
 *
 * Implements the Inside Macintosh C API on top of libs8.a so Classic Mac OS
 * C source programs compile natively for System 8, draw into System 8
 * Platinum windows, share the menu bar and clipboard, and obey the Classic
 * control panel's On/Off setting.
 */
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "macos/MacToolbox.h"
#include "s8/app.h"
#include "s8/macbin.h"

/* ---- Internal structures ---- */

typedef struct MemHeader {
	Size size;
	uint8_t state;
	uint8_t is_handle;
	uint16_t pad;
} MemHeader;

typedef struct MenuItemRec {
	char text[64];
	int shortcut;
	int disabled;
	int mark;
} MenuItemRec;

struct MenuInfo {
	int16_t menuID;
	char title[64];
	int count;
	MenuItemRec items[64];
};

struct ControlRecord {
	ControlHandle next;
	WindowPtr owner;
	Rect rect;
	int16_t value, min, max, procID;
	int16_t hilite;
	Boolean visible;
	int32_t refCon;
	char title[64];
};

struct TERec {
	Rect destRect;
	Rect viewRect;
	GrafPtr inPort;
	Handle hText;
	int32_t length;
	int32_t selStart, selEnd;
	int active;
};

/* ---- Global Toolbox state ---- */

QDGlobals qd;

static char app_name[S8_NAME_MAX] = "Classic App";
static char app_icon[S8_NAME_MAX] = "classic_app";
static int s8_started;
static OSErr last_mem_err;
static OSErr last_res_err;

static WindowPeek win_list;
static WindowPeek front_win;
static MenuHandle mbar[16];
static int mbar_count;

/* Pending synthesized events from System 8 window/menu actions. */
static EventRecord ev_queue[32];
static int ev_head, ev_tail;
static int32_t pending_menu_pick;
static int pending_part;
static WindowPtr pending_part_win;
static Point last_mouse_global;
static int mouse_is_down;

static char param_text[4][128];

/* Open Resource Files (index 1..8). */
static struct {
	int in_use;
	uint8_t *raw;
	S8RsrcMap map;
} res_files[8];
static int cur_res_file;

/* Open File Manager fds (refNum 1..16). */
static int open_fds[16];

static uint32_t mac_ticks(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)ts.tv_sec * 60u +
	       (((uint32_t)ts.tv_nsec / 1000u) * 60u) / 1000000u;
}

static void noop_draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	(void)w;
	(void)s;
	(void)dirty;
}

static void push_event(const EventRecord *ev)
{
	int next = (ev_tail + 1) % 32;

	if (next == ev_head)
		return;
	ev_queue[ev_tail] = *ev;
	ev_tail = next;
}

static void ensure_s8(void)
{
	const char *force = getenv("S8_CLASSIC_FORCE");

	if (s8_started)
		return;
	if (s8_init(app_name, app_icon, S8_APP_CLASSIC)) {
		fprintf(stderr, "%s: window server not running\n", app_name);
		exit(1);
	}
	if (!s8_classic()->enabled && !(force && *force == '1')) {
		s8_alert("alert_caution",
			 "This Classic Mac OS application cannot run because "
			 "Mac OS compatibility is turned off in the Classic "
			 "control panel.", "OK", 0, 0);
		exit(0);
	}
	s8_started = 1;
}

void MacToolboxInitApp(const char *name, const char *icon)
{
	if (name && *name)
		snprintf(app_name, sizeof(app_name), "%s", name);
	if (icon && *icon)
		snprintf(app_icon, sizeof(app_icon), "%s", icon);
}

/* ---- Pascal / C strings ---- */

unsigned char *c2pstr(char *s)
{
	size_t n = strlen(s);

	if (n > 255)
		n = 255;
	memmove(s + 1, s, n);
	s[0] = (char)(unsigned char)n;
	return (unsigned char *)s;
}

char *p2cstr(unsigned char *s)
{
	unsigned n = s[0];

	memmove(s, s + 1, n);
	s[n] = 0;
	return (char *)s;
}

static void pstr_to_c(ConstStr255Param p, char *out, size_t room)
{
	size_t n;

	if (!p || !room) {
		if (room)
			out[0] = 0;
		return;
	}
	n = p[0];
	if (n >= room)
		n = room - 1;
	memcpy(out, p + 1, n);
	out[n] = 0;
}

static void c_to_pstr(const char *c, Str255 out)
{
	size_t n = c ? strlen(c) : 0;

	if (n > 255)
		n = 255;
	out[0] = (unsigned char)n;
	if (n)
		memcpy(out + 1, c, n);
}

/* ---- Memory Manager ---- */

Ptr NewPtr(Size byteCount)
{
	MemHeader *h;

	if (byteCount < 0) {
		last_mem_err = paramErr;
		return nil;
	}
	h = malloc(sizeof(*h) + (size_t)byteCount);
	if (!h) {
		last_mem_err = memFullErr;
		return nil;
	}
	h->size = byteCount;
	h->state = 0;
	h->is_handle = 0;
	last_mem_err = noErr;
	return (Ptr)(h + 1);
}

Ptr NewPtrClear(Size byteCount)
{
	Ptr p = NewPtr(byteCount);

	if (p && byteCount > 0)
		memset(p, 0, (size_t)byteCount);
	return p;
}

void DisposePtr(Ptr p)
{
	if (!p)
		return;
	free(((MemHeader *)p) - 1);
	last_mem_err = noErr;
}

Size GetPtrSize(Ptr p)
{
	if (!p) {
		last_mem_err = nilHandleErr;
		return 0;
	}
	last_mem_err = noErr;
	return (((MemHeader *)p) - 1)->size;
}

void SetPtrSize(Ptr p, Size newSize)
{
	(void)p;
	(void)newSize;
	last_mem_err = noErr;
}

Handle NewHandle(Size byteCount)
{
	Ptr *mp;
	Ptr data;

	if (byteCount < 0) {
		last_mem_err = paramErr;
		return nil;
	}
	mp = malloc(sizeof(Ptr));
	if (!mp) {
		last_mem_err = memFullErr;
		return nil;
	}
	data = NewPtr(byteCount);
	if (!data) {
		free(mp);
		return nil;
	}
	(((MemHeader *)data) - 1)->is_handle = 1;
	*mp = data;
	last_mem_err = noErr;
	return mp;
}

Handle NewHandleClear(Size byteCount)
{
	Handle h = NewHandle(byteCount);

	if (h && *h && byteCount > 0)
		memset(*h, 0, (size_t)byteCount);
	return h;
}

void DisposeHandle(Handle h)
{
	if (!h)
		return;
	if (*h)
		DisposePtr(*h);
	free(h);
	last_mem_err = noErr;
}

Size GetHandleSize(Handle h)
{
	if (!h || !*h) {
		last_mem_err = nilHandleErr;
		return 0;
	}
	last_mem_err = noErr;
	return (((MemHeader *)*h) - 1)->size;
}

void SetHandleSize(Handle h, Size newSize)
{
	MemHeader *old, *fresh;

	if (!h || !*h || newSize < 0) {
		last_mem_err = paramErr;
		return;
	}
	old = ((MemHeader *)*h) - 1;
	fresh = realloc(old, sizeof(*fresh) + (size_t)newSize);
	if (!fresh) {
		last_mem_err = memFullErr;
		return;
	}
	fresh->size = newSize;
	*h = (Ptr)(fresh + 1);
	last_mem_err = noErr;
}

void HLock(Handle h)
{
	if (h && *h)
		(((MemHeader *)*h) - 1)->state |= 0x80;
}

void HUnlock(Handle h)
{
	if (h && *h)
		(((MemHeader *)*h) - 1)->state &= ~0x80;
}

void HPurge(Handle h)
{
	if (h && *h)
		(((MemHeader *)*h) - 1)->state |= 0x40;
}

void HNoPurge(Handle h)
{
	if (h && *h)
		(((MemHeader *)*h) - 1)->state &= ~0x40;
}

SignedByte HGetState(Handle h)
{
	if (!h || !*h)
		return 0;
	return (SignedByte)(((MemHeader *)*h) - 1)->state;
}

void HSetState(Handle h, SignedByte flags)
{
	if (h && *h)
		(((MemHeader *)*h) - 1)->state = (uint8_t)flags;
}

void BlockMove(const void *srcPtr, void *destPtr, Size byteCount)
{
	if (byteCount > 0 && srcPtr && destPtr)
		memmove(destPtr, srcPtr, (size_t)byteCount);
}

void BlockMoveData(const void *srcPtr, void *destPtr, Size byteCount)
{
	BlockMove(srcPtr, destPtr, byteCount);
}

int32_t FreeMem(void)
{
	return (int32_t)s8_classic()->mem_kb * 1024;
}

Size MaxBlock(void)
{
	return FreeMem();
}

void MaxApplZone(void) {}
void MoreMasters(void) {}

OSErr MemError(void)
{
	return last_mem_err;
}

/* ---- QuickDraw ---- */

static S8Surface *port_surface(GrafPtr port, S8Window **win_out)
{
	S8Window *w;

	if (!port)
		port = qd.thePort;
	if (!port || !port->s8_win)
		return 0;
	w = port->s8_win;
	if (win_out)
		*win_out = w;
	return &w->surface;
}

static S8Rect rect_to_s8(const Rect *r)
{
	return s8_rect(r->left, r->top, r->right - r->left, r->bottom - r->top);
}

static void apply_port_clip(GrafPtr port, S8Surface *s)
{
	S8Rect clip = s8_surface_bounds(s);

	if (port->clipRgn && *port->clipRgn) {
		Region *rg = (Region *)*port->clipRgn;

		clip = s8_rect_intersect(clip, rect_to_s8(&rg->rgnBBox));
	}
	s8_clip(s, clip);
}

static void damage_port(S8Window *w, S8Rect r)
{
	if (w && !s8_rect_empty(r))
		s8_invalidate(w, r);
}

void InitGraf(void *globalPtr)
{
	(void)globalPtr;
	ensure_s8();
	memset(&qd, 0, sizeof(qd));
	qd.randSeed = 1;
	qd.white = s8_qd_pat_white;
	qd.ltGray = s8_qd_pat_ltgray;
	qd.gray = s8_qd_pat_gray;
	qd.dkGray = s8_qd_pat_dkgray;
	qd.black = s8_qd_pat_black;
	SetRect(&qd.screenBits.bounds, 0, 0,
		(int16_t)s8_screen_w(), (int16_t)s8_screen_h());
}

void InitPort(GrafPtr port)
{
	if (!port)
		return;
	port->bkPat = qd.white;
	port->fillPat = qd.black;
	port->pnLoc.h = 0;
	port->pnLoc.v = 0;
	port->pnSize.h = 1;
	port->pnSize.v = 1;
	port->pnMode = patCopy;
	port->pnPat = qd.black;
	port->pnVis = 0;
	port->txFont = systemFont;
	port->txFace = 0;
	port->txMode = srcOr;
	port->txSize = 12;
	port->fgColor = blackColor;
	port->bkColor = whiteColor;
	port->fg_idx = S8_BLACK;
	port->bg_idx = S8_WHITE;
	if (!port->visRgn)
		port->visRgn = NewRgn();
	if (!port->clipRgn)
		port->clipRgn = NewRgn();
	SetRectRgn(port->clipRgn, -32000, -32000, 32000, 32000);
}

void OpenPort(GrafPtr port)
{
	if (!port)
		return;
	memset(port, 0, sizeof(*port));
	InitPort(port);
	qd.thePort = port;
}

void ClosePort(GrafPtr port)
{
	if (!port)
		return;
	if (port->visRgn) {
		DisposeRgn(port->visRgn);
		port->visRgn = nil;
	}
	if (port->clipRgn) {
		DisposeRgn(port->clipRgn);
		port->clipRgn = nil;
	}
	if (qd.thePort == port)
		qd.thePort = nil;
}

void SetPort(GrafPtr port) { qd.thePort = port; }
void GetPort(GrafPtr *port) { if (port) *port = qd.thePort; }

void PortSize(int16_t width, int16_t height)
{
	if (!qd.thePort)
		return;
	qd.thePort->portRect.right = (int16_t)(qd.thePort->portRect.left + width);
	qd.thePort->portRect.bottom = (int16_t)(qd.thePort->portRect.top + height);
}

void MovePortTo(int16_t leftGlobal, int16_t topGlobal)
{
	if (qd.thePort && qd.thePort->s8_win)
		s8_window_move(qd.thePort->s8_win, leftGlobal, topGlobal);
}

void ClipRect(const Rect *r)
{
	if (qd.thePort && qd.thePort->clipRgn && r)
		RectRgn(qd.thePort->clipRgn, r);
}

void GetClip(RgnHandle rgn)
{
	if (qd.thePort && qd.thePort->clipRgn && rgn)
		CopyRgn(qd.thePort->clipRgn, rgn);
}

void SetClip(RgnHandle rgn)
{
	if (qd.thePort && qd.thePort->clipRgn && rgn)
		CopyRgn(rgn, qd.thePort->clipRgn);
}

void PenNormal(void)
{
	if (!qd.thePort)
		return;
	qd.thePort->pnSize.h = 1;
	qd.thePort->pnSize.v = 1;
	qd.thePort->pnMode = patCopy;
	qd.thePort->pnPat = qd.black;
}

void PenSize(int16_t width, int16_t height)
{
	if (!qd.thePort)
		return;
	qd.thePort->pnSize.h = width;
	qd.thePort->pnSize.v = height;
}

void PenMode(int16_t mode)
{
	if (qd.thePort)
		qd.thePort->pnMode = mode;
}

void PenPat(const Pattern *pat)
{
	if (qd.thePort && pat)
		qd.thePort->pnPat = *pat;
}

void BackPat(const Pattern *pat)
{
	if (qd.thePort && pat)
		qd.thePort->bkPat = *pat;
}

void GetPen(Point *pt)
{
	if (qd.thePort && pt)
		*pt = qd.thePort->pnLoc;
}

void GetPenState(PenState *pnState)
{
	if (!qd.thePort || !pnState)
		return;
	pnState->pnLoc = qd.thePort->pnLoc;
	pnState->pnSize = qd.thePort->pnSize;
	pnState->pnMode = qd.thePort->pnMode;
	pnState->pnPat = qd.thePort->pnPat;
}

void SetPenState(const PenState *pnState)
{
	if (!qd.thePort || !pnState)
		return;
	qd.thePort->pnLoc = pnState->pnLoc;
	qd.thePort->pnSize = pnState->pnSize;
	qd.thePort->pnMode = pnState->pnMode;
	qd.thePort->pnPat = pnState->pnPat;
}

void HidePen(void) { if (qd.thePort) qd.thePort->pnVis--; }
void ShowPen(void) { if (qd.thePort) qd.thePort->pnVis++; }

void MoveTo(int16_t h, int16_t v)
{
	if (!qd.thePort)
		return;
	qd.thePort->pnLoc.h = h;
	qd.thePort->pnLoc.v = v;
}

void Move(int16_t dh, int16_t dv)
{
	if (!qd.thePort)
		return;
	qd.thePort->pnLoc.h = (int16_t)(qd.thePort->pnLoc.h + dh);
	qd.thePort->pnLoc.v = (int16_t)(qd.thePort->pnLoc.v + dv);
}

void LineTo(int16_t h, int16_t v)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	int x0, y0, minx, miny, maxx, maxy;

	if (!p)
		return;
	x0 = p->pnLoc.h;
	y0 = p->pnLoc.v;
	p->pnLoc.h = h;
	p->pnLoc.v = v;
	if (!s || p->pnVis < 0)
		return;
	apply_port_clip(p, s);
	s8_qd_line(s, x0, y0, h, v, p->pnSize.h, p->pnSize.v, p->pnMode,
		   p->pnPat.pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	minx = x0 < h ? x0 : h;
	miny = y0 < v ? y0 : v;
	maxx = (x0 > h ? x0 : h) + p->pnSize.h;
	maxy = (y0 > v ? y0 : v) + p->pnSize.v;
	damage_port(w, s8_rect(minx, miny, maxx - minx, maxy - miny));
}

void Line(int16_t dh, int16_t dv)
{
	if (qd.thePort)
		LineTo((int16_t)(qd.thePort->pnLoc.h + dh),
		       (int16_t)(qd.thePort->pnLoc.v + dv));
}

void SetRect(Rect *r, int16_t left, int16_t top, int16_t right, int16_t bottom)
{
	if (!r)
		return;
	r->left = left;
	r->top = top;
	r->right = right;
	r->bottom = bottom;
}

void OffsetRect(Rect *r, int16_t dh, int16_t dv)
{
	if (!r)
		return;
	r->left = (int16_t)(r->left + dh);
	r->right = (int16_t)(r->right + dh);
	r->top = (int16_t)(r->top + dv);
	r->bottom = (int16_t)(r->bottom + dv);
}

void InsetRect(Rect *r, int16_t dh, int16_t dv)
{
	if (!r)
		return;
	r->left = (int16_t)(r->left + dh);
	r->right = (int16_t)(r->right - dh);
	r->top = (int16_t)(r->top + dv);
	r->bottom = (int16_t)(r->bottom - dv);
}

Boolean SectRect(const Rect *src1, const Rect *src2, Rect *dstRect)
{
	Rect r;

	r.left = src1->left > src2->left ? src1->left : src2->left;
	r.top = src1->top > src2->top ? src1->top : src2->top;
	r.right = src1->right < src2->right ? src1->right : src2->right;
	r.bottom = src1->bottom < src2->bottom ? src1->bottom : src2->bottom;
	if (r.left >= r.right || r.top >= r.bottom) {
		SetRect(dstRect, 0, 0, 0, 0);
		return false;
	}
	*dstRect = r;
	return true;
}

void UnionRect(const Rect *src1, const Rect *src2, Rect *dstRect)
{
	dstRect->left = src1->left < src2->left ? src1->left : src2->left;
	dstRect->top = src1->top < src2->top ? src1->top : src2->top;
	dstRect->right = src1->right > src2->right ? src1->right : src2->right;
	dstRect->bottom = src1->bottom > src2->bottom ? src1->bottom : src2->bottom;
}

Boolean PtInRect(Point pt, const Rect *r)
{
	return pt.h >= r->left && pt.h < r->right &&
	       pt.v >= r->top && pt.v < r->bottom;
}

Boolean EqualRect(const Rect *a, const Rect *b)
{
	return a->left == b->left && a->top == b->top &&
	       a->right == b->right && a->bottom == b->bottom;
}

Boolean EmptyRect(const Rect *r)
{
	return r->right <= r->left || r->bottom <= r->top;
}

void FrameRect(const Rect *r)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r || p->pnVis < 0)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_frame_rect(s, sr, p->pnSize.h, p->pnSize.v, p->pnMode,
			 p->pnPat.pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void PaintRect(const Rect *r)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r || p->pnVis < 0)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_fill_rect(s, sr, p->pnMode, p->pnPat.pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void EraseRect(const Rect *r)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_fill_rect(s, sr, patCopy, p->bkPat.pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void InvertRect(const Rect *r)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_invert_rect(s, sr);
	s8_unclip(s);
	damage_port(w, sr);
}

void FillRect(const Rect *r, const Pattern *pat)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r || !pat)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_fill_rect(s, sr, patCopy, pat->pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void FrameRoundRect(const Rect *r, int16_t ow, int16_t oh)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r || p->pnVis < 0)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_round_rect(s, sr, ow, oh, 0, p->pnSize.h, p->pnSize.v,
			 p->pnMode, p->pnPat.pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void PaintRoundRect(const Rect *r, int16_t ow, int16_t oh)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r || p->pnVis < 0)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_round_rect(s, sr, ow, oh, 1, p->pnSize.h, p->pnSize.v,
			 p->pnMode, p->pnPat.pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void EraseRoundRect(const Rect *r, int16_t ow, int16_t oh)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_round_rect(s, sr, ow, oh, 1, 1, 1, patCopy, p->bkPat.pat,
			 p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void InvertRoundRect(const Rect *r, int16_t ow, int16_t oh)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_round_rect(s, sr, ow, oh, 1, 1, 1, patXor, qd.black.pat,
			 p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void FillRoundRect(const Rect *r, int16_t ow, int16_t oh, const Pattern *pat)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r || !pat)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_round_rect(s, sr, ow, oh, 1, 1, 1, patCopy, pat->pat,
			 p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void FrameOval(const Rect *r)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r || p->pnVis < 0)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_oval(s, sr, 0, p->pnSize.h, p->pnSize.v, p->pnMode,
		   p->pnPat.pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void PaintOval(const Rect *r)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r || p->pnVis < 0)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_oval(s, sr, 1, p->pnSize.h, p->pnSize.v, p->pnMode,
		   p->pnPat.pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void EraseOval(const Rect *r)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_oval(s, sr, 1, 1, 1, patCopy, p->bkPat.pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void InvertOval(const Rect *r)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_oval(s, sr, 1, 1, 1, patXor, qd.black.pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void FillOval(const Rect *r, const Pattern *pat)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r || !pat)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_oval(s, sr, 1, 1, 1, patCopy, pat->pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void FrameArc(const Rect *r, int16_t startAngle, int16_t arcAngle)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r || p->pnVis < 0)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_arc(s, sr, startAngle, arcAngle, 0, p->pnSize.h, p->pnSize.v,
		  p->pnMode, p->pnPat.pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void PaintArc(const Rect *r, int16_t startAngle, int16_t arcAngle)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r || p->pnVis < 0)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_arc(s, sr, startAngle, arcAngle, 1, 1, 1,
		  p->pnMode, p->pnPat.pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void EraseArc(const Rect *r, int16_t startAngle, int16_t arcAngle)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_arc(s, sr, startAngle, arcAngle, 1, 1, 1,
		  patCopy, p->bkPat.pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

void FillArc(const Rect *r, int16_t startAngle, int16_t arcAngle,
	     const Pattern *pat)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r || !pat)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_arc(s, sr, startAngle, arcAngle, 1, 1, 1,
		  patCopy, pat->pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
}

/* ---- Regions ---- */

RgnHandle NewRgn(void)
{
	RgnHandle h = (RgnHandle)NewHandleClear(sizeof(Region));

	if (h && *h)
		(*h)->rgnSize = sizeof(Region);
	return h;
}

void DisposeRgn(RgnHandle rgn) { DisposeHandle((Handle)rgn); }

void SetEmptyRgn(RgnHandle rgn)
{
	if (rgn && *rgn)
		SetRect(&(*rgn)->rgnBBox, 0, 0, 0, 0);
}

void RectRgn(RgnHandle rgn, const Rect *r)
{
	if (rgn && *rgn && r)
		(*rgn)->rgnBBox = *r;
}

void SetRectRgn(RgnHandle rgn, int16_t left, int16_t top, int16_t right,
		int16_t bottom)
{
	if (rgn && *rgn)
		SetRect(&(*rgn)->rgnBBox, left, top, right, bottom);
}

void CopyRgn(RgnHandle srcRgn, RgnHandle dstRgn)
{
	if (srcRgn && *srcRgn && dstRgn && *dstRgn)
		(*dstRgn)->rgnBBox = (*srcRgn)->rgnBBox;
}

void OffsetRgn(RgnHandle rgn, int16_t dh, int16_t dv)
{
	if (rgn && *rgn)
		OffsetRect(&(*rgn)->rgnBBox, dh, dv);
}

void InsetRgn(RgnHandle rgn, int16_t dh, int16_t dv)
{
	if (rgn && *rgn)
		InsetRect(&(*rgn)->rgnBBox, dh, dv);
}

Boolean PtInRgn(Point pt, RgnHandle rgn)
{
	return rgn && *rgn ? PtInRect(pt, &(*rgn)->rgnBBox) : false;
}

Boolean EmptyRgn(RgnHandle rgn)
{
	return !rgn || !*rgn || EmptyRect(&(*rgn)->rgnBBox);
}

/* ---- QuickDraw Text & Color ---- */

void TextFont(int16_t font) { if (qd.thePort) qd.thePort->txFont = font; }
void TextFace(uint8_t face) { if (qd.thePort) qd.thePort->txFace = face; }
void TextMode(int16_t mode) { if (qd.thePort) qd.thePort->txMode = mode; }
void TextSize(int16_t size) { if (qd.thePort) qd.thePort->txSize = size; }

void DrawText(const void *textBuf, int16_t firstByte, int16_t byteCount)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	const S8Font *f;
	int scale = 1, style, end_x;

	if (!p || !textBuf || byteCount <= 0)
		return;
	f = s8_qd_font(p->txFont, p->txSize, &scale);
	style = s8_qd_style_to_s8(p->txFace);
	if (!s || p->pnVis < 0) {
		p->pnLoc.h = (int16_t)(p->pnLoc.h +
			s8_text_scaled_width(f, (const char *)textBuf + firstByte,
					     byteCount, style, scale));
		return;
	}
	apply_port_clip(p, s);
	end_x = s8_text_scaled(s, p->pnLoc.h, p->pnLoc.v, f,
			       (const char *)textBuf + firstByte, byteCount,
			       p->fg_idx, style, scale);
	s8_unclip(s);
	damage_port(w, s8_rect(p->pnLoc.h, p->pnLoc.v - f->ascent * scale - 1,
			       end_x - p->pnLoc.h + 2,
			       s8_font_height(f) * scale + 2));
	p->pnLoc.h = (int16_t)end_x;
}

void DrawChar(char ch) { DrawText(&ch, 0, 1); }

void DrawString(ConstStr255Param s)
{
	if (s && s[0])
		DrawText(s + 1, 0, s[0]);
}

int16_t TextWidth(const void *textBuf, int16_t firstByte, int16_t byteCount)
{
	GrafPtr p = qd.thePort;
	int scale = 1;
	const S8Font *f = s8_qd_font(p ? p->txFont : 0, p ? p->txSize : 12,
				     &scale);

	if (!textBuf || byteCount <= 0)
		return 0;
	return (int16_t)s8_text_scaled_width(f, (const char *)textBuf + firstByte,
					     byteCount,
					     p ? s8_qd_style_to_s8(p->txFace) : 0,
					     scale);
}

int16_t CharWidth(char ch) { return TextWidth(&ch, 0, 1); }
int16_t StringWidth(ConstStr255Param s) { return s ? TextWidth(s + 1, 0, s[0]) : 0; }

void GetFontInfo(FontInfo *info)
{
	GrafPtr p = qd.thePort;
	int scale = 1;
	const S8Font *f = s8_qd_font(p ? p->txFont : 0, p ? p->txSize : 12,
				     &scale);

	if (!info)
		return;
	info->ascent = (int16_t)(f->ascent * scale);
	info->descent = (int16_t)(f->descent * scale);
	info->widMax = (int16_t)(12 * scale);
	info->leading = (int16_t)(2 * scale);
}

void ForeColor(int32_t color)
{
	if (!qd.thePort)
		return;
	qd.thePort->fgColor = color;
	qd.thePort->fg_idx = s8_qd_color_to_idx(color);
}

void BackColor(int32_t color)
{
	if (!qd.thePort)
		return;
	qd.thePort->bkColor = color;
	qd.thePort->bg_idx = s8_qd_color_to_idx(color);
}

void RGBForeColor(const RGBColor *color)
{
	if (qd.thePort && color)
		qd.thePort->fg_idx = s8_qd_rgb_to_idx(color->red, color->green,
						      color->blue);
}

void RGBBackColor(const RGBColor *color)
{
	if (qd.thePort && color)
		qd.thePort->bg_idx = s8_qd_rgb_to_idx(color->red, color->green,
						      color->blue);
}

void CopyBits(const BitMap *srcBits, const BitMap *dstBits,
	      const Rect *srcRect, const Rect *dstRect, int16_t mode,
	      RgnHandle maskRgn)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect dr;

	(void)dstBits;
	(void)maskRgn;
	if (!s || !srcBits || !srcBits->baseAddr || !srcRect || !dstRect)
		return;
	dr = rect_to_s8(dstRect);
	apply_port_clip(p, s);
	s8_qd_copybits_1bpp(s, dr, (const uint8_t *)srcBits->baseAddr,
			    srcBits->rowBytes, rect_to_s8(&srcBits->bounds),
			    rect_to_s8(srcRect), mode, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, dr);
}

void ScrollRect(const Rect *r, int16_t dh, int16_t dv, RgnHandle updateRgn)
{
	GrafPtr p = qd.thePort;
	S8Window *w = 0;
	S8Surface *s = port_surface(p, &w);
	S8Rect sr;

	if (!s || !r)
		return;
	sr = rect_to_s8(r);
	apply_port_clip(p, s);
	s8_qd_scroll_rect(s, sr, dh, dv, p->bkPat.pat, p->fg_idx, p->bg_idx);
	s8_unclip(s);
	damage_port(w, sr);
	if (updateRgn)
		RectRgn(updateRgn, r);
}

void LocalToGlobal(Point *pt)
{
	S8Window *w;

	if (!pt || !qd.thePort || !qd.thePort->s8_win)
		return;
	w = qd.thePort->s8_win;
	pt->h = (int16_t)(pt->h + w->x);
	pt->v = (int16_t)(pt->v + w->y);
}

void GlobalToLocal(Point *pt)
{
	S8Window *w;

	if (!pt || !qd.thePort || !qd.thePort->s8_win)
		return;
	w = qd.thePort->s8_win;
	pt->h = (int16_t)(pt->h - w->x);
	pt->v = (int16_t)(pt->v - w->y);
}

void InitCursor(void) { s8_cursor(S8_CURSOR_ARROW); }
void SetCursor(const Cursor *crsr) { (void)crsr; }
void HideCursor(void) {}
void ShowCursor(void) {}

int16_t Random(void)
{
	qd.randSeed = qd.randSeed * 16807 + 1;
	return (int16_t)((qd.randSeed >> 16) & 0xFFFF);
}

/* ---- Window Manager ---- */

static WindowPeek window_for_s8(S8Window *sw)
{
	WindowPeek w;

	for (w = win_list; w; w = w->nextWindow)
		if (w->port.s8_win == sw)
			return w;
	return nil;
}

static void proc_to_s8(int16_t procID, Boolean goAway, int *kind, int *flags)
{
	*kind = S8_WIN_DOCUMENT;
	*flags = goAway ? S8_WF_CLOSE : 0;
	switch (procID) {
	case dBoxProc:
		*kind = S8_WIN_ALERT;
		*flags = S8_WF_MODAL;
		break;
	case plainDBox:
	case altDBoxProc:
		*kind = S8_WIN_PLAIN;
		*flags = 0;
		break;
	case movableDBoxProc:
		*kind = S8_WIN_DIALOG;
		*flags = S8_WF_MODAL;
		break;
	case noGrowDocProc:
		*flags |= S8_WF_COLLAPSE;
		break;
	case zoomNoGrow:
		*flags |= S8_WF_ZOOM | S8_WF_COLLAPSE;
		break;
	case zoomDocProc:
		*flags |= S8_WF_GROW | S8_WF_ZOOM | S8_WF_COLLAPSE;
		break;
	default:
		*flags |= S8_WF_GROW | S8_WF_COLLAPSE;
		break;
	}
}

void InitWindows(void) { ensure_s8(); }

WindowPtr NewWindow(void *wStorage, const Rect *boundsRect,
		    ConstStr255Param title, Boolean visible, int16_t theProc,
		    WindowPtr behind, Boolean goAwayFlag, int32_t refCon)
{
	WindowPeek w = wStorage ? (WindowPeek)wStorage : calloc(1, sizeof(*w));
	char ctitle[S8_TITLE_MAX];
	int kind, flags, ww, wh;
	S8Window *sw;

	(void)behind;
	ensure_s8();
	if (!w || !boundsRect)
		return nil;
	memset(w, 0, sizeof(*w));
	InitPort(&w->port);
	ww = boundsRect->right - boundsRect->left;
	wh = boundsRect->bottom - boundsRect->top;
	if (ww < 16)
		ww = 16;
	if (wh < 16)
		wh = 16;
	pstr_to_c(title, ctitle, sizeof(ctitle));
	proc_to_s8(theProc, goAwayFlag, &kind, &flags);
	sw = s8_window_new(kind, flags, boundsRect->left, boundsRect->top,
			   ww, wh, ctitle);
	if (!sw) {
		if (!wStorage)
			free(w);
		return nil;
	}
	sw->draw = noop_draw;
	sw->user = w;
	s8_fill(&sw->surface, s8_rect(0, 0, ww, wh), S8_WHITE);
	s8_invalidate_all(sw);

	w->port.s8_win = sw;
	SetRect(&w->port.portRect, 0, 0, (int16_t)ww, (int16_t)wh);
	RectRgn(w->port.visRgn, &w->port.portRect);
	w->windowKind = 8;
	w->visible = visible;
	w->hilited = true;
	w->goAwayFlag = goAwayFlag;
	w->refCon = refCon;
	w->procID = theProc;
	w->strucRgn = NewRgn();
	w->contRgn = NewRgn();
	w->updateRgn = NewRgn();
	RectRgn(w->updateRgn, &w->port.portRect);
	w->needs_update = 1;
	w->nextWindow = win_list;
	win_list = w;
	front_win = w;
	qd.thePort = &w->port;
	if (visible)
		s8_window_show(sw, 1);
	return (WindowPtr)w;
}

WindowPtr NewCWindow(void *wStorage, const Rect *boundsRect,
		     ConstStr255Param title, Boolean visible, int16_t theProc,
		     WindowPtr behind, Boolean goAwayFlag, int32_t refCon)
{
	return NewWindow(wStorage, boundsRect, title, visible, theProc, behind,
			 goAwayFlag, refCon);
}

WindowPtr GetNewWindow(int16_t windowID, void *wStorage, WindowPtr behind)
{
	Handle h = GetResource(s8_fourcc('W', 'I', 'N', 'D'), windowID);
	const uint8_t *d;
	Rect r;
	int16_t proc;
	Boolean vis, go_away;
	int32_t ref;
	Str255 title;
	WindowPtr w;

	if (!h || !*h || GetHandleSize(h) < 19)
		return nil;
	d = (const uint8_t *)*h;
	r.top = (int16_t)s8_be16(d);
	r.left = (int16_t)s8_be16(d + 2);
	r.bottom = (int16_t)s8_be16(d + 4);
	r.right = (int16_t)s8_be16(d + 6);
	proc = (int16_t)s8_be16(d + 8);
	vis = s8_be16(d + 10) != 0;
	go_away = s8_be16(d + 12) != 0;
	ref = (int32_t)s8_be32(d + 14);
	title[0] = d[18];
	if (19 + title[0] <= GetHandleSize(h))
		memcpy(title + 1, d + 19, title[0]);
	else
		title[0] = 0;
	w = NewWindow(wStorage, &r, title, vis, proc, behind, go_away, ref);
	ReleaseResource(h);
	return w;
}

void CloseWindow(WindowPtr wp)
{
	WindowPeek w = (WindowPeek)wp;
	WindowPeek *link;

	if (!w)
		return;
	KillControls(wp);
	if (w->port.s8_win) {
		s8_window_free(w->port.s8_win);
		w->port.s8_win = 0;
	}
	ClosePort(&w->port);
	DisposeRgn(w->strucRgn);
	DisposeRgn(w->contRgn);
	DisposeRgn(w->updateRgn);
	for (link = &win_list; *link; link = &(*link)->nextWindow) {
		if (*link == w) {
			*link = w->nextWindow;
			break;
		}
	}
	if (front_win == w)
		front_win = win_list;
}

void DisposeWindow(WindowPtr w)
{
	if (!w)
		return;
	CloseWindow(w);
	free(w);
}

void ShowWindow(WindowPtr wp)
{
	WindowPeek w = (WindowPeek)wp;

	if (!w || !w->port.s8_win)
		return;
	w->visible = true;
	s8_window_show(w->port.s8_win, 1);
}

void HideWindow(WindowPtr wp)
{
	WindowPeek w = (WindowPeek)wp;

	if (!w || !w->port.s8_win)
		return;
	w->visible = false;
	s8_window_show(w->port.s8_win, 0);
}

void SelectWindow(WindowPtr wp)
{
	WindowPeek w = (WindowPeek)wp;

	if (!w || !w->port.s8_win)
		return;
	front_win = w;
	s8_window_front(w->port.s8_win);
}

WindowPtr FrontWindow(void) { return (WindowPtr)front_win; }
void BringToFront(WindowPtr w) { SelectWindow(w); }
void SendBehind(WindowPtr w, WindowPtr behind) { (void)w; (void)behind; }

void SetWTitle(WindowPtr wp, ConstStr255Param title)
{
	WindowPeek w = (WindowPeek)wp;
	char ctitle[S8_TITLE_MAX];

	if (!w || !w->port.s8_win)
		return;
	pstr_to_c(title, ctitle, sizeof(ctitle));
	s8_window_title(w->port.s8_win, ctitle);
}

void GetWTitle(WindowPtr w, Str255 title)
{
	(void)w;
	c_to_pstr("", title);
}

void MoveWindow(WindowPtr wp, int16_t hGlobal, int16_t vGlobal, Boolean front)
{
	WindowPeek w = (WindowPeek)wp;

	if (!w || !w->port.s8_win)
		return;
	s8_window_move(w->port.s8_win, hGlobal, vGlobal);
	if (front)
		SelectWindow(wp);
}

void SizeWindow(WindowPtr wp, int16_t width, int16_t height, Boolean fUpdate)
{
	WindowPeek w = (WindowPeek)wp;
	S8Window *sw;

	if (!w || !w->port.s8_win)
		return;
	sw = w->port.s8_win;
	s8_window_resize(sw, width, height);
	SetRect(&w->port.portRect, 0, 0, width, height);
	RectRgn(w->port.visRgn, &w->port.portRect);
	s8_fill(&sw->surface, s8_rect(0, 0, width, height), S8_WHITE);
	if (fUpdate) {
		RectRgn(w->updateRgn, &w->port.portRect);
		w->needs_update = 1;
	}
}

void BeginUpdate(WindowPtr wp)
{
	WindowPeek w = (WindowPeek)wp;

	if (w)
		w->needs_update = 0;
}

void EndUpdate(WindowPtr wp)
{
	WindowPeek w = (WindowPeek)wp;

	if (!w || !w->port.s8_win)
		return;
	SetEmptyRgn(w->updateRgn);
	s8_invalidate_all(w->port.s8_win);
	s8_update();
}

void InvalRect(const Rect *badRect)
{
	WindowPeek w = qd.thePort ? window_for_s8(qd.thePort->s8_win) : nil;

	if (!w)
		return;
	if (badRect)
		RectRgn(w->updateRgn, badRect);
	w->needs_update = 1;
}

void ValidRect(const Rect *goodRect) { (void)goodRect; }
void InvalRgn(RgnHandle badRgn) { if (badRgn && *badRgn) InvalRect(&(*badRgn)->rgnBBox); }
void ValidRgn(RgnHandle goodRgn) { (void)goodRgn; }

int16_t FindWindow(Point pt, WindowPtr *theWindow)
{
	WindowPeek w;

	if (theWindow)
		*theWindow = nil;
	if (pending_part) {
		int part = pending_part;

		if (theWindow)
			*theWindow = pending_part_win;
		pending_part = 0;
		return (int16_t)part;
	}
	if (pt.v < S8_MENUBAR_H)
		return inMenuBar;
	for (w = win_list; w; w = w->nextWindow) {
		S8Window *sw = w->port.s8_win;

		if (!sw || !w->visible)
			continue;
		if (pt.h >= sw->x && pt.h < sw->x + sw->w &&
		    pt.v >= sw->y && pt.v < sw->y + sw->h) {
			if (theWindow)
				*theWindow = (WindowPtr)w;
			return inContent;
		}
	}
	return inDesk;
}

void DragWindow(WindowPtr w, Point startPt, const Rect *boundsRect)
{
	(void)w;
	(void)startPt;
	(void)boundsRect;
}

int32_t GrowWindow(WindowPtr w, Point startPt, const Rect *bBox)
{
	(void)w;
	(void)startPt;
	(void)bBox;
	return 0;
}

Boolean TrackGoAway(WindowPtr w, Point thePt)
{
	(void)w;
	(void)thePt;
	return true;
}

Boolean TrackBox(WindowPtr w, Point thePt, int16_t partCode)
{
	(void)w;
	(void)thePt;
	(void)partCode;
	return true;
}

void ZoomWindow(WindowPtr w, int16_t partCode, Boolean front)
{
	(void)w;
	(void)partCode;
	(void)front;
}

void SetWRefCon(WindowPtr w, int32_t data) { if (w) ((WindowPeek)w)->refCon = data; }
int32_t GetWRefCon(WindowPtr w) { return w ? ((WindowPeek)w)->refCon : 0; }
void DrawGrowIcon(WindowPtr w) { (void)w; }
void HiliteWindow(WindowPtr w, Boolean fHilite) { if (w) ((WindowPeek)w)->hilited = fHilite; }

/* ---- Event Manager ---- */

static uint16_t s8_mods_to_mac(int mods)
{
	uint16_t m = 0;

	if (mods & S8_MOD_CMD)
		m |= cmdKey;
	if (mods & S8_MOD_SHIFT)
		m |= shiftKey;
	if (mods & S8_MOD_CAPS)
		m |= alphaLock;
	if (mods & S8_MOD_OPTION)
		m |= optionKey;
	if (mods & S8_MOD_CTRL)
		m |= controlKey;
	return m;
}

static void pump_s8_event(int timeout_ms)
{
	S8Event ev;
	EventRecord me;

	if (!s8_next_event(&ev, timeout_ms))
		return;
	memset(&me, 0, sizeof(me));
	me.when = mac_ticks();
	me.where = last_mouse_global;
	me.modifiers = s8_mods_to_mac(ev.mods);

	switch (ev.type) {
	case S8_EV_MOUSE_DOWN:
		mouse_is_down = 1;
		last_mouse_global.h = (int16_t)ev.gx;
		last_mouse_global.v = (int16_t)ev.gy;
		me.what = mouseDown;
		me.where = last_mouse_global;
		push_event(&me);
		break;
	case S8_EV_MOUSE_UP:
		mouse_is_down = 0;
		last_mouse_global.h = (int16_t)ev.gx;
		last_mouse_global.v = (int16_t)ev.gy;
		me.what = mouseUp;
		me.where = last_mouse_global;
		push_event(&me);
		break;
	case S8_EV_MOUSE_MOVE:
		last_mouse_global.h = (int16_t)ev.gx;
		last_mouse_global.v = (int16_t)ev.gy;
		break;
	case S8_EV_KEY: {
		unsigned ch = ev.ch;

		if (!ch) {
			if (ev.key == S8_KEY_RETURN || ev.key == S8_KEY_ENTER)
				ch = '\r';
			else if (ev.key == S8_KEY_BACKSPACE)
				ch = 8;
			else if (ev.key == S8_KEY_TAB)
				ch = '\t';
			else if (ev.key == S8_KEY_ESCAPE)
				ch = 27;
			else if (ev.key == S8_KEY_LEFT)
				ch = 28;
			else if (ev.key == S8_KEY_RIGHT)
				ch = 29;
			else if (ev.key == S8_KEY_UP)
				ch = 30;
			else if (ev.key == S8_KEY_DOWN)
				ch = 31;
		}
		me.what = ev.repeat ? autoKey : keyDown;
		me.message = ch & 0xFF;
		push_event(&me);
		break;
	}
	case S8_EV_MENU:
		pending_menu_pick = ((int32_t)ev.menu << 16) | (ev.item & 0xFFFF);
		pending_part = inMenuBar;
		pending_part_win = nil;
		me.what = mouseDown;
		me.where.h = 40;
		me.where.v = 10;
		push_event(&me);
		break;
	case S8_EV_CLOSE: {
		WindowPeek w = window_for_s8(ev.window);

		if (w) {
			pending_part = inGoAway;
			pending_part_win = (WindowPtr)w;
			me.what = mouseDown;
			push_event(&me);
		}
		break;
	}
	case S8_EV_SIZED: {
		WindowPeek w = window_for_s8(ev.window);

		if (w) {
			SetRect(&w->port.portRect, 0, 0,
				(int16_t)ev.window->w, (int16_t)ev.window->h);
			RectRgn(w->port.visRgn, &w->port.portRect);
			s8_fill(&ev.window->surface,
				s8_rect(0, 0, ev.window->w, ev.window->h),
				S8_WHITE);
			RectRgn(w->updateRgn, &w->port.portRect);
			w->needs_update = 1;
		}
		break;
	}
	case S8_EV_ACTIVE:
	case S8_EV_IDLE: {
		WindowPeek w = window_for_s8(ev.window);

		if (w) {
			if (ev.type == S8_EV_ACTIVE)
				front_win = w;
			me.what = activateEvt;
			me.message = (uint32_t)(uintptr_t)w;
			if (ev.type == S8_EV_ACTIVE)
				me.modifiers |= activeFlag;
			push_event(&me);
		}
		break;
	}
	case S8_EV_APP:
		if (ev.what == S8_AE_QUIT)
			ExitToShell();
		break;
	}
}

Boolean WaitNextEvent(uint16_t eventMask, EventRecord *theEvent,
		      uint32_t sleep, RgnHandle mouseRgn)
{
	WindowPeek w;

	(void)mouseRgn;
	ensure_s8();
	s8_update();
	memset(theEvent, 0, sizeof(*theEvent));
	theEvent->when = mac_ticks();
	theEvent->where = last_mouse_global;

	if (ev_head != ev_tail) {
		*theEvent = ev_queue[ev_head];
		ev_head = (ev_head + 1) % 32;
		return (eventMask & (1u << theEvent->what)) != 0;
	}
	if (eventMask & updateMask) {
		for (w = win_list; w; w = w->nextWindow) {
			if (w->visible && w->needs_update) {
				theEvent->what = updateEvt;
				theEvent->message = (uint32_t)(uintptr_t)w;
				return true;
			}
		}
	}
	pump_s8_event(sleep > 60 ? 1000 : (int)(sleep * 16));
	if (ev_head != ev_tail) {
		*theEvent = ev_queue[ev_head];
		ev_head = (ev_head + 1) % 32;
		return (eventMask & (1u << theEvent->what)) != 0;
	}
	return false;
}

Boolean GetNextEvent(uint16_t eventMask, EventRecord *theEvent)
{
	return WaitNextEvent(eventMask, theEvent, 2, nil);
}

Boolean EventAvail(uint16_t eventMask, EventRecord *theEvent)
{
	(void)eventMask;
	memset(theEvent, 0, sizeof(*theEvent));
	if (ev_head != ev_tail) {
		*theEvent = ev_queue[ev_head];
		return true;
	}
	return false;
}

void FlushEvents(uint16_t whichMask, uint16_t stopMask)
{
	(void)whichMask;
	(void)stopMask;
	ev_head = ev_tail = 0;
}

void GetMouse(Point *mouseLoc)
{
	if (!mouseLoc)
		return;
	*mouseLoc = last_mouse_global;
	GlobalToLocal(mouseLoc);
}

Boolean Button(void) { return mouse_is_down != 0; }
Boolean StillDown(void) { pump_s8_event(0); return mouse_is_down != 0; }
Boolean WaitMouseUp(void) { return StillDown(); }
uint32_t TickCount(void) { return mac_ticks(); }
void SysBeep(int16_t duration) { (void)duration; s8_beep(); }
void SystemTask(void) {}
void SystemClick(const EventRecord *e, WindowPtr w) { (void)e; (void)w; }

/* ---- Menu Manager ---- */

void InitMenus(void)
{
	ensure_s8();
	mbar_count = 0;
}

MenuHandle NewMenu(int16_t menuID, ConstStr255Param menuTitle)
{
	MenuHandle mh = (MenuHandle)NewHandleClear(sizeof(MenuInfo));

	if (!mh || !*mh)
		return nil;
	(*mh)->menuID = menuID;
	pstr_to_c(menuTitle, (*mh)->title, sizeof((*mh)->title));
	return mh;
}

MenuHandle GetMenu(int16_t resourceID)
{
	Handle h = GetResource(s8_fourcc('M', 'E', 'N', 'U'), resourceID);
	const uint8_t *d, *end;
	MenuHandle mh;
	int16_t mid;
	Str255 title;
	size_t sz;

	if (!h || !*h)
		return nil;
	d = (const uint8_t *)*h;
	sz = (size_t)GetHandleSize(h);
	if (sz < 15) {
		ReleaseResource(h);
		return nil;
	}
	end = d + sz;
	mid = (int16_t)s8_be16(d);
	d += 14;
	title[0] = *d++;
	if (d + title[0] > end) {
		ReleaseResource(h);
		return nil;
	}
	memcpy(title + 1, d, title[0]);
	d += title[0];
	mh = NewMenu(mid, title);
	while (mh && d < end && *d) {
		uint8_t ilen = *d++;
		MenuItemRec *it;

		if (d + ilen + 4 > end || (*mh)->count >= 64)
			break;
		it = &(*mh)->items[(*mh)->count++];
		memset(it, 0, sizeof(*it));
		if (ilen >= sizeof(it->text))
			ilen = sizeof(it->text) - 1;
		memcpy(it->text, d, ilen);
		it->text[ilen] = 0;
		d += ilen;
		d++;		/* icon */
		it->shortcut = *d++;
		it->mark = *d++;
		d++;		/* style */
	}
	ReleaseResource(h);
	return mh;
}

void DisposeMenu(MenuHandle theMenu) { DisposeHandle((Handle)theMenu); }

void AppendMenu(MenuHandle menu, ConstStr255Param data)
{
	char buf[256], *p, *tok;

	if (!menu || !*menu || !data)
		return;
	pstr_to_c(data, buf, sizeof(buf));
	p = buf;
	while ((tok = strsep(&p, ";")) && (*menu)->count < 64) {
		MenuItemRec *it;
		char *q, *dst;

		if (!*tok)
			continue;
		it = &(*menu)->items[(*menu)->count++];
		memset(it, 0, sizeof(*it));
		dst = it->text;
		for (q = tok; *q && dst < it->text + sizeof(it->text) - 1; q++) {
			if (*q == '(' && q == tok) {
				it->disabled = 1;
			} else if (*q == '/' && q[1]) {
				it->shortcut = (unsigned char)q[1];
				q++;
			} else if (*q == '!' && q[1]) {
				it->mark = (unsigned char)q[1];
				q++;
			} else if (*q == '<' && q[1]) {
				q++;
			} else {
				*dst++ = *q;
			}
		}
		*dst = 0;
	}
}

void InsertMenuItem(MenuHandle m, ConstStr255Param s, int16_t afterItem)
{
	(void)afterItem;
	AppendMenu(m, s);
}

void DeleteMenuItem(MenuHandle m, int16_t item)
{
	if (!m || !*m || item < 1 || item > (*m)->count)
		return;
	memmove(&(*m)->items[item - 1], &(*m)->items[item],
		(size_t)((*m)->count - item) * sizeof(MenuItemRec));
	(*m)->count--;
}

void InsertMenu(MenuHandle theMenu, int16_t beforeID)
{
	int i;

	if (!theMenu || !*theMenu || mbar_count >= 16)
		return;
	for (i = 0; i < mbar_count; i++)
		if ((*mbar[i])->menuID == (*theMenu)->menuID)
			return;
	if (beforeID > 0) {
		for (i = 0; i < mbar_count; i++) {
			if ((*mbar[i])->menuID == beforeID) {
				memmove(&mbar[i + 1], &mbar[i],
					(size_t)(mbar_count - i) * sizeof(MenuHandle));
				mbar[i] = theMenu;
				mbar_count++;
				return;
			}
		}
	}
	mbar[mbar_count++] = theMenu;
}

void DeleteMenu(int16_t menuID)
{
	int i;

	for (i = 0; i < mbar_count; i++) {
		if ((*mbar[i])->menuID == menuID) {
			memmove(&mbar[i], &mbar[i + 1],
				(size_t)(mbar_count - i - 1) * sizeof(MenuHandle));
			mbar_count--;
			return;
		}
	}
}

void ClearMenuBar(void) { mbar_count = 0; }

Handle GetNewMBar(int16_t menuBarID)
{
	Handle h = GetResource(s8_fourcc('M', 'B', 'A', 'R'), menuBarID);
	const uint8_t *d;
	int16_t count, i;

	if (!h || !*h || GetHandleSize(h) < 2)
		return nil;
	ClearMenuBar();
	d = (const uint8_t *)*h;
	count = (int16_t)s8_be16(d);
	for (i = 0; i < count && 2 + (i + 1) * 2 <= GetHandleSize(h); i++) {
		MenuHandle mh = GetMenu((int16_t)s8_be16(d + 2 + i * 2));

		if (mh)
			InsertMenu(mh, 0);
	}
	return h;
}

void SetMenuBar(Handle menuList) { (void)menuList; }

void DrawMenuBar(void)
{
	static S8Menu sm[16];
	static S8Item si[16][64];
	int i, j, out = 0;

	for (i = 0; i < mbar_count && out < 16; i++) {
		MenuInfo *mi = *mbar[i];

		/* Skip Classic Apple menu symbol (0x14): System 8 owns the Apple menu. */
		if ((unsigned char)mi->title[0] == 0x14)
			continue;
		sm[out].id = mi->menuID;
		sm[out].title = mi->title;
		sm[out].items = si[out];
		sm[out].count = mi->count;
		for (j = 0; j < mi->count; j++) {
			MenuItemRec *r = &mi->items[j];

			if (r->text[0] == '-' && !r->text[1]) {
				si[out][j].id = 0;
				si[out][j].text = "";
				si[out][j].shortcut = 0;
				si[out][j].flags = S8_MI_SEPARATOR;
			} else {
				si[out][j].id = j + 1;
				si[out][j].text = r->text;
				si[out][j].shortcut = r->shortcut;
				si[out][j].flags =
					(r->disabled ? S8_MI_DISABLED : 0) |
					(r->mark ? S8_MI_CHECKED : 0);
			}
		}
		out++;
	}
	s8_menus(sm, out);
}

int32_t MenuSelect(Point startPt)
{
	int32_t res = pending_menu_pick;

	(void)startPt;
	pending_menu_pick = 0;
	return res;
}

int32_t MenuKey(char ch)
{
	int i, j, up = toupper((unsigned char)ch);

	for (i = 0; i < mbar_count; i++) {
		MenuInfo *mi = *mbar[i];

		for (j = 0; j < mi->count; j++) {
			if (!mi->items[j].disabled &&
			    toupper(mi->items[j].shortcut) == up)
				return ((int32_t)mi->menuID << 16) | (j + 1);
		}
	}
	return 0;
}

void HiliteMenu(int16_t menuID) { (void)menuID; }

void EnableItem(MenuHandle m, int16_t item)
{
	if (!m || !*m || item < 1 || item > (*m)->count)
		return;
	(*m)->items[item - 1].disabled = 0;
}

void DisableItem(MenuHandle m, int16_t item)
{
	if (!m || !*m || item < 1 || item > (*m)->count)
		return;
	(*m)->items[item - 1].disabled = 1;
}

void CheckItem(MenuHandle m, int16_t item, Boolean checked)
{
	if (!m || !*m || item < 1 || item > (*m)->count)
		return;
	(*m)->items[item - 1].mark = checked ? 0x12 : 0;
}

void SetItemMark(MenuHandle m, int16_t item, int16_t markChar)
{
	if (!m || !*m || item < 1 || item > (*m)->count)
		return;
	(*m)->items[item - 1].mark = markChar;
}

void SetMenuItemText(MenuHandle m, int16_t item, ConstStr255Param s)
{
	if (!m || !*m || item < 1 || item > (*m)->count)
		return;
	pstr_to_c(s, (*m)->items[item - 1].text,
		  sizeof((*m)->items[item - 1].text));
}

void GetMenuItemText(MenuHandle m, int16_t item, Str255 s)
{
	if (!m || !*m || item < 1 || item > (*m)->count) {
		c_to_pstr("", s);
		return;
	}
	c_to_pstr((*m)->items[item - 1].text, s);
}

int16_t CountMItems(MenuHandle m) { return (m && *m) ? (int16_t)(*m)->count : 0; }

MenuHandle GetMenuHandle(int16_t menuID)
{
	int i;

	for (i = 0; i < mbar_count; i++)
		if ((*mbar[i])->menuID == menuID)
			return mbar[i];
	return nil;
}

void AppendResMenu(MenuHandle m, ResType t) { (void)m; (void)t; }

/* ---- Control Manager ---- */

ControlHandle NewControl(WindowPtr wp, const Rect *bounds,
			 ConstStr255Param title, Boolean visible,
			 int16_t value, int16_t min, int16_t max,
			 int16_t procID, int32_t refCon)
{
	WindowPeek w = (WindowPeek)wp;
	ControlHandle ch = (ControlHandle)NewHandleClear(sizeof(ControlRecord));
	ControlRecord *c;

	if (!ch || !*ch || !w || !bounds)
		return nil;
	c = *ch;
	c->owner = wp;
	c->rect = *bounds;
	c->value = value;
	c->min = min;
	c->max = max;
	c->procID = procID;
	c->visible = visible;
	c->refCon = refCon;
	pstr_to_c(title, c->title, sizeof(c->title));
	c->next = w->controlList;
	w->controlList = ch;
	if (visible)
		Draw1Control(ch);
	return ch;
}

void DisposeControl(ControlHandle ch)
{
	ControlHandle *link;

	if (!ch || !*ch)
		return;
	for (link = &((WindowPeek)(*ch)->owner)->controlList; *link;
	     link = &(**link)->next) {
		if (*link == ch) {
			*link = (**link)->next;
			break;
		}
	}
	DisposeHandle((Handle)ch);
}

void KillControls(WindowPtr wp)
{
	WindowPeek w = (WindowPeek)wp;

	if (!w)
		return;
	while (w->controlList)
		DisposeControl(w->controlList);
}

void Draw1Control(ControlHandle ch)
{
	ControlRecord *c;
	S8Window *sw;
	S8Rect r;
	int state;

	if (!ch || !*ch || !(*ch)->visible || !(*ch)->owner ||
	    !(*ch)->owner->s8_win)
		return;
	c = *ch;
	sw = c->owner->s8_win;
	r = rect_to_s8(&c->rect);
	state = (c->hilite == 255 ? S8_DISABLED : 0) |
		(c->hilite && c->hilite != 255 ? S8_PRESSED : 0) |
		(c->value ? S8_CHECKED : 0);
	if (c->procID == checkBoxProc)
		s8_draw_checkbox(&sw->surface, s8_theme(), r, c->title, state);
	else if (c->procID == radioButProc)
		s8_draw_radio(&sw->surface, s8_theme(), r, c->title, state);
	else
		s8_draw_button(&sw->surface, s8_theme(), r, c->title, state);
	s8_invalidate(sw, r);
}

void DrawControls(WindowPtr wp)
{
	WindowPeek w = (WindowPeek)wp;
	ControlHandle ch;

	if (!w)
		return;
	for (ch = w->controlList; ch; ch = (*ch)->next)
		Draw1Control(ch);
}

void ShowControl(ControlHandle ch)
{
	if (ch && *ch) {
		(*ch)->visible = true;
		Draw1Control(ch);
	}
}

void HideControl(ControlHandle ch)
{
	if (ch && *ch)
		(*ch)->visible = false;
}

int16_t FindControl(Point pt, WindowPtr wp, ControlHandle *out)
{
	WindowPeek w = (WindowPeek)wp;
	ControlHandle ch;

	if (out)
		*out = nil;
	if (!w)
		return 0;
	for (ch = w->controlList; ch; ch = (*ch)->next) {
		if (!(*ch)->visible || (*ch)->hilite == 255)
			continue;
		if (PtInRect(pt, &(*ch)->rect)) {
			if (out)
				*out = ch;
			return (*ch)->procID == pushButProc ? inButton
							    : inCheckBox;
		}
	}
	return 0;
}

int16_t TrackControl(ControlHandle ch, Point pt, ControlActionUPP action)
{
	(void)action;
	if (!ch || !*ch || (*ch)->hilite == 255)
		return 0;
	if (!PtInRect(pt, &(*ch)->rect))
		return 0;
	return (*ch)->procID == pushButProc ? inButton : inCheckBox;
}

void HiliteControl(ControlHandle ch, int16_t h)
{
	if (ch && *ch) {
		(*ch)->hilite = h;
		Draw1Control(ch);
	}
}

void SetControlValue(ControlHandle ch, int16_t v)
{
	if (ch && *ch) {
		(*ch)->value = v;
		Draw1Control(ch);
	}
}

int16_t GetControlValue(ControlHandle ch) { return (ch && *ch) ? (*ch)->value : 0; }
void SetControlMinimum(ControlHandle ch, int16_t v) { if (ch && *ch) (*ch)->min = v; }
int16_t GetControlMinimum(ControlHandle ch) { return (ch && *ch) ? (*ch)->min : 0; }
void SetControlMaximum(ControlHandle ch, int16_t v) { if (ch && *ch) (*ch)->max = v; }
int16_t GetControlMaximum(ControlHandle ch) { return (ch && *ch) ? (*ch)->max : 0; }

void SetControlTitle(ControlHandle ch, ConstStr255Param title)
{
	if (ch && *ch) {
		pstr_to_c(title, (*ch)->title, sizeof((*ch)->title));
		Draw1Control(ch);
	}
}

void GetControlTitle(ControlHandle ch, Str255 title)
{
	c_to_pstr((ch && *ch) ? (*ch)->title : "", title);
}

void MoveControl(ControlHandle ch, int16_t h, int16_t v)
{
	if (ch && *ch)
		OffsetRect(&(*ch)->rect, (int16_t)(h - (*ch)->rect.left),
			   (int16_t)(v - (*ch)->rect.top));
}

void SizeControl(ControlHandle ch, int16_t w, int16_t h)
{
	if (ch && *ch) {
		(*ch)->rect.right = (int16_t)((*ch)->rect.left + w);
		(*ch)->rect.bottom = (int16_t)((*ch)->rect.top + h);
	}
}

void SetControlReference(ControlHandle ch, int32_t d) { if (ch && *ch) (*ch)->refCon = d; }
int32_t GetControlReference(ControlHandle ch) { return (ch && *ch) ? (*ch)->refCon : 0; }

/* ---- Dialog Manager ---- */

void InitDialogs(ProcPtr resumeProc) { (void)resumeProc; ensure_s8(); }

void ParamText(ConstStr255Param p0, ConstStr255Param p1,
	       ConstStr255Param p2, ConstStr255Param p3)
{
	pstr_to_c(p0, param_text[0], sizeof(param_text[0]));
	pstr_to_c(p1, param_text[1], sizeof(param_text[1]));
	pstr_to_c(p2, param_text[2], sizeof(param_text[2]));
	pstr_to_c(p3, param_text[3], sizeof(param_text[3]));
}

static int16_t run_alert(const char *icon, int16_t alertID)
{
	char msg[256];

	snprintf(msg, sizeof(msg), "%s%s%s",
		 param_text[0][0] ? param_text[0] : "Classic Alert",
		 param_text[1][0] ? " " : "", param_text[1]);
	(void)alertID;
	return (int16_t)s8_alert(icon, msg, "OK", 0, 0);
}

int16_t Alert(int16_t id, ProcPtr f) { (void)f; return run_alert("alert_note", id); }
int16_t StopAlert(int16_t id, ProcPtr f) { (void)f; return run_alert("alert_stop", id); }
int16_t NoteAlert(int16_t id, ProcPtr f) { (void)f; return run_alert("alert_note", id); }
int16_t CautionAlert(int16_t id, ProcPtr f) { (void)f; return run_alert("alert_caution", id); }

DialogPtr GetNewDialog(int16_t id, void *storage, WindowPtr behind)
{
	return GetNewWindow(id, storage, behind);
}

void DisposeDialog(DialogPtr d) { DisposeWindow(d); }

void ModalDialog(ProcPtr filterProc, int16_t *itemHit)
{
	(void)filterProc;
	if (itemHit)
		*itemHit = 1;
}

/* ---- TextEdit ---- */

void TEInit(void) {}

TEHandle TENew(const Rect *destRect, const Rect *viewRect)
{
	TEHandle h = (TEHandle)NewHandleClear(sizeof(TERec));

	if (!h || !*h)
		return nil;
	(*h)->destRect = *destRect;
	(*h)->viewRect = *viewRect;
	(*h)->inPort = qd.thePort;
	(*h)->hText = NewHandle(0);
	return h;
}

void TEDispose(TEHandle hTE)
{
	if (!hTE || !*hTE)
		return;
	DisposeHandle((*hTE)->hText);
	DisposeHandle((Handle)hTE);
}

void TESetText(const void *text, int32_t length, TEHandle hTE)
{
	if (!hTE || !*hTE || length < 0)
		return;
	SetHandleSize((*hTE)->hText, length);
	if (length && text)
		memcpy(*(*hTE)->hText, text, (size_t)length);
	(*hTE)->length = length;
	(*hTE)->selStart = (*hTE)->selEnd = length;
}

Handle TEGetText(TEHandle hTE) { return (hTE && *hTE) ? (*hTE)->hText : nil; }
void TEClick(Point pt, Boolean extend, TEHandle hTE) { (void)pt; (void)extend; (void)hTE; }

void TEKey(char key, TEHandle hTE)
{
	TERec *te;

	if (!hTE || !*hTE)
		return;
	te = *hTE;
	if (key == 8) {
		if (te->length > 0) {
			te->length--;
			SetHandleSize(te->hText, te->length);
		}
	} else if (key >= 32 || key == '\r') {
		SetHandleSize(te->hText, te->length + 1);
		(*te->hText)[te->length++] = key;
	}
	te->selStart = te->selEnd = te->length;
	TEUpdate(&te->viewRect, hTE);
}

void TEUpdate(const Rect *rUpdate, TEHandle hTE)
{
	TERec *te;
	GrafPtr saved;
	S8Window *w = 0;
	S8Surface *s;
	char *buf;
	int y;

	(void)rUpdate;
	if (!hTE || !*hTE)
		return;
	te = *hTE;
	saved = qd.thePort;
	qd.thePort = te->inPort;
	s = port_surface(te->inPort, &w);
	if (!s) {
		qd.thePort = saved;
		return;
	}
	EraseRect(&te->viewRect);
	buf = malloc((size_t)te->length + 1);
	if (buf) {
		char *line, *p;

		if (te->length)
			memcpy(buf, *te->hText, (size_t)te->length);
		buf[te->length] = 0;
		y = te->destRect.top + 12;
		p = buf;
		while ((line = strsep(&p, "\r\n"))) {
			MoveTo(te->destRect.left + 2, (int16_t)y);
			DrawText(line, 0, (int16_t)strlen(line));
			y += 14;
		}
		free(buf);
	}
	qd.thePort = saved;
}

void TEIdle(TEHandle hTE) { (void)hTE; }
void TEActivate(TEHandle hTE) { if (hTE && *hTE) (*hTE)->active = 1; }
void TEDeactivate(TEHandle hTE) { if (hTE && *hTE) (*hTE)->active = 0; }

void TESetSelect(int32_t a, int32_t b, TEHandle hTE)
{
	if (hTE && *hTE) {
		(*hTE)->selStart = a;
		(*hTE)->selEnd = b;
	}
}

void TECopy(TEHandle hTE)
{
	if (hTE && *hTE && (*hTE)->length > 0) {
		ZeroScrap();
		PutScrap((*hTE)->length, s8_fourcc('T', 'E', 'X', 'T'),
			 *(*hTE)->hText);
	}
}

void TECut(TEHandle hTE)
{
	TECopy(hTE);
	TEDelete(hTE);
}

void TEPaste(TEHandle hTE)
{
	Handle tmp = NewHandle(0);
	int32_t off = 0, n;

	if (!hTE || !*hTE || !tmp)
		return;
	n = GetScrap(tmp, s8_fourcc('T', 'E', 'X', 'T'), &off);
	if (n > 0) {
		TESetText(*tmp, n, hTE);
		TEUpdate(&(*hTE)->viewRect, hTE);
	}
	DisposeHandle(tmp);
}

void TEDelete(TEHandle hTE)
{
	if (hTE && *hTE) {
		TESetText("", 0, hTE);
		TEUpdate(&(*hTE)->viewRect, hTE);
	}
}

/* ---- Resource Manager ---- */

int16_t OpenResFile(ConstStr255Param fileName)
{
	char path[512];
	uint8_t *rsrc = 0;
	size_t rlen = 0;
	int i;

	pstr_to_c(fileName, path, sizeof(path));
	if (s8_mac_load_forks(path, 0, 0, &rsrc, &rlen, 0) || !rsrc) {
		last_res_err = fnfErr;
		return -1;
	}
	for (i = 1; i < 8; i++) {
		if (!res_files[i].in_use) {
			if (s8_rsrc_parse(rsrc, rlen, &res_files[i].map)) {
				free(rsrc);
				last_res_err = resFNotFound;
				return -1;
			}
			res_files[i].in_use = 1;
			res_files[i].raw = rsrc;
			cur_res_file = i;
			last_res_err = noErr;
			return (int16_t)i;
		}
	}
	free(rsrc);
	last_res_err = resFNotFound;
	return -1;
}

void CloseResFile(int16_t refNum)
{
	if (refNum < 1 || refNum >= 8 || !res_files[refNum].in_use)
		return;
	s8_rsrc_free(&res_files[refNum].map);
	free(res_files[refNum].raw);
	memset(&res_files[refNum], 0, sizeof(res_files[refNum]));
	if (cur_res_file == refNum)
		cur_res_file = 0;
}

int16_t CurResFile(void) { return (int16_t)cur_res_file; }
void UseResFile(int16_t refNum) { if (refNum >= 0 && refNum < 8) cur_res_file = refNum; }

static Handle rsrc_to_handle(const S8Rsrc *r)
{
	Handle h;

	if (!r) {
		last_res_err = resNotFound;
		return nil;
	}
	h = NewHandle((Size)r->size);
	if (h && *h && r->size)
		memcpy(*h, r->data, r->size);
	last_res_err = h ? noErr : memFullErr;
	return h;
}

Handle Get1Resource(ResType t, int16_t id)
{
	if (cur_res_file < 1 || cur_res_file >= 8 ||
	    !res_files[cur_res_file].in_use) {
		last_res_err = resNotFound;
		return nil;
	}
	return rsrc_to_handle(s8_rsrc_find(&res_files[cur_res_file].map, t, id));
}

Handle GetResource(ResType t, int16_t id)
{
	int i;

	if (cur_res_file >= 1 && res_files[cur_res_file].in_use) {
		const S8Rsrc *r = s8_rsrc_find(&res_files[cur_res_file].map, t, id);

		if (r)
			return rsrc_to_handle(r);
	}
	for (i = 7; i >= 1; i--) {
		if (res_files[i].in_use) {
			const S8Rsrc *r = s8_rsrc_find(&res_files[i].map, t, id);

			if (r)
				return rsrc_to_handle(r);
		}
	}
	last_res_err = resNotFound;
	return nil;
}

Handle GetNamedResource(ResType t, ConstStr255Param name)
{
	char cname[64];
	int i;

	pstr_to_c(name, cname, sizeof(cname));
	for (i = 7; i >= 1; i--) {
		if (res_files[i].in_use) {
			const S8Rsrc *r = s8_rsrc_find_named(&res_files[i].map, t, cname);

			if (r)
				return rsrc_to_handle(r);
		}
	}
	last_res_err = resNotFound;
	return nil;
}

int16_t Count1Resources(ResType t)
{
	if (cur_res_file < 1 || !res_files[cur_res_file].in_use)
		return 0;
	return (int16_t)s8_rsrc_count(&res_files[cur_res_file].map, t);
}

int16_t CountResources(ResType t) { return Count1Resources(t); }

Handle GetIndResource(ResType t, int16_t index)
{
	if (cur_res_file < 1 || !res_files[cur_res_file].in_use)
		return nil;
	return rsrc_to_handle(s8_rsrc_ind(&res_files[cur_res_file].map, t, index));
}

void ReleaseResource(Handle h) { DisposeHandle(h); }
void DetachResource(Handle h) { (void)h; }
OSErr ResError(void) { return last_res_err; }

void GetIndString(Str255 out, int16_t id, int16_t index)
{
	Handle h = GetResource(s8_fourcc('S', 'T', 'R', '#'), id);
	const uint8_t *d, *end;
	uint16_t count, i;

	out[0] = 0;
	if (!h || !*h || GetHandleSize(h) < 2 || index < 1) {
		if (h)
			ReleaseResource(h);
		return;
	}
	d = (const uint8_t *)*h;
	end = d + GetHandleSize(h);
	count = s8_be16(d);
	d += 2;
	for (i = 1; i <= count && d < end; i++) {
		uint8_t n = *d++;

		if (d + n > end)
			break;
		if (i == index) {
			out[0] = n;
			memcpy(out + 1, d, n);
			break;
		}
		d += n;
	}
	ReleaseResource(h);
}

/* ---- Scrap Manager ---- */

int32_t ZeroScrap(void)
{
	s8_scrap_set("", 0);
	return noErr;
}

int32_t PutScrap(int32_t length, ResType theType, const void *source)
{
	if (theType == s8_fourcc('T', 'E', 'X', 'T') && source && length >= 0)
		s8_scrap_set((const char *)source, (int)length);
	return noErr;
}

int32_t GetScrap(Handle hDest, ResType theType, int32_t *offset)
{
	int len = 0;
	char *text;

	if (offset)
		*offset = 0;
	if (theType != s8_fourcc('T', 'E', 'X', 'T'))
		return -102;
	text = s8_scrap_get(&len);
	if (!text)
		return -102;
	if (hDest) {
		SetHandleSize(hDest, len);
		if (*hDest && len)
			memcpy(*hDest, text, (size_t)len);
	}
	free(text);
	return len;
}

/* ---- File Manager ---- */

OSErr FSOpen(ConstStr255Param fileName, int16_t vRefNum, int16_t *refNum)
{
	char path[256];
	int fd, i;

	(void)vRefNum;
	pstr_to_c(fileName, path, sizeof(path));
	fd = open(path, O_RDWR | O_CLOEXEC);
	if (fd < 0)
		fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return fnfErr;
	for (i = 1; i < 16; i++) {
		if (!open_fds[i]) {
			open_fds[i] = fd + 1;
			if (refNum)
				*refNum = (int16_t)i;
			return noErr;
		}
	}
	close(fd);
	return ioErr;
}

OSErr FSClose(int16_t refNum)
{
	if (refNum < 1 || refNum >= 16 || !open_fds[refNum])
		return rfNumErr;
	close(open_fds[refNum] - 1);
	open_fds[refNum] = 0;
	return noErr;
}

OSErr FSRead(int16_t refNum, int32_t *count, void *buffPtr)
{
	ssize_t n;

	if (refNum < 1 || refNum >= 16 || !open_fds[refNum] || !count)
		return rfNumErr;
	n = read(open_fds[refNum] - 1, buffPtr, (size_t)*count);
	if (n < 0)
		return ioErr;
	if (n < *count) {
		*count = (int32_t)n;
		return eofErr;
	}
	*count = (int32_t)n;
	return noErr;
}

OSErr FSWrite(int16_t refNum, int32_t *count, const void *buffPtr)
{
	ssize_t n;

	if (refNum < 1 || refNum >= 16 || !open_fds[refNum] || !count)
		return rfNumErr;
	n = write(open_fds[refNum] - 1, buffPtr, (size_t)*count);
	if (n < 0)
		return ioErr;
	*count = (int32_t)n;
	return noErr;
}

OSErr GetEOF(int16_t refNum, int32_t *logEOF)
{
	off_t cur, end;

	if (refNum < 1 || refNum >= 16 || !open_fds[refNum] || !logEOF)
		return rfNumErr;
	cur = lseek(open_fds[refNum] - 1, 0, SEEK_CUR);
	end = lseek(open_fds[refNum] - 1, 0, SEEK_END);
	lseek(open_fds[refNum] - 1, cur, SEEK_SET);
	*logEOF = (int32_t)end;
	return noErr;
}

OSErr SetEOF(int16_t refNum, int32_t logEOF)
{
	if (refNum < 1 || refNum >= 16 || !open_fds[refNum])
		return rfNumErr;
	return ftruncate(open_fds[refNum] - 1, logEOF) ? ioErr : noErr;
}

OSErr GetFPos(int16_t refNum, int32_t *filePos)
{
	if (refNum < 1 || refNum >= 16 || !open_fds[refNum] || !filePos)
		return rfNumErr;
	*filePos = (int32_t)lseek(open_fds[refNum] - 1, 0, SEEK_CUR);
	return noErr;
}

OSErr SetFPos(int16_t refNum, int16_t posMode, int32_t posOff)
{
	int whence = posMode == 2 ? SEEK_END : posMode == 3 ? SEEK_CUR : SEEK_SET;

	if (refNum < 1 || refNum >= 16 || !open_fds[refNum])
		return rfNumErr;
	return lseek(open_fds[refNum] - 1, posOff, whence) < 0 ? eofErr : noErr;
}

OSErr Create(ConstStr255Param fileName, int16_t vRefNum, OSType creator,
	     OSType fileType)
{
	char path[256];
	int fd;

	(void)vRefNum;
	(void)creator;
	(void)fileType;
	pstr_to_c(fileName, path, sizeof(path));
	fd = open(path, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644);
	if (fd < 0)
		return dupFNErr;
	close(fd);
	return noErr;
}

OSErr FSDelete(ConstStr255Param fileName, int16_t vRefNum)
{
	char path[256];

	(void)vRefNum;
	pstr_to_c(fileName, path, sizeof(path));
	return unlink(path) ? fnfErr : noErr;
}

/* ---- OS Utilities & Gestalt ---- */

void InitFonts(void) {}

OSErr Gestalt(OSType selector, int32_t *response)
{
	if (!response)
		return paramErr;
	if (selector == s8_fourcc('s', 'y', 's', 'v')) {
		*response = s8_classic()->sys_ver;
		return noErr;
	}
	if (selector == s8_fourcc('p', 'r', 'o', 'c')) {
		*response = 4;	/* gestalt68030 */
		return noErr;
	}
	if (selector == s8_fourcc('q', 'd', 'r', 'w')) {
		*response = 0x0230;	/* 32-bit QuickDraw */
		return noErr;
	}
	if (selector == s8_fourcc('r', 'a', 'm', ' ')) {
		*response = (int32_t)s8_classic()->mem_kb * 1024;
		return noErr;
	}
	if (selector == s8_fourcc('a', 'p', 'p', 'r')) {
		*response = 1;	/* Appearance Manager present */
		return noErr;
	}
	return gestaltUndefSelectorErr;
}

void NumToString(int32_t theNum, Str255 theString)
{
	char buf[32];

	snprintf(buf, sizeof(buf), "%ld", (long)theNum);
	c_to_pstr(buf, theString);
}

void StringToNum(ConstStr255Param theString, int32_t *theNum)
{
	char buf[64];

	pstr_to_c(theString, buf, sizeof(buf));
	if (theNum)
		*theNum = (int32_t)strtol(buf, 0, 10);
}

Boolean EqualString(ConstStr255Param s1, ConstStr255Param s2,
		    Boolean caseSens, Boolean diacSens)
{
	char a[256], b[256];

	(void)diacSens;
	pstr_to_c(s1, a, sizeof(a));
	pstr_to_c(s2, b, sizeof(b));
	return (caseSens ? strcmp(a, b) : strcasecmp(a, b)) == 0;
}

void GetDateTime(uint32_t *secs)
{
	/* Mac epoch is 1904-01-01 (+2082844800 seconds from Unix epoch). */
	if (secs)
		*secs = (uint32_t)((uint64_t)time(0) + 2082844800ULL);
}

void SecondsToDate(uint32_t s, DateTimeRec *d)
{
	time_t ut = (time_t)((int64_t)s - 2082844800LL);
	struct tm *tm = localtime(&ut);

	if (!d || !tm)
		return;
	d->year = (int16_t)(tm->tm_year + 1900);
	d->month = (int16_t)(tm->tm_mon + 1);
	d->day = (int16_t)tm->tm_mday;
	d->hour = (int16_t)tm->tm_hour;
	d->minute = (int16_t)tm->tm_min;
	d->second = (int16_t)tm->tm_sec;
	d->dayOfWeek = (int16_t)(tm->tm_wday + 1);
}

void Delay(uint32_t numTicks, uint32_t *finalTicks)
{
	usleep(numTicks * 16667u);
	if (finalTicks)
		*finalTicks = mac_ticks();
}

Fixed FixMul(Fixed a, Fixed b)
{
	return (Fixed)(((int64_t)a * (int64_t)b) >> 16);
}

Fixed FixDiv(Fixed x, Fixed y)
{
	if (y == 0)
		return x >= 0 ? 0x7FFFFFFF : (Fixed)0x80000000u;
	return (Fixed)(((int64_t)x << 16) / y);
}

void ExitToShell(void)
{
	while (win_list)
		CloseWindow((WindowPtr)win_list);
	s8_update();
	exit(0);
}
