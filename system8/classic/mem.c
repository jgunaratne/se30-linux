/* SPDX-License-Identifier: GPL-2.0 */
/* Guest address space, Low-Memory Globals, Master Pointers, and Heap. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#ifdef __m68k__
#include <sys/syscall.h>
#include <asm/cachectl.h>
#endif

#include "classic.h"

void vm_cache_flush(const MacVM *vm, uint32_t addr, uint32_t len)
{
#ifdef __m68k__
	uint32_t start, end;

	if (!vm || !vm->native_m68k || !len)
		return;
	addr = vm_norm_addr(vm, addr);
	if (addr >= vm->ram_size)
		return;
	if (len > vm->ram_size - addr)
		len = vm->ram_size - addr;
	start = addr & ~4095u;
	end = (addr + len + 4095u) & ~4095u;
	if (end > vm->ram_size)
		end = vm->ram_size;
	if (end > start)
		syscall(SYS_cacheflush, (unsigned long)start,
			FLUSH_SCOPE_PAGE, FLUSH_CACHE_BOTH,
			(unsigned long)(end - start));
#else
	(void)vm;
	(void)addr;
	(void)len;
#endif
}

#ifdef __m68k__
static int range_is_unmapped(uint32_t limit)
{
	FILE *f = fopen("/proc/self/maps", "r");
	char line[256];

	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f)) {
		unsigned long lo = 0, hi = 0;

		if (sscanf(line, "%lx-%lx", &lo, &hi) == 2 && lo < limit) {
			fclose(f);
			return 0;
		}
	}
	fclose(f);
	return 1;
}
#endif

#define MAC_INIT_BLOCKS		256

uint32_t vm_ticks(void)
{
	struct timespec ts;
	uint64_t sec, us;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	/* Match the Classic Mac / ASC 60.154 Hz VBL rate (22257 / 370 Hz)
	 * without overflowing 64-bit arithmetic, so 370-sample/VBL RealSound
	 * streams do not slowly drift dry against the 22257 Hz audio FIFO. */
	sec = (uint64_t)(uint32_t)ts.tv_sec;
	us = (uint64_t)((uint32_t)ts.tv_nsec / 1000u);
	return (uint32_t)(sec * 60ULL +
			  (sec * 57000000ULL + us * 22257ULL) / 370000000ULL);
}

uint32_t vm_ticks_refresh(MacVM *vm)
{
	uint32_t t = vm_ticks();

	vm->cached_ticks = t;
	vm->last_clk_step = vm->step_count;
	return t;
}

