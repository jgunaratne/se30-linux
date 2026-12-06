/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Unit tests for the 68k CPU interpreter, guest Memory Manager, Resource Fork
 * parser, Segment Loader, and OS/Toolbox traps.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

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

int main(void)
{
	printf("Classic 68k CPU & Mac OS Toolbox unit tests:\n");
	test_cpu_alu_and_branches();
	test_cpu_stack_movem_link();
	test_cpu_shifts_bits_68020();
	test_guest_memory_and_traps();
	printf("%d checks passed\n", passed);
	return 0;
}
