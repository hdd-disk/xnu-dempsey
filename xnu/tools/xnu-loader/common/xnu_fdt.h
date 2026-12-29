/*
 * Minimal flattened device tree reader.
 *
 * lk2nd hands the next stage a flattened device tree. This is just enough
 * of the format to find a property in a node; it is used by the shim to
 * locate the initrd container and the command line.
 *
 * Format (Device Tree Specification):
 *   header, memory reservation block, structure block, strings block.
 *   The structure block is a sequence of tokens: FDT_BEGIN_NODE,
 *   FDT_END_NODE, FDT_PROP, FDT_NOP and FDT_END.
 *
 * Every field of a flattened device tree is big endian. libfdt keeps the
 * byte order of the blob it was given, so the reader detects it instead of
 * assuming one.
 */
#ifndef _XNU_LOADER_FDT_H_
#define _XNU_LOADER_FDT_H_

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define FDT_MAGIC		0xd00dfeedU
#define FDT_MAGIC_SWAPPED	0xedfe0dd0U

#define FDT_BEGIN_NODE		0x00000001U
#define FDT_END_NODE		0x00000002U
#define FDT_PROP		0x00000003U
#define FDT_NOP			0x00000004U
#define FDT_END			0x00000009U

#define FDT_MAX_DEPTH		16
#define FDT_MAX_PATH		256

struct fdt_header {
	uint32_t magic;
	uint32_t totalsize;
	uint32_t off_dt_struct;
	uint32_t off_dt_strings;
	uint32_t off_mem_rsvmap;
	uint32_t version;
	uint32_t last_comp_version;
	uint32_t boot_cpuid_phys;
	uint32_t size_dt_strings;
	uint32_t size_dt_struct;
};

struct xnu_fdt {
	const uint8_t *base;
	const uint8_t *struct_block;
	const char *strings;
	int big_endian;
};

/* The loader is freestanding, so it brings its own copy. */
static inline void xnu_memcpy(void *dst, const void *src, uint32_t len)
{
	unsigned char *d = (unsigned char *)dst;
	const unsigned char *s = (const unsigned char *)src;

	while (len--)
		*d++ = *s++;
}

static inline uint32_t xnu_fdt_strlen(const char *s)
{
	uint32_t n = 0;

	while (s[n])
		n++;
	return n;
}

static inline int xnu_fdt_str_eq(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return *a == *b;
}

/* Read a 32 bit field of the blob in the byte order of the blob. */
static inline uint32_t xnu_fdt_get32(const struct xnu_fdt *fdt, const void *p)
{
	uint32_t v;

	xnu_memcpy(&v, p, sizeof(v));
	if (fdt->big_endian)
		v = __builtin_bswap32(v);
	return v;
}

static inline int xnu_fdt_check(const void *dtb, struct xnu_fdt *out)
{
	const struct fdt_header *hdr = (const struct fdt_header *)dtb;
	uint32_t magic;

	if (!dtb)
		return 0;

	xnu_memcpy(&magic, &hdr->magic, sizeof(magic));
	if (magic == FDT_MAGIC)
		out->big_endian = 0;
	else if (magic == FDT_MAGIC_SWAPPED)
		out->big_endian = 1;
	else
		return 0;

	out->base = (const uint8_t *)dtb;
	out->struct_block = out->base + xnu_fdt_get32(out, &hdr->off_dt_struct);
	out->strings = (const char *)(out->base +
	    xnu_fdt_get32(out, &hdr->off_dt_strings));
	return 1;
}

/*
 * Find a property of a node. The path is absolute, for example
 * "/chosen". The returned pointer is the property value.
 */
static inline const void *xnu_fdt_find(const struct xnu_fdt *fdt, const char *path,
				       const char *prop, uint32_t *lenp)
{
	const uint8_t *p = fdt->struct_block;
	char cur[FDT_MAX_PATH];
	uint32_t cur_start[FDT_MAX_DEPTH];
	uint32_t cur_len = 0;
	int depth = 0;

	cur[0] = '\0';
	for (;;) {
		uint32_t tag = xnu_fdt_get32(fdt, p);

		p += 4;

		switch (tag) {
		case FDT_BEGIN_NODE: {
			const char *name = (const char *)(uintptr_t)p;
			uint32_t nlen = xnu_fdt_strlen(name);

			/* The name is a NUL terminated string padded to a
			 * four byte boundary. */
			p = (const uint8_t *)(((uintptr_t)name + nlen + 1 + 3) &
			    ~(uintptr_t)3);

			if (depth < FDT_MAX_DEPTH)
				cur_start[depth] = cur_len;
			depth++;

			if (nlen && cur_len + 1 + nlen < FDT_MAX_PATH) {
				cur[cur_len++] = '/';
				for (uint32_t i = 0; i < nlen; i++)
					cur[cur_len + i] = name[i];
				cur_len += nlen;
				cur[cur_len] = '\0';
			} else {
				cur[cur_len] = '\0';
			}
			break;
		}

		case FDT_END_NODE:
			if (depth > 0) {
				depth--;
				if (depth < FDT_MAX_DEPTH)
					cur_len = cur_start[depth];
				cur[cur_len] = '\0';
			}
			break;

		case FDT_PROP: {
			uint32_t plen = xnu_fdt_get32(fdt, p);
			uint32_t noff = xnu_fdt_get32(fdt, p + 4);
			const char *name = fdt->strings + noff;
			const void *value = (const void *)(uintptr_t)(p + 8);

			p = (const uint8_t *)(((uintptr_t)value + plen + 3) &
			    ~(uintptr_t)3);

			if (xnu_fdt_str_eq(cur, path) && xnu_fdt_str_eq(name, prop)) {
				if (lenp)
					*lenp = plen;
				return value;
			}
			break;
		}

		case FDT_NOP:
			break;

		case FDT_END:
		default:
			return NULL;
		}
	}
}

