/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Classic: clean-room 68k Macintosh binary compatibility layer for System 8.
 *
 * Runs classic 68k Mac OS applications (MacBinary, AppleDouble, HFS /rsrc,
 * or raw resource forks) inside an isolated Linux process with a flat
 * guest address space, authentic A5 world and jump table, resource manager,
 * and Line-A (0xAxxx) OS & Toolbox trap dispatcher bridged directly onto
 * System 8's window server, Platinum windows, menu bar, and clipboard.
 */
#ifndef S8_CLASSIC_H
#define S8_CLASSIC_H

#include <stddef.h>
#include <stdint.h>

#include "macos/QuickDraw.h"
#include "s8/app.h"
#include "s8/macbin.h"

/* Guest address space layout. */
#define MAC_LOWMEM_END		0x00002000u
#define MAC_MP_BASE		0x00002000u
#define MAC_MP_COUNT		4096u		/* 16 KB: 0x2000..0x5FFF */
#define MAC_STUB_BASE		0x00006000u
#define MAC_EXIT_STUB		0x00006000u	/* 0xA9F4 (_ExitToShell) */
#define MAC_CALLBACK_RET	0x00006008u	/* sentinel return PC for callbacks */
#define MAC_TRAP_STUB		0x00006010u	/* default implemented trap address */
#define MAC_UNIMPL_TRAP		0x00006020u	/* _Unimplemented trap address */
#define MAC_ROM_STUB		0x00006040u	/* synthetic 128K+ ROM header */
#define MAC_SCRATCH_BASE	0x00006100u
#define MAC_SOUNDBUF		0x00006400u	/* 1 KB scratch sound buffer */
#define MAC_SOUNDBUF_BYTES	740u		/* 370 samples/VBL (even bytes) */
/* VBL ticks made good at once after a spell of not being run: more than
 * this many late are not run at all (see vm_ticks_refresh). */
#define MAC_VBL_CATCHUP		4
/* ... and how far apart, at the least, those made good are started. */
#define MAC_VBL_SPACING_US	6000u
/* A sound that falls silent goes on being sent, as silence, for this many
 * VBLs (two seconds): a rest in a tune is then part of one unbroken stream,
 * which the sound engine can keep a steady cushion of, rather than the end
 * of one sound and the start of the next. */
#define MAC_SOUND_TAIL_FRAMES	120
#define MAC_HEAP_BASE		0x00008000u

/* Key Classic Mac OS Low-Memory Global addresses. */
#define LM_HEAPEND		0x0114u
#define LM_THEZONE		0x0118u
#define LM_RNDSEED		0x0126u
#define LM_APPLLIMIT		0x0130u
#define LM_SYSEVTMASK		0x0144u
#define LM_TICKS		0x016Au
#define LM_MBSTATE		0x0172u
#define LM_KEYMAP		0x0174u
#define LM_VIA			0x01D4u
#define LM_TIME			0x020Cu
#define LM_MEMERR		0x0220u
#define LM_SDVOLUME		0x0260u
#define LM_SOUNDBASE		0x0266u
#define LM_ROM85		0x028Eu
#define LM_APPLZONE		0x02AAu
#define LM_ROMBASE		0x02AEu
#define LM_DOUBLETIME		0x02F0u
#define LM_CARETTIME		0x02F4u
#define LM_LO3BYTES		0x031Au
#define LM_SCRNBASE		0x0824u
#define LM_MTEMP		0x0828u
#define LM_RAWMOUSE		0x082Cu
#define LM_MOUSE		0x0830u
#define LM_CURRENTA5		0x0904u
#define LM_CURAPREFNUM		0x0900u
#define LM_CURAPNAME		0x0910u
#define LM_DESKPATTERN		0x0CABu
#define LM_GRAYRGN		0x09EEu
#define LM_CURMAP		0x0A58u
#define LM_RESERR		0x0A60u
#define LM_APPLSCRATCH		0x0A78u
#define LM_MBARHEIGHT		0x0BAAu
#define LM_HILITEMODE		0x0938u

/* 68k SR condition code bits. */
#define SR_C			0x0001u
#define SR_V			0x0002u
#define SR_Z			0x0004u
#define SR_N			0x0008u
#define SR_X			0x0010u
#define SR_CCR_MASK		0x001Fu