void vm_init_lowmem_defaults(MacVM *vm)
{
	/* Synthetic ExitToShell return trampoline at MAC_EXIT_STUB. */
	vm_wr16(vm, MAC_EXIT_STUB, 0xA9F4);	/* _ExitToShell */
	vm_wr16(vm, MAC_EXIT_STUB + 2, 0x4E75);	/* RTS */
	vm_wr16(vm, MAC_CALLBACK_RET, 0x4AFC);	/* ILLEGAL sentinel (native) */
	vm_wr16(vm, MAC_TRAP_STUB, 0x4E75);	/* RTS */
	vm_wr16(vm, MAC_UNIMPL_TRAP, 0x4E75);	/* RTS */
	vm_cache_flush(vm, MAC_STUB_BASE, 64);

	/* Synthetic 128K+ / Mac II ROM header at MAC_ROM_STUB. */
	vm_wr16(vm, MAC_ROM_STUB + 8, 0x0178);	/* ROM version (Mac II/SE30) */

	/* Initialize standard Low-Memory Globals. */
	vm_wr32(vm, LM_APPLZONE, MAC_HEAP_BASE);
	vm_wr32(vm, LM_THEZONE, MAC_HEAP_BASE);
	vm_wr32(vm, LM_HEAPEND, vm->heap_end);
	vm_wr32(vm, LM_APPLLIMIT, vm->heap_end);
	vm_wr16(vm, LM_ROM85, 0x3FFF);		/* Color QuickDraw / 128K+ ROM */
	vm_wr32(vm, LM_ROMBASE, MAC_ROM_STUB);
	vm_wr32(vm, LM_LO3BYTES, 0x00FFFFFFu);
	memset(vm->ram + MAC_SOUNDBUF, 0x80, MAC_SOUNDBUF_BYTES);
	vm_wr8(vm, LM_SDVOLUME, vm->sound_vol);
	vm_wr32(vm, LM_SOUNDBASE, MAC_SOUNDBUF);
	vm_wr32(vm, LM_VIA, MAC_STUB_BASE + 0x200u);
	vm_wr16(vm, LM_SYSEVTMASK, 0xFFFF);
	vm_wr8(vm, LM_MBSTATE, 0x80);		/* mouse button up */
	vm_wr32(vm, LM_DOUBLETIME, 24);
	vm_wr32(vm, LM_CARETTIME, 32);
	vm_wr16(vm, LM_MBARHEIGHT, S8_MENUBAR_H);
	vm_wr32(vm, LM_RNDSEED, 1);
	vm_wr8(vm, LM_HILITEMODE, 0xFF);
	vm_write_bytes(vm, LM_DESKPATTERN, s8_qd_pat_gray.pat, 8);
	vm->res_load = 1;
	vm->last_vbl_tick = vm_ticks();
	vm_sync_lowmem(vm);
}

void vm_block_set_name(MacBlock *b, const char *name)
{
	free(b->rsrc_name);
	b->rsrc_name = 0;
	if (name && name[0]) {
		size_t n = strlen(name);

		if (n > 63)
			n = 63;
		b->rsrc_name = malloc(n + 1);
		if (b->rsrc_name) {
			memcpy(b->rsrc_name, name, n);
			b->rsrc_name[n] = 0;
		}
	}
}

void vm_free_ui_tables(MacVM *vm)
{
	int i;

	for (i = 0; i < MAC_MAX_DIALOGS; i++) {
		free(vm->dialogs[i].items);
		vm->dialogs[i].items = 0;
		vm->dialogs[i].used = 0;
		vm->dialogs[i].item_count = 0;
	}
	for (i = 0; i < MAC_MAX_MENUS; i++) {
		free(vm->menus[i].items);
		vm->menus[i].items = 0;
		vm->menus[i].used = 0;
		vm->menus[i].count = 0;
	}
	vm->mbar_count = 0;
}

