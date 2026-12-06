/* SPDX-License-Identifier: GPL-2.0 */
/* Classic 68k Macintosh binary container and resource fork parser. */
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "s8/macbin.h"

#define MAC_MAX_FORK	(16 * 1024 * 1024)
#define MAC_MAX_RSRC	4096

void s8_fourcc_str(uint32_t code, char out[5])
{
	int i;

	for (i = 0; i < 4; i++) {
		unsigned char c = (unsigned char)(code >> (24 - 8 * i));

		out[i] = (c >= 0x20 && c <= 0x7E) ? (char)c : '?';
	}
	out[4] = 0;
}

static uint32_t pad128(uint32_t n)
{
	return (n + 127u) & ~127u;
}

/* ---- Resource Fork parser ---- */

int s8_rsrc_parse(const uint8_t *raw, size_t len, S8RsrcMap *map)
{
	uint32_t data_off, map_off, data_len, map_len;
	uint16_t type_off, name_off, ntypes_m1;
	size_t type_base, name_base, i;
	int total = 0, out = 0;

	memset(map, 0, sizeof(*map));
	if (!raw || len < 256 + 30)
		return -1;
	data_off = s8_be32(raw);
	map_off = s8_be32(raw + 4);
	data_len = s8_be32(raw + 8);
	map_len = s8_be32(raw + 12);
	if (data_off < 16 || map_len < 30)
		return -1;
	if ((size_t)data_off + data_len > len ||
	    (size_t)map_off + map_len > len ||
	    map_off < data_off + data_len)
		return -1;
	type_off = s8_be16(raw + map_off + 24);
	name_off = s8_be16(raw + map_off + 26);
	if (type_off < 28 || (uint32_t)type_off + 2u > map_len ||
	    (uint32_t)name_off > map_len)
		return -1;
	type_base = (size_t)map_off + type_off;
	name_base = (size_t)map_off + name_off;
	ntypes_m1 = s8_be16(raw + type_base);
	if (ntypes_m1 == 0xFFFF) {
		map->raw = raw;
		map->raw_len = len;
		return 0;
	}
	if ((size_t)(ntypes_m1 + 1) * 8 + 2 > (size_t)map_len - type_off)
		return -1;

	/* First pass: validate and count entries. */
	for (i = 0; i <= ntypes_m1; i++) {
		const uint8_t *te = raw + type_base + 2 + i * 8;
		uint16_t cnt_m1 = s8_be16(te + 4);
		uint16_t ref_off = s8_be16(te + 6);
		size_t need = (size_t)(cnt_m1 + 1) * 12;

		if (type_base + ref_off + need > (size_t)map_off + map_len)
			return -1;
		total += (int)cnt_m1 + 1;
		if (total > MAC_MAX_RSRC)
			return -1;
	}

	map->items = calloc(total ? (size_t)total : 1, sizeof(*map->items));
	if (!map->items)
		return -1;
	map->raw = raw;
	map->raw_len = len;

	/* Second pass: populate entries. */
	for (i = 0; i <= ntypes_m1; i++) {
		const uint8_t *te = raw + type_base + 2 + i * 8;
		uint32_t rtype = s8_be32(te);
		uint16_t cnt_m1 = s8_be16(te + 4);
		uint16_t ref_off = s8_be16(te + 6);
		size_t j;

		for (j = 0; j <= cnt_m1; j++) {
			const uint8_t *re = raw + type_base + ref_off + j * 12;
			int16_t rid = (int16_t)s8_be16(re);
			int16_t noff = (int16_t)s8_be16(re + 2);
			uint8_t attrs = re[4];
			uint32_t doff = ((uint32_t)re[5] << 16) |
					((uint32_t)re[6] << 8) | re[7];
			uint32_t rlen;
			S8Rsrc *it;

			if ((size_t)doff + 4 > data_len) {
				s8_rsrc_free(map);
				return -1;
			}
			rlen = s8_be32(raw + data_off + doff);
			if ((size_t)doff + 4 + rlen > data_len) {
				s8_rsrc_free(map);
				return -1;
			}
			it = &map->items[out++];
			it->type = rtype;
			it->id = rid;
			it->attrs = attrs;
			it->data = raw + data_off + doff + 4;
			it->size = rlen;
			if (noff >= 0 &&
			    name_base + (size_t)noff < (size_t)map_off + map_len) {
				uint8_t nlen = raw[name_base + (size_t)noff];

				if (name_base + (size_t)noff + 1 + nlen <=
				    (size_t)map_off + map_len) {
					size_t copy = nlen < sizeof(it->name) - 1
						      ? nlen
						      : sizeof(it->name) - 1;
					memcpy(it->name,
					       raw + name_base + (size_t)noff + 1,
					       copy);
					it->name[copy] = 0;
				}
			}
		}
	}
	map->count = out;
	return 0;
}

