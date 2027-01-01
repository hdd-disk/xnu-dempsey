/*
 * XNU boot arguments as the kernel sees them.
 *
 * This mirrors xnu/pexpert/pexpert/arm/boot.h of the kernel tree. The
 * loader and the kernel must agree byte for byte, so the layout here is
 * written out explicitly instead of being shared through a header that
 * the kernel does not export to user space.
 */
#ifndef _XNU_LOADER_BOOTARGS_H_
#define _XNU_LOADER_BOOTARGS_H_

#define XNU_BOOT_LINE_LENGTH 256

/* Boot_Video, see xnu/pexpert/pexpert/arm/boot.h */
struct xnu_boot_video {
	unsigned long	v_baseAddr;
	unsigned long	v_display;
	unsigned long	v_rowBytes;
	unsigned long	v_width;
	unsigned long	v_height;
	unsigned long	v_depth;
};

/* boot_args, see xnu/pexpert/pexpert/arm/boot.h */
struct xnu_boot_args {
	unsigned short		Revision;
	unsigned short		Version;
	unsigned int		virtBase;
	unsigned int		physBase;
	unsigned int		memSize;
	unsigned int		topOfKernelData;
	struct xnu_boot_video	Video;
	unsigned int		machineType;
	void			*deviceTreeP;
	unsigned int		deviceTreeLength;
	char			CommandLine[XNU_BOOT_LINE_LENGTH];
};

#define XNU_BOOT_ARGS_REVISION	1
#define XNU_BOOT_ARGS_VERSION	2

#define XNU_GRAPHICS_MODE	1
#define XNU_FB_TEXT_MODE	2

/*
 * Microsoft Lumia 640 (RM-1075, "dempsey").
 *
 * The values come from the mainline Linux device tree of this board
 * (framebuffer@3200000, a8r8g8b8, 720x1280, stride 2880) and from the
 * layout lk2nd uses on this SoC: LK2ND_BOOT_MEM_SIZE is 0x03200000, so
 * lk2nd reserves the first 50 MiB of DDR for the next stage and the
 * panel buffer starts right behind it.
 */
#define DEMPSEY_FB_PHYS		0x03200000U
#define DEMPSEY_FB_WIDTH	720U
#define DEMPSEY_FB_HEIGHT	1280U
#define DEMPSEY_FB_ROWBYTES	2880U
#define DEMPSEY_FB_DEPTH	32U

/*
 * The layout of the boot image.
 *
 * lk2nd loads the "kernel" of the boot image at 0x00008000 and the device
 * tree at 0x01E00000, and it ignores the addresses of the boot image
 * header. Its fastboot path does not load the initrd at all, so everything
 * has to be inside the kernel part of the image.
 *
 * The kernel part holds, in this order:
 *
 *	0x00008000	the shim, the first code that runs
 *	0x00698000	the payload, which loads the kernel image
 *	0x006A0000	the Mach-O image of the kernel
 *	the end		the device tree
 *
 * The payload has to sit behind the memory window of the kernel, because
 * the kernel image is copied over the window: the window ends at
 * 0x00697000 and the payload starts at 0x00698000, behind it.
 */
#define DEMPSEY_BOOT_SHIM_PHYS	0x00008000U
#define DEMPSEY_PAYLOAD_PHYS	0x00698000U
#define DEMPSEY_KERNEL_PHYS	0x006A0000U
/*
 * The bound the Mach-O reader is given: it has to cover the whole image,
 * which is 9.65 MiB for the debug kernel of this board. The image starts
 * at 0x006A0000, so sixteen megabytes still end at 0x016A0000, below the
 * scratch at 0x02000000.
 */
#define DEMPSEY_KERNEL_MAX	0x01000000U

/*
 * Where the payload puts the device tree, the boot arguments and the
 * bootstrap page table. They go right behind the image of the kernel,
 * aligned so that the structures start on a large boundary: the kernel
 * reserves the memory between the end of its image and its first
 * available page, so the device tree stays valid until IOKit is started
 * and all the memory above it remains available to the VM.
 */
#define DEMPSEY_LOADER_ALIGN	0x10000U

/*
 * The RAM of this board starts at 0x00800000: the memory below that is
 * the region of the boot loader and the secure world. The loader maps
 * only the banks of the RAM partition table, so nothing may be placed
 * lower than that.
 *
 * The window ends exactly where the framebuffer starts, so the VM can
 * never allocate over the panel buffer.
 */
#define DEMPSEY_PHYS_BASE	0x00800000U
#define DEMPSEY_MEM_SIZE	0x02A00000U
#define DEMPSEY_VIRT_BASE	0x80000000U

/*
 * The kernel maps the memory window at the virtual base, so a physical
 * address P inside the window is at virtual address
 *
 *	V = DEMPSEY_VIRT_BASE + (P - DEMPSEY_PHYS_BASE)
 *
 * This is the same conversion the payload uses for the segments of the
 * kernel. Pointers handed to the kernel in the boot arguments (the device
 * tree) have to use it; adding the virtual base to a physical address
 * instead leaves a pointer that is DEMPSEY_PHYS_BASE too high.
 */
#define DEMPSEY_PHYS_TO_VIRT(p) \
	((uint32_t)(p) - DEMPSEY_PHYS_BASE + DEMPSEY_VIRT_BASE)

#define DEMPSEY_CMDLINE		"serial=3 -v cpus=1"

#endif /* _XNU_LOADER_BOOTARGS_H_ */
