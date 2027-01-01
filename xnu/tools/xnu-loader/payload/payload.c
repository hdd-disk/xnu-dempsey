/*
 * xnu-payload: loads the XNU kernel and hands control to it.
 *
 * The payload is entered from the shim with
 *
 *	r0 = physical address of the device tree
 *	r1 = physical address of the initrd container
 *	r2 = physical end of the container
 *	r3 = command line from the device tree (may be NULL)
 *
 * The container holds the Mach-O image of the kernel, the payload itself
 * and the command line. The payload copies the kernel segments to the
 * physical addresses the kernel is linked for, builds the boot arguments
 * the kernel expects and jumps into the kernel entry point with the MMU
 * and the caches off, exactly the way the kernel's own startup code
 * expects to be entered.
 *
 * The kernel is linked at DEMPSEY_VIRT_BASE (0x80000000) and the RAM
 * window starts at physical DEMPSEY_PHYS_BASE (0x00800000), so a segment at
 * virtual address V belongs at physical DEMPSEY_PHYS_BASE + (V - VIRT_BASE).
 */

#include <stdint.h>
#include <stddef.h>

#include "../common/xnu_bootargs.h"
#include "../common/xnu_devicetree.h"
#include "../common/xnu_fdt.h"
#include "../common/xnu_macho.h"

/* ------------------------------------------------------------------ */
/* Container                                                            */
/* ------------------------------------------------------------------ */

#define XNU_CONTAINER_MAGIC	0x43554e58U	/* "XNUC" */

/* The link address of the entry point, defined by payload/payload.lds. */
extern char __main_link[];

/* First byte of the payload image, defined by payload/payload.lds. */
extern char __image_start[];

struct xnu_container {
	uint32_t magic;
	uint32_t payload_offset;
	uint32_t payload_size;
	uint32_t kernel_offset;	/* offset of the Mach-O inside the container */
	uint32_t kernel_size;
	uint32_t cmdline_offset;	/* offset of the NUL terminated command line */
	uint32_t reserved[10];
};

/* ------------------------------------------------------------------ */
/* Helpers                                                              */
/* ------------------------------------------------------------------ */

static void mem_zero(void *dst, uint32_t len)
{
	uint32_t *d = (uint32_t *)dst;

	while (len >= 4) {
		*d++ = 0;
		len -= 4;
	}
	if (len) {
		unsigned char *db = (unsigned char *)d;

		while (len--)
			*db++ = 0;
	}
}

/*
 * Fill the panel buffer with one colour.
 *
 * The loader leaves the display controller scanning out the buffer at this
 * address. Painting it shows whether the panel shows that buffer at all,
 * and the colour tells how far the boot got: the payload paints it red, the
 * kernel paints it green when the platform expert runs and blue when the
 * virtual memory machine is up.
 */
static void paint_panel(uint32_t colour, uint32_t fb_phys, uint32_t width,
			uint32_t height)
{
	volatile uint32_t *fb = (volatile uint32_t *)(uintptr_t)fb_phys;
	uint32_t y, x;

	for (y = 0; y < height; y++) {
		volatile uint32_t *line = fb + (uint32_t)y * width;

		for (x = 0; x < width; x++)
			line[x] = colour;
	}

	/* Make the writes reach the memory before the kernel is entered. */
	__asm__ volatile("dsb sy" ::: "memory");
}

/*
 * Mark the step the payload is at.
 *
 * Color bands disabled - using full text console instead.
 */
static void mark_step(uint32_t colour)
{
	(void)colour;
	return;
}

/*
 * Look for the framebuffer of the loader in the device tree.
 *
 * lk2nd can describe the framebuffer it uses with a "simple-framebuffer"
 * node (the "lk2nd.pass-simplefb" option of its command line). The display
 * controller scans out that buffer, so the kernel has to write into it.
 *
 * The address and the geometry are taken from the node. A node without a
 * usable description is ignored, and the board default stays in place.
 */
static void step_band(uint32_t slot, uint32_t colour)
{
	(void)slot;
	(void)colour;
}