static inline int xnu_fdt_prop_u32(const struct xnu_fdt *fdt, const char *path,
				   const char *prop, uint32_t *out)
{
	const void *v = xnu_fdt_find(fdt, path, prop, NULL);
	uint32_t value;

	if (!v)
		return 0;
	xnu_memcpy(&value, v, sizeof(value));
	if (fdt->big_endian)
		value = __builtin_bswap32(value);
	*out = value;
	return 1;
}

/*
 * Find a node by its "compatible" property and copy its path.
 *
 * The path is needed because the other properties of the node are looked up
 * by path. The compatible property holds a list of strings, so every entry
 * of the list is compared.
 */
static inline int xnu_fdt_find_compatible(const struct xnu_fdt *fdt,
					   const char *compatible,
					   char *path_out, uint32_t path_size)
{
	const uint8_t *p = fdt->struct_block;
	char cur[FDT_MAX_PATH];
	uint32_t cur_start[FDT_MAX_DEPTH];
	uint32_t cur_len = 0;
	int depth = 0;

	cur[0] = '\0';
	for (;;) {
		uint32_t tag = xnu_fdt_get32(fdt, p);

		p += 4;

		switch (tag) {
		case FDT_BEGIN_NODE: {
			const char *name = (const char *)(uintptr_t)p;
			uint32_t nlen = xnu_fdt_strlen(name);

			p = (const uint8_t *)(((uintptr_t)name + nlen + 1 + 3) &
			    ~(uintptr_t)3);

			if (depth < FDT_MAX_DEPTH)
				cur_start[depth] = cur_len;
			depth++;

			if (nlen && cur_len + 1 + nlen < FDT_MAX_PATH) {
				cur[cur_len++] = '/';
				for (uint32_t i = 0; i < nlen; i++)
					cur[cur_len + i] = name[i];
				cur_len += nlen;
				cur[cur_len] = '\0';
			} else {
				cur[cur_len] = '\0';
			}
			break;
		}

		case FDT_END_NODE:
			if (depth > 0) {
				depth--;
				if (depth < FDT_MAX_DEPTH)
					cur_len = cur_start[depth];
				cur[cur_len] = '\0';
			}
			break;

		case FDT_PROP: {
			uint32_t plen = xnu_fdt_get32(fdt, p);
			uint32_t noff = xnu_fdt_get32(fdt, p + 4);
			const char *name = fdt->strings + noff;
			const void *value = (const void *)(uintptr_t)(p + 8);

			p = (const uint8_t *)(((uintptr_t)value + plen + 3) &
			    ~(uintptr_t)3);

			if (xnu_fdt_str_eq(name, "compatible")) {
				const char *v = (const char *)value;
				uint32_t left = plen;

				while (left) {
					uint32_t vlen = xnu_fdt_strlen(v);

					if (vlen + 1 > left)
						break;
					if (xnu_fdt_str_eq(v, compatible)) {
						uint32_t n = xnu_fdt_strlen(cur);

						if (n + 1 <= path_size) {
							xnu_memcpy(path_out, cur,
							    n + 1);
							return 1;
						}
						return 0;
					}
					v += vlen + 1;
					left -= vlen + 1;
				}
			}
			break;
		}

		case FDT_NOP:
			break;

		case FDT_END:
		default:
			return 0;
		}
	}
}

/*
 * Read a property that holds two 32 bit values, for example the "reg" of a
 * framebuffer node.
 */
static inline int xnu_fdt_prop_u32x2(const struct xnu_fdt *fdt, const char *path,
				     const char *prop, uint32_t *a, uint32_t *b)
{
	const void *v = xnu_fdt_find(fdt, path, prop, NULL);
	uint32_t value[2];

	if (!v)
		return 0;
	xnu_memcpy(value, v, sizeof(value));
	if (fdt->big_endian) {
		value[0] = __builtin_bswap32(value[0]);
		value[1] = __builtin_bswap32(value[1]);
	}
	*a = value[0];
	*b = value[1];
	return 1;
}

#endif /* _XNU_LOADER_FDT_H_ */