/* Guest GrafPort & WindowRecord classic offsets (Inside Macintosh). */
#define GP_PORTBITS		2
#define GP_PORTRECT		16	/* Rect: top, left, bottom, right */
#define GP_VISRGN		24
#define GP_CLIPRGN		28
#define GP_BKPAT		32	/* 8 bytes */
#define GP_FILLPAT		40	/* 8 bytes */
#define GP_PNLOC		48	/* Point: v, h */
#define GP_PNSIZE		52	/* Point: v, h */
#define GP_PNMODE		56
#define GP_PNPAT		58	/* 8 bytes */
#define GP_PNVIS		66
#define GP_TXFONT		68
#define GP_TXFACE		70
#define GP_TXMODE		72
#define GP_TXSIZE		74
#define GP_FGCOLOR		80
#define GP_BKCOLOR		84
#define GP_SIZE			108

#define WR_WINKIND		108
#define WR_VISIBLE		110
#define WR_HILITED		111
#define WR_GOAWAY		112
#define WR_STRUCRGN		114
#define WR_CONTRGN		118
#define WR_UPDATERGN		122
#define WR_CONTROLLIST		140
#define WR_NEXTWINDOW		144
#define WR_REFCON		152
#define WR_SIZE			156

/* DialogRecord extends WindowRecord (Inside Macintosh). */
#define DR_ITEMS		156
#define DR_TEXTH		160
#define DR_EDITFIELD		164
#define DR_EDITOPEN		166
#define DR_ADEFITEM		168
#define DR_SIZE			170

/* QDGlobals layout relative to *globalPtr (InitGraf(&qd.thePort)):
 *   thePort    at  0
 *   white      at -8
 *   black      at -16
 *   gray       at -24
 *   ltGray     at -32
 *   dkGray     at -40
 *   arrow      at -108 (68 bytes)
 *   screenBits at -122 (14 bytes: baseAddr(4), rowBytes(2), bounds(8))
 *   randSeed   at -126 (4 bytes)
 */
#define QD_THEPORT		0
#define QD_WHITE		(-8)
#define QD_BLACK		(-16)
#define QD_GRAY			(-24)
#define QD_LTGRAY		(-32)
#define QD_DKGRAY		(-40)
#define QD_ARROW		(-108)
#define QD_SCREENBITS		(-122)
#define QD_RANDSEED		(-126)

#define MAC_MAX_BLOCKS		4096
#define MAC_MAX_WINDOWS		16
#define MAC_MAX_DIALOGS		8
#define MAC_MAX_DLG_ITEMS	64
#define MAC_MAX_MENUS		16
#define MAC_MAX_CONTROLS	128
#define MAC_MAX_TES		16
#define MAC_MAX_RESFILES	8
#define MAC_MAX_FILES		16
#define MAC_MAX_SEGS		64
#define MAC_MAX_VBLS		8
#define MAC_EVQ_SIZE		64

typedef struct {
	uint32_t d[8];
	uint32_t a[8];
	uint32_t pc;
	uint16_t sr;
	int halted;
	int exit_code;
	char fault[128];
} Cpu68k;

typedef struct {
	uint32_t addr;
	uint32_t size;
	uint32_t rsrc_type;
	char *rsrc_name;	/* heap-allocated only when non-empty */
	int16_t mp_idx;		/* -1 for Ptr, >= 0 for Handle */
	int16_t rsrc_id;
	uint8_t used;
	uint8_t state;
	uint8_t is_rsrc;
	uint8_t rsrc_unloaded;
	uint8_t rsrc_file;
} MacBlock;

typedef struct {
	int used;
	uint32_t guest_addr;	/* WindowRecord address in guest RAM */
	int owns_guest;
	S8Window *s8;
	int16_t proc_id;
	int visible;
	int go_away;
	int needs_update;
	uint8_t fg_idx, bg_idx;
	uint8_t *copybits_shadow;	/* last 1-bpp full-window frame for dirty diff */
	int shadow_dx, shadow_dy, shadow_w, shadow_h, shadow_rb, shadow_valid;
	uint32_t shadow_mirror;		/* front dialog guest_addr last mirrored */
	int shadow_mdx, shadow_mdy;
	int mirror_clean;		/* 0 after direct draw to this dialog */
	uint8_t shadow_fg, shadow_bg;
	char title[S8_TITLE_MAX];
} MacWin;

