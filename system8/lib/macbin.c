/* SPDX-License-Identifier: GPL-2.0 */
/* Classic 68k Macintosh binary container and resource fork parser. */
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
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

/* ---- File reading helpers ---- */

static uint8_t *read_file_all(const char *path, size_t *len_out)
{
	struct stat st;
	uint8_t *buf;
	size_t done = 0;
	int fd;

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) ||
	    st.st_size < 0 || st.st_size > MAC_MAX_FORK) {
		close(fd);
		return 0;
	}
	buf = malloc(st.st_size ? (size_t)st.st_size : 1);
	if (!buf) {
		close(fd);
		return 0;
	}
	while (done < (size_t)st.st_size) {
		ssize_t n = read(fd, buf + done, (size_t)st.st_size - done);

		if (n <= 0) {
			free(buf);
			close(fd);
			return 0;
		}
		done += (size_t)n;
	}
	close(fd);
	*len_out = done;
	return buf;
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

int s8_mac_load_forks(const char *path, uint8_t **data_out, size_t *dlen_out,
		      uint8_t **rsrc_out, size_t *rlen_out, S8MacInfo *info_out)
{
	S8MacInfo info;
	struct stat st;
	uint8_t *raw = 0, *rsrc = 0, *data = 0;
	size_t raw_len = 0, rlen = 0, dlen = 0;
	char side[1100];
	uint32_t doff, dl, roff, rl;

	memset(&info, 0, sizeof(info));
	if (data_out)
		*data_out = 0;
	if (dlen_out)
		*dlen_out = 0;
	if (rsrc_out)
		*rsrc_out = 0;
	if (rlen_out)
		*rlen_out = 0;

	if (!path || stat(path, &st) || !S_ISREG(st.st_mode))
		return -1;

	/* 1. Try MacBinary II/III or raw resource fork directly from path. */
	raw = read_file_all(path, &raw_len);
	if (raw && raw_len >= 128 &&
	    parse_macbinary_hdr(raw, raw_len, &doff, &dl, &roff, &rl, &info) &&
	    rl >= 256) {
		if (!inspect_rsrc_meta(raw + roff, rl, &info)) {
			if (data_out && dl) {
				data = malloc(dl);
				if (data)
					memcpy(data, raw + doff, dl);
				dlen = dl;
			}
			if (rsrc_out) {
				rsrc = malloc(rl);
				if (rsrc)
					memcpy(rsrc, raw + roff, rl);
				rlen = rl;
			}
			free(raw);
			goto done;
		}
		memset(&info, 0, sizeof(info));
	}

	/* 2. Linux HFS resource fork: <path>/rsrc. */
	snprintf(side, sizeof(side), "%s/rsrc", path);
	rsrc = read_file_all(side, &rlen);
	if (rsrc && rlen >= 256) {
		info.format = S8_MAC_HFS;
		info.type = s8_fourcc('A', 'P', 'P', 'L');
		info.data_len = (uint32_t)raw_len;
		info.rsrc_len = (uint32_t)rlen;
		if (!inspect_rsrc_meta(rsrc, rlen, &info)) {
			if (data_out) {
				data = raw;
				dlen = raw_len;
				raw = 0;
			}
			if (!rsrc_out) {
				free(rsrc);
				rsrc = 0;
			}
			free(raw);
			goto done;
		}
		free(rsrc);
		rsrc = 0;
		memset(&info, 0, sizeof(info));
	}

	/* 3. AppleDouble sidecar: ._name or .rsrc/name. */
	{
		static const char *const prefixes[] = { "._", ".rsrc/" };
		int k;

		for (k = 0; k < 2; k++) {
			uint8_t *ad;
			size_t ad_len;

			sidecar_path(path, prefixes[k], side, sizeof(side));
			ad = read_file_all(side, &ad_len);
			if (!ad)
				continue;
			if (parse_appledouble(ad, ad_len, &roff, &rl,
					      &info.type, &info.creator)) {
				info.format = S8_MAC_APPLEDOUBLE;
				info.data_len = (uint32_t)raw_len;
				info.rsrc_len = rl;
				if (!inspect_rsrc_meta(ad + roff, rl, &info)) {
					if (data_out) {
						data = raw;
						dlen = raw_len;
						raw = 0;
					}
					if (rsrc_out) {
						rsrc = malloc(rl);
						if (rsrc)
							memcpy(rsrc, ad + roff, rl);
						rlen = rl;
					}
					free(ad);
					free(raw);
					goto done;
				}
			}
			free(ad);
			memset(&info, 0, sizeof(info));
		}
	}

	/* 4. Raw standalone resource fork file. */
	if (raw && raw_len >= 256 + 30) {
		info.format = S8_MAC_RAW_RSRC;
		info.type = s8_fourcc('A', 'P', 'P', 'L');
		info.rsrc_len = (uint32_t)raw_len;
		if (!inspect_rsrc_meta(raw, raw_len, &info)) {
			if (rsrc_out) {
				rsrc = raw;
				rlen = raw_len;
				raw = 0;
			}
			free(raw);
			goto done;
		}
	}

	free(raw);
	return -1;

done:
	if (data_out)
		*data_out = data;
	if (dlen_out)
		*dlen_out = dlen;
	if (rsrc_out)
		*rsrc_out = rsrc;
	if (rlen_out)
		*rlen_out = rlen;
	if (info_out)
		*info_out = info;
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