void s8_rsrc_free(S8RsrcMap *map)
{
	free(map->items);
	memset(map, 0, sizeof(*map));
}

const S8Rsrc *s8_rsrc_find(const S8RsrcMap *map, uint32_t type, int16_t id)
{
	int i;

	for (i = 0; i < map->count; i++)
		if (map->items[i].type == type && map->items[i].id == id)
			return &map->items[i];
	return 0;
}

const S8Rsrc *s8_rsrc_find_named(const S8RsrcMap *map, uint32_t type,
				 const char *name)
{
	int i;

	if (!name)
		return 0;
	for (i = 0; i < map->count; i++)
		if (map->items[i].type == type &&
		    !strcasecmp(map->items[i].name, name))
			return &map->items[i];
	return 0;
}

int s8_rsrc_count(const S8RsrcMap *map, uint32_t type)
{
	int i, n = 0;

	for (i = 0; i < map->count; i++)
		if (map->items[i].type == type)
			n++;
	return n;
}

const S8Rsrc *s8_rsrc_ind(const S8RsrcMap *map, uint32_t type, int index_1based)
{
	int i, n = 0;

	if (index_1based < 1)
		return 0;
	for (i = 0; i < map->count; i++)
		if (map->items[i].type == type && ++n == index_1based)
			return &map->items[i];
	return 0;
}

/* ---- File reading & read-only mmap helpers ---- */

static const uint8_t *map_file_ro(const char *path, size_t *len_out)
{
	struct stat st;
	void *p;
	int fd;

	*len_out = 0;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) ||
	    st.st_size <= 0 || st.st_size > MAC_MAX_FORK) {
		close(fd);
		return 0;
	}
	p = mmap(0, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (p == MAP_FAILED)
		return 0;
	*len_out = (size_t)st.st_size;
	return (const uint8_t *)p;
}

static void unmap_file_ro(const uint8_t *p, size_t len)
{
	if (p && len)
		munmap((void *)p, len);
}

void s8_mac_unmap(S8MacMap *map)
{
	if (!map)
		return;
	if (map->map_base && map->map_len)
		munmap(map->map_base, map->map_len);
	memset(map, 0, sizeof(*map));
}

static int inspect_rsrc_meta(const uint8_t *rsrc, size_t rlen, S8MacInfo *info)
{
	S8RsrcMap map;
	const S8Rsrc *r;

	if (s8_rsrc_parse(rsrc, rlen, &map))
		return -1;
	r = s8_rsrc_find(&map, s8_fourcc('C', 'O', 'D', 'E'), 0);
	if (r && r->size >= 16)
		info->has_code0 = 1;
	r = s8_rsrc_find(&map, s8_fourcc('v', 'e', 'r', 's'), 1);
	if (r && r->size >= 7) {
		uint8_t slen = r->data[6];

		if ((size_t)7 + slen <= r->size) {
			size_t copy = slen < sizeof(info->version) - 1
				      ? slen : sizeof(info->version) - 1;
			memcpy(info->version, r->data + 7, copy);
			info->version[copy] = 0;
		}
	}
	s8_rsrc_free(&map);
	return 0;
}

/* Checks whether hdr[0..127] is a plausible MacBinary II/III header. */
static int parse_macbinary_hdr(const uint8_t hdr[128], size_t file_size,
			       uint32_t *data_off, uint32_t *dlen,
			       uint32_t *rsrc_off, uint32_t *rlen,
			       S8MacInfo *info)
{
	uint8_t nlen;
	uint16_t sec;
	uint32_t dl, rl, doff, roff;

	if (file_size < 128)
		return 0;
	if (hdr[0] != 0 || hdr[74] != 0 || hdr[82] != 0)
		return 0;
	nlen = hdr[1];
	if (nlen < 1 || nlen > 63)
		return 0;
	dl = s8_be32(hdr + 83);
	rl = s8_be32(hdr + 87);
	sec = s8_be16(hdr + 120);
	if (dl > MAC_MAX_FORK || rl > MAC_MAX_FORK)
		return 0;
	doff = 128u + (sec ? pad128(sec) : 0u);
	roff = doff + (dl ? pad128(dl) : 0u);
	if ((size_t)roff + rl > file_size)
		return 0;
	if (data_off)
		*data_off = doff;
	if (dlen)
		*dlen = dl;
	if (rsrc_off)
		*rsrc_off = roff;
	if (rlen)
		*rlen = rl;
	if (info) {
		info->format = S8_MAC_MACBINARY;
		info->type = s8_be32(hdr + 65);
		info->creator = s8_be32(hdr + 69);
		memcpy(info->name, hdr + 2, nlen);
		info->name[nlen] = 0;
		info->data_len = dl;
		info->rsrc_len = rl;
	}
	return 1;
}

