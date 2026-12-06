/* SPDX-License-Identifier: GPL-2.0 */
/* Classic Mac OS Resource Manager and Segment Loader (CODE 0 + _LoadSeg). */
#define _GNU_SOURCE
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/mman.h>

#include "classic.h"

static int find_in_dir_ci(const char *dir, const char *leaf, char *out,
			  size_t room)
{
	DIR *d;
	struct dirent *de;

	if (!dir || !*dir || !leaf || !*leaf)
		return -1;
	snprintf(out, room, "%s/%s", dir, leaf);
	if (!access(out, R_OK))
		return 0;
	d = opendir(dir);
	if (!d)
		return -1;
	while ((de = readdir(d))) {
		if (!strcasecmp(de->d_name, leaf)) {
			snprintf(out, room, "%s/%s", dir, de->d_name);
			closedir(d);
			return 0;
		}
	}
	closedir(d);
	return -1;
}

int vm_resolve_path(const MacVM *vm, const char *mac_name, char *out,
		    size_t room)
{
	const char *leaf, *colon;

	if (!mac_name || !*mac_name || !room)
		return -1;
	out[0] = 0;
	if (mac_name[0] == '/') {
		snprintf(out, room, "%s", mac_name);
		return access(out, R_OK) == 0 ? 0 : -1;
	}
	colon = strrchr(mac_name, ':');
	leaf = colon ? colon + 1 : mac_name;
	if (!*leaf)
		return -1;
	if (vm->app_dir[0] && !find_in_dir_ci(vm->app_dir, leaf, out, room))
		return 0;
	if (!find_in_dir_ci(".", leaf, out, room))
		return 0;
	if (vm->app_dir[0])
		snprintf(out, room, "%s/%s", vm->app_dir, leaf);
	else
		snprintf(out, room, "%s", leaf);
	return -1;
}

int vm_open_res_file(MacVM *vm, const char *path)
{
	S8MacMap rmap;
	char resolved[S8_PATH_MAX];
	const char *use_path = path;
	int i;

	memset(&rmap, 0, sizeof(rmap));
	if (!vm_resolve_path(vm, path, resolved, sizeof(resolved)))
		use_path = resolved;
	if (s8_mac_map_rsrc(use_path, &rmap, 0) || !rmap.rsrc) {
		vm->res_err = fnfErr;
		return -1;
	}
	for (i = 1; i < MAC_MAX_RESFILES; i++) {
		if (!vm->res_files[i].used) {
			if (s8_rsrc_parse(rmap.rsrc, rmap.rsrc_len,
					  &vm->res_files[i].map)) {
				s8_mac_unmap(&rmap);
				vm->res_err = resFNotFound;
				return -1;
			}
			vm->res_files[i].used = 1;
			vm->res_files[i].file_map = rmap;
			vm->cur_res_file = i;
			vm->res_err = noErr;
			return i;
		}
	}
	s8_mac_unmap(&rmap);
	vm->res_err = resFNotFound;
	return -1;
}

void vm_close_res_file(MacVM *vm, int refnum)
{
	int i;

	if (refnum < 1 || refnum >= MAC_MAX_RESFILES ||
	    !vm->res_files[refnum].used)
		return;
	for (i = 0; i < vm->block_cap; i++) {
		if (vm->blocks[i].used && vm->blocks[i].is_rsrc &&
		    vm->blocks[i].rsrc_file == (uint8_t)refnum)
			vm->blocks[i].is_rsrc = 0;
	}
	s8_rsrc_free(&vm->res_files[refnum].map);
	s8_mac_unmap(&vm->res_files[refnum].file_map);
	memset(&vm->res_files[refnum], 0, sizeof(vm->res_files[refnum]));
	if (vm->cur_res_file == refnum) {
		vm->cur_res_file = 0;
		for (i = MAC_MAX_RESFILES - 1; i >= 1; i--) {
			if (vm->res_files[i].used) {
				vm->cur_res_file = i;
				break;
			}
		}
	}
}

