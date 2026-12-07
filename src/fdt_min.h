/* fdt_min.h - tiny dependency-free Flattened Device Tree editor (C99).
 * Only what bb10_kexec needs: find /chosen and set/insert u32 properties.
 * All FDT fields are big-endian; the blob is edited in place and may grow
 * by a few dozen bytes (caller guarantees spare room after the blob).
 */
#ifndef FDT_MIN_H
#define FDT_MIN_H

#include <stdint.h>
#include <string.h>

#define FDT_MAGIC       0xd00dfeedU
#define FDT_BEGIN_NODE  1U
#define FDT_END_NODE    2U
#define FDT_PROP        3U
#define FDT_NOP         4U
#define FDT_END         9U

static inline uint32_t fdt_rd32(const void *p)
{
	const uint8_t *b = (const uint8_t *)p;
	return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
	       ((uint32_t)b[2] << 8) | b[3];
}

static inline void fdt_wr32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = v >> 24; b[1] = v >> 16; b[2] = v >> 8; b[3] = v;
}

/* header field offsets */
enum { H_MAGIC = 0, H_TOTALSIZE = 4, H_OFF_STRUCT = 8, H_OFF_STRINGS = 12,
       H_OFF_RSVMAP = 16, H_VERSION = 20, H_LASTCOMP = 24, H_BOOTCPU = 28,
       H_SIZE_STRINGS = 32, H_SIZE_STRUCT = 36 };

#define FDT_ALIGN4(x) (((x) + 3U) & ~3U)

/* Returns 0 if blob looks like a valid FDT. */
static inline int fdt_check(const void *blob, uint32_t max_size)
{
	if (fdt_rd32(blob) != FDT_MAGIC) return -1;
	if (fdt_rd32((const uint8_t *)blob + H_TOTALSIZE) > max_size) return -2;
	return 0;
}

/* Offset (from blob start) of the first token after the node-name of the
 * direct child "name" of the root node, or 0 if not found. */
static inline uint32_t fdt_find_root_child(const void *blob, const char *name)
{
	const uint8_t *b = (const uint8_t *)blob;
	uint32_t p = fdt_rd32(b + H_OFF_STRUCT);
	uint32_t end = p + fdt_rd32(b + H_SIZE_STRUCT);
	int depth = 0;

	while (p + 4 <= end) {
		uint32_t tok = fdt_rd32(b + p);
		p += 4;
		if (tok == FDT_BEGIN_NODE) {
			const char *nm = (const char *)(b + p);
			uint32_t l = (uint32_t)strlen(nm) + 1;
			depth++;
			if (depth == 2 && strcmp(nm, name) == 0)
				return p + FDT_ALIGN4(l);
			p += FDT_ALIGN4(l);
		} else if (tok == FDT_END_NODE) {
			depth--;
			if (depth <= 0) break;
		} else if (tok == FDT_PROP) {
			uint32_t len = fdt_rd32(b + p);
			p += 8 + FDT_ALIGN4(len);
		} else if (tok == FDT_NOP) {
			/* skip */
		} else {
			break; /* FDT_END or garbage */
		}
	}
	return 0;
}

/* Find string 'name' in the strings block; returns its offset or -1. */
static inline int32_t fdt_find_string(const void *blob, const char *name)
{
	const uint8_t *b = (const uint8_t *)blob;
	uint32_t off = fdt_rd32(b + H_OFF_STRINGS);
	uint32_t sz = fdt_rd32(b + H_SIZE_STRINGS);
	uint32_t i = 0, n = (uint32_t)strlen(name) + 1;

	while (i + n <= sz) {
		if (memcmp(b + off + i, name, n) == 0)
			return (int32_t)i;
		i += (uint32_t)strlen((const char *)(b + off + i)) + 1;
	}
	return -1;
}

/* Set (or create) a property in /chosen holding either a 32-bit or 64-bit
 * big-endian value. 'cells' is the width used if the property must be created
 * (1 -> u32, 2 -> u64). An existing property keeps its own width.
 * Returns 0 on success, negative on error. */
static inline int fdt_chosen_set_addr(void *blob, const char *prop,
				      uint64_t value, int cells)
{
	uint8_t *b = (uint8_t *)blob;
	uint32_t node = fdt_find_root_child(b, "chosen");
	uint32_t p, end;

	if (!node) return -1;

	/* 1) existing property: overwrite in place */
	p = node;
	end = fdt_rd32(b + H_OFF_STRUCT) + fdt_rd32(b + H_SIZE_STRUCT);
	for (;;) {
		uint32_t tok;
		if (p + 4 > end) return -2;
		tok = fdt_rd32(b + p);
		if (tok == FDT_NOP) { p += 4; continue; }
		if (tok != FDT_PROP) break;
		{
			uint32_t len = fdt_rd32(b + p + 4);
			uint32_t nameoff = fdt_rd32(b + p + 8);
			const char *pn = (const char *)(b + fdt_rd32(b + H_OFF_STRINGS) + nameoff);
			if (strcmp(pn, prop) == 0) {
				if (len == 4) {
					fdt_wr32(b + p + 12, (uint32_t)value);
				} else if (len == 8) {
					fdt_wr32(b + p + 12, (uint32_t)(value >> 32));
					fdt_wr32(b + p + 16, (uint32_t)value);
				} else {
					return -3;
				}
				return 0;
			}
			p += 12 + FDT_ALIGN4(len);
		}
	}

	/* 2) create it right after the node name */
	{
		uint32_t total = fdt_rd32(b + H_TOTALSIZE);
		uint32_t off_str = fdt_rd32(b + H_OFF_STRINGS);
		uint32_t sz_str = fdt_rd32(b + H_SIZE_STRINGS);
		uint32_t sz_struct = fdt_rd32(b + H_SIZE_STRUCT);
		uint32_t dlen = (uint32_t)cells * 4U;
		uint32_t plen = 12 + dlen;
		int32_t so = fdt_find_string(b, prop);

		if (so < 0) {
			/* append name to strings block (must be the last block) */
			uint32_t nl = (uint32_t)strlen(prop) + 1;
			if (off_str + sz_str != total) return -4;
			memcpy(b + total, prop, nl);
			so = (int32_t)sz_str;
			sz_str += nl;
			total += nl;
			fdt_wr32(b + H_SIZE_STRINGS, sz_str);
		}
		/* shift everything after the insertion point */
		memmove(b + node + plen, b + node, total - node);
		fdt_wr32(b + node, FDT_PROP);
		fdt_wr32(b + node + 4, dlen);
		fdt_wr32(b + node + 8, (uint32_t)so);
		if (cells == 2) {
			fdt_wr32(b + node + 12, (uint32_t)(value >> 32));
			fdt_wr32(b + node + 16, (uint32_t)value);
		} else {
			fdt_wr32(b + node + 12, (uint32_t)value);
		}
		fdt_wr32(b + H_SIZE_STRUCT, sz_struct + plen);
		fdt_wr32(b + H_OFF_STRINGS, off_str + plen);
		fdt_wr32(b + H_TOTALSIZE, total + plen);
	}
	return 0;
}

#endif
