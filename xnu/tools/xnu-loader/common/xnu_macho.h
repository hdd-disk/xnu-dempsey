/*
 * Minimal Mach-O reader for the XNU loader.
 *
 * The kernel image the XNU build produces is a 32 bit Mach-O executable.
 * The loader needs two things out of it: the segments, so that they can be
 * copied to the physical addresses the kernel is linked for, and the entry
 * point, which is the program counter of the initial thread state.
 */

#ifndef _XNU_LOADER_MACHO_H_
#define _XNU_LOADER_MACHO_H_

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define XNU_MH_MAGIC		0xfeedfaceU
#define XNU_LC_SEGMENT		0x00000001U
#define XNU_LC_UNIXTHREAD	0x00000005U

#define XNU_MACHO_MAX_SEGMENTS	16

struct xnu_macho_header {
	uint32_t magic;
	uint32_t cputype;
	uint32_t cpusubtype;
	uint32_t filetype;
	uint32_t ncmds;
	uint32_t sizeofcmds;
	uint32_t flags;
};

struct xnu_segment_command {
	uint32_t cmd;
	uint32_t cmdsize;
	char segname[16];
	uint32_t vmaddr;
	uint32_t vmsize;
	uint32_t fileoff;
	uint32_t filesize;
	uint32_t maxprot;
	uint32_t initprot;
	uint32_t nsects;
	uint32_t flags;
};

/*
 * A thread command carries the flavor and the word count of the state
 * before the state itself, so the program counter sits behind them.
 */
#define XNU_THREAD_STATE_FLAVOR_ARM32	1U

struct xnu_thread_command {
	uint32_t cmd;
	uint32_t cmdsize;
	uint32_t flavor;
	uint32_t count;
	uint32_t r[13];
	uint32_t sp;
	uint32_t lr;
	uint32_t pc;
	uint32_t cpsr;
};

struct xnu_macho_segment {
	uint32_t vmaddr;
	uint32_t vmsize;
	uint32_t fileoff;
	uint32_t filesize;
	char name[16];
};

struct xnu_macho_info {
	uint32_t entry_virt;
	uint32_t entry_valid;
	uint32_t nsegments;
	struct xnu_macho_segment segments[XNU_MACHO_MAX_SEGMENTS];
};

/*
 * Parse the load commands of a 32 bit Mach-O image. The image is not
 * copied or modified; the segment information points into it.
 */
static inline void xnu_macho_copy(void *dst, const void *src, uint32_t len)
{
	unsigned char *d = (unsigned char *)dst;
	const unsigned char *s = (const unsigned char *)src;

	while (len--)
		*d++ = *s++;
}

static inline int xnu_macho_parse(const void *image, uint32_t size,
				   struct xnu_macho_info *info)
{
	const struct xnu_macho_header *hdr = (const struct xnu_macho_header *)image;
	const uint8_t *cmds;
	uint32_t i;

	{
		unsigned char *p = (unsigned char *)info;
		uint32_t n = sizeof(*info);

		while (n--)
			*p++ = 0;
	}

	if (size < sizeof(*hdr))
		return 0;
	if (hdr->magic != XNU_MH_MAGIC)
		return 0;
	if (hdr->ncmds > 4096)
		return 0;

	cmds = (const uint8_t *)image + sizeof(*hdr);

	for (i = 0; i < hdr->ncmds; i++) {
		uint32_t cmd, cmdsize;

		if ((uint32_t)(cmds - (const uint8_t *)image) + 8 > size)
			break;
		xnu_macho_copy(&cmd, cmds, sizeof(cmd));
		xnu_macho_copy(&cmdsize, cmds + 4, sizeof(cmdsize));
		if (cmdsize < 8)
			break;

		if (cmd == XNU_LC_SEGMENT) {
			const struct xnu_segment_command *seg =
			    (const struct xnu_segment_command *)(const void *)cmds;

			if (info->nsegments < XNU_MACHO_MAX_SEGMENTS) {
				struct xnu_macho_segment *out =
				    &info->segments[info->nsegments++];

				out->vmaddr = seg->vmaddr;
				out->vmsize = seg->vmsize;
				out->fileoff = seg->fileoff;
				out->filesize = seg->filesize;
				xnu_macho_copy(out->name, seg->segname, sizeof(out->name));
				out->name[sizeof(out->name) - 1] = '\0';
			}
		} else if (cmd == XNU_LC_UNIXTHREAD) {
			const struct xnu_thread_command *th =
			    (const struct xnu_thread_command *)(const void *)cmds;

			if (th->flavor == XNU_THREAD_STATE_FLAVOR_ARM32 &&
			    th->count >= 17) {
				info->entry_virt = th->pc;
				info->entry_valid = 1;
			}
		}

		cmds += cmdsize;
	}

	return info->entry_valid && info->entry_virt != 0;
}

#endif /* _XNU_LOADER_MACHO_H_ */