static int parse_appledouble(const uint8_t *ad, size_t ad_len,
			     uint32_t *rsrc_off, uint32_t *rlen,
			     uint32_t *type, uint32_t *creator)
{
	uint16_t nent, i;

	if (ad_len < 26 || s8_be32(ad) != 0x00051607u)
		return 0;
	nent = s8_be16(ad + 24);
	if ((size_t)26 + nent * 12u > ad_len)
		return 0;
	*rsrc_off = 0;
	*rlen = 0;
	for (i = 0; i < nent; i++) {
		const uint8_t *e = ad + 26 + i * 12;
		uint32_t id = s8_be32(e);
		uint32_t off = s8_be32(e + 4);
		uint32_t len = s8_be32(e + 8);

		if ((size_t)off + len > ad_len)
			return 0;
		if (id == 2) {
			*rsrc_off = off;
			*rlen = len;
		} else if (id == 9 && len >= 8) {
			if (type)
				*type = s8_be32(ad + off);
			if (creator)
				*creator = s8_be32(ad + off + 4);
		}
	}
	return *rlen >= 256;
}

/* Builds sibling sidecar path: "<dir>/<prefix><base>". */
static void sidecar_path(const char *path, const char *prefix, char *out,
			 size_t room)
{
	const char *slash = strrchr(path, '/');

	if (slash)
		snprintf(out, room, "%.*s/%s%s", (int)(slash - path), path,
			 prefix, slash + 1);
	else
		snprintf(out, room, "%s%s", prefix, path);
}

static int map_forks_internal(const char *path,
			      const uint8_t **data_base, size_t *data_map_len,
			      const uint8_t **data_ptr, size_t *dlen_out,
			      S8MacMap *rmap_out, S8MacInfo *info_out)
{
	S8MacInfo info;
	struct stat st;
	const uint8_t *raw = 0, *rbase = 0;
	size_t raw_len = 0, rmap_len = 0;
	char side[1100];
	uint32_t doff = 0, dl = 0, roff = 0, rl = 0;

	memset(&info, 0, sizeof(info));
	if (data_base)
		*data_base = 0;
	if (data_map_len)
		*data_map_len = 0;
	if (data_ptr)
		*data_ptr = 0;
	if (dlen_out)
		*dlen_out = 0;
	if (rmap_out)
		memset(rmap_out, 0, sizeof(*rmap_out));

	if (!path || stat(path, &st) || !S_ISREG(st.st_mode))
		return -1;

	/* 1. Try MacBinary II/III directly from path (zero-copy mmap). */
	raw = map_file_ro(path, &raw_len);
	if (raw && raw_len >= 128 &&
	    parse_macbinary_hdr(raw, raw_len, &doff, &dl, &roff, &rl, &info) &&
	    rl >= 256) {
		if (!inspect_rsrc_meta(raw + roff, rl, &info)) {
			if (data_ptr && dl) {
				*data_ptr = raw + doff;
				*dlen_out = dl;
			}
			if (rmap_out) {
				rmap_out->rsrc = raw + roff;
				rmap_out->rsrc_len = rl;
				rmap_out->map_base = (void *)raw;
				rmap_out->map_len = raw_len;
				raw = 0;
			} else if (data_base && dl) {
				*data_base = raw;
				*data_map_len = raw_len;
				raw = 0;
			}
			if (raw)
				unmap_file_ro(raw, raw_len);
			if (info_out)
				*info_out = info;
			return 0;
		}
		memset(&info, 0, sizeof(info));
	}

	/* 2. Linux HFS resource fork: <path>/rsrc. */
	snprintf(side, sizeof(side), "%s/rsrc", path);
	rbase = map_file_ro(side, &rmap_len);
	if (rbase && rmap_len >= 256) {
		info.format = S8_MAC_HFS;
		info.type = s8_fourcc('A', 'P', 'P', 'L');
		info.data_len = (uint32_t)raw_len;
		info.rsrc_len = (uint32_t)rmap_len;
		if (!inspect_rsrc_meta(rbase, rmap_len, &info)) {
			if (data_base && data_ptr && raw && raw_len) {
				*data_base = raw;
				*data_map_len = raw_len;
				*data_ptr = raw;
				*dlen_out = raw_len;
				raw = 0;
			}
			if (rmap_out) {
				rmap_out->rsrc = rbase;
				rmap_out->rsrc_len = rmap_len;
				rmap_out->map_base = (void *)rbase;
				rmap_out->map_len = rmap_len;
				rbase = 0;
			}
			unmap_file_ro(rbase, rmap_len);
			unmap_file_ro(raw, raw_len);
			if (info_out)
				*info_out = info;
			return 0;
		}
		unmap_file_ro(rbase, rmap_len);
		rbase = 0;
		memset(&info, 0, sizeof(info));
	}

	/* 3. AppleDouble sidecar: ._name or .rsrc/name. */
	{
		static const char *const prefixes[] = { "._", ".rsrc/" };
		int k;

		for (k = 0; k < 2; k++) {
			const uint8_t *ad;
			size_t ad_len;

			sidecar_path(path, prefixes[k], side, sizeof(side));
			ad = map_file_ro(side, &ad_len);
			if (!ad)
				continue;
			if (parse_appledouble(ad, ad_len, &roff, &rl,
					      &info.type, &info.creator)) {
				info.format = S8_MAC_APPLEDOUBLE;
				info.data_len = (uint32_t)raw_len;
				info.rsrc_len = rl;
				if (!inspect_rsrc_meta(ad + roff, rl, &info)) {
					if (data_base && data_ptr && raw &&
					    raw_len) {
						*data_base = raw;
						*data_map_len = raw_len;
						*data_ptr = raw;
						*dlen_out = raw_len;
						raw = 0;
					}
					if (rmap_out) {
						rmap_out->rsrc = ad + roff;
						rmap_out->rsrc_len = rl;
						rmap_out->map_base = (void *)ad;
						rmap_out->map_len = ad_len;
						ad = 0;
					}
					unmap_file_ro(ad, ad_len);
					unmap_file_ro(raw, raw_len);
					if (info_out)
						*info_out = info;
					return 0;
				}
			}
			unmap_file_ro(ad, ad_len);
			memset(&info, 0, sizeof(info));
		}
	}

	/* 4. Raw standalone resource fork file. */
	if (raw && raw_len >= 256 + 30) {
		info.format = S8_MAC_RAW_RSRC;
		info.type = s8_fourcc('A', 'P', 'P', 'L');
		info.rsrc_len = (uint32_t)raw_len;
		if (!inspect_rsrc_meta(raw, raw_len, &info)) {
			if (rmap_out) {
				rmap_out->rsrc = raw;
				rmap_out->rsrc_len = raw_len;
				rmap_out->map_base = (void *)raw;
				rmap_out->map_len = raw_len;
				raw = 0;
			}
			unmap_file_ro(raw, raw_len);
			if (info_out)
				*info_out = info;
			return 0;
		}
	}

	unmap_file_ro(raw, raw_len);
	return -1;
}

