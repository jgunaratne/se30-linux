/* SPDX-License-Identifier: GPL-2.0 */
/*
 * What a program and the window server say to each other.
 *
 * They talk over a Unix socket of the kind that keeps messages whole
 * (SOCK_SEQPACKET), so one read is one message. Every message starts with
 * an S8Header. Both ends are built by the same compiler for the same
 * machine, so the structures go over as they are.
 *
 * A window's picture is memory the two share: the program makes it (a file
 * that exists only in memory), draws into it one byte per pixel, and passes
 * the file along with the message that mentions it. The server only reads.
 */
#ifndef S8_PROTO_H
#define S8_PROTO_H

#include <stdint.h>

#include "s8/theme.h"

#define S8_PROTO_VERSION	6
#define S8_SOCKET_ENV		"S8_SOCKET"
#define S8_SOCKET_DEFAULT	"/tmp/.system8"
#define S8_MAX_MSG		8192
#define S8_NAME_MAX		32
#define S8_TITLE_MAX		64
#define S8_PATH_MAX		256
#define S8_TEXT_MAX		256
#define S8_SCRAP_MAX		(S8_MAX_MSG - 16)
#define S8_DRAG_RECTS		24

typedef struct {
	uint16_t type;
	uint16_t size;		/* of the whole message */
} S8Header;

/* Kinds of window. */
enum {
	S8_WIN_DOCUMENT,	/* title bar; what its boxes are is in flags */
	S8_WIN_DIALOG,		/* title bar, can be moved, nothing else */
	S8_WIN_ALERT,		/* a heavy border and no title: must be answered */
	S8_WIN_PLAIN,		/* a thin border and a shadow */
	S8_WIN_DESKTOP,		/* the whole screen, behind everything */
	S8_WIN_BARE,		/* nothing but its picture */
};

/* Window flags. */
#define S8_WF_CLOSE		0x0001	/* has a close box */
#define S8_WF_ZOOM		0x0002	/* has a zoom box */
#define S8_WF_COLLAPSE		0x0004	/* has a box that rolls it up */
#define S8_WF_GROW		0x0008	/* has a size box */
#define S8_WF_MODAL		0x0010	/* its program's other windows wait */
#define S8_WF_CLICK_THROUGH	0x0020	/* the click that brings it forward
					 * is also passed to it */
#define S8_WF_CENTER		0x0040	/* the server places it mid-screen */
#define S8_WF_HIDDEN		0x0080	/* made without being shown */
#define S8_WF_FLOAT		0x0100	/* stays above ordinary windows */

#define S8_POS_AUTO		(-32768) /* x or y: let the server choose */

/* Modifier keys. */
#define S8_MOD_SHIFT		0x01
#define S8_MOD_CTRL		0x02
#define S8_MOD_OPTION		0x04
#define S8_MOD_CMD		0x08
#define S8_MOD_CAPS		0x10

/* Keys that are not characters. Characters come as Unicode in ch. */
enum {
	S8_KEY_NONE,
	S8_KEY_RETURN,
	S8_KEY_ENTER,
	S8_KEY_TAB,
	S8_KEY_ESCAPE,
	S8_KEY_BACKSPACE,	/* the big Delete key */
	S8_KEY_DELETE,		/* forward delete */
	S8_KEY_LEFT,
	S8_KEY_RIGHT,
	S8_KEY_UP,
	S8_KEY_DOWN,
	S8_KEY_HOME,
	S8_KEY_END,
	S8_KEY_PAGE_UP,
	S8_KEY_PAGE_DOWN,
	S8_KEY_F1,		/* F1..F12 follow in order */
	S8_KEY_F12 = S8_KEY_F1 + 11,
};

/* Pointer shapes. */
enum {
	S8_CURSOR_ARROW,
	S8_CURSOR_IBEAM,
	S8_CURSOR_WATCH,
	S8_CURSOR_CROSS,
	S8_CURSOR_HAND,
	S8_CURSOR_COUNT,
};

/* Menu item flags. */
#define S8_MI_DISABLED		0x01
#define S8_MI_CHECKED		0x02
#define S8_MI_SEPARATOR		0x04
#define S8_MI_BOLD		0x08

/* Program flags, in S8Hello. */
#define S8_APP_FINDER		0x01	/* owns the desktop; gets told about
					 * "About This Computer" and the like */
