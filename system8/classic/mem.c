/* SPDX-License-Identifier: GPL-2.0 */
/* Guest address space, Low-Memory Globals, Master Pointers, and Heap. */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "classic.h"

uint32_t vm_ticks(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 60 + ts.tv_nsec * 60 / 1000000000LL);
}

void vm_init_lowmem_defaults(MacVM *vm)
{
	/* Synthetic ExitToShell return trampoline at MAC_EXIT_STUB. */
	vm_wr16(vm, MAC_EXIT_STUB, 0xA9F4);	/* _ExitToShell */
	vm_wr16(vm, MAC_EXIT_STUB + 2, 0x4E75);	/* RTS */
	vm_wr16(vm, MAC_CALLBACK_RET, 0x4E71);	/* NOP sentinel */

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

int vm_init(MacVM *vm, uint32_t ram_bytes)
{
	memset(vm, 0, sizeof(*vm));
	if (ram_bytes < 256u * 1024u)
		ram_bytes = 256u * 1024u;
	if (ram_bytes > 4096u * 1024u)
		ram_bytes = 4096u * 1024u;
	vm->ram = calloc(1, ram_bytes);
	if (!vm->ram)
		return -1;
	vm->ram_size = ram_bytes;
	vm->heap_start = MAC_HEAP_BASE;
	vm->heap_end = ram_bytes - 0x10000u;	/* leave 64 KB for stack + A5 */
	vm->sys_ver = S8_CLASSIC_SYS_755;
	vm->rand_seed = 1;
	vm_init_lowmem_defaults(vm);
	return 0;
}

void vm_free(MacVM *vm)
{
	int i;

	vm_close_all_windows(vm);
	for (i = 0; i < MAC_MAX_RESFILES; i++) {
		if (vm->res_files[i].used) {
			s8_rsrc_free(&vm->res_files[i].map);
			free(vm->res_files[i].raw);
			vm->res_files[i].used = 0;
		}
	}
	free(vm->ram);
	vm->ram = 0;
	vm->ram_size = 0;
}

void vm_sync_lowmem(MacVM *vm)
{
	uint32_t mac_secs = (uint32_t)((uint64_t)time(0) + 2082844800ULL);
	uint32_t pt = ((uint32_t)(uint16_t)vm->mouse_gy << 16) |
		      (uint16_t)vm->mouse_gx;

	vm_wr32(vm, LM_TICKS, vm_ticks());
	vm_wr32(vm, LM_TIME, mac_secs);
	vm_wr16(vm, LM_MEMERR, (uint16_t)vm->mem_err);
	vm_wr16(vm, LM_RESERR, (uint16_t)vm->res_err);
	vm_wr32(vm, LM_HEAPEND, vm->heap_end);
	vm_wr32(vm, LM_APPLLIMIT, vm->heap_end);
	vm_wr16(vm, LM_CURMAP, (uint16_t)vm->cur_res_file);
	vm_wr8(vm, LM_MBSTATE, vm->mouse_down ? 0x00 : 0x80);
	vm_wr32(vm, LM_MTEMP, pt);
	vm_wr32(vm, LM_RAWMOUSE, pt);
	vm_wr32(vm, LM_MOUSE, pt);
	vm_write_bytes(vm, LM_KEYMAP, vm->key_map, 16);
	if (vm->a5_addr)
		vm_wr32(vm, LM_CURRENTA5, vm->a5_addr);
}

/* Strip Classic 24-bit Handle flag bits when an address exceeds RAM size. */
uint32_t vm_norm_addr(const MacVM *vm, uint32_t addr)
{
	if (addr < vm->ram_size)
		return addr;
	if ((addr & 0x00FFFFFFu) < vm->ram_size)
		return addr & 0x00FFFFFFu;
	return addr;
}

uint8_t vm_rd8(const MacVM *vm, uint32_t addr)
{
	addr = vm_norm_addr(vm, addr);
	return addr < vm->ram_size ? vm->ram[addr] : 0;
}

uint16_t vm_rd16(const MacVM *vm, uint32_t addr)
{
	addr = vm_norm_addr(vm, addr);
	if (addr + 2u > vm->ram_size)
		return 0;
	return s8_be16(vm->ram + addr);
}

uint32_t vm_rd32(const MacVM *vm, uint32_t addr)
{
	addr = vm_norm_addr(vm, addr);
	if (addr + 4u > vm->ram_size)
		return 0;
	return s8_be32(vm->ram + addr);
}

void vm_wr8(MacVM *vm, uint32_t addr, uint8_t v)
{
	addr = vm_norm_addr(vm, addr);
	if (addr < vm->ram_size)
		vm->ram[addr] = v;
}

void vm_wr16(MacVM *vm, uint32_t addr, uint16_t v)
{
	addr = vm_norm_addr(vm, addr);
	if (addr + 2u <= vm->ram_size)
		s8_put_be16(vm->ram + addr, v);
}

void vm_wr32(MacVM *vm, uint32_t addr, uint32_t v)
{
	addr = vm_norm_addr(vm, addr);
	if (addr + 4u <= vm->ram_size)
		s8_put_be32(vm->ram + addr, v);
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

void vm_push16(MacVM *vm, uint16_t v)
{
	vm->cpu.a[7] -= 2;
	vm_wr16(vm, vm->cpu.a[7], v);
}

void vm_push32(MacVM *vm, uint32_t v)
{
	vm->cpu.a[7] -= 4;
	vm_wr32(vm, vm->cpu.a[7], v);
}

uint16_t vm_pop16(MacVM *vm)
{
	uint16_t v = vm_rd16(vm, vm->cpu.a[7]);

	vm->cpu.a[7] += 2;
	return v;
}

uint32_t vm_pop32(MacVM *vm)
{
	uint32_t v = vm_rd32(vm, vm->cpu.a[7]);

	vm->cpu.a[7] += 4;
	return v;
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

		for (i = 0; i < MAC_MAX_BLOCKS; i++) {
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

static MacBlock *alloc_block(MacVM *vm, uint32_t size, int clear, int mp_idx)
{
	uint32_t addr;
	int i, slot = -1;

	for (i = 0; i < MAC_MAX_BLOCKS; i++) {
		if (!vm->blocks[i].used) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		vm->mem_err = memFullErr;
		return 0;
	}
	addr = find_gap(vm, size);
	if (!addr) {
		vm->mem_err = memFullErr;
		return 0;
	}
	if (clear && size)
		memset(vm->ram + addr, 0, size);
	memset(&vm->blocks[slot], 0, sizeof(vm->blocks[slot]));
	vm->blocks[slot].used = 1;
	vm->blocks[slot].addr = addr;
	vm->blocks[slot].size = size;
	vm->blocks[slot].mp_idx = mp_idx;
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
	for (i = 0; i < MAC_MAX_BLOCKS; i++)
		if (vm->blocks[i].used && vm->blocks[i].mp_idx < 0 &&
		    vm->blocks[i].addr == addr)
			return &vm->blocks[i];
	return 0;
}

void vm_free_ptr(MacVM *vm, uint32_t addr)
{
	MacBlock *b = find_ptr_block(vm, addr);

	if (b) {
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
	for (i = 0; i < MAC_MAX_BLOCKS; i++)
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
	b->used = 1;
	if (!fresh) {
		vm->mem_err = memFullErr;
		return -1;
	}
	if (old_addr && fresh != old_addr && old_size)
		memmove(vm->ram + fresh, vm->ram + old_addr, old_size);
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
	fresh = find_gap(vm, new_size);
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

	for (i = 0; i < MAC_MAX_BLOCKS; i++)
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

		for (i = 0; i < MAC_MAX_BLOCKS; i++) {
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