static uint32_t load_rsrc_handle(MacVM *vm, int refnum, const S8Rsrc *r)
{
	uint32_t h, addr;
	MacBlock *b;
	int i;

	if (!r) {
		vm->res_err = resNotFound;
		return 0;
	}
	/* Return existing resource handle if already tracked in guest heap. */
	for (i = 0; i < vm->block_cap; i++) {
		b = &vm->blocks[i];
		if (b->used && b->mp_idx >= 0 && b->is_rsrc &&
		    b->rsrc_file == (uint8_t)refnum && b->rsrc_type == r->type &&
		    b->rsrc_id == r->id) {
			h = MAC_MP_BASE + (uint32_t)b->mp_idx * 4u;
			if ((b->rsrc_unloaded || !b->addr) && vm->res_load) {
				if (vm_realloc_handle(vm, h, r->size)) {
					vm->res_err = memFullErr;
					return 0;
				}
				addr = vm_handle_deref(vm, h);
				if (r->size) {
					vm_write_bytes(vm, addr, r->data, r->size);
					vm_cache_flush(vm, addr, r->size);
				}
				b->rsrc_unloaded = 0;
			}
			vm->res_err = noErr;
			return h;
		}
	}
	if (!vm->res_load) {
		h = vm_alloc_handle(vm, 0, 0);
		if (!h) {
			vm->res_err = memFullErr;
			return 0;
		}
		vm_empty_handle(vm, h);
		b = vm_find_handle_block(vm, h);
		if (b) {
			b->is_rsrc = 1;
			b->rsrc_unloaded = 1;
			b->rsrc_type = r->type;
			b->rsrc_id = r->id;
			b->rsrc_file = (uint8_t)refnum;
			if (r->attrs & 0x20u)
				b->state |= 0x40u;	/* resPurgeable */
			vm_block_set_name(b, r->name);
		}
		vm->res_err = noErr;
		return h;
	}
	h = vm_alloc_handle(vm, r->size, 0);
	if (!h) {
		vm->res_err = memFullErr;
		return 0;
	}
	addr = vm_handle_deref(vm, h);
	if (r->size) {
		vm_write_bytes(vm, addr, r->data, r->size);
		vm_cache_flush(vm, addr, r->size);
	}
	b = vm_find_handle_block(vm, h);
	if (b) {
		b->is_rsrc = 1;
		b->rsrc_unloaded = 0;
		b->rsrc_type = r->type;
		b->rsrc_id = r->id;
		b->rsrc_file = (uint8_t)refnum;
		if (r->attrs & 0x20u)
			b->state |= 0x40u;	/* resPurgeable */
		vm_block_set_name(b, r->name);
	}
	vm->res_err = noErr;
	return h;
}

static uint32_t find_added_rsrc(MacVM *vm, uint32_t type, int16_t id,
				const char *name, int one_only)
{
	int i;

	for (i = 0; i < vm->block_cap; i++) {
		MacBlock *b = &vm->blocks[i];

		if (!b->used || b->mp_idx < 0 || !b->is_rsrc ||
		    b->rsrc_type != type)
			continue;
		if (one_only && b->rsrc_file != (uint8_t)vm->cur_res_file)
			continue;
		if (name) {
			if (b->rsrc_name && !strcasecmp(b->rsrc_name, name))
				return MAC_MP_BASE + (uint32_t)b->mp_idx * 4u;
		} else if (b->rsrc_id == id) {
			return MAC_MP_BASE + (uint32_t)b->mp_idx * 4u;
		}
	}
	return 0;
}

