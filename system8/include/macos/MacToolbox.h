/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Classic Mac OS Toolbox C API (Carbon-like source compatibility for System 8).
 *
 * Programs written against these headers compile natively for Linux/m68k or
 * the host machine, link with libmacos.a and libs8.a, and run as ordinary
 * System 8 applications with Platinum windows, shared menus and clipboard,
 * while honoring the Classic control panel's On/Off toggle.
 */
#ifndef MACOS_MACTOOLBOX_H
#define MACOS_MACTOOLBOX_H

#include "macos/MacTypes.h"
#include "macos/QuickDraw.h"

/* ---- Window Manager ---- */

enum {
	documentProc	= 0,
	dBoxProc	= 1,
	plainDBox	= 2,
	altDBoxProc	= 3,
	noGrowDocProc	= 4,
	movableDBoxProc	= 5,
	zoomDocProc	= 8,
	zoomNoGrow	= 12,
	rDocProc	= 16,
};

enum {
	inDesk		= 0,
	inMenuBar	= 1,
	inSysWindow	= 2,
	inContent	= 3,
	inDrag		= 4,
	inGrow		= 5,
	inGoAway	= 6,
	inZoomIn	= 7,
	inZoomOut	= 8,
};

typedef struct WindowRecord WindowRecord;
typedef WindowRecord *WindowPeek;
typedef GrafPtr WindowPtr;
typedef WindowPtr DialogPtr;

typedef struct ControlRecord ControlRecord;
typedef ControlRecord *ControlPtr;
typedef ControlPtr *ControlHandle;

struct WindowRecord {
	GrafPort port;
	int16_t windowKind;
	Boolean visible;
	Boolean hilited;
	Boolean goAwayFlag;
	Boolean spareFlag;
	RgnHandle strucRgn;
	RgnHandle contRgn;
	RgnHandle updateRgn;
	Handle windowDefProc;
	Handle dataHandle;
	Handle titleHandle;
	int16_t titleWidth;
	ControlHandle controlList;
	WindowPeek nextWindow;
	Handle windowPic;
	int32_t refCon;
	int16_t procID;
	int needs_update;
};

void InitWindows(void);
WindowPtr NewWindow(void *wStorage, const Rect *boundsRect,
		    ConstStr255Param title, Boolean visible, int16_t theProc,
		    WindowPtr behind, Boolean goAwayFlag, int32_t refCon);
WindowPtr NewCWindow(void *wStorage, const Rect *boundsRect,
		     ConstStr255Param title, Boolean visible, int16_t theProc,
		     WindowPtr behind, Boolean goAwayFlag, int32_t refCon);
WindowPtr GetNewWindow(int16_t windowID, void *wStorage, WindowPtr behind);
void DisposeWindow(WindowPtr theWindow);
void CloseWindow(WindowPtr theWindow);
void ShowWindow(WindowPtr theWindow);
void HideWindow(WindowPtr theWindow);
void SelectWindow(WindowPtr theWindow);
WindowPtr FrontWindow(void);
void BringToFront(WindowPtr theWindow);
void SendBehind(WindowPtr theWindow, WindowPtr behindWindow);
void SetWTitle(WindowPtr theWindow, ConstStr255Param title);
void GetWTitle(WindowPtr theWindow, Str255 title);
void MoveWindow(WindowPtr theWindow, int16_t hGlobal, int16_t vGlobal,
		Boolean front);
void SizeWindow(WindowPtr theWindow, int16_t w, int16_t h, Boolean fUpdate);
void BeginUpdate(WindowPtr theWindow);
void EndUpdate(WindowPtr theWindow);
void InvalRect(const Rect *badRect);
void ValidRect(const Rect *goodRect);
void InvalRgn(RgnHandle badRgn);
void ValidRgn(RgnHandle goodRgn);
int16_t FindWindow(Point thePoint, WindowPtr *theWindow);
void DragWindow(WindowPtr theWindow, Point startPt, const Rect *boundsRect);
int32_t GrowWindow(WindowPtr theWindow, Point startPt, const Rect *bBox);
Boolean TrackGoAway(WindowPtr theWindow, Point thePt);
Boolean TrackBox(WindowPtr theWindow, Point thePt, int16_t partCode);
void ZoomWindow(WindowPtr theWindow, int16_t partCode, Boolean front);
void SetWRefCon(WindowPtr theWindow, int32_t data);
int32_t GetWRefCon(WindowPtr theWindow);
void DrawGrowIcon(WindowPtr theWindow);
void HiliteWindow(WindowPtr theWindow, Boolean fHilite);