typedef struct {
	char text[64];
	int shortcut;
	int disabled;
	int mark;
} MacMenuItem;

typedef struct {
	int used;
	uint32_t handle;	/* guest MenuHandle */
	int16_t id;
	char title[64];
	int count;
	MacMenuItem *items;	/* allocated on demand (64 items) */
} MacMenu;

typedef struct {
	int used;
	uint32_t handle;	/* guest ControlHandle */
	uint32_t win_addr;
	int16_t top, left, bottom, right;
	int16_t value, min, max, proc_id, hilite;
	int visible;
	uint32_t refcon;
	char title[64];
} MacCtrl;

typedef struct {
	int used;
	uint32_t handle;	/* guest TEHandle */
	uint32_t port_addr;
	uint32_t text_handle;
	int16_t dest_t, dest_l, dest_b, dest_r;
	int16_t view_t, view_l, view_b, view_r;
	int32_t sel_start, sel_end;
	int active;
} MacTE;

typedef struct {
	uint16_t what;
	uint32_t message;
	uint32_t when;
	int16_t v, h;
	uint16_t modifiers;
} MacEvent;

typedef struct {
	uint8_t kind;		/* DITL item type byte (bit 7 = disabled) */
	int16_t top, left, bottom, right;
	uint32_t handle;	/* ControlHandle, userItem proc, or data handle */
	int16_t res_id;		/* ICON / PICT resource id */
	int hidden;
	char text[128];
} MacDlgItem;

typedef struct {
	int used;
	uint32_t win_addr;
	int item_count;
	int edit_item;		/* 1-based active editText item, or 0 */
	MacDlgItem *items;	/* allocated on demand (MAC_MAX_DLG_ITEMS) */
} MacDialog;

typedef struct {
	int used;
	uint32_t task_addr;	/* guest VBLTask* */
	uint32_t sound_fn;	/* fn pointer for cached native unwrap offset */
	uint16_t sound_off;	/* first even SoundBase offset written */
	uint8_t sound_state;	/* 0=unknown, 1=probe next tick, 2=latched */
} MacVBL;

typedef struct {
	int used;
	S8MacMap file_map;
	S8RsrcMap map;
} MacResFile;