int s8_mac_map_rsrc(const char *path, S8MacMap *out, S8MacInfo *info_out)
{
	if (!out)
		return -1;
	return map_forks_internal(path, 0, 0, 0, 0, out, info_out);
}

int s8_mac_load_forks(const char *path, uint8_t **data_out, size_t *dlen_out,
		      uint8_t **rsrc_out, size_t *rlen_out, S8MacInfo *info_out)
{
	const uint8_t *dbase = 0, *dptr = 0;
	size_t dmap_len = 0, dlen = 0;
	S8MacMap rmap;
	S8MacInfo info;
	uint8_t *data = 0, *rsrc = 0;

	memset(&rmap, 0, sizeof(rmap));
	memset(&info, 0, sizeof(info));
	if (data_out)
		*data_out = 0;
	if (dlen_out)
		*dlen_out = 0;
	if (rsrc_out)
		*rsrc_out = 0;
	if (rlen_out)
		*rlen_out = 0;

	if (map_forks_internal(path, data_out ? &dbase : 0,
			       data_out ? &dmap_len : 0,
			       data_out ? &dptr : 0, data_out ? &dlen : 0,
			       (rsrc_out || data_out) ? &rmap : 0, &info))
		return -1;

	if (data_out && dptr && dlen) {
		data = malloc(dlen);
		if (!data) {
			unmap_file_ro(dbase, dmap_len);
			s8_mac_unmap(&rmap);
			return -1;
		}
		memcpy(data, dptr, dlen);
	}
	if (rsrc_out && rmap.rsrc && rmap.rsrc_len) {
		rsrc = malloc(rmap.rsrc_len);
		if (!rsrc) {
			free(data);
			unmap_file_ro(dbase, dmap_len);
			s8_mac_unmap(&rmap);
			return -1;
		}
		memcpy(rsrc, rmap.rsrc, rmap.rsrc_len);
	}
	if (dlen_out)
		*dlen_out = data ? dlen : 0;
	if (rlen_out)
		*rlen_out = rsrc ? rmap.rsrc_len : 0;
	if (data_out)
		*data_out = data;
	if (rsrc_out)
		*rsrc_out = rsrc;
	if (info_out)
		*info_out = info;
	unmap_file_ro(dbase, dmap_len);
	s8_mac_unmap(&rmap);
	return 0;
}