/* ---- Event Manager ---- */

enum {
	nullEvent	= 0,
	mouseDown	= 1,
	mouseUp		= 2,
	keyDown		= 3,
	keyUp		= 4,
	autoKey		= 5,
	updateEvt	= 6,
	diskEvt		= 7,
	activateEvt	= 8,
	osEvt		= 15,
};

enum {
	mDownMask	= 1 << mouseDown,
	mUpMask		= 1 << mouseUp,
	keyDownMask	= 1 << keyDown,
	keyUpMask	= 1 << keyUp,
	autoKeyMask	= 1 << autoKey,
	updateMask	= 1 << updateEvt,
	diskMask	= 1 << diskEvt,
	activMask	= 1 << activateEvt,
	osMask		= 1 << osEvt,
	everyEvent	= 0xFFFF,
};

enum {
	activeFlag	= 0x0001,
	btnState	= 0x0080,
	cmdKey		= 0x0100,
	shiftKey	= 0x0200,
	alphaLock	= 0x0400,
	optionKey	= 0x0800,
	controlKey	= 0x1000,
};

enum {
	charCodeMask	= 0x000000FF,
	keyCodeMask	= 0x0000FF00,
};

typedef struct EventRecord {
	uint16_t what;
	uint32_t message;
	uint32_t when;
	Point where;
	uint16_t modifiers;
} EventRecord;

Boolean WaitNextEvent(uint16_t eventMask, EventRecord *theEvent,
		      uint32_t sleep, RgnHandle mouseRgn);
Boolean GetNextEvent(uint16_t eventMask, EventRecord *theEvent);
Boolean EventAvail(uint16_t eventMask, EventRecord *theEvent);
void FlushEvents(uint16_t whichMask, uint16_t stopMask);
void GetMouse(Point *mouseLoc);
Boolean Button(void);
Boolean StillDown(void);
Boolean WaitMouseUp(void);
uint32_t TickCount(void);
void SysBeep(int16_t duration);
void SystemTask(void);
void SystemClick(const EventRecord *theEvent, WindowPtr theWindow);

/* ---- Menu Manager ---- */

typedef struct MenuInfo MenuInfo;
typedef MenuInfo *MenuPtr;
typedef MenuPtr *MenuHandle;

void InitMenus(void);
MenuHandle NewMenu(int16_t menuID, ConstStr255Param menuTitle);
MenuHandle GetMenu(int16_t resourceID);
void DisposeMenu(MenuHandle theMenu);
void AppendMenu(MenuHandle menu, ConstStr255Param data);
void InsertMenuItem(MenuHandle theMenu, ConstStr255Param itemString,
		    int16_t afterItem);
void DeleteMenuItem(MenuHandle theMenu, int16_t item);
void InsertMenu(MenuHandle theMenu, int16_t beforeID);
void DeleteMenu(int16_t menuID);
void ClearMenuBar(void);
Handle GetNewMBar(int16_t menuBarID);
void SetMenuBar(Handle menuList);
void DrawMenuBar(void);
int32_t MenuSelect(Point startPt);
int32_t MenuKey(char ch);
void HiliteMenu(int16_t menuID);
void EnableItem(MenuHandle theMenu, int16_t item);
void DisableItem(MenuHandle theMenu, int16_t item);
void CheckItem(MenuHandle theMenu, int16_t item, Boolean checked);
void SetItemMark(MenuHandle theMenu, int16_t item, int16_t markChar);
void SetMenuItemText(MenuHandle theMenu, int16_t item,
		     ConstStr255Param itemString);
