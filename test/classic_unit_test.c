/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Unit tests for the 68k CPU interpreter, guest Memory Manager, Resource Fork
 * parser, Segment Loader, and OS/Toolbox traps.
 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "classic.h"

static int passed;

static void check(const char *name, int ok)
{
	if (!ok) {
		fprintf(stderr, "FAIL: %s\n", name);
		assert(ok);
	}
	printf("  PASS  %s\n", name);
	passed++;
}

static void put_words(MacVM *vm, uint32_t addr, const uint16_t *w, int n)
{
	int i;

	for (i = 0; i < n; i++)
		vm_wr16(vm, addr + (uint32_t)i * 2u, w[i]);
}

static void test_cpu_alu_and_branches(void)
{
	MacVM vm;
	/*
	 * Compute sum of 1..10 using DBRA, then multiply and divide:
	 *   0x8000: MOVEQ #0, D0          ; 7000
	 *   0x8002: MOVEQ #10, D1         ; 720A
	 * loop (0x8004):
	 *   0x8004: ADD.L D1, D0          ; D081
	 *   0x8006: SUBQ.W #1, D1         ; 5341
	 *   0x8008: BNE.S loop (-6)       ; 66FA
	 *   0x800A: MULU.W #3, D0         ; C0FC 0003   -> 165
	 *   0x800E: DIVU.W #10, D0        ; 80FC 000A   -> rem=5, quot=16 (0x00050010)
	 *   0x8012: _ExitToShell          ; A9F4
	 */
	static const uint16_t prog[] = {
		0x7000, 0x720A, 0xD081, 0x5341, 0x66FA,
		0xC0FC, 0x0003, 0x80FC, 0x000A, 0xA9F4
	};

	assert(!vm_init(&vm, 512 * 1024));
	vm.headless = 1;
	put_words(&vm, 0x8000, prog, (int)(sizeof(prog) / 2));
	vm.cpu.pc = 0x8000;
	vm.cpu.a[7] = 0x70000;
	cpu68k_run(&vm, 1000);
	check("68k loop, ADD, SUBQ, BNE, MULU.W, DIVU.W",
	      vm.cpu.halted && !vm.cpu.fault[0] && vm.cpu.d[0] == 0x00050010u);
	vm_free(&vm);
}

static void test_cpu_stack_movem_link(void)
{
	MacVM vm;
	/*
	 * Test byte SP alignment (-(SP)/(SP)+ step by 2), LINK/UNLK, MOVEM, BSR/RTS:
	 *   0x8000: MOVE.B #$7A, -(SP)    ; 1F3C 007A
	 *   0x8004: MOVE.B (SP)+, D2      ; 141F
	 *   0x8006: MOVEQ #11, D0         ; 700B
	 *   0x8008: MOVEQ #22, D1         ; 7216
	 *   0x800A: BSR.S sub (+4 -> 0x8010) ; 6104
	 *   0x800C: ADD.L D1, D0          ; D081   -> 11 + 22 = 33
	 *   0x800E: _ExitToShell          ; A9F4
	 * sub (0x8010):
	 *   0x8010: LINK A6, #-8          ; 4E56 FFF8
	 *   0x8014: MOVEM.L D0-D1, -(SP)  ; 48E7 C000
	 *   0x8018: MOVEQ #99, D0         ; 7063
	 *   0x801A: MOVEQ #88, D1         ; 7258
	 *   0x801C: MOVEM.L (SP)+, D0-D1  ; 4CDF 0003
	 *   0x8020: UNLK A6               ; 4E5E
	 *   0x8022: RTS                   ; 4E75
	 */
	static const uint16_t prog[] = {
		0x1F3C, 0x007A, 0x141F, 0x700B, 0x7216, 0x6104, 0xD081, 0xA9F4,
		0x4E56, 0xFFF8, 0x48E7, 0xC000, 0x7063, 0x7258, 0x4CDF, 0x0003,
		0x4E5E, 0x4E75
	};

	assert(!vm_init(&vm, 512 * 1024));
	vm.headless = 1;
	put_words(&vm, 0x8000, prog, (int)(sizeof(prog) / 2));
	vm.cpu.pc = 0x8000;
	vm.cpu.a[7] = 0x70000;
	cpu68k_run(&vm, 1000);
	check("68k byte-SP alignment, LINK/UNLK, MOVEM, BSR/RTS",
	      vm.cpu.halted && !vm.cpu.fault[0] &&
	      (vm.cpu.d[2] & 0xFFu) == 0x7Au && vm.cpu.d[0] == 33u &&
	      vm.cpu.a[7] == 0x70000u);
	vm_free(&vm);
}

