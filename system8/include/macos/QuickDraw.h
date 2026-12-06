/* SPDX-License-Identifier: GPL-2.0 */
/* Classic Mac OS QuickDraw types, drawing API, and S8 surface rasterizer. */
#ifndef MACOS_QUICKDRAW_H
#define MACOS_QUICKDRAW_H

#include "macos/MacTypes.h"
#include "s8/gfx.h"

typedef struct Pattern {
	uint8_t pat[8];
} Pattern;

typedef struct BitMap {
	Ptr baseAddr;
	int16_t rowBytes;
	Rect bounds;
} BitMap;

typedef struct Cursor {
	uint16_t data[16];
	uint16_t mask[16];
	Point hotSpot;
} Cursor;

typedef struct RGBColor {
	uint16_t red;
	uint16_t green;
	uint16_t blue;
} RGBColor;

typedef struct PenState {
	Point pnLoc;
	Point pnSize;
	int16_t pnMode;
	Pattern pnPat;
} PenState;

typedef struct FontInfo {
	int16_t ascent;
	int16_t descent;
	int16_t widMax;
	int16_t leading;
} FontInfo;

typedef struct Region {
	int16_t rgnSize;
	Rect rgnBBox;
} Region, *RgnPtr, **RgnHandle;

typedef struct GrafPort {
	int16_t device;
	BitMap portBits;
	Rect portRect;
	RgnHandle visRgn;
	RgnHandle clipRgn;
	Pattern bkPat;
	Pattern fillPat;
	Point pnLoc;
	Point pnSize;
	int16_t pnMode;
	Pattern pnPat;
	int16_t pnVis;
	int16_t txFont;
	uint8_t txFace;
	uint8_t filler;
	int16_t txMode;
	int16_t txSize;
	Fixed spExtra;
	int32_t fgColor;
	int32_t bkColor;
	int16_t colrBit;
	int16_t patStretch;
	Handle picSave;
	Handle rgnSave;
	Handle polySave;
	void *grafProcs;
	/* System 8 backing state (not visible to guest 68k structs). */
	void *s8_win;
	uint8_t fg_idx;
	uint8_t bg_idx;
} GrafPort, *GrafPtr;

typedef struct QDGlobals {
	char privates[76];
	int32_t randSeed;
	BitMap screenBits;
	Cursor arrow;
	Pattern dkGray;
	Pattern ltGray;
	Pattern gray;
	Pattern black;
	Pattern white;
	GrafPtr thePort;
} QDGlobals;

/* Transfer modes. */
enum {
	srcCopy		= 0,
	srcOr		= 1,
	srcXor		= 2,
	srcBic		= 3,
	notSrcCopy	= 4,
	notSrcOr	= 5,
	notSrcXor	= 6,
	notSrcBic	= 7,
	patCopy		= 8,
	patOr		= 9,
	patXor		= 10,
	patBic		= 11,
	notPatCopy	= 12,
	notPatOr	= 13,
	notPatXor	= 14,
	notPatBic	= 15,
};

/* Classic 8-color QuickDraw constants. */
enum {
	blackColor	= 33,
	whiteColor	= 30,
	redColor	= 205,
	greenColor	= 341,
	blueColor	= 409,
	cyanColor	= 273,
	magentaColor	= 137,
	yellowColor	= 69,
};

/* Classic text styles (Style). */
enum {
	normal		= 0x00,
	bold		= 0x01,
	italic		= 0x02,
	underline	= 0x04,
	outline		= 0x08,
	shadow		= 0x10,
};

/* Standard font numbers. */
enum {
	systemFont	= 0,
	applFont	= 1,
	geneva		= 3,
	monaco		= 4,
	chicago		= 0,
};

/* Standard 8x8 Macintosh patterns. */
extern const Pattern s8_qd_pat_white;
extern const Pattern s8_qd_pat_ltgray;
extern const Pattern s8_qd_pat_gray;
extern const Pattern s8_qd_pat_dkgray;
extern const Pattern s8_qd_pat_black;

/* Shared low-level QuickDraw rasterizer over S8Surface (used by both
 * libmacos and the 68k Classic binary runner). */
uint8_t s8_qd_color_to_idx(int32_t qd_color);
uint8_t s8_qd_rgb_to_idx(uint16_t r, uint16_t g, uint16_t b);
int s8_qd_style_to_s8(uint8_t txFace);
const S8Font *s8_qd_font(int16_t txFont, int16_t txSize, int *scale_out);

void s8_qd_put_pixel(S8Surface *s, int x, int y, int mode, const uint8_t pat[8],
		     uint8_t fg, uint8_t bg);
void s8_qd_fill_rect(S8Surface *s, S8Rect r, int mode, const uint8_t pat[8],
		     uint8_t fg, uint8_t bg);
void s8_qd_frame_rect(S8Surface *s, S8Rect r, int pw, int ph, int mode,
		      const uint8_t pat[8], uint8_t fg, uint8_t bg);
void s8_qd_invert_rect(S8Surface *s, S8Rect r);
void s8_qd_line(S8Surface *s, int x0, int y0, int x1, int y1, int pw, int ph,
		int mode, const uint8_t pat[8], uint8_t fg, uint8_t bg);
void s8_qd_oval(S8Surface *s, S8Rect r, int filled, int pw, int ph, int mode,
		const uint8_t pat[8], uint8_t fg, uint8_t bg);
void s8_qd_round_rect(S8Surface *s, S8Rect r, int oval_w, int oval_h,
		      int filled, int pw, int ph, int mode,
		      const uint8_t pat[8], uint8_t fg, uint8_t bg);