#define S8_APP_RAW_CTRL		0x02	/* Control is not a second Command */
#define S8_APP_HIDDEN		0x04	/* not listed among the programs */
#define S8_APP_CLASSIC		0x08	/* classic 68k Mac OS compatibility */

/* Mac OS Classic compatibility settings. */
#define S8_CLASSIC_MEM_MIN	256
#define S8_CLASSIC_MEM_DEFAULT	1024
#define S8_CLASSIC_MEM_MAX	4096
#define S8_CLASSIC_SYS_71	0x0710
#define S8_CLASSIC_SYS_755	0x0755
#define S8_CLASSIC_SYS_80	0x0800

enum {
	S8_CLASSIC_APPLY,	/* apply settings (quits classic apps if off) */
	S8_CLASSIC_STOP,	/* quit all running classic apps */
};

typedef struct {
	uint8_t enabled;	/* 1: classic Mac OS binaries/API enabled */
	uint8_t reserved[3];
	uint16_t mem_kb;	/* RAM allocated per classic app, in KB */
	uint16_t sys_ver;	/* Mac OS version reported to Gestalt */
} S8ClassicCfg;

/* Sound settings: classic Macintosh 0..7 speaker volume and alert sound. */
#define S8_SOUND_VOL_MIN	0
#define S8_SOUND_VOL_MAX	7
#define S8_SOUND_VOL_DEFAULT	5
#define S8_SOUND_NAME_MAX	32
#define S8_SOUNDS_MAX		24
#define S8_SOUND_PCM_MAX	1024

enum {
	S8_SOUND_APPLY,		/* update volume / mute / alert sound */
	S8_SOUND_PREVIEW,	/* update settings and play the alert sound */
};

typedef struct {
	uint8_t volume;			/* 0 (mute) .. 7 (loudest) */
	uint8_t muted;			/* 1 if muted */
	uint8_t hw_available;		/* 1 if audio output backend is active */
	uint8_t pad;
	char alert[S8_SOUND_NAME_MAX];	/* selected alert sound name */
} S8SoundCfg;

/* ---- from a program to the server ---- */
enum {
	S8_C_HELLO = 1,
	S8_C_WINDOW_NEW,	/* S8WindowNew, with the picture's file */
	S8_C_WINDOW_FREE,	/* S8WindowRef */
	S8_C_WINDOW_SHOW,	/* S8WindowShow */
	S8_C_WINDOW_FRONT,	/* S8WindowRef */
	S8_C_WINDOW_TITLE,	/* S8WindowTitle */
	S8_C_WINDOW_PLACE,	/* S8WindowPlace, maybe with a new file */
	S8_C_WINDOW_DAMAGE,	/* S8WindowDamage: this part was redrawn */
	S8_C_WINDOW_LIMITS,	/* S8WindowLimits */
	S8_C_MENUS,		/* S8Menus, then the menus */
	S8_C_POPUP,		/* S8Popup, then its items */
	S8_C_CURSOR,		/* S8CursorSet */
	S8_C_DRAG,		/* S8Drag: outlines follow the pointer */
	S8_C_BEEP,		/* S8Header alone */
	S8_C_ZOOM,		/* S8Zoom: rectangles growing or shrinking */
	S8_C_LAUNCH,		/* S8Launch */
	S8_C_SEND,		/* S8AppEvent, to the program named in it */
	S8_C_LOOK,		/* S8LookSet */
	S8_C_SHUT_DOWN,		/* S8ShutDown */
	S8_C_PONG,		/* S8Ping, sent back */
	S8_C_APPS,		/* S8Header alone; answered by S8_S_APPS */
	S8_C_SCRAP_SET,		/* S8Scrap: put text on the clipboard */
	S8_C_SCRAP_GET,		/* S8Header alone; answered by S8_S_SCRAP */
	S8_C_CLASSIC_SET,	/* S8ClassicSet */
	S8_C_SOUND_SET,		/* S8SoundSet */
	S8_C_SOUND_LIST,	/* S8Header alone; answered by S8_S_SOUND_LIST */
	S8_C_SOUND_PLAY,	/* S8SoundPlay */
	S8_C_SOUND_PCM,		/* S8SoundPcm: 22257 Hz 8-bit u8 mono PCM */
};