static void test_cpu_shifts_bits_68020(void)
{
	MacVM vm;
	/*
	 *   0x8000: MOVEQ #1, D0          ; 7001
	 *   0x8002: LSL.L #8, D0          ; E188 -> 256
	 *   0x8004: BSET #3, D0           ; 08C0 0003 -> 264
	 *   0x8008: BCLR #8, D0           ; 0880 0008 -> 8
	 *   0x800C: MOVEQ #-16, D1        ; 72F0
	 *   0x800E: ASR.L #2, D1          ; E481 -> -4 (0xFFFFFFFC)
	 *   0x8010: MULS.L D0, D1         ; 4C00 1800 -> -32 (68020)
	 *   0x8014: _ExitToShell          ; A9F4
	 */
	static const uint16_t prog[] = {
		0x7001, 0xE188, 0x08C0, 0x0003, 0x0880, 0x0008,
		0x72F0, 0xE481, 0x4C00, 0x1800, 0xA9F4
	};

	assert(!vm_init(&vm, 512 * 1024));
	vm.headless = 1;
	put_words(&vm, 0x8000, prog, (int)(sizeof(prog) / 2));
	vm.cpu.pc = 0x8000;
	vm.cpu.a[7] = 0x70000;
	cpu68k_run(&vm, 1000);
	check("68k shifts, BSET/BCLR, ASR, and 68020 MULS.L",
	      vm.cpu.halted && !vm.cpu.fault[0] &&
	      vm.cpu.d[0] == 8u && (int32_t)vm.cpu.d[1] == -32);
	vm_free(&vm);
}

static void test_guest_memory_and_traps(void)
{
	MacVM vm;
	uint32_t h1, p1, h2, before, after;
	char buf[32];

	assert(!vm_init(&vm, 512 * 1024));
	vm.headless = 1;
	vm.sys_ver = S8_CLASSIC_SYS_80;
	before = vm_free_mem(&vm);

	/* Allocate Handle, write data, grow Handle (forces relocation past p1). */
	h1 = vm_alloc_handle(&vm, 16, 1);
	p1 = vm_alloc_ptr(&vm, 64, 1);
	assert(h1 && p1);
	vm_write_bytes(&vm, vm_handle_deref(&vm, h1), "MacOS8!", 8);
	assert(!vm_set_handle_size(&vm, h1, 128));
	vm_read_bytes(&vm, vm_handle_deref(&vm, h1), buf, 8);
	check("Handle relocation preserves contents and updates master pointer",
	      vm_handle_size(&vm, h1) == 128 && !strcmp(buf, "MacOS8!"));

	/* Test _Gestalt('sysv') and _Pack7 NumToString via Line-A traps. */
	vm.cpu.a[7] = 0x70000;
	vm.cpu.d[0] = s8_fourcc('s', 'y', 's', 'v');
	mac_trap(&vm, 0xA1AD);
	check("_Gestalt('sysv') returns configured Mac OS version",
	      vm.cpu.d[0] == 0 && vm.cpu.a[0] == S8_CLASSIC_SYS_80);

	vm.cpu.d[0] = 12345;
	vm.cpu.a[0] = p1;
	vm_push16(&vm, 0);		/* NumToString selector */
	mac_trap(&vm, 0xA9EE);
	vm_read_pstr(&vm, p1, buf, sizeof(buf));
	check("_Pack7 NumToString formats decimal Pascal string",
	      !strcmp(buf, "12345"));

	/* FreeMem recovers after disposing blocks. */
	h2 = vm_alloc_handle(&vm, 4096, 1);
	assert(h2);
	vm_free_handle(&vm, h2);
	vm_free_handle(&vm, h1);
	vm_free_ptr(&vm, p1);
	after = vm_free_mem(&vm);
	check("FreeMem recovers after DisposeHandle and DisposePtr",
	      after == before);
	vm_free(&vm);
}