typedef struct MacVM {
	Cpu68k cpu;
	uint8_t *ram;
	uint32_t ram_size;
	uint32_t ram_limit;		/* ram_size >= 4 ? ram_size - 4 : 0 */
	int ram_is_mmap;
	int ram_mapped;			/* 1 when ram is valid (even at addr 0) */
	int native_m68k;		/* 1 when executing 68k natively on m68k */
	uint32_t heap_start;
	uint32_t heap_end;
	uint32_t a5_addr;
	uint32_t jt_offset;
	uint32_t jt_size;
	uint32_t qd_theport_addr;	/* address of app's qd.thePort */
	uint32_t cur_port;		/* current guest GrafPtr */
	uint32_t main_gdev;		/* synthetic 1-bit GDHandle */

	MacBlock *blocks;		/* grows from 256 up to MAC_MAX_BLOCKS */
	int block_cap;
	uint8_t mp_used[MAC_MP_COUNT];
	int16_t mem_err;
	int16_t res_err;
	int res_load;			/* SetResLoad flag (default 1) */

	/* Loaded CODE segments (seg_id -> guest addr). */
	uint32_t seg_addr[MAC_MAX_SEGS];

	/* Resource files. */
	MacResFile res_files[MAC_MAX_RESFILES];
	int cur_res_file;

	/* Open POSIX files for File Manager. */
	int open_fds[MAC_MAX_FILES];

	/* Windows, Dialogs, Menus, Controls, TextEdit, VBL tasks. */
	MacWin wins[MAC_MAX_WINDOWS];
	MacDialog dialogs[MAC_MAX_DIALOGS];
	uint32_t front_win;
	MacMenu menus[MAC_MAX_MENUS];
	int mbar[MAC_MAX_MENUS];	/* indices into menus[] */
	int mbar_count;
	MacCtrl ctrls[MAC_MAX_CONTROLS];
	MacTE tes[MAC_MAX_TES];
	MacVBL vbls[MAC_MAX_VBLS];
	uint32_t last_vbl_tick;
	uint32_t last_vbl_us;		/* clock when the last VBL was let go */
	uint32_t last_blit_tick;
	uint32_t last_pump_tick;
	uint32_t last_sync_tick;
	uint32_t step_count;
	uint32_t last_clk_step;
	uint32_t cached_ticks;
	/* Times native execution has gone into the guest, and that count
	 * when the clock was last read: see vm_ticks_fast. */
	uint32_t native_entries, last_clk_entries;
	uint32_t last_time_tick;
	uint32_t cached_mac_secs;
	uint32_t last_osev_step;
	int osev_spins;
	int in_vbl;

	/* Classic sound state (SdVolume + SoundBase 370-sample/VBL buffer). */
	uint8_t sound_vol;		/* 0..7, synced with System 8 prefs */
	int sound_wr_seen;		/* SoundBase written during VBL tick */
	uint16_t sound_wr_first;	/* first even offset written */
	int sound_tail_frames;		/* trailing silent frames after audio */
	uint32_t sound_frames_sent;	/* count of PCM frames emitted */
	void (*sound_cb)(const uint8_t *pcm, int count, void *user);
	void *sound_cb_user;

	/* Event queue & synthesized S8->Mac bridge state. */
	MacEvent evq[MAC_EVQ_SIZE];
	int ev_head, ev_tail;
	uint32_t pending_menu;
	int pending_part;
	uint32_t pending_win;
	int16_t mouse_gx, mouse_gy;
	int mouse_down;
	uint16_t cur_mods;
	uint8_t key_map[16];
	uint32_t pending_keyup_tick;
	uint32_t pending_keyup_msg;

	/* ParamText ^0..^3 */
	char param_text[4][128];

	/* Runtime config & app metadata. */
	S8MacInfo info;
	char app_path[S8_PATH_MAX];
	char app_dir[S8_PATH_MAX];
	char app_name[S8_NAME_MAX];
	uint16_t sys_ver;
	uint32_t rand_seed;
	int headless;			/* 1 for unit tests without server */
	uint32_t trap_table[1024];	/* custom trap patches if set */
} MacVM;

/* ---- mem.c ---- */
int vm_init(MacVM *vm, uint32_t ram_bytes);
void vm_free(MacVM *vm);
uint32_t vm_ticks(void);
uint32_t vm_clock_us(void);
uint32_t vm_ticks_refresh(MacVM *vm);
void vm_sync_lowmem_at(MacVM *vm, uint32_t ticks);
void vm_sync_lowmem(MacVM *vm);

static inline uint32_t vm_ticks_fast(MacVM *vm)
{
	/* The clock is read again only once the program has had time to
	 * see it change. Interpreted, that is a couple of thousand
	 * instructions on; native, once it has been run at all since. On an
	 * SE/30 a read of the clock is a system call of a tenth of a
	 * millisecond, and handling one 60th of a second can ask for it half
	 * a dozen times. */
	if (__builtin_expect(vm->cached_ticks != 0, 1)) {
		if (vm->native_m68k
			    ? vm->native_entries == vm->last_clk_entries
			    : (uint32_t)(vm->step_count - vm->last_clk_step) <
				      2048u)
			return vm->cached_ticks;
	}
	return vm_ticks_refresh(vm);
}

/* Strip Classic 24-bit Handle flag bits when an address exceeds RAM size. */
static inline uint32_t vm_norm_addr(const MacVM *vm, uint32_t addr)
{
	if (__builtin_expect(addr < vm->ram_size, 1))
		return addr;
	if ((addr & 0x00FFFFFFu) < vm->ram_size)
		return addr & 0x00FFFFFFu;
	return addr;
}

static inline uint8_t vm_rd8(const MacVM *vm, uint32_t addr)
{
	if (__builtin_expect(addr < vm->ram_size, 1))
		return vm->ram[addr];
	addr = vm_norm_addr(vm, addr);
	return addr < vm->ram_size ? vm->ram[addr] : 0;
}

static inline uint16_t vm_rd16(const MacVM *vm, uint32_t addr)
{
	if (__builtin_expect(addr <= vm->ram_limit, 1))
		return s8_be16(vm->ram + addr);
	addr = vm_norm_addr(vm, addr);
	if (vm->ram_size < 2u || addr > vm->ram_size - 2u)
		return 0;
	return s8_be16(vm->ram + addr);
}