int vm_init(MacVM *vm, uint32_t ram_bytes)
{
	void *p;

	memset(vm, 0, sizeof(*vm));
	if (ram_bytes < 256u * 1024u)
		ram_bytes = 256u * 1024u;
	if (ram_bytes > 4096u * 1024u)
		ram_bytes = 4096u * 1024u;
#ifdef __m68k__
	{
		const char *interp = getenv("S8_CLASSIC_INTERP");

		if ((!interp || *interp != '1') &&
		    range_is_unmapped(ram_bytes)) {
			p = mmap((void *)0, ram_bytes,
				 PROT_READ | PROT_WRITE | PROT_EXEC,
				 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
				 -1, 0);
			if (p == (void *)0) {
				vm->ram = (uint8_t *)0;
				vm->ram_is_mmap = 1;
				vm->ram_mapped = 1;
				vm->native_m68k = 1;
			}
		}
	}
#endif
	if (!vm->ram_mapped) {
		p = mmap(0, ram_bytes, PROT_READ | PROT_WRITE,
			 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (p != MAP_FAILED) {
			vm->ram = (uint8_t *)p;
			vm->ram_is_mmap = 1;
			vm->ram_mapped = 1;
		} else {
			vm->ram = calloc(1, ram_bytes);
			vm->ram_is_mmap = 0;
			vm->ram_mapped = vm->ram != 0;
		}
	}
	if (!vm->ram_mapped)
		return -1;
	vm->blocks = calloc(MAC_INIT_BLOCKS, sizeof(*vm->blocks));
	if (!vm->blocks) {
		if (vm->ram_is_mmap)
			munmap(vm->ram, ram_bytes);
		else
			free(vm->ram);
		vm->ram = 0;
		vm->ram_mapped = 0;
		vm->native_m68k = 0;
		return -1;
	}
	vm->block_cap = MAC_INIT_BLOCKS;
	vm->ram_size = ram_bytes;
	vm->ram_limit = ram_bytes >= 4u ? ram_bytes - 4u : 0;
	vm->heap_start = MAC_HEAP_BASE;
	vm->heap_end = ram_bytes - 0x10000u;	/* leave 64 KB for stack + A5 */
	vm->sys_ver = S8_CLASSIC_SYS_755;
	vm->sound_vol = S8_SOUND_VOL_DEFAULT;
	vm->rand_seed = 1;
	vm_init_lowmem_defaults(vm);
	return 0;
}

void vm_free(MacVM *vm)
{
	int i;

	if (vm->native_m68k)
		cpu68k_native_set_timer(0);
	vm_close_all_windows(vm);
	vm_free_ui_tables(vm);
	for (i = 0; i < MAC_MAX_RESFILES; i++) {
		if (vm->res_files[i].used) {
			s8_rsrc_free(&vm->res_files[i].map);
			s8_mac_unmap(&vm->res_files[i].file_map);
			vm->res_files[i].used = 0;
		}
	}
	if (vm->blocks) {
		for (i = 0; i < vm->block_cap; i++)
			free(vm->blocks[i].rsrc_name);
		free(vm->blocks);
		vm->blocks = 0;
		vm->block_cap = 0;
	}
	if (vm->ram_mapped) {
		if (vm->ram_is_mmap)
			munmap(vm->ram, vm->ram_size);
		else
			free(vm->ram);
		vm->ram = 0;
		vm->ram_mapped = 0;
	}
	vm->ram_size = 0;
	vm->ram_limit = 0;
	vm->ram_is_mmap = 0;
	vm->native_m68k = 0;
}

void vm_sync_lowmem_at(MacVM *vm, uint32_t ticks)
{
	uint32_t pt = ((uint32_t)(uint16_t)vm->mouse_gy << 16) |
		      (uint16_t)vm->mouse_gx;

	if (!vm->cached_mac_secs ||
	    (uint32_t)(ticks - vm->last_time_tick) >= 60u) {
		vm->cached_mac_secs =
			(uint32_t)((uint64_t)time(0) + 2082844800ULL);
		vm->last_time_tick = ticks;
	}
	vm->last_sync_tick = ticks;
	vm_wr32(vm, LM_TICKS, ticks);
	vm_wr32(vm, LM_TIME, vm->cached_mac_secs);
	vm_wr16(vm, LM_MEMERR, (uint16_t)vm->mem_err);
	vm_wr16(vm, LM_RESERR, (uint16_t)vm->res_err);
	vm_wr32(vm, LM_HEAPEND, vm->heap_end);
	vm_wr32(vm, LM_APPLLIMIT, vm->heap_end);
	vm_wr16(vm, LM_CURMAP, (uint16_t)vm->cur_res_file);
	vm_wr8(vm, LM_MBSTATE, vm->mouse_down ? 0x00 : 0x80);
	vm_wr32(vm, LM_MTEMP, pt);
	vm_wr32(vm, LM_RAWMOUSE, pt);
	vm_wr32(vm, LM_MOUSE, pt);
	memcpy(vm->ram + LM_KEYMAP, vm->key_map, 16);
	if (vm->a5_addr)
		vm_wr32(vm, LM_CURRENTA5, vm->a5_addr);
}

void vm_sync_lowmem(MacVM *vm)
{
	vm_sync_lowmem_at(vm, vm_ticks_refresh(vm));
}

void vm_read_bytes(const MacVM *vm, uint32_t addr, void *dst, uint32_t len)
{
	uint8_t *out = dst;
	uint32_t i;

	addr = vm_norm_addr(vm, addr);
	if (addr + len <= vm->ram_size) {
		memcpy(out, vm->ram + addr, len);
		return;
	}
	for (i = 0; i < len; i++)
		out[i] = vm_rd8(vm, addr + i);
}

void vm_write_bytes(MacVM *vm, uint32_t addr, const void *src, uint32_t len)
{
	const uint8_t *in = src;
	uint32_t i;

	addr = vm_norm_addr(vm, addr);
	if (addr + len <= vm->ram_size) {
		memcpy(vm->ram + addr, in, len);
		return;
	}
	for (i = 0; i < len; i++)
		vm_wr8(vm, addr + i, in[i]);
}

void vm_read_pstr(const MacVM *vm, uint32_t addr, char *out, size_t room)
{
	uint8_t len;

	if (!room)
		return;
	if (!addr) {
		out[0] = 0;
		return;
	}
	len = vm_rd8(vm, addr);
	if (len >= room)
		len = (uint8_t)(room - 1);
	vm_read_bytes(vm, addr + 1, out, len);
	out[len] = 0;
}

void vm_write_pstr(MacVM *vm, uint32_t addr, const char *s)
{
	size_t n;

	if (!addr)
		return;
	n = s ? strlen(s) : 0;
	if (n > 255)
		n = 255;
	vm_wr8(vm, addr, (uint8_t)n);
	if (n)
		vm_write_bytes(vm, addr + 1, s, (uint32_t)n);
}

void vm_rd_rect(const MacVM *vm, uint32_t addr, int16_t *t, int16_t *l,
		int16_t *b, int16_t *r)
{
	*t = (int16_t)vm_rd16(vm, addr);
	*l = (int16_t)vm_rd16(vm, addr + 2);
	*b = (int16_t)vm_rd16(vm, addr + 4);
	*r = (int16_t)vm_rd16(vm, addr + 6);
}

void vm_wr_rect(MacVM *vm, uint32_t addr, int16_t t, int16_t l,
		int16_t b, int16_t r)
{
	vm_wr16(vm, addr, (uint16_t)t);
	vm_wr16(vm, addr + 2, (uint16_t)l);
	vm_wr16(vm, addr + 4, (uint16_t)b);
	vm_wr16(vm, addr + 6, (uint16_t)r);
}

/* ---- Guest Heap Allocator ---- */

static uint32_t align4(uint32_t n)
{
	return (n + 3u) & ~3u;
}

/* Finds the lowest gap of at least need bytes in [heap_start, heap_end). */
static uint32_t find_gap(const MacVM *vm, uint32_t need)
{
	uint32_t cur = vm->heap_start;

	if (need == 0)
		need = 4;
	need = align4(need);
	for (;;) {
		uint32_t next_blk = vm->heap_end;
		int i;

		for (i = 0; i < vm->block_cap; i++) {
			const MacBlock *b = &vm->blocks[i];
			uint32_t bend;

			if (!b->used || !b->addr)
				continue;
			bend = b->addr + align4(b->size ? b->size : 4);
			if (b->addr <= cur && bend > cur) {
				cur = bend;
				next_blk = cur;
				break;
			}
			if (b->addr > cur && b->addr < next_blk)
				next_blk = b->addr;
		}
		if (next_blk == cur)
			continue;
		if (cur + need <= next_blk)
			return cur;
		if (next_blk >= vm->heap_end)
			return 0;
		cur = next_blk;
	}
}

void vm_purge_mem(MacVM *vm, uint32_t needed)
{
	int i;

	for (i = 0; i < vm->block_cap; i++) {
		MacBlock *b = &vm->blocks[i];

		if (!b->used || b->mp_idx < 0 || !b->addr)
			continue;
		if (!(b->state & 0x40u) || (b->state & 0x80u))
			continue;
		b->addr = 0;
		b->size = 0;
		if (b->is_rsrc)
			b->rsrc_unloaded = 1;
		vm_wr32(vm, MAC_MP_BASE + (uint32_t)b->mp_idx * 4u, 0);
		if (needed && find_gap(vm, needed))
			return;
	}
}

uint32_t vm_compact_mem(MacVM *vm, uint32_t needed)
{
	uint32_t cursor = vm->heap_start;

	for (;;) {
		int best = -1, i;
		uint32_t best_addr = vm->heap_end;

		for (i = 0; i < vm->block_cap; i++) {
			const MacBlock *b = &vm->blocks[i];

			if (!b->used || !b->addr)
				continue;
			if (b->addr >= cursor && b->addr < best_addr) {
				best_addr = b->addr;
				best = i;
			}
		}
		if (best < 0)
			break;
		{
			MacBlock *b = &vm->blocks[best];
			uint32_t span = align4(b->size ? b->size : 4);

			if (b->mp_idx >= 0 && !(b->state & 0x80u)) {
				uint32_t dst;

				b->used = 0;
				dst = find_gap(vm, b->size);
				b->used = 1;
				if (dst && dst < b->addr) {
					if (b->size) {
						memmove(vm->ram + dst,
							vm->ram + b->addr,
							b->size);
						vm_cache_flush(vm, dst,
							       b->size);
					}
					b->addr = dst;
					vm_wr32(vm,
						MAC_MP_BASE +
							(uint32_t)b->mp_idx *
								4u,
						dst);
					if (needed && find_gap(vm, needed))
						return vm_max_block(vm);
				}
			}
			cursor = best_addr + span;
		}
	}
	return vm_max_block(vm);
}

static uint32_t find_gap_with_reclaim(MacVM *vm, uint32_t need)
{
	uint32_t addr = find_gap(vm, need);

	if (addr)
		return addr;
	vm_purge_mem(vm, need);
	addr = find_gap(vm, need);
	if (addr)
		return addr;
	vm_compact_mem(vm, need);
	return find_gap(vm, need);
}

static int grow_blocks(MacVM *vm)
{
	int next = vm->block_cap ? vm->block_cap * 2 : MAC_INIT_BLOCKS;
	MacBlock *nb;

	if (vm->block_cap >= MAC_MAX_BLOCKS)
		return -1;
	if (next > MAC_MAX_BLOCKS)
		next = MAC_MAX_BLOCKS;
	nb = realloc(vm->blocks, (size_t)next * sizeof(*nb));
	if (!nb)
		return -1;
	memset(nb + vm->block_cap, 0,
	       (size_t)(next - vm->block_cap) * sizeof(*nb));
	vm->blocks = nb;
	vm->block_cap = next;
	return 0;
}

static MacBlock *alloc_block(MacVM *vm, uint32_t size, int clear, int mp_idx)
{
	uint32_t addr;
	int i, slot = -1;

	for (i = 0; i < vm->block_cap; i++) {
		if (!vm->blocks[i].used) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		int old_cap = vm->block_cap;

		if (grow_blocks(vm) == 0)
			slot = old_cap;
	}
	if (slot < 0) {
		vm->mem_err = memFullErr;
		return 0;
	}
	addr = find_gap_with_reclaim(vm, size);
	if (!addr) {
		vm->mem_err = memFullErr;
		return 0;
	}
	if (clear && size)
		memset(vm->ram + addr, 0, size);
	free(vm->blocks[slot].rsrc_name);
	memset(&vm->blocks[slot], 0, sizeof(vm->blocks[slot]));
	vm->blocks[slot].used = 1;
	vm->blocks[slot].addr = addr;
	vm->blocks[slot].size = size;
	vm->blocks[slot].mp_idx = (int16_t)mp_idx;
	vm->mem_err = noErr;
	return &vm->blocks[slot];
}

uint32_t vm_alloc_ptr(MacVM *vm, uint32_t size, int clear)
{
	MacBlock *b = alloc_block(vm, size, clear, -1);

	return b ? b->addr : 0;
}

static MacBlock *find_ptr_block(MacVM *vm, uint32_t addr)
{
	int i;

	addr = vm_norm_addr(vm, addr);
	for (i = 0; i < vm->block_cap; i++)
		if (vm->blocks[i].used && vm->blocks[i].mp_idx < 0 &&
		    vm->blocks[i].addr == addr)
			return &vm->blocks[i];
	return 0;
}

void vm_free_ptr(MacVM *vm, uint32_t addr)
{
	MacBlock *b = find_ptr_block(vm, addr);

	if (b) {
		free(b->rsrc_name);
		b->rsrc_name = 0;
		b->used = 0;
		vm->mem_err = noErr;
	} else {
		vm->mem_err = memWZErr;
	}
}

int32_t vm_ptr_size(MacVM *vm, uint32_t addr)
{
	MacBlock *b = find_ptr_block(vm, addr);

	if (!b) {
		vm->mem_err = memWZErr;
		return 0;
	}
	vm->mem_err = noErr;
	return (int32_t)b->size;
}

int vm_set_ptr_size(MacVM *vm, uint32_t addr, uint32_t new_size)
{
	MacBlock *b = find_ptr_block(vm, addr);

	if (!b) {
		vm->mem_err = memWZErr;
		return -1;
	}
	if (new_size <= b->size) {
		b->size = new_size;
		vm->mem_err = noErr;
		return 0;
	}
	vm->mem_err = memFullErr;
	return -1;
}

uint32_t vm_alloc_handle(MacVM *vm, uint32_t size, int clear)
{
	int mp = -1;
	uint32_t i, haddr;
	MacBlock *b;

	for (i = 0; i < MAC_MP_COUNT; i++) {
		if (!vm->mp_used[i]) {
			mp = (int)i;
			break;
		}
	}
	if (mp < 0) {
		vm->mem_err = memFullErr;
		return 0;
	}
	b = alloc_block(vm, size, clear, mp);
	if (!b)
		return 0;
	vm->mp_used[mp] = 1;
	haddr = MAC_MP_BASE + (uint32_t)mp * 4u;
	vm_wr32(vm, haddr, b->addr);
	return haddr;
}

MacBlock *vm_find_handle_block(MacVM *vm, uint32_t handle)
{
	uint32_t mp;
	int i;

	handle = vm_norm_addr(vm, handle);
	if (handle < MAC_MP_BASE ||
	    handle >= MAC_MP_BASE + MAC_MP_COUNT * 4u ||
	    (handle & 3u))
		return 0;
	mp = (handle - MAC_MP_BASE) / 4u;
	for (i = 0; i < vm->block_cap; i++)
		if (vm->blocks[i].used && vm->blocks[i].mp_idx == (int)mp)
			return &vm->blocks[i];
	return 0;
}

void vm_free_handle(MacVM *vm, uint32_t handle)
{
	MacBlock *b = vm_find_handle_block(vm, handle);

	if (!b) {
		vm->mem_err = nilHandleErr;
		return;
	}
	vm->mp_used[b->mp_idx] = 0;
	vm_wr32(vm, MAC_MP_BASE + (uint32_t)b->mp_idx * 4u, 0);
	free(b->rsrc_name);
	b->rsrc_name = 0;
	b->used = 0;
	vm->mem_err = noErr;
}

uint32_t vm_handle_deref(const MacVM *vm, uint32_t handle)
{
	if (!handle)
		return 0;
	return vm_norm_addr(vm, vm_rd32(vm, handle));
}

int32_t vm_handle_size(MacVM *vm, uint32_t handle)
{
	MacBlock *b = vm_find_handle_block(vm, handle);

	if (!b) {
		vm->mem_err = nilHandleErr;
		return 0;
	}
	vm->mem_err = noErr;
	return (int32_t)b->size;
}

int vm_set_handle_size(MacVM *vm, uint32_t handle, uint32_t new_size)
{
	MacBlock *b = vm_find_handle_block(vm, handle);
	uint32_t old_addr, old_size, fresh;

	if (!b) {
		vm->mem_err = nilHandleErr;
		return -1;
	}
	if (b->addr && new_size <= b->size) {
		b->size = new_size;
		vm->mem_err = noErr;
		return 0;
	}
	old_addr = b->addr;
	old_size = b->size;
	/* Temporarily mark unused if unlocked so find_gap can relocate. */
	b->used = 0;
	fresh = find_gap(vm, new_size);
	if (!fresh) {
		vm_purge_mem(vm, new_size);
		fresh = find_gap(vm, new_size);
	}
	b->used = 1;
	if (!fresh) {
		vm->mem_err = memFullErr;
		return -1;
	}
	if (old_addr && fresh != old_addr && old_size) {
		memmove(vm->ram + fresh, vm->ram + old_addr, old_size);
		vm_cache_flush(vm, fresh, old_size);
	}
	b->addr = fresh;
	b->size = new_size;
	b->rsrc_unloaded = 0;
	vm_wr32(vm, MAC_MP_BASE + (uint32_t)b->mp_idx * 4u, fresh);
	vm->mem_err = noErr;
	return 0;
}

void vm_empty_handle(MacVM *vm, uint32_t handle)
{
	MacBlock *b = vm_find_handle_block(vm, handle);

	if (!b) {
		vm->mem_err = nilHandleErr;
		return;
	}
	b->addr = 0;
	b->size = 0;
	if (b->is_rsrc)
		b->rsrc_unloaded = 1;
	vm_wr32(vm, MAC_MP_BASE + (uint32_t)b->mp_idx * 4u, 0);
	vm->mem_err = noErr;
}

int vm_realloc_handle(MacVM *vm, uint32_t handle, uint32_t new_size)
{
	MacBlock *b = vm_find_handle_block(vm, handle);
	uint32_t fresh;

	if (!b) {
		vm->mem_err = nilHandleErr;
		return -1;
	}
	b->addr = 0;
	b->size = 0;
	fresh = find_gap_with_reclaim(vm, new_size);
	if (!fresh) {
		vm_wr32(vm, MAC_MP_BASE + (uint32_t)b->mp_idx * 4u, 0);
		vm->mem_err = memFullErr;
		return -1;
	}
	b->addr = fresh;
	b->size = new_size;
	b->rsrc_unloaded = 0;
	vm_wr32(vm, MAC_MP_BASE + (uint32_t)b->mp_idx * 4u, fresh);
	vm->mem_err = noErr;
	return 0;
}

uint32_t vm_free_mem(const MacVM *vm)
{
	uint32_t used = 0;
	int i;

	for (i = 0; i < vm->block_cap; i++)
		if (vm->blocks[i].used && vm->blocks[i].addr)
			used += align4(vm->blocks[i].size ? vm->blocks[i].size : 4);
	return vm->heap_end > vm->heap_start + used
	       ? vm->heap_end - vm->heap_start - used : 0;
}

uint32_t vm_max_block(const MacVM *vm)
{
	uint32_t cur = vm->heap_start, best = 0;

	for (;;) {
		uint32_t next_blk = vm->heap_end;
		int i;

		for (i = 0; i < vm->block_cap; i++) {
			const MacBlock *b = &vm->blocks[i];
			uint32_t bend;

			if (!b->used || !b->addr)
				continue;
			bend = b->addr + align4(b->size ? b->size : 4);
			if (b->addr <= cur && bend > cur) {
				cur = bend;
				next_blk = cur;
				break;
			}
			if (b->addr > cur && b->addr < next_blk)
				next_blk = b->addr;
		}
		if (next_blk == cur)
			continue;
		if (next_blk > cur && next_blk - cur > best)
			best = next_blk - cur;
		if (next_blk >= vm->heap_end)
			break;
		cur = next_blk;
	}
	return best;
}