static void test_classic_game_traps(void)
{
	MacVM vm;
	uint32_t h, p, free_before, gd_h, pm_h, pm;
	uint32_t bm1, bm2, r1, r2, port, vbl, ev_buf;

	assert(!vm_init(&vm, 512 * 1024));
	vm.headless = 1;
	vm.cpu.a[7] = 0x70000;

	/* _EmptyHandle + _ReallocHandle */
	free_before = vm_free_mem(&vm);
	h = vm_alloc_handle(&vm, 512, 1);
	assert(h && vm_handle_deref(&vm, h));
	vm.cpu.a[0] = h;
	mac_trap(&vm, 0xA02B);		/* _EmptyHandle */
	check("_EmptyHandle zeroes master pointer and recovers heap space",
	      vm_handle_deref(&vm, h) == 0 && vm_free_mem(&vm) == free_before);
	vm.cpu.a[0] = h;
	vm.cpu.d[0] = 256;
	mac_trap(&vm, 0xA027);		/* _ReallocHandle */
	p = vm_handle_deref(&vm, h);
	check("_ReallocHandle allocates fresh storage for emptied handle",
	      p != 0 && vm_handle_size(&vm, h) == 256);
	vm_free_handle(&vm, h);

	/* _GetTrapAddress: _Unimplemented (0x9F) vs implemented traps */
	vm.cpu.d[0] = 0x9F;
	mac_trap(&vm, 0xA146);
	p = vm.cpu.a[0];
	vm.cpu.d[0] = 0x2A;		/* _GetMainDevice / regular trap */
	mac_trap(&vm, 0xA146);
	check("_GetTrapAddress distinguishes _Unimplemented from normal traps",
	      p == MAC_UNIMPL_TRAP && vm.cpu.a[0] == MAC_TRAP_STUB &&
	      p != vm.cpu.a[0]);

	/* QuickDraw bitwise ops: _BitAnd, _BitOr, _BitXor, _BitShift */
	vm_push32(&vm, 0);
	vm_push32(&vm, 0x0FF00FF0u);
	vm_push32(&vm, 0x00FFFF00u);
	mac_trap(&vm, 0xA858);		/* _BitAnd */
	check("_BitAnd computes 32-bit intersection",
	      vm_pop32(&vm) == 0x00F00F00u);

	vm_push32(&vm, 0);
	vm_push32(&vm, 0x12340000u);
	vm_push16(&vm, (uint16_t)-8);	/* logical right shift by 8 */
	mac_trap(&vm, 0xA85C);		/* _BitShift */
	check("_BitShift shifts unsigned 32-bit values right for negative count",
	      vm_pop32(&vm) == 0x00123400u);

	/* _GetMainDevice -> 1-bit PixMap */
	vm_push32(&vm, 0);
	mac_trap(&vm, 0xAA2A);
	gd_h = vm_pop32(&vm);
	pm_h = gd_h ? vm_rd32(&vm, vm_handle_deref(&vm, gd_h) + 22) : 0;
	pm = pm_h ? vm_handle_deref(&vm, pm_h) : 0;
	check("_GetMainDevice returns 1-bit monochrome main GDevice",
	      gd_h != 0 && pm != 0 && vm_rd16(&vm, pm + 32) == 1);

	/* Offscreen 1-bpp QuickDraw (_SetPortBits + _PaintRect + _CopyBits) */
	port = vm_alloc_ptr(&vm, GP_SIZE, 1);
	bm1 = vm_alloc_ptr(&vm, 14, 1);
	bm2 = vm_alloc_ptr(&vm, 14, 1);
	r1 = vm_alloc_ptr(&vm, 8, 1);
	r2 = vm_alloc_ptr(&vm, 8, 1);
	{
		uint32_t bits1 = vm_alloc_ptr(&vm, 16, 1);
		uint32_t bits2 = vm_alloc_ptr(&vm, 16, 1);

		vm_wr32(&vm, bm1 + 0, bits1);
		vm_wr16(&vm, bm1 + 4, 2);	/* 16px wide = 2 bytes/row */
		vm_wr_rect(&vm, bm1 + 6, 0, 0, 8, 16);
		vm_wr32(&vm, bm2 + 0, bits2);
		vm_wr16(&vm, bm2 + 4, 2);
		vm_wr_rect(&vm, bm2 + 6, 0, 0, 8, 16);

		vm_push32(&vm, port);
		mac_trap(&vm, 0xA86F);		/* _OpenPort */
		vm_push32(&vm, bm1);
		mac_trap(&vm, 0xA875);		/* _SetPortBits */
		vm_wr_rect(&vm, r1, 1, 0, 3, 8);
		vm_push32(&vm, r1);
		mac_trap(&vm, 0xA8A2);		/* _PaintRect */

		vm_wr_rect(&vm, r2, 2, 8, 4, 16);
		vm_push32(&vm, bm1);
		vm_push32(&vm, bm2);
		vm_push32(&vm, r1);
		vm_push32(&vm, r2);
		vm_push16(&vm, 0);		/* srcCopy */
		vm_push32(&vm, 0);		/* maskRgn = nil */
		mac_trap(&vm, 0xA8EC);		/* _CopyBits */
		check("Offscreen 1-bpp PaintRect and CopyBits write expected bits",
		      vm_rd8(&vm, bits1 + 2) == 0xFF &&
		      vm_rd8(&vm, bits1 + 4) == 0xFF &&
		      vm_rd8(&vm, bits2 + 5) == 0xFF &&
		      vm_rd8(&vm, bits2 + 7) == 0xFF &&
		      vm_rd8(&vm, bits2 + 0) == 0x00);
	}

	/* VBL Task Queue (_VInstall, vm_run_vbls, _VRemove) */
	{
		/* 0x8200: ADDQ.W #1, (0x8300).W ; 5278 8300 -> too far, use (A0) */
		/* 0x8200: ADDQ.W #1, 12(A0)     ; 5268 000C (bump vblPhase) */
		/* 0x8204: MOVE.W #1, 10(A0)     ; 317C 0001 000A (re-arm vblCount) */
		/* 0x820A: RTS                   ; 4E75 */
		static const uint16_t vbl_fn[] = {
			0x5268, 0x000C, 0x317C, 0x0001, 0x000A, 0x4E75
		};

		put_words(&vm, 0x8200, vbl_fn, (int)(sizeof(vbl_fn) / 2));
		vbl = vm_alloc_ptr(&vm, 16, 1);
		vm_wr16(&vm, vbl + 4, 1);	/* vType */
		vm_wr32(&vm, vbl + 6, 0x8200);
		vm_wr16(&vm, vbl + 10, 1);	/* vblCount = 1 */
		vm_wr16(&vm, vbl + 12, 0);	/* counter in vblPhase */
		vm.cpu.a[0] = vbl;
		mac_trap(&vm, 0xA033);		/* _VInstall */
		vm.last_vbl_tick = vm_ticks() - 1;
		vm_run_vbls(&vm);
		vm.last_vbl_tick = vm_ticks() - 1;
		vm_run_vbls(&vm);
		vm.cpu.a[0] = vbl;
		mac_trap(&vm, 0xA034);		/* _VRemove */
		vm.last_vbl_tick = vm_ticks() - 1;
		vm_run_vbls(&vm);
		check("VBL task fires via _VInstall/vm_run_vbls and stops after _VRemove",
		      vm_rd16(&vm, vbl + 12) == 2 && !vm.cpu.fault[0]);
	}

	/* _OSEventAvail / _GetOSEvent return 0 on hit and -1 on miss */
	ev_buf = vm_alloc_ptr(&vm, 16, 1);
	vm.cpu.d[0] = 0x001E;
	vm.cpu.a[0] = ev_buf;
	mac_trap(&vm, 0xA031);
	check("_GetOSEvent returns -1 when event queue is empty",
	      (int16_t)vm.cpu.d[0] == -1);
	vm.evq[vm.ev_tail].what = 3;		/* keyDown */
	vm.evq[vm.ev_tail].message = 'D';
	vm.ev_tail = (vm.ev_tail + 1) % MAC_EVQ_SIZE;
	vm.cpu.d[0] = 0x001E;
	vm.cpu.a[0] = ev_buf;
	mac_trap(&vm, 0xA030);			/* _OSEventAvail (peek) */
	p = vm.cpu.d[0];
	vm.cpu.d[0] = 0x001E;
	vm.cpu.a[0] = ev_buf;
	mac_trap(&vm, 0xA031);			/* _GetOSEvent (pop) */
	check("_OSEventAvail peeks and _GetOSEvent pops with D0=0",
	      (int16_t)p == 0 && (int16_t)vm.cpu.d[0] == 0 &&
	      vm_rd16(&vm, ev_buf) == 3 && vm_rd32(&vm, ev_buf + 2) == 'D' &&
	      vm.ev_head == vm.ev_tail);

	vm_free(&vm);
}

