/*
 * xnu-payload lives in the kernel part of the boot image.
 *
 * lk2nd loads the kernel part at 0x00008000, it ignores the addresses of
 * the boot image header, and its fastboot path does not load the initrd,
 * so the payload has to be inside the kernel part. It sits behind the
 * memory window of the kernel, because the kernel image is copied over
 * that window: the window ends at 0x00697000 and the payload starts at
 * 0x00698000.
 *
 * The payload is position dependent on purpose: it checks the address it
 * was linked for at run time and reports a mismatch instead of jumping
 * into the weeds.
 */

OUTPUT_ARCH(arm)
ENTRY(_start)

SECTIONS
{
	. = 0x00698000;

	.text : {
		__image_start = .;
		*(.text.start)
		*(.text*)
	}
	.rodata : {
		*(.rodata*)
	}
	.data : {
		*(.data*)
	}
	.bss : {
		__bss_start = .;
		*(.bss*)
		*(COMMON)
		. = ALIGN(4);
		__bss_end = .;
	}

	. = ALIGN(8);
	__stack_bottom = .;
	. = . + 0x4000;
	__stack_top = .;

	/DISCARD/ : {
		*(.comment)
		*(.ARM.attributes)
	}

	/*
	 * The address the entry point has at run time tells whether the
	 * table of the loader maps the code of the payload onto itself:
	 * the address it is linked for is the address it has to run at.
	 */
	PROVIDE(__main_link = xnu_payload_main);
}