int s8_mac_probe(const char *path, S8MacInfo *info_out)
{
	uint8_t hdr[256];
	struct stat st;
	S8MacInfo info;
	char side[1100];
	ssize_t n;
	int fd, maybe = 0;

	if (!path || stat(path, &st) || !S_ISREG(st.st_mode))
		return 0;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	n = read(fd, hdr, sizeof(hdr));
	close(fd);

	/* Quick header filter before reading full forks. */
	if (n >= 128 &&
	    parse_macbinary_hdr(hdr, (size_t)st.st_size, 0, 0, 0, 0, &info) &&
	    info.type == s8_fourcc('A', 'P', 'P', 'L') &&
	    info.rsrc_len >= 256)
		maybe = 1;
	if (!maybe && n >= 16 && st.st_size >= 256 + 30) {
		uint32_t doff = s8_be32(hdr);
		uint32_t moff = s8_be32(hdr + 4);
		uint32_t dlen = s8_be32(hdr + 8);
		uint32_t mlen = s8_be32(hdr + 12);

		if (doff >= 16 && mlen >= 30 && moff >= doff + dlen &&
		    (size_t)moff + mlen <= (size_t)st.st_size)
			maybe = 1;
	}
	if (!maybe) {
		snprintf(side, sizeof(side), "%s/rsrc", path);
		if (!access(side, R_OK))
			maybe = 1;
	}
	if (!maybe) {
		sidecar_path(path, "._", side, sizeof(side));
		if (!access(side, R_OK))
			maybe = 1;
	}
	if (!maybe) {
		sidecar_path(path, ".rsrc/", side, sizeof(side));
		if (!access(side, R_OK))
			maybe = 1;
	}
	if (!maybe)
		return 0;

	if (s8_mac_load_forks(path, 0, 0, 0, 0, &info))
		return 0;
	if (!info.has_code0)
		return 0;
	if (info.format == S8_MAC_MACBINARY &&
	    info.type != s8_fourcc('A', 'P', 'P', 'L'))
		return 0;
	if (info_out)
		*info_out = info;
	return 1;
}

int s8_mac_is_app(const char *path)
{
	return s8_mac_probe(path, 0);
}

/* ---- Classic Macintosh Finder Icon extraction (BNDL / ICN# / icl4 / icl8) ---- */

/* Standard Apple 4-bit icon CLUT (clut 4) mapped onto s8_palette (clut 8). */
static const uint8_t mac_clut4_to_8[16] = {
	0, 5, 23, 216, 32, 176, 236, 192,
	227, 203, 137, 94, 43, 249, 252, 255,
};

void s8_mac_icon_rebind(S8MacIcon *ic)
{
	ic->large.w = 32;
	ic->large.h = 32;
	ic->large.pixels = ic->large_px;
	ic->large.mask = ic->large_mask;
	ic->large.mono = ic->large_mono;
	ic->small.w = 16;
	ic->small.h = 16;
	ic->small.pixels = ic->small_px;
	ic->small.mask = ic->small_mask;
	ic->small.mono = ic->small_mono;
}

static int find_bndl_icon_id(const S8RsrcMap *map, uint32_t file_type,
			     int16_t *id_out)
{
	uint32_t t_bndl = s8_fourcc('B', 'N', 'D', 'L');
	uint32_t t_fref = s8_fourcc('F', 'R', 'E', 'F');
	uint32_t t_icn = s8_fourcc('I', 'C', 'N', '#');
	int n = s8_rsrc_count(map, t_bndl), k;

	for (k = 1; k <= n; k++) {
		const S8Rsrc *b = s8_rsrc_ind(map, t_bndl, k);
		const uint8_t *icn_tab = 0, *fref_tab = 0;
		uint16_t icn_cnt = 0, fref_cnt = 0, ntypes_m1, ti;
		size_t pos = 8;

		if (!b || b->size < 8)
			continue;
		ntypes_m1 = s8_be16(b->data + 6);
		for (ti = 0; ti <= ntypes_m1 && pos + 6 <= b->size; ti++) {
			uint32_t rt = s8_be32(b->data + pos);
			uint16_t cnt = (uint16_t)(s8_be16(b->data + pos + 4) + 1);
			size_t bytes = (size_t)cnt * 4u;

			pos += 6;
			if (pos + bytes > b->size)
				break;
			if (rt == t_icn) {
				icn_tab = b->data + pos;
				icn_cnt = cnt;
			} else if (rt == t_fref) {
				fref_tab = b->data + pos;
				fref_cnt = cnt;
			}
			pos += bytes;
		}
		if (!icn_tab || !fref_tab)
			continue;
		for (ti = 0; ti < fref_cnt; ti++) {
			int16_t fref_rid = (int16_t)s8_be16(fref_tab + ti * 4u + 2);
			const S8Rsrc *fr = s8_rsrc_find(map, t_fref, fref_rid);
			int16_t local_id;
			uint16_t ii;

			if (!fr || fr->size < 6)
				continue;
			if (s8_be32(fr->data) != file_type)
				continue;
			local_id = (int16_t)s8_be16(fr->data + 4);
			for (ii = 0; ii < icn_cnt; ii++) {
				int16_t lid = (int16_t)s8_be16(icn_tab + ii * 4u);

				if (lid == local_id) {
					*id_out = (int16_t)s8_be16(icn_tab + ii * 4u + 2);
					return 0;
				}
			}
		}
	}
	return -1;
}