static void test_classic_icon_extraction(void)
{
	/* Synthetic BNDL mapping 'APPL' -> ICN# 128 (+ icl4 128) and
	 * 'dc2d' -> ICN# 129 (1-bpp only). */
	static const uint8_t bndl[] = {
		'd', 'c', '2', 'j', 0, 0, 0, 1,
		'I', 'C', 'N', '#', 0, 1, 0, 0, 0, 128, 0, 1, 0, 129,
		'F', 'R', 'E', 'F', 0, 1, 0, 0, 0, 128, 0, 1, 0, 129,
	};
	static const uint8_t fref_appl[] = { 'A', 'P', 'P', 'L', 0, 0, 0 };
	static const uint8_t fref_doc[]  = { 'd', 'c', '2', 'd', 0, 1, 0 };
	uint8_t icn128[256], icl4_128[512], icn129[256];
	S8Rsrc items[6];
	S8RsrcMap map;
	S8MacIcon out, copy;

	memset(icn128, 0, sizeof(icn128));
	memset(icl4_128, 0, sizeof(icl4_128));
	memset(icn129, 0, sizeof(icn129));
	/* ICN# 128: top-left 2x2 black, full 32x32 opaque mask; icl4 = red(3). */
	icn128[0] = 0xC0;
	icn128[4] = 0xC0;
	memset(icn128 + 128, 0xFF, 128);
	icl4_128[0] = 0x33;	/* two red pixels (clut4[3] -> s8_palette[216]) */
	/* ICN# 129: full white interior with top row black border. */
	memset(icn129, 0xFF, 4);
	memset(icn129 + 128, 0xFF, 128);

	memset(items, 0, sizeof(items));
	items[0].type = s8_fourcc('B', 'N', 'D', 'L'); items[0].id = 128;
	items[0].data = bndl; items[0].size = sizeof(bndl);
	items[1].type = s8_fourcc('F', 'R', 'E', 'F'); items[1].id = 128;
	items[1].data = fref_appl; items[1].size = sizeof(fref_appl);
	items[2].type = s8_fourcc('F', 'R', 'E', 'F'); items[2].id = 129;
	items[2].data = fref_doc; items[2].size = sizeof(fref_doc);
	items[3].type = s8_fourcc('I', 'C', 'N', '#'); items[3].id = 128;
	items[3].data = icn128; items[3].size = sizeof(icn128);
	items[4].type = s8_fourcc('i', 'c', 'l', '4'); items[4].id = 128;
	items[4].data = icl4_128; items[4].size = sizeof(icl4_128);
	items[5].type = s8_fourcc('I', 'C', 'N', '#'); items[5].id = 129;
	items[5].data = icn129; items[5].size = sizeof(icn129);

	memset(&map, 0, sizeof(map));
	map.items = items;
	map.count = 6;

	check("BNDL/FREF extracts APPL icl4+ICN# with 16x16 downsample",
	      !s8_mac_extract_icon(&map, s8_fourcc('A', 'P', 'P', 'L'), &out) &&
	      out.large.w == 32 && out.large.h == 32 &&
	      out.large.pixels[0] == 216 && out.large.pixels[1] == 216 &&
	      (out.large.mono[0] & 0xC0) == 0xC0 &&
	      out.small.w == 16 && out.small.h == 16 &&
	      (out.small.mask[0] & 0x80) != 0 &&
	      (out.small.mono[0] & 0x80) != 0);

	copy = out;
	s8_mac_icon_rebind(&copy);
	check("s8_mac_icon_rebind points S8Icon buffers at copied struct",
	      copy.large.pixels == copy.large_px &&
	      copy.small.mono == copy.small_mono);

	check("BNDL/FREF extracts creator document ICN# 129 for type 'dc2d'",
	      !s8_mac_extract_icon(&map, s8_fourcc('d', 'c', '2', 'd'), &out) &&
	      out.large.pixels[0] == S8_BLACK &&
	      out.large.pixels[32] == S8_WHITE &&
	      out.small.pixels[0] == S8_BLACK);
}