void GetMenuItemText(MenuHandle theMenu, int16_t item, Str255 itemString);
int16_t CountMItems(MenuHandle theMenu);
MenuHandle GetMenuHandle(int16_t menuID);
void AppendResMenu(MenuHandle theMenu, ResType theType);

/* ---- Control Manager ---- */

enum {
	pushButProc	= 0,
	checkBoxProc	= 1,
	radioButProc	= 2,
	scrollBarProc	= 16,
};

enum {
	inButton	= 10,
	inCheckBox	= 11,
	inUpButton	= 20,
	inDownButton	= 21,
	inPageUp	= 22,
	inPageDown	= 23,
	inThumb		= 129,
};

typedef void (*ControlActionUPP)(ControlHandle theControl, int16_t partCode);

ControlHandle NewControl(WindowPtr theWindow, const Rect *boundsRect,
			 ConstStr255Param title, Boolean visible,
			 int16_t value, int16_t min, int16_t max,
			 int16_t procID, int32_t refCon);
void DisposeControl(ControlHandle theControl);
void KillControls(WindowPtr theWindow);
void ShowControl(ControlHandle theControl);
void HideControl(ControlHandle theControl);
void DrawControls(WindowPtr theWindow);
void Draw1Control(ControlHandle theControl);
int16_t FindControl(Point thePoint, WindowPtr theWindow,
		    ControlHandle *theControl);
int16_t TrackControl(ControlHandle theControl, Point thePoint,
		     ControlActionUPP actionProc);
void HiliteControl(ControlHandle theControl, int16_t hiliteState);
void SetControlValue(ControlHandle theControl, int16_t theValue);
int16_t GetControlValue(ControlHandle theControl);
void SetControlMinimum(ControlHandle theControl, int16_t minValue);
int16_t GetControlMinimum(ControlHandle theControl);
void SetControlMaximum(ControlHandle theControl, int16_t maxValue);
int16_t GetControlMaximum(ControlHandle theControl);
void SetControlTitle(ControlHandle theControl, ConstStr255Param title);
void GetControlTitle(ControlHandle theControl, Str255 title);
void MoveControl(ControlHandle theControl, int16_t h, int16_t v);
void SizeControl(ControlHandle theControl, int16_t w, int16_t h);
void SetControlReference(ControlHandle theControl, int32_t data);
int32_t GetControlReference(ControlHandle theControl);

/* ---- Dialog Manager ---- */

void InitDialogs(ProcPtr resumeProc);
void ParamText(ConstStr255Param param0, ConstStr255Param param1,
	       ConstStr255Param param2, ConstStr255Param param3);
int16_t Alert(int16_t alertID, ProcPtr filterProc);
int16_t StopAlert(int16_t alertID, ProcPtr filterProc);
int16_t NoteAlert(int16_t alertID, ProcPtr filterProc);
int16_t CautionAlert(int16_t alertID, ProcPtr filterProc);
DialogPtr GetNewDialog(int16_t dialogID, void *dStorage, WindowPtr behind);
void DisposeDialog(DialogPtr theDialog);
void ModalDialog(ProcPtr filterProc, int16_t *itemHit);

/* ---- TextEdit ---- */

typedef struct TERec TERec;
typedef TERec *TEPtr;
typedef TEPtr *TEHandle;

void TEInit(void);
TEHandle TENew(const Rect *destRect, const Rect *viewRect);
void TEDispose(TEHandle hTE);
void TESetText(const void *text, int32_t length, TEHandle hTE);
Handle TEGetText(TEHandle hTE);
void TEClick(Point pt, Boolean extend, TEHandle hTE);
void TEKey(char key, TEHandle hTE);
void TEUpdate(const Rect *rUpdate, TEHandle hTE);
void TEIdle(TEHandle hTE);
void TEActivate(TEHandle hTE);
void TEDeactivate(TEHandle hTE);
void TESetSelect(int32_t selStart, int32_t selEnd, TEHandle hTE);
void TECut(TEHandle hTE);
void TECopy(TEHandle hTE);
void TEPaste(TEHandle hTE);
void TEDelete(TEHandle hTE);