static int has_icon_family(const S8RsrcMap *map, int16_t id)
{
	const S8Rsrc *r;

	r = s8_rsrc_find(map, s8_fourcc('I', 'C', 'N', '#'), id);
	if (r && r->size >= 256)
		return 1;
	r = s8_rsrc_find(map, s8_fourcc('i', 'c', 'l', '8'), id);
	if (r && r->size >= 1024)
		return 1;
	r = s8_rsrc_find(map, s8_fourcc('i', 'c', 'l', '4'), id);
	if (r && r->size >= 512)
		return 1;
	r = s8_rsrc_find(map, s8_fourcc('I', 'C', 'O', 'N'), id);
	if (r && r->size >= 128)
		return 1;
	return 0;
}

static void mono_from_pixels(const uint8_t *px, uint8_t *mono, int w, int h)
{
	int stride = w / 8, x, y;

	memset(mono, 0, (size_t)h * (size_t)stride);
	for (y = 0; y < h; y++) {
		for (x = 0; x < w; x++) {
			uint8_t idx = px[y * w + x];
			int lum = (int)s8_palette[idx][0] +
				  (int)s8_palette[idx][1] +
				  (int)s8_palette[idx][2];
			if (lum < 384)
				mono[y * stride + (x >> 3)] |=
					(uint8_t)(0x80u >> (x & 7));
		}
	}
}

static void pixels_from_mono(const uint8_t *mono, uint8_t *px, int w, int h)
{
	int stride = w / 8, x, y;

	for (y = 0; y < h; y++) {
		for (x = 0; x < w; x++) {
			int bit = (mono[y * stride + (x >> 3)] >>
				   (7 - (x & 7))) & 1;
			px[y * w + x] = bit ? S8_BLACK : S8_WHITE;
		}
	}
}

static void unpack_4bit_pixels(const uint8_t *src, uint8_t *px, int count)
{
	int i;

	for (i = 0; i < count; i += 2) {
		uint8_t b = src[i >> 1];

		px[i] = mac_clut4_to_8[b >> 4];
		px[i + 1] = mac_clut4_to_8[b & 0x0Fu];
	}
}

static void fixup_icon_mask(uint8_t *mask, const uint8_t *mono, size_t nbytes)
{
	size_t i;
	int any_mask = 0, any_mono = 0;

	for (i = 0; i < nbytes; i++) {
		if (mask[i])
			any_mask = 1;
		if (mono[i])
			any_mono = 1;
	}
	if (!any_mask) {
		if (any_mono)
			memcpy(mask, mono, nbytes);
		else
			memset(mask, 0xFF, nbytes);
		return;
	}
	for (i = 0; i < nbytes; i++)
		mask[i] |= mono[i];
}