static void find_loader_framebuffer(uint32_t dtb_phys,
				    struct xnu_boot_video *video)
{
	struct xnu_fdt fdt;
	char path[FDT_MAX_PATH];
	uint32_t base, size, width, height, stride, depth;
	uint32_t reg_len = 0;
	const void *reg;

	if (!xnu_fdt_check((const void *)(uintptr_t)dtb_phys, &fdt))
		return;
	if (!xnu_fdt_find_compatible(&fdt, "simple-framebuffer", path,
				     sizeof(path)))
		return;
	reg = xnu_fdt_find(&fdt, path, "reg", &reg_len);
	if (!reg)
		return;
	if (reg_len == 8) {
		if (!xnu_fdt_prop_u32x2(&fdt, path, "reg", &base, &size))
			return;
	} else if (reg_len == 16) {
		uint32_t vals[4];

		xnu_memcpy(vals, reg, sizeof(vals));
		if (fdt.big_endian) {
			vals[0] = __builtin_bswap32(vals[0]);
			vals[1] = __builtin_bswap32(vals[1]);
			vals[2] = __builtin_bswap32(vals[2]);
			vals[3] = __builtin_bswap32(vals[3]);
		}
		if (vals[0] != 0 || vals[2] != 0)
			return;
		base = vals[1];
		size = vals[3];
	} else {
		return;
	}
	if (base < DEMPSEY_PHYS_BASE || !size)
		return;

	width = 0;
	height = 0;
	stride = 0;
	depth = 32;
	xnu_fdt_prop_u32(&fdt, path, "width", &width);
	xnu_fdt_prop_u32(&fdt, path, "height", &height);
	xnu_fdt_prop_u32(&fdt, path, "stride", &stride);
	xnu_fdt_prop_u32(&fdt, path, "bpp", &depth);

	if (!width || !height || !stride) {
		return;
	}

	video->v_baseAddr = base;
	video->v_rowBytes = stride;
	video->v_width = width;
	video->v_height = height;
	video->v_depth = depth;
}

/*
 * Copy memory a word at a time.
 *
 * The compiler is told not to use the builtins, so a copy that is written
 * byte by byte stays a byte by byte copy: the image of the kernel is six
 * megabytes, and that takes tens of seconds on this processor. The
 * segments of the image start at a multiple of four, and so do the
 * addresses they are copied to, so a word at a time is enough.
 */
static void mem_copy(void *dst, const void *src, uint32_t len)
{
	uint32_t *d = (uint32_t *)dst;
	const uint32_t *s = (const uint32_t *)src;

	while (len >= 4) {
		*d++ = *s++;
		len -= 4;
	}
	if (len) {
		unsigned char *db = (unsigned char *)d;
		const unsigned char *sb = (const unsigned char *)s;

		while (len--)
			*db++ = *sb++;
	}
}

/* Compare a name of a segment with a string. */
static int name_is(const char *name, const char *what)
{
	uint32_t i;

	for (i = 0; i < 16; i++) {
		if (what[i] == '\0')
			return name[i] == '\0';
		if (name[i] != what[i])
			return 0;
	}
	return 0;
}

static uint32_t align_up(uint32_t value, uint32_t align)
{
	return (value + align - 1) & ~(align - 1);
}

/*
 * Stop here.
 *
 * The message is not printed: the loader may not map the debug UART, and
 * a write to an address that is not mapped would take the payload down
 * before it could do anything else. The colour of the panel says where
 * the boot stopped.
 */
static void fail_band(uint32_t colour)
{
	volatile uint32_t *fb = (volatile uint32_t *)(uintptr_t)DEMPSEY_FB_PHYS;
	uint32_t start = (DEMPSEY_FB_HEIGHT * 3U / 4U) * DEMPSEY_FB_WIDTH;
	uint32_t count = (DEMPSEY_FB_HEIGHT / 4U) * DEMPSEY_FB_WIDTH;
	uint32_t i;

	for (i = 0; i < count; i++)
		fb[start + i] = colour;
	__asm__ volatile("dsb sy" ::: "memory");
}

static void hang(const char *why)
{
	(void)why;
	for (;;)
		__asm__ volatile("wfi");
}

