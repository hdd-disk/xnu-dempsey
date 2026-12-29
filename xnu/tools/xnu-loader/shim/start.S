/*
 * xnu-shim startup.
 *
 * lk2nd loads the shim at physical 0x8000 (base + 0x8000, base being the
 * start of DDR) and jumps to the first word of the image. The image is
 * linked at that address.
 *
 * The shim is written in assembly on purpose. It is the first code that
 * runs after the loader, and the loader leaves the processor in a state
 * that this code has to survive: nothing is known about the page table of
 * the loader, about the caches or about the peripherals it maps. So the
 * shim touches no peripheral, needs no stack and no data of its own, and
 * it only writes into the panel buffer, which is plain memory.
 *
 * It does three things:
 *
 *   1. it paints the panel, so that the colour on the screen says how far
 *      the boot got: magenta here, red in the payload, green and blue in
 *      the kernel;
 *   2. it jumps into the payload, which lives in the initrd container;
 *   3. if anything goes wrong it stops, and the panel keeps its colour.
 *
 * lk2nd enters the next stage as entry(0, machtype, tags_phys), so r2 holds
 * the physical address of the flattened device tree that lk2nd loaded. The
 * device tree is handed to the payload.
 *
 * The initrd container is at 0x02200000: lk2nd loads the initrd at
 * ROUNDDOWN(LK2ND_BOOT_MEM_SIZE - size, 4096) and LK2ND_BOOT_MEM_SIZE is
 * 0x03200000 on this SoC, so a container of sixteen megabytes always
 * starts there. The payload inside it is at 0x02201000.
 */

	.section	.text.start, "ax"
	.arm
	.globl	_start
_start:
	/*
	 * The header of an ARM Linux zImage. lk2nd looks for the magic
	 * number before it accepts an image as a kernel, so the shim carries
	 * the header even though it is not a compressed kernel. The branch
	 * over it is the first thing the processor does.
	 *
	 * The offset of the device tree is at 0x2C of the image; the field
	 * is written there by the build.
	 */
	.rept	8
	mov	r0, r0
	.endr
	b	reset
	.word	0x016f2818		/* magic number of a Linux zImage */
	.word	0			/* start offset */
	.word	0			/* end offset */
	.space	20			/* the rest of the header */

reset:
	/* Interrupts and aborts off. */
	cpsid	if

	/* Keep the address of the device tree of the loader. */
	mov	r6, r2

	/*
	 * Paint the panel magenta. The display controller of the loader
	 * keeps scanning out this buffer, so the colour shows on the screen
	 * as soon as the first line is written.
	 */
	ldr	r0, =0x03200000
	ldr	r1, =(720 * 1280)
	ldr	r2, =0xFFFF00FF		/* magenta, 32 bits per pixel */
paint_loop:
	str	r2, [r0], #4
	subs	r1, r1, #1
	bne	paint_loop
	dsb	sy
	isb	sy

	/*
	 * There is no initrd any more: lk2nd does not load one in its
	 * fastboot path, so the payload is part of the kernel part of the
	 * boot image.
	 */

	/* Paint the panel green and hand over to the payload. */
	ldr	r0, =0x03200000
	ldr	r1, =(720 * 1280)
	ldr	r2, =0xFF00FF00		/* green */
green_loop:
	str	r2, [r0], #4
	subs	r1, r1, #1
	bne	green_loop
	dsb	sy
	isb	sy

	/*
	 * Hand over to the payload, which is in the kernel part of the boot
	 * image at a fixed address:
	 *	r0 = physical address of the device tree
	 *	r1 = the address of the payload
	 *	r2 = the end of the kernel part of the image
	 *	r3 = the command line (the payload reads it from the tree)
	 */
	mov	r0, r6
	ldr	r1, =0x00698000
	ldr	r2, =0x00E50000
	mov	r3, #0
	ldr	r4, =0x00698000
	bx	r4

	/* The payload returned: stop here and keep the colour. */
hang:
	wfi
	b	hang