typedef struct {
	int calls;
	int total_samples;
	uint8_t first_sample;
	uint8_t last_sample;
} SoundCapture;

static void capture_cb(const uint8_t *pcm, int count, void *user)
{
	SoundCapture *cap = user;

	if (cap->calls == 0 && count > 0)
		cap->first_sample = pcm[0];
	if (count > 0)
		cap->last_sample = pcm[count - 1];
	cap->calls++;
	cap->total_samples += count;
}

static void test_classic_sound_bridge(void)
{
	MacVM vm;
	SoundCapture cap = { 0, 0, 0, 0 };
	uint32_t pb, vbl, fn, ff;

	assert(!vm_init(&vm, 256u * 1024u));
	vm.cpu.a[7] = vm.ram_size - 0x1000u;
	vm.headless = 1;
	vm.sound_cb = capture_cb;
	vm.sound_cb_user = &cap;

	check("LM_SDVOLUME defaults to System 8 speaker volume (5)",
	      vm_rd8(&vm, LM_SDVOLUME) == S8_SOUND_VOL_DEFAULT &&
	      vm_rd8(&vm, MAC_SOUNDBUF) == 0x80);

	/* _Control(-4, csCode=2, vol=3) updates LM_SDVOLUME. */
	pb = vm_alloc_ptr(&vm, 64, 1);
	vm_wr16(&vm, pb + 24, (uint16_t)-4);
	vm_wr16(&vm, pb + 26, 2);
	vm_wr16(&vm, pb + 28, 3);
	vm.cpu.a[0] = pb;
	mac_trap(&vm, 0xA204);
	check("_Control(-4, 2, vol) updates LM_SDVOLUME to 3",
	      vm.cpu.d[0] == 0 && vm_rd8(&vm, LM_SDVOLUME) == 3);

	/* VBL SoundBase capture unwraps from first written offset (+80). */
	fn = vm_alloc_ptr(&vm, 64, 1);
	vm_wr16(&vm, fn + 0, 0x2278);	/* MOVEA.L (0x0266).W, A1 */
	vm_wr16(&vm, fn + 2, 0x0266);
	vm_wr16(&vm, fn + 4, 0x137C);	/* MOVE.B #0xC0, 82(A1) */
	vm_wr16(&vm, fn + 6, 0x00C0);
	vm_wr16(&vm, fn + 8, 0x0052);
	vm_wr16(&vm, fn + 10, 0x137C);	/* MOVE.B #0xB0, 80(A1) */
	vm_wr16(&vm, fn + 12, 0x00B0);
	vm_wr16(&vm, fn + 14, 0x0050);
	vm_wr16(&vm, fn + 16, 0x137C);	/* MOVE.B #0x40, 78(A1) */
	vm_wr16(&vm, fn + 18, 0x0040);
	vm_wr16(&vm, fn + 20, 0x004E);
	vm_wr16(&vm, fn + 22, 0x4E75);	/* RTS */

	vbl = vm_alloc_ptr(&vm, 32, 1);
	vm_wr16(&vm, vbl + 4, 1);	/* vType */
	vm_wr32(&vm, vbl + 6, fn);
	vm_wr16(&vm, vbl + 10, 1);	/* vblCount = 1 */
	vm.cpu.a[0] = vbl;
	mac_trap(&vm, 0xA033);	/* _VInstall */
	vm.last_vbl_tick = vm_ticks() - 1;
	vm_run_vbls(&vm);
	check("VBL SoundBase capture emits 370 wrapped PCM samples",
	      cap.calls == 1 && cap.total_samples == 370 &&
	      cap.first_sample == 0xB0 && cap.last_sample == 0x40);

	/* .Sound driver _Write(refNum=-4) Free-Form Synthesizer emits PCM. */
	ff = vm_alloc_ptr(&vm, 64, 1);
	vm_wr16(&vm, ff + 0, 0);		/* ffMode */
	vm_wr32(&vm, ff + 2, 0x00008000u);	/* 0.5x rate (11128 Hz -> 2x) */
	vm_wr8(&vm, ff + 6, 0xE0);
	vm_wr8(&vm, ff + 7, 0x20);
	vm_wr16(&vm, pb + 24, (uint16_t)-4);
	vm_wr32(&vm, pb + 32, ff);
	vm_wr32(&vm, pb + 36, 8);
	vm.cpu.a[0] = pb;
	mac_trap(&vm, 0xA003);
	check(".Sound _Write(ffMode) resamples and emits PCM",
	      vm.cpu.d[0] == 0 && cap.calls == 2 &&
	      cap.total_samples == 374 && cap.last_sample == 0x20);

	vm_free(&vm);
}