static void fail_hang(uint32_t colour, const char *why)
{
	fail_band(colour);
	hang(why);
}

/*
 * Enter the kernel.
 *
 * The kernel expects the memory management unit and the caches to be off:
 * it builds its own translation tables, and the loader maps the memory
 * window as not executable, so an instruction fetched through the tables
 * of the loader would abort. The whole handover is one assembly block that
 * uses no stack, so that the state of the processor can be changed under
 * its own feet.
 */
static void __attribute__((noreturn, naked))
enter_kernel(uint32_t entry, uint32_t args, uint32_t dt)
{
	__asm__ volatile(
	    "mov r3, #0\n\t"
	    /*
	     * The caches and the memory management unit are already off: the
	     * loader turned them off and the payload never turned them on.
	     * Only the instruction cache and the translation lookaside buffer
	     * have to be invalidated, because the kernel is entered at an
	     * address that was written while the processor was running.
	     * The whole-cache operations are not used: they are optional on
	     * ARMv7 and the Cortex-A7 takes an undefined instruction on
	     * some of them.
	     */
	    "mrc p15, 0, r4, c1, c0, 0\n\t"
	    "bic r4, r4, #1\n\t"		/* turn the memory management unit off */
	    "bic r4, r4, #4\n\t"		/* turn the data cache off */
	    "bic r4, r4, #0x1000\n\t"		/* turn the instruction cache off */
	    "mcr p15, 0, r4, c1, c0, 0\n\t"
	    "isb\n\t"
	    "mcr p15, 0, r3, c7, c5, 0\n\t"	/* invalidate the instruction cache */
	    "mcr p15, 0, r3, c8, c7, 0\n\t"	/* invalidate the translation lookaside buffer */
	    "dsb\n\t"
	    "isb\n\t"
	    "mov r12, r0\n\t"			/* the entry point */
	    "mov r0, r1\n\t"			/* the boot arguments */
	    "mov r1, #0\n\t"			/* the machine type */
	    "bx r12\n\t"			/* r2 is the device tree */
	    ::: "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r12",
	    "memory");
}

/* ------------------------------------------------------------------ */
/* Kernel image                                                         */
/* ------------------------------------------------------------------ */

struct kernel_image {
	uint32_t entry_phys;	/* physical address of the entry point */
	uint32_t end_phys;	/* first physical address behind the image */
};

/*
 * Copy the Mach-O segments to the physical addresses the kernel expects
 * and find the entry point.
 */
static int load_macho(uint32_t macho_phys, uint32_t macho_size,
		       struct kernel_image *out)
{
	struct xnu_macho_info info;
	uint32_t i;

	mark_step(0xFFFF0080U);		/* the image of the kernel is read */

	if (!xnu_macho_parse((const void *)(uintptr_t)macho_phys, macho_size, &info)) {
		mark_step(0xFFFF0000U);		/* the image is not a Mach-O */
		return 0;
	}

	mark_step(0xFF800080U);		/* the image is copied now */

	out->end_phys = 0;

	for (i = 0; i < info.nsegments; i++) {
		const struct xnu_macho_segment *seg = &info.segments[i];
		uint32_t phys;

		if (seg->vmaddr < DEMPSEY_VIRT_BASE) {
			continue;
		}

		phys = DEMPSEY_PHYS_BASE + (seg->vmaddr - DEMPSEY_VIRT_BASE);

		/*
		 * The end of the image has to cover the segments that are
		 * not copied as well. __LINKEDIT keeps its virtual range:
		 * once the kernel has jettisoned the segment it hands that
		 * range back to the VM, so the loader structures and the
		 * kernel's early translation tables must live above the
		 * whole Mach-O image, not just above the copied part.
		 */
		if (phys + seg->vmsize > out->end_phys)
			out->end_phys = phys + seg->vmsize;

		/*
		 * The segment with the symbol table is not needed at run
		 * time, and it is copied over the loader itself: it sits
		 * right behind the image of the kernel, which is where the
		 * payload is.
		 */
		if (name_is(seg->name, "__LINKEDIT")) {
			continue;
		}

		if (seg->filesize) {
			if (seg->fileoff > macho_size ||
			    seg->filesize > macho_size - seg->fileoff)
				return 0;
			/* The segment is copied now: the colour of the
			 * panel says which one it is. */
			mark_step(0xFF800080U);
			mem_copy((void *)(uintptr_t)phys,
			    (const void *)(uintptr_t)(macho_phys + seg->fileoff),
			    seg->filesize);
		}
		/* Zero the part of the segment that is not in the file: that
		 * is the bss. */
		if (seg->vmsize > seg->filesize)
			mem_zero((void *)(uintptr_t)(phys + seg->filesize),
			    seg->vmsize - seg->filesize);
	}