/* ---- Memory Manager ---- */

Ptr NewPtr(Size byteCount);
Ptr NewPtrClear(Size byteCount);
void DisposePtr(Ptr p);
Size GetPtrSize(Ptr p);
void SetPtrSize(Ptr p, Size newSize);
Handle NewHandle(Size byteCount);
Handle NewHandleClear(Size byteCount);
void DisposeHandle(Handle h);
Size GetHandleSize(Handle h);
void SetHandleSize(Handle h, Size newSize);
void HLock(Handle h);
void HUnlock(Handle h);
void HPurge(Handle h);
void HNoPurge(Handle h);
SignedByte HGetState(Handle h);
void HSetState(Handle h, SignedByte flags);
void BlockMove(const void *srcPtr, void *destPtr, Size byteCount);
void BlockMoveData(const void *srcPtr, void *destPtr, Size byteCount);
int32_t FreeMem(void);
Size MaxBlock(void);
void MaxApplZone(void);
void MoreMasters(void);
OSErr MemError(void);

/* ---- Resource Manager ---- */

int16_t OpenResFile(ConstStr255Param fileName);
void CloseResFile(int16_t refNum);
int16_t CurResFile(void);
void UseResFile(int16_t refNum);
Handle GetResource(ResType theType, int16_t theID);
Handle Get1Resource(ResType theType, int16_t theID);
Handle GetNamedResource(ResType theType, ConstStr255Param name);
int16_t CountResources(ResType theType);
int16_t Count1Resources(ResType theType);
Handle GetIndResource(ResType theType, int16_t index);
void ReleaseResource(Handle theResource);
void DetachResource(Handle theResource);
OSErr ResError(void);
void GetIndString(Str255 theString, int16_t strListID, int16_t index);

/* ---- Scrap Manager ---- */

int32_t ZeroScrap(void);
int32_t PutScrap(int32_t length, ResType theType, const void *source);
int32_t GetScrap(Handle hDest, ResType theType, int32_t *offset);

/* ---- File Manager ---- */

OSErr FSOpen(ConstStr255Param fileName, int16_t vRefNum, int16_t *refNum);
OSErr FSClose(int16_t refNum);
OSErr FSRead(int16_t refNum, int32_t *count, void *buffPtr);
OSErr FSWrite(int16_t refNum, int32_t *count, const void *buffPtr);
OSErr GetEOF(int16_t refNum, int32_t *logEOF);
OSErr SetEOF(int16_t refNum, int32_t logEOF);
OSErr GetFPos(int16_t refNum, int32_t *filePos);
OSErr SetFPos(int16_t refNum, int16_t posMode, int32_t posOff);
OSErr Create(ConstStr255Param fileName, int16_t vRefNum, OSType creator,
	     OSType fileType);
OSErr FSDelete(ConstStr255Param fileName, int16_t vRefNum);

/* ---- OS Utilities & Gestalt ---- */

typedef struct DateTimeRec {
	int16_t year;
	int16_t month;
	int16_t day;
	int16_t hour;
	int16_t minute;
	int16_t second;
	int16_t dayOfWeek;
} DateTimeRec;

void InitFonts(void);
OSErr Gestalt(OSType selector, int32_t *response);
void NumToString(int32_t theNum, Str255 theString);
void StringToNum(ConstStr255Param theString, int32_t *theNum);
Boolean EqualString(ConstStr255Param str1, ConstStr255Param str2,
		    Boolean caseSensitive, Boolean diacSensitive);
void GetDateTime(uint32_t *secs);
void SecondsToDate(uint32_t s, DateTimeRec *d);
void Delay(uint32_t numTicks, uint32_t *finalTicks);
Fixed FixMul(Fixed a, Fixed b);
Fixed FixDiv(Fixed x, Fixed y);
void ExitToShell(void);

/* Optional System 8 helper: gives a native C Toolbox program its app name
 * before InitGraf() connects to the window server. */
void MacToolboxInitApp(const char *name, const char *icon);

#endif