static void test_vm_ticks_monotonic(void)
{
	struct timespec nap = { 0, 10000000L };	/* 10 ms */
	uint32_t start = vm_ticks(), prev = start, cur = start;
	int i, monotonic = 1;

	/* Span > 100 ms so sub-second ticks advance smoothly past 35.8 ms
	 * (where naive 32-bit `tv_nsec * 60` overflows on 32-bit m68k). */
	for (i = 0; i < 12; i++) {
		nanosleep(&nap, 0);
		cur = vm_ticks();
		if ((int32_t)(cur - prev) < 0)
			monotonic = 0;
		prev = cur;
	}
	check("vm_ticks advances monotonically at 60 Hz",
	      monotonic && (cur - start) >= 5u && (cur - start) <= 20u);
}

static void test_low_mem_reclaim_and_mmap(void)
{
	MacVM vm;
	uint32_t h1, h2, h3, h4, p_lock, handles[300];
	int i, all_ok = 1;

	check("MacVM struct stays compact (< 64 KB) for 8 MB Macs",
	      sizeof(MacVM) < 64u * 1024u);

	assert(!vm_init(&vm, 256u * 1024u));
	vm.headless = 1;

	/* Purgeable handles are reclaimed automatically when heap fills up. */
	h1 = vm_alloc_handle(&vm, 80u * 1024u, 0);
	h2 = vm_alloc_handle(&vm, 60u * 1024u, 0);
	assert(h1 && h2);
	vm_wr8(&vm, vm_handle_deref(&vm, h2), 0x5A);
	vm.cpu.a[0] = h1;
	mac_trap(&vm, 0xA049);	/* _HPurge(h1) */
	h3 = vm_alloc_handle(&vm, 80u * 1024u, 0);
	check("alloc_handle reclaims HPurge handles under guest memory pressure",
	      h3 != 0 && vm_handle_deref(&vm, h1) == 0 &&
	      vm_rd8(&vm, vm_handle_deref(&vm, h2)) == 0x5A);

	/* Compaction coalesces fragmented gaps while keeping locked Ptr fixed. */
	vm_free_handle(&vm, h1);
	vm_free_handle(&vm, h2);
	vm_free_handle(&vm, h3);
	p_lock = vm_alloc_ptr(&vm, 16u * 1024u, 0);
	h1 = vm_alloc_handle(&vm, 48u * 1024u, 0);
	h2 = vm_alloc_handle(&vm, 48u * 1024u, 0);
	assert(p_lock && h1 && h2);
	vm_wr32(&vm, vm_handle_deref(&vm, h2), 0xCAFEBABEu);
	vm_wr32(&vm, p_lock, 0x12345678u);
	vm_free_handle(&vm, h1);
	/* Now h2 sits in the middle between two 48 KB gaps; requesting 90 KB
	 * forces compaction of h2 down next to immovable p_lock. */
	h4 = vm_alloc_handle(&vm, 90u * 1024u, 0);
	check("heap compaction coalesces unlocked handles without moving Ptr",
	      h4 != 0 && vm_rd32(&vm, vm_handle_deref(&vm, h2)) == 0xCAFEBABEu &&
	      vm_rd32(&vm, p_lock) == 0x12345678u);

	/* Growable block table expands cleanly past initial 256 slots. */
	vm_free_handle(&vm, h2);
	vm_free_handle(&vm, h4);
	vm_free_ptr(&vm, p_lock);
	for (i = 0; i < 300; i++) {
		handles[i] = vm_alloc_handle(&vm, 32, 0);
		if (!handles[i])
			all_ok = 0;
	}
	for (i = 0; i < 300; i++)
		if (handles[i])
			vm_free_handle(&vm, handles[i]);
	check("growable block table handles >256 simultaneous allocations",
	      all_ok && vm.block_cap >= 300);

	vm_free(&vm);
}