	out->entry_phys = DEMPSEY_PHYS_BASE + (info.entry_virt - DEMPSEY_VIRT_BASE);
	return 1;
}

/*
 * Where the image of the kernel is moved to before the segments are copied.
 *
 * The kernel part of the boot image holds the payload and, right behind it,
 * the Mach-O image of the kernel. The segments of the kernel are copied to
 * the addresses the kernel is linked for, which start only 1.4 MB above the
 * image: a segment copied straight out of the image overwrites the source of
 * the segments that follow it. The whole image is therefore copied into the
 * free memory first, and the segments are loaded from that copy, which
 * overlaps nothing.
 */
/*
 * The scratch has to hold the whole image, not just the parts that are
 * copied: the size check below compares against the extent of the image,
 * and the debug kernel of this board is 9.65 MiB, so eight megabytes
 * refused it. Sixteen megabytes still fit between the structures behind
 * the image (they start at 0x01200000 for the current kernel) and the
 * fault vectors at 0x030A0000, and the panel is at 0x03200000.
 */
#define DEMPSEY_IMAGE_SCRATCH		0x02000000U
#define DEMPSEY_IMAGE_SCRATCH_SIZE	0x01000000U

/*
 * Return codes for load_kernel so the caller can distinguish failures on
 * the panel instead of leaving a silent blue screen.
 */
#define LOAD_OK			0
#define LOAD_ERR_PARSE		1
#define LOAD_ERR_SIZE		2
#define LOAD_ERR_MACHO		3

static int load_kernel(struct kernel_image *out)
{
	struct xnu_macho_info info;
	uint32_t size = 0;
	uint32_t i;

	if (!xnu_macho_parse((const void *)(uintptr_t)DEMPSEY_KERNEL_PHYS,
			     DEMPSEY_KERNEL_MAX, &info))
		return LOAD_ERR_PARSE;

	/*
	 * Copy only up to the end of the segments load_macho actually copies.
	 * __LINKEDIT is skipped by load_macho (its vmaddr range is still kept
	 * in out->end_phys from the load commands, which sit inside __TEXT),
	 * so copying its bytes into scratch wastes time and grows the scratch
	 * footprint past 8 MiB unnecessarily.
	 */
	for (i = 0; i < info.nsegments; i++) {
		const struct xnu_macho_segment *seg = &info.segments[i];
		uint32_t end;

		if (seg->vmaddr < DEMPSEY_VIRT_BASE ||
		    name_is(seg->name, "__LINKEDIT") ||
		    !seg->filesize)
			continue;

		if (seg->fileoff > DEMPSEY_KERNEL_MAX ||
		    seg->filesize > DEMPSEY_KERNEL_MAX - seg->fileoff)
			return LOAD_ERR_SIZE;

		end = seg->fileoff + seg->filesize;
		if (end > size)
			size = end;
	}

	if (!size || size > DEMPSEY_IMAGE_SCRATCH_SIZE)
		return LOAD_ERR_SIZE;

	step_band(2, 0xFFFF8000U);	/* orange: copying kernel to scratch */

	mem_copy((void *)(uintptr_t)DEMPSEY_IMAGE_SCRATCH,
	    (const void *)(uintptr_t)DEMPSEY_KERNEL_PHYS, size);
	__asm__ volatile("dsb sy" ::: "memory");

	step_band(3, 0xFFFF00FFU);	/* magenta: loading Mach-O segments */

	return load_macho(DEMPSEY_IMAGE_SCRATCH, size, out) ? LOAD_OK : LOAD_ERR_MACHO;
}