static const S8Rsrc *find_rsrc_in(MacVM *vm, uint32_t type, int16_t id,
				  int one_only, int *file_out)
{
	int i;

	if (vm->cur_res_file >= 1 && vm->cur_res_file < MAC_MAX_RESFILES &&
	    vm->res_files[vm->cur_res_file].used) {
		const S8Rsrc *r = s8_rsrc_find(
			&vm->res_files[vm->cur_res_file].map, type, id);
		if (r) {
			if (file_out)
				*file_out = vm->cur_res_file;
			return r;
		}
	}
	if (one_only)
		return 0;
	for (i = MAC_MAX_RESFILES - 1; i >= 1; i--) {
		if (vm->res_files[i].used) {
			const S8Rsrc *r = s8_rsrc_find(&vm->res_files[i].map,
						       type, id);
			if (r) {
				if (file_out)
					*file_out = i;
				return r;
			}
		}
	}
	return 0;
}

uint32_t vm_get_resource(MacVM *vm, uint32_t type, int16_t id, int one_only)
{
	int ref = 0;
	const S8Rsrc *r = find_rsrc_in(vm, type, id, one_only, &ref);

	if (r)
		return load_rsrc_handle(vm, ref, r);
	{
		uint32_t h = find_added_rsrc(vm, type, id, 0, one_only);

		if (h) {
			vm->res_err = noErr;
			return h;
		}
	}
	vm->res_err = resNotFound;
	return 0;
}

uint32_t vm_get_named_resource(MacVM *vm, uint32_t type, const char *name,
			       int one_only)
{
	int i;

	if (vm->cur_res_file >= 1 && vm->cur_res_file < MAC_MAX_RESFILES &&
	    vm->res_files[vm->cur_res_file].used) {
		const S8Rsrc *r = s8_rsrc_find_named(
			&vm->res_files[vm->cur_res_file].map, type, name);
		if (r)
			return load_rsrc_handle(vm, vm->cur_res_file, r);
	}
	if (!one_only) {
		for (i = MAC_MAX_RESFILES - 1; i >= 1; i--) {
			if (vm->res_files[i].used) {
				const S8Rsrc *r = s8_rsrc_find_named(
					&vm->res_files[i].map, type, name);
				if (r)
					return load_rsrc_handle(vm, i, r);
			}
		}
	}
	{
		uint32_t h = find_added_rsrc(vm, type, 0, name, one_only);

		if (h) {
			vm->res_err = noErr;
			return h;
		}
	}
	vm->res_err = resNotFound;
	return 0;
}

int16_t vm_count_resources(MacVM *vm, uint32_t type, int one_only)
{
	int i, total = 0;

	if (one_only) {
		if (vm->cur_res_file >= 1 &&
		    vm->res_files[vm->cur_res_file].used)
			return (int16_t)s8_rsrc_count(
				&vm->res_files[vm->cur_res_file].map, type);
		return 0;
	}
	for (i = 1; i < MAC_MAX_RESFILES; i++)
		if (vm->res_files[i].used)
			total += s8_rsrc_count(&vm->res_files[i].map, type);
	return (int16_t)total;
}

uint32_t vm_get_ind_resource(MacVM *vm, uint32_t type, int16_t index,
			     int one_only)
{
	int i, rem = index;

	if (index < 1) {
		vm->res_err = resNotFound;
		return 0;
	}
	if (one_only) {
		if (vm->cur_res_file >= 1 &&
		    vm->res_files[vm->cur_res_file].used)
			return load_rsrc_handle(vm, vm->cur_res_file,
				s8_rsrc_ind(&vm->res_files[vm->cur_res_file].map,
					    type, index));
		vm->res_err = resNotFound;
		return 0;
	}
	for (i = MAC_MAX_RESFILES - 1; i >= 1; i--) {
		int c;

		if (!vm->res_files[i].used)
			continue;
		c = s8_rsrc_count(&vm->res_files[i].map, type);
		if (rem <= c)
			return load_rsrc_handle(vm, i,
				s8_rsrc_ind(&vm->res_files[i].map, type, rem));
		rem -= c;
	}
	vm->res_err = resNotFound;
	return 0;
}

void vm_release_resource(MacVM *vm, uint32_t handle)
{
	vm_free_handle(vm, handle);
}