static inline uint32_t vm_rd32(const MacVM *vm, uint32_t addr)
{
	if (__builtin_expect(addr <= vm->ram_limit, 1))
		return s8_be32(vm->ram + addr);
	addr = vm_norm_addr(vm, addr);
	if (vm->ram_size < 4u || addr > vm->ram_size - 4u)
		return 0;
	return s8_be32(vm->ram + addr);
}

static inline void vm_note_sound_write(MacVM *vm, uint32_t addr, uint32_t len)
{
	if (addr + len <= MAC_SOUNDBUF ||
	    addr >= MAC_SOUNDBUF + MAC_SOUNDBUF_BYTES)
		return;
	if (len == 1 && (addr & 1u))
		return;
	if (!vm->sound_wr_seen) {
		uint32_t off = addr >= MAC_SOUNDBUF ? addr - MAC_SOUNDBUF : 0;

		vm->sound_wr_seen = 1;
		vm->sound_wr_first = (uint16_t)(off & ~3u);
	}
}

static inline void vm_wr8(MacVM *vm, uint32_t addr, uint8_t v)
{
	if (__builtin_expect(addr < vm->ram_size, 1)) {
		vm->ram[addr] = v;
		if (__builtin_expect(vm->in_vbl, 0))
			vm_note_sound_write(vm, addr, 1);
		return;
	}
	addr = vm_norm_addr(vm, addr);
	if (addr < vm->ram_size) {
		vm->ram[addr] = v;
		if (__builtin_expect(vm->in_vbl, 0))
			vm_note_sound_write(vm, addr, 1);
	}
}

static inline void vm_wr16(MacVM *vm, uint32_t addr, uint16_t v)
{
	if (__builtin_expect(addr <= vm->ram_limit, 1)) {
		s8_put_be16(vm->ram + addr, v);
		if (__builtin_expect(vm->in_vbl, 0))
			vm_note_sound_write(vm, addr, 2);
		return;
	}
	addr = vm_norm_addr(vm, addr);
	if (vm->ram_size >= 2u && addr <= vm->ram_size - 2u) {
		s8_put_be16(vm->ram + addr, v);
		if (__builtin_expect(vm->in_vbl, 0))
			vm_note_sound_write(vm, addr, 2);
	}
}

static inline void vm_wr32(MacVM *vm, uint32_t addr, uint32_t v)
{
	if (__builtin_expect(addr <= vm->ram_limit, 1)) {
		s8_put_be32(vm->ram + addr, v);
		if (__builtin_expect(vm->in_vbl, 0))
			vm_note_sound_write(vm, addr, 4);
		return;
	}
	addr = vm_norm_addr(vm, addr);
	if (vm->ram_size >= 4u && addr <= vm->ram_size - 4u) {
		s8_put_be32(vm->ram + addr, v);
		if (__builtin_expect(vm->in_vbl, 0))
			vm_note_sound_write(vm, addr, 4);
	}
}

void vm_read_bytes(const MacVM *vm, uint32_t addr, void *dst, uint32_t len);
void vm_write_bytes(MacVM *vm, uint32_t addr, const void *src, uint32_t len);
void vm_read_pstr(const MacVM *vm, uint32_t addr, char *out, size_t room);
void vm_write_pstr(MacVM *vm, uint32_t addr, const char *s);
void vm_rd_rect(const MacVM *vm, uint32_t addr, int16_t *t, int16_t *l,
		int16_t *b, int16_t *r);
void vm_wr_rect(MacVM *vm, uint32_t addr, int16_t t, int16_t l,
		int16_t b, int16_t r);

static inline void vm_push16(MacVM *vm, uint16_t v)
{
	vm->cpu.a[7] -= 2;
	vm_wr16(vm, vm->cpu.a[7], v);
}

static inline void vm_push32(MacVM *vm, uint32_t v)
{
	vm->cpu.a[7] -= 4;
	vm_wr32(vm, vm->cpu.a[7], v);
}

static inline uint16_t vm_pop16(MacVM *vm)
{
	uint16_t v = vm_rd16(vm, vm->cpu.a[7]);

	vm->cpu.a[7] += 2;
	return v;
}

static inline uint32_t vm_pop32(MacVM *vm)
{
	uint32_t v = vm_rd32(vm, vm->cpu.a[7]);

	vm->cpu.a[7] += 4;
	return v;
}