/* ------------------------------------------------------------------ */
/* Diagnostics                                                          */
/* ------------------------------------------------------------------ */

/*
 * A stub that paints a band of the panel with one colour and stops.
 *
 * It uses only immediate loads and a branch to its own label, so it does
 * not care where it is: the payload copies it over the entry point of the
 * kernel to find out whether the processor can execute the memory at that
 * address at all.
 */
#define DEMPSEY_PAINT_STUB(name, addr, colour, count)			\
	__asm__(							\
	    ".pushsection .text.stub, \"ax\"\n\t"			\
	    ".balign 4\n\t"						\
	    ".global " #name "_start\n\t"				\
	    ".global " #name "_end\n\t"					\
	    #name "_start:\n\t"						\
	    "movw r7, #:lower16:" #addr "\n\t"				\
	    "movt r7, #:upper16:" #addr "\n\t"				\
	    "movw r8, #:lower16:" #colour "\n\t"			\
	    "movt r8, #:upper16:" #colour "\n\t"			\
	    "movw r9, #:lower16:" #count "\n\t"				\
	    "movt r9, #:upper16:" #count "\n\t"				\
	    "1: str r8, [r7], #4\n\t"					\
	    "subs r9, r9, #1\n\t"					\
	    "bne 1b\n\t"						\
	    "2: b 2b\n\t"						\
	    #name "_end:\n\t"						\
	    ".popsection\n\t");

/* Paints the top band green and stops: the entry point of the kernel. */
DEMPSEY_PAINT_STUB(dempsey_stub_entry, 0x03200000U, 0xFF00FF00U, 138240U)

/*
 * Paints the bottom of the panel and stops: the handlers of the faults.
 * The top of the panel is left alone, so that the stage bands stay
 * readable behind the colour of the fault.
 */
DEMPSEY_PAINT_STUB(dempsey_fault_undef, 0x03432800U, 0xFF00FFFFU, 115200U)
DEMPSEY_PAINT_STUB(dempsey_fault_prefetch, 0x03432800U, 0xFFFF00FFU, 115200U)
DEMPSEY_PAINT_STUB(dempsey_fault_data, 0x03432800U, 0xFFFF0000U, 115200U)

extern const uint32_t dempsey_stub_entry_start[];
extern const uint32_t dempsey_stub_entry_end[];
extern const uint32_t dempsey_fault_undef_start[];
extern const uint32_t dempsey_fault_undef_end[];
extern const uint32_t dempsey_fault_prefetch_start[];
extern const uint32_t dempsey_fault_prefetch_end[];
extern const uint32_t dempsey_fault_data_start[];
extern const uint32_t dempsey_fault_data_end[];

/* Where the table of the system jumps of the processor goes. */
#define DEMPSEY_VECTORS		0x030A0000U

static void copy_stub(void *dst, const uint32_t *begin, const uint32_t *end)
{
	uint32_t *d = (uint32_t *)dst;

	while (begin < end)
		*d++ = *begin++;
}

/* An ARM branch from the vector at slot to target. */
static uint32_t branch_to(uint32_t slot, uint32_t target)
{
	return 0xEA000000U | (((target - (slot + 8U)) >> 2) & 0x00FFFFFFU);
}

/*
 * Point the system jumps at our own handlers, so that a refused fetch, a
 * refused load or store, or an instruction the processor does not know, is
 * painted on the panel instead of being lost.
 */