void vm_load_resource(MacVM *vm, uint32_t handle)
{
	MacBlock *b = vm_find_handle_block(vm, handle);
	const S8Rsrc *r;

	if (!b || !b->is_rsrc)
		return;
	if (b->addr && !b->rsrc_unloaded) {
		vm->res_err = noErr;
		return;
	}
	if (b->rsrc_file < 1 || b->rsrc_file >= MAC_MAX_RESFILES ||
	    !vm->res_files[b->rsrc_file].used) {
		vm->res_err = resNotFound;
		return;
	}
	r = s8_rsrc_find(&vm->res_files[b->rsrc_file].map, b->rsrc_type,
			 b->rsrc_id);
	if (!r) {
		vm->res_err = resNotFound;
		return;
	}
	if (vm_realloc_handle(vm, handle, r->size)) {
		vm->res_err = memFullErr;
		return;
	}
	if (r->size) {
		uint32_t addr = vm_handle_deref(vm, handle);

		vm_write_bytes(vm, addr, r->data, r->size);
		vm_cache_flush(vm, addr, r->size);
	}
	b->rsrc_unloaded = 0;
	vm->res_err = noErr;
}

void vm_detach_resource(MacVM *vm, uint32_t handle)
{
	MacBlock *b = vm_find_handle_block(vm, handle);

	if (b) {
		b->is_rsrc = 0;
		b->rsrc_unloaded = 0;
		vm->res_err = noErr;
	} else {
		vm->res_err = resNotFound;
	}
}

void vm_add_resource(MacVM *vm, uint32_t handle, uint32_t type, int16_t id,
		     const char *name)
{
	MacBlock *b = vm_find_handle_block(vm, handle);

	if (!b) {
		vm->res_err = addResFailed;
		return;
	}
	b->is_rsrc = 1;
	b->rsrc_unloaded = 0;
	b->rsrc_type = type;
	b->rsrc_id = id;
	b->rsrc_file = (uint8_t)(vm->cur_res_file ? vm->cur_res_file : 1);
	vm_block_set_name(b, name);
	vm->res_err = noErr;
}

int vm_get_ind_string(MacVM *vm, int16_t str_id, int16_t index, char *out,
		      size_t room)
{
	const S8Rsrc *r = find_rsrc_in(vm, s8_fourcc('S', 'T', 'R', '#'),
				       str_id, 0, 0);
	const uint8_t *d, *end;
	uint16_t count, i;

	if (room)
		out[0] = 0;
	if (!r || r->size < 2 || index < 1)
		return -1;
	d = r->data;
	end = d + r->size;
	count = s8_be16(d);
	d += 2;
	for (i = 1; i <= count && d < end; i++) {
		uint8_t n = *d++;

		if (d + n > end)
			return -1;
		if (i == index) {
			size_t copy = n < room - 1 ? n : room - 1;

			memcpy(out, d, copy);
			out[copy] = 0;
			return 0;
		}
		d += n;
	}
	return -1;
}

/* ---- Segment Loader (CODE 0 + _LoadSeg + _Launch) ---- */

