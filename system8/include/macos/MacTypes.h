/* SPDX-License-Identifier: GPL-2.0 */
/* Classic Mac OS fundamental types and error codes. */
#ifndef MACOS_MACTYPES_H
#define MACOS_MACTYPES_H

#include <stddef.h>
#include <stdint.h>

typedef uint8_t Boolean;
typedef uint8_t Byte;
typedef int8_t SignedByte;
typedef int16_t OSErr;
typedef int32_t OSStatus;
typedef uint32_t OSType;
typedef uint32_t FourCharCode;
typedef uint32_t ResType;
typedef int32_t Fixed;
typedef int32_t Size;
typedef char *Ptr;
typedef Ptr *Handle;
typedef unsigned char Str255[256];
typedef unsigned char Str63[64];
typedef unsigned char Str31[32];
typedef unsigned char Str15[16];
typedef unsigned char *StringPtr;
typedef const unsigned char *ConstStr255Param;
typedef void (*ProcPtr)(void);

#ifndef nil
#define nil ((void *)0)
#endif
#ifndef true
#define true 1
#endif
#ifndef false
#define false 0
#endif

/* Classic Mac OS vertical-then-horizontal coordinate order. */
typedef struct Point {
	int16_t v;
	int16_t h;
} Point;

typedef struct Rect {
	int16_t top;
	int16_t left;
	int16_t bottom;
	int16_t right;
} Rect;

/* Standard error codes (Inside Macintosh). */
enum {
	noErr		= 0,
	paramErr	= -50,
	eofErr		= -39,
	fnOpnErr	= -38,
	bdNamErr	= -37,
	ioErr		= -36,
	nsvErr		= -35,
	dskFulErr	= -34,
	dirFulErr	= -33,
	fnfErr		= -43,
	wPrErr		= -44,
	fLckdErr	= -45,
	vLckdErr	= -46,
	fBsyErr		= -47,
	dupFNErr	= -48,
	opWrErr		= -49,
	rfNumErr	= -51,
	permErr		= -54,
	memFullErr	= -108,
	nilHandleErr	= -109,
	memWZErr	= -111,
	memPurErr	= -112,
	resNotFound	= -192,
	resFNotFound	= -193,
	addResFailed	= -194,
	rmvResFailed	= -196,
	unimpErr	= -4,
	gestaltUnknownErr = -5550,
	gestaltUndefSelectorErr = -5551,
};

static inline int16_t HiWord(int32_t x) { return (int16_t)((uint32_t)x >> 16); }
static inline int16_t LoWord(int32_t x) { return (int16_t)(x & 0xFFFF); }

unsigned char *c2pstr(char *s);
char *p2cstr(unsigned char *s);

#endif
