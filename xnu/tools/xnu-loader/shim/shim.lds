/*
 * xnu-shim is loaded by lk2nd at base + 0x8000, base being the start of
 * DDR (0x00000000 on this SoC), so the image is linked at that address.
 *
 * The shim is assembly and needs neither data nor a stack, so the image
 * holds nothing but the code. The device tree is appended behind it, and
 * the build reads __image_end from this file to find the place.
 */

OUTPUT_ARCH(arm)
ENTRY(_start)

SECTIONS
{
	. = 0x00008000;

	.text : {
		*(.text.start)
		*(.text*)
	}
	.rodata : {
		*(.rodata*)
	}
	.data : {
		*(.data*)
	}

	. = ALIGN(4096);
	__image_end = .;

	/DISCARD/ : {
		*(.comment)
		*(.ARM.attributes)
	}
}