static int decode_icon_family(const S8RsrcMap *map, int16_t id, S8MacIcon *out)
{
	const S8Rsrc *icn = s8_rsrc_find(map, s8_fourcc('I', 'C', 'N', '#'), id);
	const S8Rsrc *icl8 = s8_rsrc_find(map, s8_fourcc('i', 'c', 'l', '8'), id);
	const S8Rsrc *icl4 = s8_rsrc_find(map, s8_fourcc('i', 'c', 'l', '4'), id);
	const S8Rsrc *icon = s8_rsrc_find(map, s8_fourcc('I', 'C', 'O', 'N'), id);
	const S8Rsrc *ics = s8_rsrc_find(map, s8_fourcc('i', 'c', 's', '#'), id);
	const S8Rsrc *ics8 = s8_rsrc_find(map, s8_fourcc('i', 'c', 's', '8'), id);
	const S8Rsrc *ics4 = s8_rsrc_find(map, s8_fourcc('i', 'c', 's', '4'), id);
	int large_color = 0;

	if (icn && icn->size < 256)
		icn = 0;
	if (icl8 && icl8->size < 1024)
		icl8 = 0;
	if (icl4 && icl4->size < 512)
		icl4 = 0;
	if (icon && icon->size < 128)
		icon = 0;
	if (!icn && !icl8 && !icl4 && !icon)
		return -1;

	memset(out, 0, sizeof(*out));

	/* 32x32 large icon. */
	if (icn) {
		memcpy(out->large_mono, icn->data, 128);
		memcpy(out->large_mask, icn->data + 128, 128);
		fixup_icon_mask(out->large_mask, out->large_mono, 128);
	} else if (icon) {
		memcpy(out->large_mono, icon->data, 128);
		memset(out->large_mask, 0xFF, 128);
	} else {
		memset(out->large_mask, 0xFF, 128);
	}

	if (icl8) {
		memcpy(out->large_px, icl8->data, 1024);
		large_color = 1;
		if (!icn && !icon)
			mono_from_pixels(out->large_px, out->large_mono, 32, 32);
	} else if (icl4) {
		unpack_4bit_pixels(icl4->data, out->large_px, 1024);
		large_color = 1;
		if (!icn && !icon)
			mono_from_pixels(out->large_px, out->large_mono, 32, 32);
	} else {
		pixels_from_mono(out->large_mono, out->large_px, 32, 32);
	}

	/* 16x16 small icon (native ics#/ics4/ics8, or downsampled from 32x32). */
	if (ics && ics->size < 64)
		ics = 0;
	if (ics8 && ics8->size < 256)
		ics8 = 0;
	if (ics4 && ics4->size < 128)
		ics4 = 0;

	if (ics || ics8 || ics4) {
		if (ics) {
			memcpy(out->small_mono, ics->data, 32);
			memcpy(out->small_mask, ics->data + 32, 32);
			fixup_icon_mask(out->small_mask, out->small_mono, 32);
		} else {
			memset(out->small_mask, 0xFF, 32);
		}
		if (ics8) {
			memcpy(out->small_px, ics8->data, 256);
			if (!ics)
				mono_from_pixels(out->small_px, out->small_mono,
						 16, 16);
		} else if (ics4) {
			unpack_4bit_pixels(ics4->data, out->small_px, 256);
			if (!ics)
				mono_from_pixels(out->small_px, out->small_mono,
						 16, 16);
		} else {
			pixels_from_mono(out->small_mono, out->small_px, 16, 16);
		}
	} else {
		int x, y, dx, dy;

		for (y = 0; y < 16; y++) {
			for (x = 0; x < 16; x++) {
				int opq = 0, blk = 0, rr = 0, gg = 0, bb = 0;
				uint8_t bit = (uint8_t)(0x80u >> (x & 7));

				for (dy = 0; dy < 2; dy++) {
					for (dx = 0; dx < 2; dx++) {
						int sx = x * 2 + dx;
						int sy = y * 2 + dy;
						uint8_t sb = (uint8_t)(0x80u >> (sx & 7));

						if (out->large_mask[sy * 4 + (sx >> 3)] & sb) {
							uint8_t pi = out->large_px[sy * 32 + sx];

							opq++;
							rr += s8_palette[pi][0];
							gg += s8_palette[pi][1];
							bb += s8_palette[pi][2];
						}
						if (out->large_mono[sy * 4 + (sx >> 3)] & sb)
							blk++;
					}
				}
				if (opq >= 2)
					out->small_mask[y * 2 + (x >> 3)] |= bit;
				if (blk >= 2 || (blk == 1 && opq <= 2))
					out->small_mono[y * 2 + (x >> 3)] |= bit;
				if (large_color && opq > 0)
					out->small_px[y * 16 + x] = (uint8_t)s8_rgb(
						rr / opq, gg / opq, bb / opq);
				else
					out->small_px[y * 16 + x] =
						(out->small_mono[y * 2 + (x >> 3)] & bit)
						? S8_BLACK : S8_WHITE;
			}
		}
	}

	s8_mac_icon_rebind(out);
	return 0;
}

int s8_mac_extract_icon(const S8RsrcMap *map, uint32_t file_type,
			S8MacIcon *out)
{
	int16_t id = 0;

	if (!map || !out)
		return -1;
	/* Custom icon (-16455 = kCustomIconResource) takes precedence. */
	if (has_icon_family(map, -16455))
		return decode_icon_family(map, -16455, out);
	if (file_type && !find_bndl_icon_id(map, file_type, &id) &&
	    has_icon_family(map, id))
		return decode_icon_family(map, id, out);
	if (file_type == s8_fourcc('A', 'P', 'P', 'L')) {
		const S8Rsrc *first;

		if (has_icon_family(map, 128))
			return decode_icon_family(map, 128, out);
		first = s8_rsrc_ind(map, s8_fourcc('I', 'C', 'N', '#'), 1);
		if (first && has_icon_family(map, first->id))
			return decode_icon_family(map, first->id, out);
	}
	return -1;
}