void s8_qd_arc(S8Surface *s, S8Rect r, int start_deg, int arc_deg, int filled,
	       int pw, int ph, int mode, const uint8_t pat[8],
	       uint8_t fg, uint8_t bg);
void s8_qd_copybits_1bpp(S8Surface *dst, S8Rect dst_r,
			 const uint8_t *src_bits, int src_rowbytes,
			 S8Rect src_bounds, S8Rect src_r, int mode,
			 uint8_t fg, uint8_t bg);
void s8_qd_scroll_rect(S8Surface *s, S8Rect r, int dh, int dv,
		       const uint8_t bk_pat[8], uint8_t fg, uint8_t bg);

/* Classic Mac OS QuickDraw C API. */
extern QDGlobals qd;

void InitGraf(void *globalPtr);
void OpenPort(GrafPtr port);
void InitPort(GrafPtr port);
void ClosePort(GrafPtr port);
void SetPort(GrafPtr port);
void GetPort(GrafPtr *port);
void PortSize(int16_t width, int16_t height);
void MovePortTo(int16_t leftGlobal, int16_t topGlobal);
void ClipRect(const Rect *r);
void GetClip(RgnHandle rgn);
void SetClip(RgnHandle rgn);

void PenNormal(void);
void PenSize(int16_t width, int16_t height);
void PenMode(int16_t mode);
void PenPat(const Pattern *pat);
void BackPat(const Pattern *pat);
void GetPen(Point *pt);
void GetPenState(PenState *pnState);
void SetPenState(const PenState *pnState);
void HidePen(void);
void ShowPen(void);

void MoveTo(int16_t h, int16_t v);
void Move(int16_t dh, int16_t dv);
void LineTo(int16_t h, int16_t v);
void Line(int16_t dh, int16_t dv);

void SetRect(Rect *r, int16_t left, int16_t top, int16_t right, int16_t bottom);
void OffsetRect(Rect *r, int16_t dh, int16_t dv);
void InsetRect(Rect *r, int16_t dh, int16_t dv);
Boolean SectRect(const Rect *src1, const Rect *src2, Rect *dstRect);
void UnionRect(const Rect *src1, const Rect *src2, Rect *dstRect);
Boolean PtInRect(Point pt, const Rect *r);
Boolean EqualRect(const Rect *rect1, const Rect *rect2);
Boolean EmptyRect(const Rect *r);

void FrameRect(const Rect *r);
void PaintRect(const Rect *r);
void EraseRect(const Rect *r);
void InvertRect(const Rect *r);
void FillRect(const Rect *r, const Pattern *pat);

void FrameRoundRect(const Rect *r, int16_t ovalWidth, int16_t ovalHeight);
void PaintRoundRect(const Rect *r, int16_t ovalWidth, int16_t ovalHeight);
void EraseRoundRect(const Rect *r, int16_t ovalWidth, int16_t ovalHeight);
void InvertRoundRect(const Rect *r, int16_t ovalWidth, int16_t ovalHeight);
void FillRoundRect(const Rect *r, int16_t ovalWidth, int16_t ovalHeight,
		   const Pattern *pat);

void FrameOval(const Rect *r);
void PaintOval(const Rect *r);
void EraseOval(const Rect *r);
void InvertOval(const Rect *r);
void FillOval(const Rect *r, const Pattern *pat);

void FrameArc(const Rect *r, int16_t startAngle, int16_t arcAngle);
void PaintArc(const Rect *r, int16_t startAngle, int16_t arcAngle);
void EraseArc(const Rect *r, int16_t startAngle, int16_t arcAngle);
void FillArc(const Rect *r, int16_t startAngle, int16_t arcAngle,
	     const Pattern *pat);

RgnHandle NewRgn(void);
void DisposeRgn(RgnHandle rgn);
void SetEmptyRgn(RgnHandle rgn);
void RectRgn(RgnHandle rgn, const Rect *r);
void SetRectRgn(RgnHandle rgn, int16_t left, int16_t top, int16_t right,
		int16_t bottom);
void CopyRgn(RgnHandle srcRgn, RgnHandle dstRgn);
void OffsetRgn(RgnHandle rgn, int16_t dh, int16_t dv);
void InsetRgn(RgnHandle rgn, int16_t dh, int16_t dv);
Boolean PtInRgn(Point pt, RgnHandle rgn);
Boolean EmptyRgn(RgnHandle rgn);

void TextFont(int16_t font);
void TextFace(uint8_t face);
void TextMode(int16_t mode);
void TextSize(int16_t size);
void DrawChar(char ch);
void DrawString(ConstStr255Param s);
void DrawText(const void *textBuf, int16_t firstByte, int16_t byteCount);
int16_t CharWidth(char ch);
int16_t StringWidth(ConstStr255Param s);
int16_t TextWidth(const void *textBuf, int16_t firstByte, int16_t byteCount);
void GetFontInfo(FontInfo *info);

void ForeColor(int32_t color);
void BackColor(int32_t color);
void RGBForeColor(const RGBColor *color);
void RGBBackColor(const RGBColor *color);
void CopyBits(const BitMap *srcBits, const BitMap *dstBits,
	      const Rect *srcRect, const Rect *dstRect, int16_t mode,
	      RgnHandle maskRgn);
void ScrollRect(const Rect *r, int16_t dh, int16_t dv, RgnHandle updateRgn);
void LocalToGlobal(Point *pt);
void GlobalToLocal(Point *pt);
void InitCursor(void);
void SetCursor(const Cursor *crsr);
void HideCursor(void);
void ShowCursor(void);
int16_t Random(void);

#endif