uint32_t vm_alloc_ptr(MacVM *vm, uint32_t size, int clear);
void vm_free_ptr(MacVM *vm, uint32_t addr);
int32_t vm_ptr_size(MacVM *vm, uint32_t addr);
int vm_set_ptr_size(MacVM *vm, uint32_t addr, uint32_t new_size);

uint32_t vm_alloc_handle(MacVM *vm, uint32_t size, int clear);
void vm_free_handle(MacVM *vm, uint32_t handle);
uint32_t vm_handle_deref(const MacVM *vm, uint32_t handle);
int32_t vm_handle_size(MacVM *vm, uint32_t handle);
int vm_set_handle_size(MacVM *vm, uint32_t handle, uint32_t new_size);
int vm_realloc_handle(MacVM *vm, uint32_t handle, uint32_t new_size);
void vm_empty_handle(MacVM *vm, uint32_t handle);
MacBlock *vm_find_handle_block(MacVM *vm, uint32_t handle);
void vm_block_set_name(MacBlock *b, const char *name);
void vm_purge_mem(MacVM *vm, uint32_t needed);
uint32_t vm_compact_mem(MacVM *vm, uint32_t needed);
void vm_free_ui_tables(MacVM *vm);
uint32_t vm_free_mem(const MacVM *vm);
uint32_t vm_max_block(const MacVM *vm);
void vm_init_lowmem_defaults(MacVM *vm);
void vm_cache_flush(const MacVM *vm, uint32_t addr, uint32_t len);

/* ---- cpu68k.c ---- */
/* Counts for S8_CLASSIC_STATS: instructions interpreted, and the signals
 * that took native execution out of the guest. */
enum {
	CPU68K_STAT_STEPS,
	CPU68K_STAT_ILL,
	CPU68K_STAT_SEGV,
	CPU68K_STAT_ALRM,
	CPU68K_STAT_RET,
	CPU68K_NSTAT
};
extern uint32_t cpu68k_stat[CPU68K_NSTAT];
#define CPU68K_NFAULT	6
extern uint32_t cpu68k_fault_pc[CPU68K_NFAULT], cpu68k_fault_n[CPU68K_NFAULT];
extern uint32_t cpu68k_fault_op[CPU68K_NFAULT], cpu68k_fault_a[CPU68K_NFAULT];
void cpu68k_step(MacVM *vm);
int cpu68k_run(MacVM *vm, int max_steps);
int vm_run_until(MacVM *vm, uint32_t stop_pc, int max_steps);
void cpu68k_native_set_timer(int on);
void cpu68k_native_install_ret(MacVM *vm);

/* ---- rsrc.c ---- */
int vm_resolve_path(const MacVM *vm, const char *mac_name, char *out,
		    size_t room);
int vm_open_app(MacVM *vm, const char *path);
int vm_launch(MacVM *vm, const char *mac_name);
int vm_open_res_file(MacVM *vm, const char *path);
void vm_close_res_file(MacVM *vm, int refnum);
uint32_t vm_load_seg(MacVM *vm, int16_t seg_id);
uint32_t vm_get_resource(MacVM *vm, uint32_t type, int16_t id, int one_only);
uint32_t vm_get_named_resource(MacVM *vm, uint32_t type, const char *name,
			       int one_only);
int16_t vm_count_resources(MacVM *vm, uint32_t type, int one_only);
uint32_t vm_get_ind_resource(MacVM *vm, uint32_t type, int16_t index,
			     int one_only);
void vm_release_resource(MacVM *vm, uint32_t handle);
void vm_load_resource(MacVM *vm, uint32_t handle);
void vm_detach_resource(MacVM *vm, uint32_t handle);
void vm_add_resource(MacVM *vm, uint32_t handle, uint32_t type, int16_t id,
		     const char *name);
int vm_get_ind_string(MacVM *vm, int16_t str_id, int16_t index, char *out,
		      size_t room);

/* ---- traps.c ---- */
void mac_trap(MacVM *vm, uint16_t opcode);
void vm_pump_events(MacVM *vm, int timeout_ms);
void vm_run_vbls(MacVM *vm);
int has_active_vbl(const MacVM *vm);
void vm_close_all_windows(MacVM *vm);

#endif