static int find_creator_icon_in_dir(const char *dir_path, uint32_t creator,
				    uint32_t file_type, S8MacIcon *out)
{
	DIR *d = opendir(dir_path);
	struct dirent *de;
	char full[1100];

	if (!d)
		return -1;
	while ((de = readdir(d))) {
		struct stat st;
		uint8_t hdr[128];
		S8MacInfo mi;
		int fd;
		ssize_t n;

		if (de->d_name[0] == '.')
			continue;
		snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);
		if (stat(full, &st) || !S_ISREG(st.st_mode) || st.st_size < 128)
			continue;
		fd = open(full, O_RDONLY | O_CLOEXEC);
		if (fd < 0)
			continue;
		n = read(fd, hdr, sizeof(hdr));
		close(fd);
		memset(&mi, 0, sizeof(mi));
		if (n == 128 &&
		    parse_macbinary_hdr(hdr, (size_t)st.st_size, 0, 0, 0, 0,
					&mi) &&
		    mi.type == s8_fourcc('A', 'P', 'P', 'L') &&
		    mi.creator == creator && mi.rsrc_len >= 256) {
			S8MacMap rmap;

			if (!s8_mac_map_rsrc(full, &rmap, 0) && rmap.rsrc) {
				S8RsrcMap map;
				int ok = -1;

				if (!s8_rsrc_parse(rmap.rsrc, rmap.rsrc_len,
						   &map)) {
					ok = s8_mac_extract_icon(&map,
								 file_type,
								 out);
					s8_rsrc_free(&map);
				}
				s8_mac_unmap(&rmap);
				if (!ok) {
					closedir(d);
					return 0;
				}
			}
		}
	}
	closedir(d);
	return -1;
}

int s8_mac_load_icon(const char *path, S8MacIcon *out)
{
	uint8_t hdr[256];
	struct stat st;
	S8MacInfo info;
	char side[1100];
	ssize_t n;
	int fd, maybe = 0;
	uint32_t ftype = 0, creator = 0;

	if (!path || !out || stat(path, &st) || !S_ISREG(st.st_mode))
		return -1;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	n = read(fd, hdr, sizeof(hdr));
	close(fd);

	memset(&info, 0, sizeof(info));
	if (n >= 128 &&
	    parse_macbinary_hdr(hdr, (size_t)st.st_size, 0, 0, 0, 0, &info)) {
		ftype = info.type;
		creator = info.creator;
		maybe = 1;
	}
	if (!maybe && n >= 16 && st.st_size >= 256 + 30) {
		uint32_t doff = s8_be32(hdr);
		uint32_t moff = s8_be32(hdr + 4);
		uint32_t dlen = s8_be32(hdr + 8);
		uint32_t mlen = s8_be32(hdr + 12);

		if (doff >= 16 && mlen >= 30 && moff >= doff + dlen &&
		    (size_t)moff + mlen <= (size_t)st.st_size)
			maybe = 1;
	}
	if (!maybe) {
		snprintf(side, sizeof(side), "%s/rsrc", path);
		if (!access(side, R_OK))
			maybe = 1;
	}
	if (!maybe) {
		sidecar_path(path, "._", side, sizeof(side));
		if (!access(side, R_OK))
			maybe = 1;
	}
	if (!maybe) {
		sidecar_path(path, ".rsrc/", side, sizeof(side));
		if (!access(side, R_OK))
			maybe = 1;
	}
	if (!maybe)
		return -1;

	/* Try extracting from the file's own resource fork first (zero-copy). */
	{
		S8MacMap rmap;

		if (!s8_mac_map_rsrc(path, &rmap, &info) && rmap.rsrc) {
			S8RsrcMap map;
			int ok = -1;

			if (info.type)
				ftype = info.type;
			if (info.creator)
				creator = info.creator;
			if (!s8_rsrc_parse(rmap.rsrc, rmap.rsrc_len, &map)) {
				ok = s8_mac_extract_icon(&map,
							 ftype ? ftype
							       : s8_fourcc('A', 'P', 'P', 'L'),
							 out);
				s8_rsrc_free(&map);
			}
			s8_mac_unmap(&rmap);
			if (!ok)
				return 0;
		}
	}

	/* For Classic data/document files without their own icon, look up
	 * (creator, type) in sibling APPL bundles in the same directory. */
	if (creator && ftype && ftype != s8_fourcc('A', 'P', 'P', 'L')) {
		const char *slash = strrchr(path, '/');
		char dir[1024];

		if (slash) {
			size_t len = slash == path ? 1 : (size_t)(slash - path);

			if (len >= sizeof(dir))
				len = sizeof(dir) - 1;
			memcpy(dir, path, len);
			dir[len] = 0;
		} else {
			strcpy(dir, ".");
		}
		if (!find_creator_icon_in_dir(dir, creator, ftype, out))
			return 0;
	}
	return -1;
}