static void install_fault_handlers(void)
{
	uint32_t *vec = (uint32_t *)(uintptr_t)DEMPSEY_VECTORS;
	uint32_t undef = DEMPSEY_VECTORS + 0x100U;
	uint32_t prefetch = DEMPSEY_VECTORS + 0x200U;
	uint32_t data = DEMPSEY_VECTORS + 0x300U;

	copy_stub((void *)(uintptr_t)undef, dempsey_fault_undef_start,
	    dempsey_fault_undef_end);
	copy_stub((void *)(uintptr_t)prefetch, dempsey_fault_prefetch_start,
	    dempsey_fault_prefetch_end);
	copy_stub((void *)(uintptr_t)data, dempsey_fault_data_start,
	    dempsey_fault_data_end);

	vec[0] = 0xEAFFFFFEU;				/* reset */
	vec[1] = branch_to(DEMPSEY_VECTORS + 0x04U, undef);
	vec[2] = 0xEAFFFFFEU;				/* supervisor call */
	vec[3] = branch_to(DEMPSEY_VECTORS + 0x0CU, prefetch);
	vec[4] = branch_to(DEMPSEY_VECTORS + 0x10U, data);
	vec[5] = 0xEAFFFFFEU;				/* interrupt */
	vec[6] = 0xEAFFFFFEU;				/* fast interrupt */
	vec[7] = 0xEAFFFFFEU;

	{
		uint32_t sctlr;

		__asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
		sctlr &= ~(1U << 13);	/* clear SCTLR.V so VBAR is used */
		__asm__ volatile("mcr p15, 0, %0, c1, c0, 0" :: "r"(sctlr));
		__asm__ volatile("isb" ::: "memory");
	}
	__asm__ volatile("dsb sy" ::: "memory");
	__asm__ volatile("mcr p15, 0, %0, c12, c0, 0" :: "r"(DEMPSEY_VECTORS));
	__asm__ volatile("isb" ::: "memory");
}

/* ------------------------------------------------------------------ */
/* Entry                                                                */
/* ------------------------------------------------------------------ */

