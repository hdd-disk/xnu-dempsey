/*
 * xnu-payload startup.
 *
 * The payload is entered from the shim with
 *	r0 = physical address of the device tree
 *	r1 = physical address of the initrd container
 *	r2 = physical end of the container
 *	r3 = command line from the device tree
 */

	.section	.text.start, "ax"
	.arm
	.globl	_start
_start:
	/*
	 * The state of the processor is left the way the loader left it. The
	 * loader hands over with the caches off, and a cache operation needs
	 * the memory management unit to be on, so nothing is touched here.
	 *
	 * The handover to the kernel switches to a flat table of this stage
	 * first (see payload.c) and turns the MMU off there, because the
	 * kernel builds its own tables.
	 */
	mov	r4, r0			/* device tree */
	mov	r5, r1			/* container */
	mov	r6, r2			/* container end */
	mov	r7, r3			/* command line */

	/* Interrupts and aborts off. */
	mrs	r0, cpsr
	orr	r0, r0, #0xc0
	bic	r0, r0, #0x06000000
	msr	cpsr_c, r0

	/* Stack: top of the payload image. */
	ldr	r0, =__stack_top
	mov	sp, r0

	/* Zero the .bss. */
	ldr	r0, =__bss_start
	ldr	r1, =__bss_end
	mov	r2, #0
bss_clear_loop:
	cmp	r0, r1
	bhs	bss_clear_done
	str	r2, [r0], #4
	b	bss_clear_loop
bss_clear_done:
	mov	r0, r4
	mov	r1, r5
	mov	r2, r6
	mov	r3, r7
	bl	xnu_payload_main

spin_here:
	b	spin_here