/* Every used block in the heap, and none on top of another. */
static int heap_consistent(const MacVM *vm)
{
	int i, j;

	for (i = 0; i < vm->block_cap; i++) {
		const MacBlock *a = &vm->blocks[i];

		if (!a->used || !a->addr)
			continue;
		if (a->addr < vm->heap_start ||
		    a->addr + ((a->size + 3u) & ~3u) > vm->heap_end)
			return 0;
		for (j = i + 1; j < vm->block_cap; j++) {
			const MacBlock *b = &vm->blocks[j];
			uint32_t ae = a->addr + ((a->size ? a->size : 4) + 3u) / 4u * 4u;
			uint32_t be = b->addr + ((b->size ? b->size : 4) + 3u) / 4u * 4u;

			if (b->used && b->addr && a->addr < be && b->addr < ae)
				return 0;
		}
	}
	return 1;
}

/* The largest free run, found a byte at a time. */
static uint32_t brute_max_block(const MacVM *vm)
{
	uint32_t a, run = 0, best = 0;

	for (a = vm->heap_start; a < vm->heap_end; a += 4) {
		int i, used = 0;

		for (i = 0; i < vm->block_cap && !used; i++) {
			const MacBlock *b = &vm->blocks[i];
			uint32_t be = b->addr + ((b->size ? b->size : 4) + 3u) / 4u * 4u;

			used = b->used && b->addr && b->addr <= a && a < be;
		}
		run = used ? 0 : run + 4;
		if (run > best)
			best = run;
	}
	return best;
}