/* ---- from the server to a program ---- */
enum {
	S8_S_WELCOME = 64,
	S8_S_MOUSE,		/* S8Mouse */
	S8_S_KEY,		/* S8Key */
	S8_S_WINDOW,		/* S8WindowEvent */
	S8_S_MENU,		/* S8MenuPick */
	S8_S_APP,		/* S8AppEvent */
	S8_S_LOOK,		/* S8Look */
	S8_S_DRAG,		/* S8DragEvent */
	S8_S_PING,		/* S8Ping */
	S8_S_APPS,		/* S8Apps */
	S8_S_SCRAP,		/* S8Scrap */
	S8_S_CLASSIC,		/* S8ClassicState */
	S8_S_SOUND,		/* S8SoundState */
	S8_S_SOUND_LIST,	/* S8SoundList */
};

typedef struct {
	S8Header hdr;
	uint16_t version;
	uint16_t flags;		/* S8_APP_* */
	int32_t pid;
	char name[S8_NAME_MAX];	/* shown in the list of programs */
	char icon[S8_NAME_MAX];	/* name of its icon, see icons/ */
} S8Hello;

typedef struct {
	S8Header hdr;
	uint16_t version;
	uint16_t screen_w, screen_h;
	uint16_t depth;		/* bits per pixel of the real screen */
	S8Theme theme;
	S8ClassicCfg classic;
	uint16_t classic_running;
	uint16_t pad;
	S8SoundCfg sound;
} S8Welcome;

typedef struct {
	S8Header hdr;
	uint32_t id;		/* the program's own number for the window */
	uint16_t kind;
	uint16_t flags;
	int16_t x, y;		/* of the inside, on the screen */
	uint16_t w, h;
	uint16_t min_w, min_h, max_w, max_h;	/* 0: no limit */
	char title[S8_TITLE_MAX];
} S8WindowNew;

typedef struct {
	S8Header hdr;
	uint32_t id;
} S8WindowRef;

typedef struct {
	S8Header hdr;
	uint32_t id;
	uint16_t show;
} S8WindowShow;

typedef struct {
	S8Header hdr;
	uint32_t id;
	char title[S8_TITLE_MAX];
} S8WindowTitle;

typedef struct {
	S8Header hdr;
	uint32_t id;
	int16_t x, y;
	uint16_t w, h;
	uint16_t has_file;	/* a picture of the new size comes along */
} S8WindowPlace;

typedef struct {
	S8Header hdr;
	uint32_t id;
	int16_t x, y;
	uint16_t w, h;
	/* Followed by as many more rectangles (S8DamageRect) as the
	 * message's size has room for: several changed places in a window
	 * cost one message. */
} S8WindowDamage;

typedef struct {
	int16_t x, y;
	uint16_t w, h;
} S8DamageRect;

typedef struct {
	S8Header hdr;
	uint32_t id;
	uint16_t min_w, min_h, max_w, max_h;
} S8WindowLimits;

/*
 * Menus go over as a run of bytes after the structure. Per menu: its id
 * and the number of its items (16 bits each), then its title, ending in a
 * zero byte. Per item: id, flags and shortcut (16 bits each, the shortcut
 * a character or 0), then its text, ending in a zero byte.
 */
typedef struct {
	S8Header hdr;
	uint16_t count;
} S8Menus;

typedef struct {
	S8Header hdr;
	uint32_t id;		/* the window it belongs to */
	int16_t x, y;		/* where on the screen its corner goes */
	uint16_t count;		/* items, encoded as in S8Menus */
} S8Popup;

typedef struct {
	S8Header hdr;
	uint16_t cursor;
} S8CursorSet;

typedef struct {
	S8Header hdr;
	uint32_t id;
	uint16_t count;
	struct {
		int16_t dx, dy;	/* from the pointer */
		uint16_t w, h;
	} rects[S8_DRAG_RECTS];
} S8Drag;

typedef struct {
	S8Header hdr;
	int16_t from_x, from_y;
	uint16_t from_w, from_h;
	int16_t to_x, to_y;
	uint16_t to_w, to_h;
} S8Zoom;

typedef struct {
	S8Header hdr;
	char path[S8_PATH_MAX];	/* the program */
	char arg[S8_PATH_MAX];	/* a document for it, or empty */
} S8Launch;

typedef struct {
	S8Header hdr;
	uint8_t look, accent, pattern, flags;
} S8LookSet;

enum {
	S8_SHUT_DOWN,
	S8_RESTART,
};

typedef struct {
	S8Header hdr;
	uint16_t how;
} S8ShutDown;

typedef struct {
	S8Header hdr;
	uint32_t serial;
} S8Ping;

typedef struct {
	S8Header hdr;
	uint16_t length;
	char text[S8_SCRAP_MAX];	/* only the first length bytes are sent */
} S8Scrap;