uint32_t vm_load_seg(MacVM *vm, int16_t seg_id)
{
	const S8Rsrc *r;
	uint32_t seg_base, code_base, jt_base, off;

	if (seg_id < 1 || seg_id >= MAC_MAX_SEGS)
		return 0;
	if (vm->seg_addr[seg_id])
		return vm->seg_addr[seg_id];
	r = find_rsrc_in(vm, s8_fourcc('C', 'O', 'D', 'E'), seg_id, 0, 0);
	if (!r || r->size < 6)
		return 0;
	seg_base = vm_alloc_ptr(vm, r->size, 0);
	if (!seg_base)
		return 0;
	vm_write_bytes(vm, seg_base, r->data, r->size);
	vm->seg_addr[seg_id] = seg_base;

	/* Standard 4-byte segment header precedes 68k instructions. */
	code_base = seg_base + 4u;
	jt_base = vm->a5_addr + vm->jt_offset;

	/* Patch every unloaded Jump Table entry belonging to seg_id:
	 *   unloaded: [off.w] [0x3F3C] [seg_id.w] [0xA9F0]
	 *   loaded:   [seg_id.w] [0x4EF9] [target.l]
	 */
	for (off = 0; off + 8u <= vm->jt_size; off += 8u) {
		uint32_t entry = jt_base + off;
		uint16_t e_off = vm_rd16(vm, entry);
		uint16_t e_op1 = vm_rd16(vm, entry + 2);
		int16_t e_seg = (int16_t)vm_rd16(vm, entry + 4);
		uint16_t e_trap = vm_rd16(vm, entry + 6);

		if (e_op1 == 0x3F3Cu && e_trap == 0xA9F0u && e_seg == seg_id) {
			uint32_t target = code_base + e_off;

			vm_wr16(vm, entry, (uint16_t)seg_id);
			vm_wr16(vm, entry + 2, 0x4EF9u);	/* JMP.L */
			vm_wr32(vm, entry + 4, target);
		}
	}
	vm_cache_flush(vm, seg_base, r->size);
	if (vm->jt_size)
		vm_cache_flush(vm, jt_base, vm->jt_size);
	return seg_base;
}

int vm_open_app(MacVM *vm, const char *path)
{
	S8MacMap rmap;
	const S8Rsrc *code0;
	uint32_t above_a5, below_a5, jt_size, jt_offset;
	uint32_t a5_base, stack_top;
	const char *slash, *base_name;

	memset(&rmap, 0, sizeof(rmap));
	if (s8_mac_map_rsrc(path, &rmap, &vm->info) || !rmap.rsrc)
		return -1;
	if (s8_rsrc_parse(rmap.rsrc, rmap.rsrc_len, &vm->res_files[1].map)) {
		s8_mac_unmap(&rmap);
		return -1;
	}
	vm->res_files[1].used = 1;
	vm->res_files[1].file_map = rmap;
	vm->cur_res_file = 1;
	vm_wr16(vm, LM_CURAPREFNUM, 1);

	snprintf(vm->app_path, sizeof(vm->app_path), "%s", path);
	slash = strrchr(path, '/');
	if (slash) {
		size_t dlen = slash == path ? 1 : (size_t)(slash - path);

		if (dlen >= sizeof(vm->app_dir))
			dlen = sizeof(vm->app_dir) - 1;
		memcpy(vm->app_dir, path, dlen);
		vm->app_dir[dlen] = 0;
		base_name = slash + 1;
	} else {
		snprintf(vm->app_dir, sizeof(vm->app_dir), ".");
		base_name = path;
	}
	if (vm->info.name[0])
		snprintf(vm->app_name, sizeof(vm->app_name), "%s",
			 vm->info.name);
	else
		snprintf(vm->app_name, sizeof(vm->app_name), "%s", base_name);
	vm_write_pstr(vm, LM_CURAPNAME, vm->app_name);

	code0 = s8_rsrc_find(&vm->res_files[1].map,
			     s8_fourcc('C', 'O', 'D', 'E'), 0);
	if (!code0 || code0->size < 16)
		return -1;

	above_a5 = s8_be32(code0->data);
	below_a5 = s8_be32(code0->data + 4);
	jt_size = s8_be32(code0->data + 8);
	jt_offset = s8_be32(code0->data + 12);

	if (above_a5 < jt_offset + jt_size)
		above_a5 = jt_offset + jt_size;
	if (above_a5 < 64)
		above_a5 = 64;
	if (below_a5 < 256)
		below_a5 = 256;
	if (16u + jt_size > code0->size)
		jt_size = code0->size - 16u;
	if (above_a5 + below_a5 + 0x18000u >= vm->ram_size)
		return -1;

	/* Place A5 world at the top of RAM, stack below it, heap below stack. */
	a5_base = (vm->ram_size - above_a5 - 64u) & ~15u;
	stack_top = (a5_base - below_a5 - 16u) & ~15u;
	vm->heap_end = (stack_top > 0x10000u + MAC_HEAP_BASE)
		       ? (stack_top - 0x10000u) : (stack_top - 0x4000u);
	vm->a5_addr = a5_base;
	vm->jt_offset = jt_offset;
	vm->jt_size = jt_size;

	/* Copy Jump Table to A5 + jt_offset. */
	if (jt_size) {
		vm_write_bytes(vm, a5_base + jt_offset, code0->data + 16,
			       jt_size);
		vm_cache_flush(vm, a5_base + jt_offset, jt_size);
	}

	vm->cpu.a[5] = a5_base;
	vm->cpu.a[7] = stack_top;
	vm_push32(vm, MAC_EXIT_STUB);
	/* Start at the first Jump Table entry (+2 = MOVE.W #1, -(SP); _LoadSeg). */
	vm->cpu.pc = a5_base + jt_offset + 2u;
	vm_sync_lowmem(vm);
	return 0;
}

