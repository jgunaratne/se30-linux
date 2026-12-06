/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Classic 68k Macintosh binaries and resource forks.
 *
 * Recognizes Macintosh applications and reads their data and resource forks
 * from any of four forms:
 *
 *   MacBinary II / III   one file with a 128-byte header, type 'APPL'
 *   Linux HFS            <path>/rsrc, as the kernel's hfs driver exposes it
 *   AppleDouble          ._<name> beside the file, or .rsrc/<name>
 *   Raw resource fork    a Macintosh resource fork file holding CODE 0
 *
 * Also parses the classic Macintosh resource map (Inside Macintosh: More
 * Macintosh Toolbox, chapter 1) so the Finder, the window server and the
 * Classic runner all read the same format.
 */
#ifndef S8_MACBIN_H
#define S8_MACBIN_H

#include <stddef.h>
#include <stdint.h>

#include "s8/gfx.h"

/* How the file on disk holds its Macintosh forks. */
enum {
	S8_MAC_NONE,
	S8_MAC_MACBINARY,
	S8_MAC_HFS,
	S8_MAC_APPLEDOUBLE,
	S8_MAC_RAW_RSRC,
};

typedef struct {
	int format;		/* S8_MAC_* */
	uint32_t type;		/* four-character file type, e.g. 'APPL' */
	uint32_t creator;	/* four-character creator code */
	char name[64];		/* Macintosh name, or empty */
	char version[48];	/* from 'vers' 1, if present */
	uint32_t data_len;
	uint32_t rsrc_len;
	int has_code0;		/* nonzero if resource fork has CODE 0 */
} S8MacInfo;

/* One resource in a parsed resource fork. */
typedef struct {
	uint32_t type;
	int16_t id;
	uint8_t attrs;
	char name[64];
	const uint8_t *data;
	uint32_t size;
} S8Rsrc;

typedef struct {
	const uint8_t *raw;
	size_t raw_len;
	S8Rsrc *items;
	int count;
} S8RsrcMap;

static inline uint32_t s8_fourcc(char a, char b, char c, char d)
{
	return ((uint32_t)(uint8_t)a << 24) | ((uint32_t)(uint8_t)b << 16) |
	       ((uint32_t)(uint8_t)c << 8) | (uint32_t)(uint8_t)d;
}

static inline uint16_t s8_be16(const uint8_t *p)
{
	return ((uint16_t)p[0] << 8) | p[1];
}

static inline uint32_t s8_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | p[3];
}

static inline void s8_put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static inline void s8_put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

/* Formats a four-character code as printable ASCII (4 bytes + NUL). */
void s8_fourcc_str(uint32_t code, char out[5]);

/* Probes path. Returns 1 if it is a classic 68k Mac OS application
 * (has CODE 0), 0 otherwise. Fills info if non-NULL. */
int s8_mac_probe(const char *path, S8MacInfo *info);

/* Fast check: 1 if path is a classic 68k Mac OS application. */
int s8_mac_is_app(const char *path);

/* Loads the data and resource forks of path into malloc'd buffers.
 * Either out pointer may be NULL. Returns 0 on success, -1 on failure. */
int s8_mac_load_forks(const char *path, uint8_t **data_out, size_t *dlen_out,
		      uint8_t **rsrc_out, size_t *rlen_out, S8MacInfo *info);

/* Read-only file-backed mapping of a Macintosh resource fork (0 KB anonymous
 * RAM; Linux demand-faults only touched pages and can evict them cleanly). */
typedef struct {
	const uint8_t *rsrc;	/* start of resource fork inside mapping */
	size_t rsrc_len;	/* byte length of resource fork */
	void *map_base;		/* mmap() address, or NULL if unmapped */
	size_t map_len;		/* mmap() length */
} S8MacMap;

/* Maps path's resource fork read-only without copying into anonymous RAM.
 * Release with s8_mac_unmap(). Returns 0 on success, -1 on failure. */
int s8_mac_map_rsrc(const char *path, S8MacMap *out, S8MacInfo *info);
void s8_mac_unmap(S8MacMap *map);

/* Parses a raw Macintosh resource fork in memory. The map borrows pointers
 * into raw, which must outlive the map. Returns 0 on success, -1 if invalid. */
int s8_rsrc_parse(const uint8_t *raw, size_t len, S8RsrcMap *map);
void s8_rsrc_free(S8RsrcMap *map);

const S8Rsrc *s8_rsrc_find(const S8RsrcMap *map, uint32_t type, int16_t id);
const S8Rsrc *s8_rsrc_find_named(const S8RsrcMap *map, uint32_t type,
				 const char *name);
int s8_rsrc_count(const S8RsrcMap *map, uint32_t type);
const S8Rsrc *s8_rsrc_ind(const S8RsrcMap *map, uint32_t type, int index_1based);

/* Extracted Classic Macintosh Finder icon pair (32x32 large + 16x16 small),
 * decoded from BNDL/FREF + icl8/icl4/ICN#/ICON and ics8/ics4/ics# resources. */
typedef struct {
	S8Icon large;
	S8Icon small;
	uint8_t large_px[32 * 32];
	uint8_t large_mask[32 * 4];
	uint8_t large_mono[32 * 4];
	uint8_t small_px[16 * 16];
	uint8_t small_mask[16 * 2];
	uint8_t small_mono[16 * 2];
} S8MacIcon;

/* Rebinds large/small S8Icon pointers to the struct's internal buffers
 * (call after copying an S8MacIcon by value). */
void s8_mac_icon_rebind(S8MacIcon *ic);

/* Extracts an icon pair for file_type (e.g. 'APPL' or a document type) from a
 * parsed resource map using BNDL/FREF (or standard fallback ICN#/ICON IDs).
 * Returns 0 on success, -1 if no icon was found. */
int s8_mac_extract_icon(const S8RsrcMap *map, uint32_t file_type,
			S8MacIcon *out);

/* Loads a Classic Macintosh icon pair for path (application or associated
 * Classic document/data file whose creator application is nearby).
 * Returns 0 on success, -1 if path has no Classic icon. */
int s8_mac_load_icon(const char *path, S8MacIcon *out);

#endif