/* What a mouse or key message is about. */
enum {
	S8_DOWN,
	S8_UP,
	S8_MOVE,
};

typedef struct {
	S8Header hdr;
	uint32_t id;
	uint16_t what;
	uint16_t mods;
	int16_t x, y;		/* in the window */
	int16_t gx, gy;		/* on the screen */
	uint16_t clicks;	/* 2 for the second click of a double click */
	uint16_t down;		/* is the button held */
	uint32_t when;		/* milliseconds, from some start */
} S8Mouse;

typedef struct {
	S8Header hdr;
	uint32_t id;
	uint16_t what;		/* S8_DOWN; a held key repeats it */
	uint16_t mods;
	uint16_t key;		/* S8_KEY_*, or 0 */
	uint16_t repeat;
	uint32_t ch;		/* the character, or 0 */
} S8Key;

/* What a window message is about. */
enum {
	S8_WE_CLOSE,		/* its close box was clicked */
	S8_WE_MOVED,
	S8_WE_SIZED,		/* make a picture of this size */
	S8_WE_ACTIVE,		/* it became the front window */
	S8_WE_IDLE,		/* it stopped being it */
};

typedef struct {
	S8Header hdr;
	uint32_t id;
	uint16_t what;
	int16_t x, y;
	uint16_t w, h;
} S8WindowEvent;

#define S8_MENU_POPUP	0xFFFF	/* S8MenuPick.menu for a pop-up's answer */

typedef struct {
	S8Header hdr;
	uint16_t menu;
	uint16_t item;		/* 0: the pop-up was dismissed */
} S8MenuPick;

/* What a program message is about. */
enum {
	S8_AE_FRONT,		/* this program came to the front */
	S8_AE_BACK,
	S8_AE_QUIT,		/* please finish */
	S8_AE_OPEN,		/* open the document named in text */
	S8_AE_ABOUT,		/* show "About This Computer" */
	S8_AE_REFRESH,		/* files changed in the folder named in text */
	S8_AE_SHUT_DOWN,	/* the user asked to shut down */
	S8_AE_RESTART,
};

typedef struct {
	S8Header hdr;
	uint16_t what;
	char app[S8_NAME_MAX];	/* S8_C_SEND: who it is for */
	char text[S8_TEXT_MAX];
} S8AppEvent;

typedef struct {
	S8Header hdr;
	S8Theme theme;
} S8Look;

enum {
	S8_DRAG_OVER,
	S8_DRAG_DROP,
};

typedef struct {
	S8Header hdr;
	uint32_t id;		/* the window under the pointer, or 0 */
	uint16_t what;
	uint16_t mods;
	int16_t x, y;		/* in that window */
	int16_t gx, gy;
} S8DragEvent;

#define S8_APPS_MAX	24

typedef struct {
	S8Header hdr;
	uint16_t count;
	struct {
		int32_t pid;
		uint16_t flags;		/* S8_APP_* */
		uint16_t pad;
		char name[S8_NAME_MAX];
		char icon[S8_NAME_MAX];
	} apps[S8_APPS_MAX];
} S8Apps;

typedef struct {
	S8Header hdr;
	S8ClassicCfg cfg;
	uint16_t action;		/* S8_CLASSIC_* */
	uint16_t pad;
} S8ClassicSet;

typedef struct {
	S8Header hdr;
	S8ClassicCfg cfg;
	uint16_t running;		/* classic apps currently running */
	uint16_t pad;
} S8ClassicState;

typedef struct {
	S8Header hdr;
	S8SoundCfg cfg;
	uint16_t action;		/* S8_SOUND_* */
	uint16_t pad;
} S8SoundSet;

typedef struct {
	S8Header hdr;
	S8SoundCfg cfg;
} S8SoundState;

typedef struct {
	S8Header hdr;
	char name[S8_SOUND_NAME_MAX];	/* empty: play current alert sound */
} S8SoundPlay;

typedef struct {
	S8Header hdr;
	uint16_t count;
	uint16_t pad;
	char names[S8_SOUNDS_MAX][S8_SOUND_NAME_MAX];
} S8SoundList;

typedef struct {
	S8Header hdr;
	uint16_t count;			/* 22257 Hz 8-bit unsigned mono PCM */
	uint16_t pad;
	uint8_t samples[S8_SOUND_PCM_MAX];
} S8SoundPcm;

#endif