static void test_heap_allocator_model(void)
{
	MacVM vm;
	uint32_t hs[40], tags[40];
	int i, step, ok = 1, max_ok = 1, data_ok = 1;
	unsigned seed = 12345;

	assert(!vm_init(&vm, 192u * 1024u));
	vm.headless = 1;
	memset(hs, 0, sizeof(hs));
	for (step = 0; step < 400 && ok; step++) {
		int k;

		seed = seed * 1103515245u + 12345u;
		k = (int)((seed >> 16) % 40u);
		if (hs[k]) {
			uint32_t p = vm_handle_deref(&vm, hs[k]);

			if (p && vm_rd32(&vm, p) != tags[k])
				data_ok = 0;
			vm_free_handle(&vm, hs[k]);
			hs[k] = 0;
		} else {
			uint32_t size = 4u + ((seed >> 8) % 6000u);

			hs[k] = vm_alloc_handle(&vm, size, 0);
			if (hs[k]) {
				tags[k] = seed;
				vm_wr32(&vm, vm_handle_deref(&vm, hs[k]), seed);
			}
		}
		if ((step % 37) == 0)
			vm_compact_mem(&vm, 0);
		ok = heap_consistent(&vm);
		if ((step % 23) == 0 && vm_max_block(&vm) != brute_max_block(&vm))
			max_ok = 0;
	}
	for (i = 0; i < 40; i++)
		if (hs[i] && vm_rd32(&vm, vm_handle_deref(&vm, hs[i])) != tags[i])
			data_ok = 0;
	check("heap blocks never overlap through allocs, frees, compaction", ok);
	check("handle contents survive compaction", data_ok);
	check("MaxBlock is the largest free run in the heap", max_ok);
	{
		/* Compacted, the free space is one run at the top. */
		vm_compact_mem(&vm, 0);
		check("full compaction leaves one free run",
		      vm_max_block(&vm) == brute_max_block(&vm) &&
		      vm_max_block(&vm) + 64u >= vm_free_mem(&vm));
	}
	vm_free(&vm);
}

int main(void)
{
	printf("Classic 68k CPU & Mac OS Toolbox unit tests:\n");
	test_cpu_alu_and_branches();
	test_cpu_stack_movem_link();
	test_cpu_shifts_bits_68020();
	test_guest_memory_and_traps();
	test_classic_game_traps();
	test_classic_icon_extraction();
	test_classic_sound_bridge();
	test_vm_ticks_monotonic();
	test_low_mem_reclaim_and_mmap();
	test_heap_allocator_model();
	printf("%d checks passed\n", passed);
	return 0;
}