int vm_launch(MacVM *vm, const char *mac_name)
{
	char target[S8_PATH_MAX];
	uint8_t appl_scratch[12];
	uint8_t *ram = vm->ram;
	uint32_t ram_size = vm->ram_size;
	int ram_is_mmap = vm->ram_is_mmap;
	int ram_mapped = vm->ram_mapped;
	int native_m68k = vm->native_m68k;
	MacBlock *blocks = vm->blocks;
	int block_cap = vm->block_cap;
	uint16_t sys_ver = vm->sys_ver;
	int headless = vm->headless;
	int16_t mx = vm->mouse_gx, my = vm->mouse_gy;
	uint32_t seed = vm->rand_seed;
	uint8_t sound_vol = vm->sound_vol;
	void (*sound_cb)(const uint8_t *, int, void *) = vm->sound_cb;
	void *sound_cb_user = vm->sound_cb_user;
	int i;

	if (vm_resolve_path(vm, mac_name, target, sizeof(target)))
		return -1;
	vm_read_bytes(vm, LM_APPLSCRATCH, appl_scratch, sizeof(appl_scratch));

	vm_close_all_windows(vm);
	vm_free_ui_tables(vm);
	for (i = 1; i < MAC_MAX_RESFILES; i++)
		if (vm->res_files[i].used)
			vm_close_res_file(vm, i);
	for (i = 1; i < MAC_MAX_FILES; i++) {
		if (vm->open_fds[i]) {
			close(vm->open_fds[i] - 1);
			vm->open_fds[i] = 0;
		}
	}
	for (i = 0; i < block_cap; i++)
		free(blocks[i].rsrc_name);
	memset(blocks, 0, (size_t)block_cap * sizeof(*blocks));

	memset(vm, 0, sizeof(*vm));
	/* Release untouched guest RAM pages back to Linux instead of dirtying
	 * the entire ram_size with memset (critical on 8 MB Macs). */
	if (!ram_is_mmap || madvise(ram, ram_size, MADV_DONTNEED) != 0)
		memset(ram, 0, ram_size);
	vm->ram = ram;
	vm->ram_size = ram_size;
	vm->ram_limit = ram_size >= 4u ? ram_size - 4u : 0;
	vm->ram_is_mmap = ram_is_mmap;
	vm->ram_mapped = ram_mapped;
	vm->native_m68k = native_m68k;
	vm->blocks = blocks;
	vm->block_cap = block_cap;
	vm->heap_start = MAC_HEAP_BASE;
	vm->heap_end = ram_size - 0x10000u;
	vm->sys_ver = sys_ver;
	vm->headless = headless;
	vm->mouse_gx = mx;
	vm->mouse_gy = my;
	vm->rand_seed = seed;
	vm->sound_vol = sound_vol;
	vm->sound_cb = sound_cb;
	vm->sound_cb_user = sound_cb_user;
	vm_init_lowmem_defaults(vm);
	vm_cache_flush(vm, 0, ram_size);
	vm_write_bytes(vm, LM_APPLSCRATCH, appl_scratch, sizeof(appl_scratch));

	return vm_open_app(vm, target);
}