void xnu_payload_main(uint32_t dtb_phys, uint32_t container, uint32_t container_end,
		      uint32_t bootargs_from_dtb)
{
	struct kernel_image image;
	struct xnu_boot_args *args;
	struct xnu_boot_video video;
	char *dt_buffer;
	char cmdline_buf[XNU_BOOT_LINE_LENGTH];
	uint32_t dt_size, dt_phys, args_phys, top_of_kernel;
	const char *cmdline;
	uint32_t i;

	(void)container;
	(void)container_end;

	/*
	 * The payload is linked for a fixed address inside the kernel part
	 * of the boot image, which lk2nd loads at 0x00008000. If the image
	 * is not where it has to be, say so instead of jumping into the
	 * weeds.
	 */
	if ((uint32_t)(uintptr_t)&__image_start != DEMPSEY_PAYLOAD_PHYS) {
		paint_panel(0xFF00FFFFU, DEMPSEY_FB_PHYS, DEMPSEY_FB_WIDTH,
			    DEMPSEY_FB_HEIGHT);
		hang("payload address mismatch");
	}

	/*
	 * The command line comes from the device tree of the loader, under
	 * /chosen. The shim does not read it: it hands over the address of
	 * the tree and the payload picks the command line out of it.
	 */
	cmdline = (const char *)(uintptr_t)bootargs_from_dtb;
	if (!cmdline || !cmdline[0]) {
		struct xnu_fdt fdt;

		if (dtb_phys &&
		    xnu_fdt_check((const void *)(uintptr_t)dtb_phys, &fdt)) {
			cmdline = (const char *)xnu_fdt_find(&fdt, "/chosen",
			    "bootargs", NULL);
		}
	}

	/*
	 * The command line is a pointer into the device tree of the loader,
	 * and the scratch copy of the image below lands on that tree: keep a
	 * copy of the string on the stack, which the copy never reaches.
	 */
	{
		uint32_t n = 0;

		while (n + 1 < sizeof(cmdline_buf) && cmdline && cmdline[n]) {
			cmdline_buf[n] = cmdline[n];
			n++;
		}
		cmdline_buf[n] = '\0';
		cmdline = cmdline_buf;
	}

	/*
	 * The very first thing: paint the panel blue. The payload touches
	 * no peripheral before this, because a write to an address the
	 * loader does not map would take it down.
	 */
	paint_panel(0xFF0000FFU, DEMPSEY_FB_PHYS, DEMPSEY_FB_WIDTH,
		    DEMPSEY_FB_HEIGHT);

	step_band(0, 0xFF00FFFFU);	/* cyan: installing faults & reading DTB */
	install_fault_handlers();

	/*
	 * The framebuffer of the board, unless the loader described its own
	 * in the device tree.
	 */
	mark_step(0xFF00FFFFU);		/* the device tree is next */

	video.v_baseAddr = DEMPSEY_FB_PHYS;
	video.v_display = XNU_GRAPHICS_MODE;
	video.v_rowBytes = DEMPSEY_FB_ROWBYTES;
	video.v_width = DEMPSEY_FB_WIDTH;
	video.v_height = DEMPSEY_FB_HEIGHT;
	video.v_depth = DEMPSEY_FB_DEPTH;
	find_loader_framebuffer(dtb_phys, &video);

	step_band(1, 0xFFFFFF00U);	/* yellow: entering load_kernel */

	/*
	 * Paint the two buffers the kernel could write into, in two
	 * different colours: the buffer of the board red and the buffer of
	 * the loader green. Which colour the panel shows says which of the
	 * two the display controller scans out. If the panel shows neither,
	 * the display controller has to be programmed.
	 *
	 * The payload runs with the memory management unit off, so the writes
	 * go out to the memory as they are.
	 */
	if (video.v_baseAddr != DEMPSEY_FB_PHYS)
		paint_panel(0xFF00FFFFU, video.v_baseAddr, video.v_width,
			    video.v_height);

	mark_step(0xFFFF00FFU);		/* the image of the kernel is next */


	/*
	 * The memory management unit and the caches are off: the loader
	 * turned them off before it jumped into the shim, and the kernel
	 * expects to be entered the same way, because it builds its own
	 * translation tables.
	 */

	/*
	 * The Mach-O image of the kernel is in the kernel part of the boot
	 * image, behind the payload: the image is moved out of the way and
	 * the segments are copied over the memory window of the kernel.
	 */
	{
		int rc = load_kernel(&image);

		if (rc == LOAD_ERR_PARSE)
			fail_hang(0xFFFF0000U, "cannot parse kernel Mach-O");
		if (rc == LOAD_ERR_SIZE)
			fail_hang(0xFFFF8000U, "kernel image size out of range");
		if (rc != LOAD_OK)
			fail_hang(0xFFFF00FFU, "cannot load kernel segments");
	}

	step_band(4, 0xFF00FF00U);	/* green: kernel copied, checking magic */

	/*
	 * The image of the kernel has to be in place now: the loader copied
	 * it to the physical addresses the segments ask for, and the kernel
	 * is entered at the address of its entry point.
	 */
	{
		/* The image starts at the beginning of its first segment,
		 * which is the header of the Mach-O. The first segment of
		 * the kernel is the text, at the virtual base. */
		uint32_t header = DEMPSEY_PHYS_BASE + 0x1000U;
		uint32_t magic = *(volatile uint32_t *)(uintptr_t)header;
		uint32_t first = *(volatile uint32_t *)(uintptr_t)image.entry_phys;

		if (magic != 0xFEEDFACEU)
			fail_hang(0xFFFFFF00U, "the image of the kernel is not in place");
		if (first == 0 || first == 0xFFFFFFFFU)
			fail_hang(0xFF00FFFFU, "the entry point of the kernel is not in place");
	}

	step_band(5, 0xFFFFFFFFU);	/* white: building XNU DT and boot_args */

	/* The image of the kernel is in place now. */
	mark_step(0xFF00FF00U);

	/*
	 * The loader structures go between the kernel image and the
	 * bootstrap page table: that area belongs to the loader, so the
	 * memory manager never hands it out and the device tree stays valid
	 * until IOKit is started.
	 *
	 * The image of the kernel is already in place at this point, so the
	 * structures are placed right behind it. The memory between the end
	 * of the image and first_avail is reserved by the kernel and never
	 * handed out, so the device tree stays valid until IOKit is started
	 * and the rest of the window stays available to the VM. Putting the
	 * structures at a fixed address near the top of the window instead
	 * would take almost all of the RAM away from the VM.
	 */
	dt_phys = align_up(image.end_phys, DEMPSEY_LOADER_ALIGN);
	if (dt_phys >= DEMPSEY_PHYS_BASE + DEMPSEY_MEM_SIZE)
		fail_hang(0xFFFFFFFFU, "the loader structures do not fit in the window");
	dt_buffer = (char *)(uintptr_t)dt_phys;
	dt_size = xnu_dt_build(dt_buffer, 0x4000, DEMPSEY_PHYS_BASE,
	    DEMPSEY_MEM_SIZE, cmdline);
	if (!dt_size)
		fail_hang(0xFFFFFFFFU, "device tree does not fit");

	/*
	 * The boot arguments and the bootstrap page table follow the device
	 * tree and must stay below the end of the window as well.
	 */
	if (align_up(dt_phys + dt_size, 4096) + sizeof(struct xnu_boot_args) +
	    0x10000 > DEMPSEY_PHYS_BASE + DEMPSEY_MEM_SIZE)
		fail_hang(0xFFFFFFFFU, "the boot arguments do not fit in the window");
	args_phys = align_up(dt_phys + dt_size, 4096);
	/*
	 * The bootstrap translation table has to be zeroed, and it has to be
	 * aligned to its size: the base address in TTBR0 is bits 31:14, so a
	 * table that is only aligned to a page would be read from the
	 * address below it, and the kernel would walk the device tree as if
	 * it were a table.
	 */
	top_of_kernel = align_up(args_phys + sizeof(struct xnu_boot_args), 0x4000U);

	mem_zero((void *)(uintptr_t)top_of_kernel, 0x4000);

	args = (struct xnu_boot_args *)(uintptr_t)args_phys;
	mem_zero(args, sizeof(*args));

	args->Revision = XNU_BOOT_ARGS_REVISION;
	args->Version = XNU_BOOT_ARGS_VERSION;
	args->virtBase = DEMPSEY_VIRT_BASE;
	args->physBase = DEMPSEY_PHYS_BASE;
	args->memSize = DEMPSEY_MEM_SIZE;
	args->topOfKernelData = top_of_kernel;

	args->Video = video;

	args->machineType = 0;
	/*
	 * The device tree pointer is a kernel virtual address: the RAM window
	 * starting at DEMPSEY_PHYS_BASE is mapped at DEMPSEY_VIRT_BASE, so the
	 * address is DEMPSEY_VIRT_BASE + (dt_phys - DEMPSEY_PHYS_BASE), not
	 * dt_phys + DEMPSEY_VIRT_BASE. The latter points one window offset too
	 * high, the kernel reads an unrelated page as the device tree, finds
	 * no "compatible" on the root node, and IOPanicPlatform takes it down
	 * with "Unable to find driver for this platform".
	 */
	args->deviceTreeP =
	    (void *)(uintptr_t)DEMPSEY_PHYS_TO_VIRT(dt_phys);
	args->deviceTreeLength = dt_size;

	for (i = 0; i < XNU_BOOT_LINE_LENGTH && cmdline && cmdline[i]; i++)
		args->CommandLine[i] = cmdline[i];
	args->CommandLine[XNU_BOOT_LINE_LENGTH - 1] = '\0';

	/* The boot arguments are in place: the kernel is next. */
	mark_step(0xFFFFFF00U);

	step_band(6, 0xFF606060U);	/* dark gray: dt & boot_args built */

	/*
	 * The handlers of the faults stay pointed at our own code: if the
	 * kernel takes an exception before it installs its own vectors, the
	 * panel says what kind of exception it was.
	 */
	install_fault_handlers();
	__asm__ volatile("dsb sy" ::: "memory");

	step_band(7, 0xFFC0C0C0U);	/* light gray: entering kernel */

	/*
	 * Clear the panel, so that the mark is the only colour on it: a black
	 * screen means the payload has jumped and nothing painted anything.
	 */
	paint_panel(0xFF000000U, DEMPSEY_FB_PHYS, DEMPSEY_FB_WIDTH,
		    DEMPSEY_FB_HEIGHT);

	enter_kernel(image.entry_phys, args_phys, dt_phys);

	hang("the kernel returned");
}
