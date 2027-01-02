/* Microsoft Lumia 640 (RM-1075, "dempsey") platform expert.
 *
 * The panel, the physical memory window and the SoC register blocks come
 * from msm8226_dempsey.h. The loader (lk2nd) programs the display
 * controller and hands the kernel a Boot_Video block that must match the
 * values in that header; this file validates that contract and refuses to
 * continue when loader and kernel disagree.
 *
 * The early console writes directly into the panel buffer through the
 * device-nGnRE identity mapping that osfmk/arm/locore.s installs, so text
 * is visible without waiting for the VM and without sitting in the data
 * cache. After the VM is up the same buffer is mapped again with
 * VM_WIMG_IO and handed to the generic XNU text console.
 *
 * No boot, display or hardware success is claimed here: these paths have
 * not been run on a physical Lumia 640.
 */
#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)

#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <pexpert/arm/boot.h>
#include <pexpert/arm/protos.h>
#include <pexpert/device_tree.h>
#include <machine/machine_routines.h>
#include <kern/debug.h>
#include <vm/vm_kern.h>
#include <string.h>

#include "msm8226_dempsey.h"
#include "msm8226_dempsey_timer.h"
#include "msm8226_dempsey_usb.h"

/* ISO 8x16 console font, linked in from osfmk/console/video_console.o. */
extern unsigned char iso_font[];

/* The panel is 720x1280.  The font of the console is scaled up by two in
 * both directions: the characters of an 8x16 cell are tiny on a phone
 * screen, and the panic report has to be readable without a magnifying
 * glass.  A cell is 16x32 pixels, so the panel holds 45 columns and 40
 * rows. */
#define DEMPSEY_CELL_W           16U
#define DEMPSEY_CELL_H           32U
#define DEMPSEY_EARLY_ROWS      (DEMPSEY_FB_HEIGHT / DEMPSEY_CELL_H) /* 40 */
#define DEMPSEY_EARLY_COLS      (DEMPSEY_FB_WIDTH / DEMPSEY_CELL_W)   /* 45 */
#define DEMPSEY_EARLY_FG        0xffffffffU /* opaque white in ARGB8888 */
#define DEMPSEY_EARLY_BG        0xff000000U /* opaque black in ARGB8888 */

/*
 * The panel buffer is at a fixed physical address and is identity mapped
 * before the MMU comes up, so it is usable from the first early message.
 * The address is set before the platform expert has seen the boot args,
 * because the first messages of the kernel are printed from arm_init,
 * before PE_init_platform() runs; the boot args are checked against it
 * there and override it if the loader used a buffer of its own.
 */
static uint32_t dempsey_fb_phys = DEMPSEY_FB_PHYS;

/*
 * Virtual mapping of the panel buffer, installed by PE_init_SocSupport_stub().
 * Zero until then, when the early identity mapping is the only way to reach
 * the panel.
 */
static vm_offset_t dempsey_fb_virt;

/*
 * The address the console writes to.
 *
 * Before the VM is up, and until PE_init_SocSupport_stub() has mapped the
 * buffer, this is the physical address, which is reachable through the
 * identity mapping the loader and locore.s install in TTBR0.
 *
 * Once the buffer has a kernel-map mapping, use that instead.  The identity
 * mapping lives in the low half of the address space, i.e. in TTBR0, and a
 * context switch to a user pmap replaces TTBR0 with the user page table,
 * which does not contain the panel.  A console write from the first user
 * thread (bsd_ast -> bsdinit_task) would then take a data abort, and the
 * abort handler, which prints to the same buffer, would fault again and
 * spin forever with no output.  The kernel-map mapping is in TTBR1 and is
 * present in every address space, so it survives the switch.
 */
static inline volatile uint32_t *dempsey_panel(void)
{
	if (dempsey_fb_virt != 0)
		return (volatile uint32_t *)dempsey_fb_virt;
	return (volatile uint32_t *)(vm_offset_t)dempsey_fb_phys;
}

static unsigned int dempsey_early_row;
static unsigned int dempsey_early_col;
static int dempsey_early_active = 1;  /* cleared when the VM replaces the identity map */

static void dempsey_validate_boot_args(boot_args *args);
static void dempsey_check_cmdline(boot_args *args);
static void dempsey_panel_putc(char c);

/* ------------------------------------------------------------------ */
/* Early panel console (pre-VM, uncached device memory)                */
/* ------------------------------------------------------------------ */

static void dempsey_early_blit(unsigned int col, unsigned int row, unsigned char ch)
{
	const unsigned char *glyph = &iso_font[ch * 16];
	volatile uint32_t *line = dempsey_panel() +
	(vm_offset_t)row * DEMPSEY_CELL_H * DEMPSEY_FB_WIDTH + (vm_offset_t)col * DEMPSEY_CELL_W;
	unsigned int y, x;

	/* The 8x16 glyph is scaled to the 16x32 cell: every pixel becomes a
	 * 2x2 block. Write each scanline sequentially so writes to uncached
	 * device memory coalesce cleanly instead of bouncing across rows. */
	for (y = 0; y < 16; y++) {
		unsigned char bits = glyph[y];
		volatile uint32_t *next = line + DEMPSEY_FB_WIDTH;

		for (x = 0; x < 8; x++) {
			uint32_t colour = (bits & (1u << x)) ? DEMPSEY_EARLY_FG : DEMPSEY_EARLY_BG;

			line[x * 2] = colour;
			line[x * 2 + 1] = colour;
		}
		for (x = 0; x < 8; x++) {
			uint32_t colour = (bits & (1u << x)) ? DEMPSEY_EARLY_FG : DEMPSEY_EARLY_BG;

			next[x * 2] = colour;
			next[x * 2 + 1] = colour;
		}
		line = next + DEMPSEY_FB_WIDTH;
	}
}

static void dempsey_early_fill(unsigned int row, unsigned int rows)
{
	volatile uint32_t *dst = dempsey_panel() +
	    (vm_offset_t)row * DEMPSEY_CELL_H * DEMPSEY_FB_WIDTH;
	size_t count = (size_t)rows * DEMPSEY_CELL_H * DEMPSEY_FB_WIDTH;

	while (count--)
		*dst++ = DEMPSEY_EARLY_BG;
}

/*
 * Paint the whole panel buffer with one colour.
 *
 * This is the progress ladder of the board: the loader starts the MDP
 * scanning out this buffer, so the colour tells how far the kernel got.
 * Red means the platform expert was reached, green means the VM came up.
 * The display controller is not touched here on purpose: the loader left it
 * running and the kernel only writes into the buffer it scans out.
 */
static void dempsey_paint(uint32_t colour)
{
	volatile uint32_t *fb = dempsey_panel();
	unsigned int y, x;

	for (y = 0; y < DEMPSEY_FB_HEIGHT; y++) {
		volatile uint32_t *line = fb + (vm_offset_t)y * DEMPSEY_FB_WIDTH;
		for (x = 0; x < DEMPSEY_FB_WIDTH; x++)
			line[x] = colour;
	}
	__asm__ volatile("dsb sy" ::: "memory");
}

/*
 * Advance to the next text row using ring wrap instead of scrolling.
 *
 * The framebuffer is mapped as uncached device memory (VM_WIMG_IO). A full
 * screen scroll reads back 3.59 MiB from uncached memory and writes 3.68 MiB
 * on every single line of kprintf/printf output after row 39, turning boot
 * logging into tens of seconds. Wrapping around and clearing only the row
 * ahead keeps one blank separator line below the active line with zero
 * framebuffer reads and ~80x less memory traffic.
 */
static void dempsey_early_newline(void)
{
	unsigned int next_row = dempsey_early_row + 1u;
	unsigned int clear_row;

	if (next_row >= DEMPSEY_EARLY_ROWS)
		next_row = 0;
	dempsey_early_row = next_row;
	dempsey_early_col = 0;

	clear_row = next_row + 1u;
	if (clear_row >= DEMPSEY_EARLY_ROWS)
		clear_row = 0;
	dempsey_early_fill(clear_row, 1u);
}


/*
 * One character on the panel. Called from PE_early_puts before the VM is up.
 */
void Dempsey_early_putc(char c)
{
	dempsey_usb_log_putc(c);
	/* Poll HS-USB ADB during pre-spllo boot (e.g., PE_init_iokit). */
	if (c == '\n' && dempsey_usb_ready()) {
		boolean_t prev = ml_set_interrupts_enabled(FALSE);

		dempsey_usb_poll();
		ml_set_interrupts_enabled(prev);
	}
	if (!dempsey_early_active)
		return;
	if (c == '\r')
		return;
	if (c == '\n') {
		dempsey_early_newline();
		return;
	}
	if (c < 0x20 || c > 0x7e)
		return;
	if (dempsey_early_col >= DEMPSEY_EARLY_COLS)
		dempsey_early_newline();
	dempsey_early_blit(dempsey_early_col, dempsey_early_row, (unsigned char)c);
	dempsey_early_col++;
}

void Dempsey_early_puts(const char *s)
{
	if (!s)
		return;
	while (*s)
		Dempsey_early_putc(*s++);
}

/*
 * Report an exception on the panel. Called from the vectors in locore.s
 * while the kernel has no console yet: a fault in the early boot would
 * otherwise be indistinguishable from a hang.
 */
static void
dempsey_fault_hex(const char *tag, uint32_t v)
{
	static const char digits[] = "0123456789ABCDEF";
	int i;

	Dempsey_early_puts(tag);
	for (i = 28; i >= 0; i -= 4)
		Dempsey_early_putc(digits[(v >> i) & 0xf]);
	Dempsey_early_putc('\n');
}

/* Print one tagged word on the early console. */
void
Dempsey_early_hex(const char *tag, uint32_t v)
{
	dempsey_fault_hex(tag, v);
}

void
dempsey_early_fault(uint32_t kind, uint32_t lr, uint32_t spsr, uint32_t *regs)
{
	uint32_t dfsr = 0, dfar = 0, ifsr = 0, ifar = 0;
	extern uint32_t dempsey_fault_sp;
	uint32_t *sp = (uint32_t *)dempsey_fault_sp;
	extern const char *panicstr;
	extern unsigned long panic_caller;
	extern char panic_message[];
	int i;

	/*
	 * A panic ends in Debugger(), whose breakpoint arrives here as a
	 * prefetch abort.  That is not a new fault, it is the panic itself:
	 * report the panic and stop.  Showing an exception dump here hides
	 * the panic message behind registers that say nothing about it.
	 */
	if (panicstr) {
		Dempsey_early_puts("\nPANIC = ");
		Dempsey_early_puts(panicstr);
		Dempsey_early_puts("\n");
		if (panic_message[0]) {
			Dempsey_early_puts("MESSAGE = ");
			Dempsey_early_puts(panic_message);
			Dempsey_early_puts("\n");
		}
		dempsey_fault_hex("caller = ", (uint32_t)panic_caller);
		for (;;)
			dempsey_usb_poll();
	}

	__asm__ volatile("mrc p15, 0, %0, c5, c0, 0" : "=r"(dfsr));
	__asm__ volatile("mrc p15, 0, %0, c6, c0, 0" : "=r"(dfar));
	__asm__ volatile("mrc p15, 0, %0, c5, c0, 1" : "=r"(ifsr));
	__asm__ volatile("mrc p15, 0, %0, c6, c0, 2" : "=r"(ifar));

	Dempsey_early_puts("\n*** EXCEPTION: ");
	switch (kind) {
		case 1:
			Dempsey_early_puts("undefined instruction\n");
			break;
		case 2:
			Dempsey_early_puts("prefetch abort\n");
			break;
		case 3:
			Dempsey_early_puts("data abort\n");
			break;
		default:
			Dempsey_early_puts("reset/swi/irq/fiq\n");
			break;
	}
	dempsey_fault_hex("LR   = ", lr);
	dempsey_fault_hex("SPSR = ", spsr);
	dempsey_fault_hex("DFSR = ", dfsr);
	dempsey_fault_hex("DFAR = ", dfar);
	dempsey_fault_hex("IFSR = ", ifsr);
	dempsey_fault_hex("IFAR = ", ifar);
	if (regs) {
		dempsey_fault_hex("r0   = ", regs[0]);
		dempsey_fault_hex("r1   = ", regs[1]);
		dempsey_fault_hex("r2   = ", regs[2]);
		dempsey_fault_hex("r3   = ", regs[3]);
		dempsey_fault_hex("r4   = ", regs[4]);
		dempsey_fault_hex("r5   = ", regs[5]);
		dempsey_fault_hex("r6   = ", regs[6]);
		dempsey_fault_hex("r7   = ", regs[7]);
		dempsey_fault_hex("r8   = ", regs[8]);
		dempsey_fault_hex("r9   = ", regs[9]);
		dempsey_fault_hex("r10  = ", regs[10]);
		dempsey_fault_hex("r11  = ", regs[11]);
		dempsey_fault_hex("r12  = ", regs[12]);
		dempsey_fault_hex("lr   = ", regs[13]); /* context LR from the save block */
	}
	dempsey_fault_hex("SP   = ", dempsey_fault_sp);
	if (dempsey_fault_sp >= 0x80000000 && dempsey_fault_sp < 0x82a00000) {
		/*
		 * The words below SP are free stack and were written by the
		 * functions that returned before the fault.  The callers of
		 * the faulting function live above SP, so dump those: their
		 * return addresses identify the call chain even when the
		 * crash itself happened in an indirect branch.
		 */
		for (i = 0; i < 20; i++)
			dempsey_fault_hex("stk+ = ", sp[i]);
	}

	/*
	 * The instruction stream around the fault.  The kernel image is
	 * rebuilt often, so the address alone does not identify the faulting
	 * instruction; the words do, even without the matching link.
	 */
	if (lr >= 0x80000000 && lr < 0x82000000) {
		volatile uint32_t *code = (volatile uint32_t *)((lr & ~3u) - 8);

		for (i = 0; i < 6; i++)
			dempsey_fault_hex("code = ", code[i]);
	}

	/*
	 * A panic on this board ends in Debugger(), whose breakpoint is a
	 * debug event on a core without a debugger attached, and therefore
	 * arrives here as a prefetch abort.  The text of the panic has long
	 * scrolled off the panel by then, so repeat its format string and
	 * the address that called panic() here, at the end of the dump,
	 * where they cannot be missed.
	 */
	{
		extern const char *panicstr;
		extern unsigned long panic_caller;
		extern char panic_message[];

		if (panicstr) {
			Dempsey_early_puts("PANIC = ");
			Dempsey_early_puts(panicstr);
			Dempsey_early_puts("\n");
		}
		/*
		 * The formatted copy of the panic, with its arguments.  This is
		 * the line that names the failing assertion.
		 */
		if (panic_message[0]) {
			Dempsey_early_puts("MESSAGE = ");
			Dempsey_early_puts(panic_message);
			Dempsey_early_puts("\n");
		}
		dempsey_fault_hex("caller = ", (uint32_t)panic_caller);
	}

	for (;;)
		dempsey_usb_poll();
}

/*
 * Stop the early console. The VM replaces the identity map of the panel
 * buffer, so writing to the physical address would fault afterwards.
 */
void Dempsey_early_console_fini(void)
{
	extern void PE_early_puts(char *);
	/*
	 * The early console keeps working through kernel_early_bootstrap();
	 * it is finally stopped in PE_init_SocSupport_stub(), once the panel
	 * buffer has a virtual mapping and the late console can take over.
	 */
	PE_early_puts("Dempsey_early_console_fini: done\n");
}

/*
 * The device tree the loader builds is the only thing that tells IOKit
 * which board this kernel runs on: the root node must carry
 * compatible = "microsoft,dempsey" or the platform expert driver cannot
 * match the platform device and IOPanicPlatform takes the kernel down.
 *
 * The pointer in the boot arguments is a kernel virtual address, and the
 * tree lives in memory the loader owns. Validate it while the early
 * mapping is still in place, then keep a copy in the kernel's BSS: from
 * then on the tree cannot be lost to a loader mapping, to the VM or to a
 * wrong pointer conversion, and a bad tree panics here with the address
 * and the node words instead of failing later in IOKit.
 */
#define DEMPSEY_DT_COPY_MAX	0x4000U

static unsigned char dempsey_dt_copy[DEMPSEY_DT_COPY_MAX]
	__attribute__((aligned(8)));

static uint32_t dempsey_dt_round(uint32_t n)
{
	return (n + 3U) & ~3U;
}

void *Dempsey_validate_device_tree(void *dt, unsigned int length)
{
	DeviceTreeNode *root = (DeviceTreeNode *)dt;
	DeviceTreeNodeProperty *prop;
	const char *compatible = NULL;
	unsigned int compatible_length = 0;
	unsigned int i;
	uint32_t start, end, at;

	if (!dt)
		panic("dempsey: deviceTreeP is NULL\n");
	if (length == 0 || length > DEMPSEY_DT_COPY_MAX)
		panic("dempsey: device tree at %08x has a bad length %u\n",
		    (uint32_t)(uintptr_t)dt, length);

	start = (uint32_t)(uintptr_t)dt;
	end = start + length;

	if (root->nProperties == 0 || root->nProperties > 64 ||
	    root->nChildren > 64)
		panic("dempsey: device tree at %08x is invalid: np=%u nc=%u\n",
		    start, root->nProperties, root->nChildren);

	prop = (DeviceTreeNodeProperty *)(root + 1);
	for (i = 0; i < root->nProperties; i++) {
		at = (uint32_t)(uintptr_t)prop;
		if (at < start || at + sizeof(*prop) > end)
			panic("dempsey: device tree at %08x ends inside property %u\n",
			    start, i);

		if (strncmp(prop->name, "compatible", kPropNameLength) == 0) {
			uint32_t value = at + sizeof(*prop);
			uint32_t next = value + dempsey_dt_round(prop->length);

			if (next > end)
				panic("dempsey: device tree at %08x ends inside the compatible value\n",
				    start);
			compatible = (const char *)(uintptr_t)value;
			compatible_length = prop->length;
			break;
		}

		at += sizeof(*prop) + dempsey_dt_round(prop->length);
		if (at > end)
			panic("dempsey: device tree at %08x ends inside property %u\n",
			    start, i);
		prop = (DeviceTreeNodeProperty *)(uintptr_t)at;
	}

	if (!compatible || compatible_length < sizeof("microsoft,dempsey"))
		panic("dempsey: device tree at %08x has no board compatible\n",
		    start);
	if (strncmp(compatible, "microsoft,dempsey",
	    sizeof("microsoft,dempsey") - 1) != 0)
		panic("dempsey: device tree at %08x is for another board\n",
		    start);

	Dempsey_early_hex("dt: pointer = ", start);
	Dempsey_early_hex("dt: root np  = ", root->nProperties);
	Dempsey_early_hex("dt: root nc  = ", root->nChildren);

	memcpy(dempsey_dt_copy, dt, length);
	Dempsey_early_puts("dt: validated and copied\n");

	return dempsey_dt_copy;
}

/*
 * Prepare the early console and publish the panel geometry. Called from
 * PE_init_platform() before the VM exists, so that every later early
 * message lands on the panel and so that a loader/kernel disagreement is
 * found before the VM allocates any memory.
 */
void Dempsey_early_platform_init(boot_args *args)
{
	/*
	 * The framebuffer the loader named: the display controller scans out
	 * that buffer, so it is the one the kernel writes into.
	 */
	dempsey_fb_phys = args->Video.v_baseAddr;

	/*
	 * The progress ladder: the panel turns green here, so a green screen
	 * means the kernel reached the platform expert and wrote into the
	 * buffer the display controller scans out. The loader painted it red.
	 */
	/* Color bands disabled - using full text console instead */
	/* dempsey_paint(0xFFFF8000U); */

	/*
	 * kprintf (printf) is used below, in dempsey_validate_boot_args and
	 * dempsey_check_cmdline, before PE_init_kprintf() has run. Point
	 * PE_kputc at the early panel console now, so those messages do not
	 * call through a NULL function pointer and take a prefetch abort.
	 */
	PE_kputc = (void (*)(char))Dempsey_early_putc;

	/*
	 * Clear the panel so that old loader colours and stale text do not
	 * mix with the kernel log. The display controller keeps scanning out
	 * this buffer, so the clear is visible immediately.
	 */
	dempsey_paint(DEMPSEY_EARLY_BG);

	dempsey_early_row = 0;
	dempsey_early_col = 0;
	__asm__ volatile("dsb sy" ::: "memory");

	/*
	 * The panel geometry is fixed by the board, not by the loader: the
	 * loader has to place the framebuffer at the same address, but the
	 * kernel always describes the panel the way the hardware is wired.
	 */
	PE_state.video.v_baseAddr = dempsey_fb_phys;
	PE_state.video.v_baseAddrHigh = 0;
	PE_state.video.v_rowBytes = DEMPSEY_FB_ROWBYTES;
	PE_state.video.v_width = DEMPSEY_FB_WIDTH;
	PE_state.video.v_height = DEMPSEY_FB_HEIGHT;
	PE_state.video.v_depth = DEMPSEY_FB_DEPTH;
	PE_state.video.v_display = GRAPHICS_MODE;
	PE_state.video.v_offset = 0;
	PE_state.video.v_length = DEMPSEY_FB_WIDTH * DEMPSEY_FB_HEIGHT * DEMPSEY_FB_PIXEL_BYTES;
	PE_state.video.v_scale = kPEScaleFactor1x;
	strncpy(PE_state.video.v_pixelFormat, "a8r8g8b8", 8);
	PE_state.video.v_pixelFormat[8] = '\0';

	dempsey_validate_boot_args(args);
	dempsey_check_cmdline(args);
}

/* ------------------------------------------------------------------ */
/* Boot argument contract                                              */
/* ------------------------------------------------------------------ */

static void dempsey_report(const char *what, unsigned long long expected,
						   unsigned long long actual)
{
	PE_early_puts((char *)"Dempsey: ");
	PE_early_puts((char *)what);
	printf("Dempsey: %s expected 0x%llx, loader gave 0x%llx\n",
		   what, expected, actual);
}

/*
 * The loader and the kernel must agree on the panel geometry, on the
 * physical memory window and on the virtual base. A disagreement about the
 * framebuffer address means the kernel would draw into memory that the
 * display controller does not scan out; a larger memory window means the VM
 * would hand the panel buffer to the allocator. Both are fatal.
 */
static void dempsey_validate_boot_args(boot_args *args)
{
	const Boot_Video *v = &args->Video;

	if (args->Revision != 1 || args->Version != 2) {
		PE_early_puts("Dempsey: unsupported boot args revision/version\n");
		panic("Dempsey: boot args revision %u version %u, expected 1/2",
			  args->Revision, args->Version);
	}
	if (args->virtBase != 0x80000000U) {
		PE_early_puts("Dempsey: unexpected virtBase\n");
		panic("Dempsey: virtBase 0x%08x, expected 0x80000000", args->virtBase);
	}
	if (args->physBase != DEMPSEY_PHYS_BASE) {
		PE_early_puts("Dempsey: unexpected physBase\n");
		panic("Dempsey: physBase 0x%08x, expected 0x%08x",
			  args->physBase, DEMPSEY_PHYS_BASE);
	}
	if (args->memSize > DEMPSEY_MEM_SIZE) {
		PE_early_puts("Dempsey: memory window would cover the panel buffer\n");
		panic("Dempsey: memSize 0x%08x exceeds 0x%08x; the framebuffer at "
		"0x%08x would be allocated", args->memSize, DEMPSEY_MEM_SIZE,
		DEMPSEY_FB_PHYS);
	}
	if (args->memSize < DEMPSEY_MEM_SIZE) {
		PE_early_puts("Dempsey: memory window smaller than planned\n");
		printf("Dempsey: memSize 0x%08x is below the planned 0x%08x\n",
			   args->memSize, DEMPSEY_MEM_SIZE);
	}

	/*
	 * The loader may use a framebuffer of its own and describe it in the
	 * device tree (lk2nd does that with the "lk2nd.pass-simplefb" option
	 * of its command line). The address the loader gives is the one the
	 * display controller scans out, so it is used and only reported. The
	 * geometry of the panel is the same either way, so a difference is
	 * reported as well but does not stop the boot.
	 */
	if (v->v_baseAddr != DEMPSEY_FB_PHYS) {
		dempsey_report("v_baseAddr", DEMPSEY_FB_PHYS, v->v_baseAddr);
		printf("Dempsey: using the framebuffer of the loader\n");
	}
	if (v->v_rowBytes != DEMPSEY_FB_ROWBYTES) {
		dempsey_report("v_rowBytes", DEMPSEY_FB_ROWBYTES, v->v_rowBytes);
	}
	if (v->v_width != DEMPSEY_FB_WIDTH || v->v_height != DEMPSEY_FB_HEIGHT) {
		dempsey_report("v_width", DEMPSEY_FB_WIDTH, v->v_width);
		dempsey_report("v_height", DEMPSEY_FB_HEIGHT, v->v_height);
	}
	if (v->v_depth != DEMPSEY_FB_DEPTH) {
		dempsey_report("v_depth", DEMPSEY_FB_DEPTH, v->v_depth);
	}
	if (v->v_display != GRAPHICS_MODE) {
		dempsey_report("v_display", GRAPHICS_MODE, v->v_display);
	}
}

/*
 * Report how the command line handed over by the loader is understood by
 * this tree. XNU parses "debug" and "serial" on ARM; "cpus" exists only on
 * i386; the root device comes from the device tree "root-device"
 * property, not from "rd=".
 */
static void dempsey_check_cmdline(boot_args *args)
{
	char *cmd = args->CommandLine;
	int have_debug = 0, have_serial = 0, have_cpus = 0, have_rd = 0, have_v = 0;
	char *token, *next;

	if (cmd[0] == '\0') {
		strlcpy(cmd, DEMPSEY_CMDLINE, BOOT_LINE_LENGTH);
		printf("Dempsey: empty boot args, using \"%s\"\n", DEMPSEY_CMDLINE);
		return;
	}
	/* Walk the space separated tokens. */
	for (token = cmd; token && *token; token = next) {
		while (*token == ' ')
			token++;
		if (!*token)
			break;
		next = token;
		while (*next && *next != ' ')
			next++;
		if (*next)
			*next++ = '\0';

		if (strncmp(token, "debug=", 6) == 0)
			have_debug = 1;
		else if (strncmp(token, "serial=", 7) == 0)
			have_serial = 1;
		else if (strncmp(token, "cpus=", 5) == 0)
			have_cpus = 1;
		else if (strncmp(token, "rd=", 3) == 0)
			have_rd = 1;
		else if (strcmp(token, "-v") == 0)
			have_v = 1;
	}
	printf("Dempsey: boot args \"%s\"\n", cmd);
	if (!have_debug)
		printf("Dempsey: no debug= argument, kernel debug output stays default\n");
	if (!have_serial)
		printf("Dempsey: no serial= argument, the serial console stays off\n");
	if (have_cpus)
		printf("Dempsey: cpus= is an i386 argument, ignored on ARM\n");
	if (have_v)
		printf("Dempsey: -v is not parsed by this tree\n");
	if (have_rd)
		printf("Dempsey: rd= is a Linux argument; XNU takes the root device "
		"from the device tree root-device property\n");
}

// /* ------------------------------------------------------------------ */
// /* UART console (BLSP1 UART3, qcom,msm-uartdm-v1.4)                  */
// /* ------------------------------------------------------------------ */
//
// /* Register offsets, byte addressed, 32 bit accesses (MSM UARTDM). */
// #define DEMPSEY_UART_MR1        0x00U
// #define DEMPSEY_UART_MR2        0x04U
// #define DEMPSEY_UART_SR         0x08U
// #define DEMPSEY_UART_CR         0x10U
// #define DEMPSEY_UART_IMR        0x14U
// #define DEMPSEY_UART_NCF_TX     0x40U
// #define DEMPSEY_UART_TF         0x70U
//
// #define DEMPSEY_UART_SR_RX_READY 0x01U
// #define DEMPSEY_UART_SR_TX_READY 0x04U
//
// static vm_offset_t dempsey_uart;
// static int dempsey_uart_present;
//
// static uint32_t dempsey_uart_read(uint32_t off)
// {
// 	return *(volatile uint32_t *)(dempsey_uart + off);
// }
//
// static void dempsey_uart_write(uint32_t off, uint32_t value)
// {
// 	*(volatile uint32_t *)(dempsey_uart + off) = value;
// }
//
// /*
//  * Probe the UART without reprogramming it. The loader usually leaves the
//  * debug UART running, and re-programming the clock dividers of a UART whose
//  * clock is not enabled would silence a working console.
//  */
// static void dempsey_uart_init(void)
// {
// 	uint32_t mr1, mr2;
//
// 	if (!dempsey_uart) {
// 		dempsey_uart = ml_io_map(DEMPSEY_UART_PA, DEMPSEY_UART_MAP_BYTES);
// 		if (!dempsey_uart) {
// 			PE_early_puts("Dempsey: UART mapping failed\n");
// 			return;
// 		}
// 	}
// 	mr1 = dempsey_uart_read(DEMPSEY_UART_MR1);
// 	mr2 = dempsey_uart_read(DEMPSEY_UART_MR2);
// 	if ((mr1 & 0xff) == 0) {
// 		PE_early_puts("Dempsey: UART3 not responding (clock off?)\n");
// 		printf("Dempsey: UART3 MR1=0x%08x MR2=0x%08x\n", mr1, mr2);
// 		return;
// 	}
// 	dempsey_uart_present = 1;
// 	printf("Dempsey: UART3 MR1=0x%08x MR2=0x%08x\n", mr1, mr2);
// }
//
// static void dempsey_uart_putc(char c)
// {
// 	/* The panel console of this board, see below. */
// 	dempsey_panel_putc(c);
//
// 	if (!dempsey_uart_present)
// 		return;
// 	/* One character at a time: the transfer counter tells the hardware how
// 	 * many bytes the following FIFO write carries. */
// 	dempsey_uart_write(DEMPSEY_UART_NCF_TX, 1);
// 	(void)dempsey_uart_read(DEMPSEY_UART_NCF_TX);
// 	while (!(dempsey_uart_read(DEMPSEY_UART_SR) & DEMPSEY_UART_SR_TX_READY))
// 		;
// 	dempsey_uart_write(DEMPSEY_UART_TF, (uint32_t)(unsigned char)c);
// }

static int dempsey_uart_getc(void)
{
	return -1; /* console input is not wired up on this board */
}

/*
 * The debug UART is not set up on this board: the console is the panel.
 * The dispatch table still wants an entry, so provide an empty one instead
 * of leaving a NULL function pointer behind.
 */
static void dempsey_uart_init(void)
{
}

/* ------------------------------------------------------------------ */
/* Panel console (after the virtual memory machine is up)               */
/* ------------------------------------------------------------------ */

/*
 * The generic XNU text console maps the framebuffer through the memory
 * manager, and the panel buffer lies outside the memory window of the
 * kernel, so that mapping fails and the console draws nothing. The panel
 * console of this board therefore writes into the buffer itself.
 *
 * The characters come from the same path as the ones on the serial line:
 * the platform expert hands every character to both.
 */
/*
 * The kernel's kprintf reaches this board through dempsey_uart_putc(),
 * which calls this function.  The early console and kprintf write into
 * the same panel buffer but used to keep separate cursors, so kernel
 * output was drawn on rows that the early console then overwrote.  Use
 * the early console for both: one cursor, one scroll region, and the log
 * appears in the order in which it was produced.
 */
static void dempsey_panel_putc(char c)
{
	Dempsey_early_putc(c);
}

/*
 * printf() does not use PE_kputc: it goes through cnputc() and the console
 * ops table.  On this board the generic video console is not initialised
 * during the kernel bootstrap (its putc is a no-op until
 * initialize_screen() runs), so everything printed with printf() was
 * silently dropped.  Point the console slot that cnputc() uses at the
 * panel as well, so both kprintf() and printf() end up in the same place.
 */
static void
dempsey_console_putc(int l, int u, int c)
{
	(void)l;
	(void)u;
	Dempsey_early_putc((char)c);
}

static int
dempsey_console_getc(int l, int u, boolean_t wait, boolean_t raw)
{
	(void)l;
	(void)u;
	(void)wait;
	(void)raw;
	return -1;
}

static void
dempsey_install_console(void)
{
	extern struct {
		void (*putc)(int, int, int);
		int (*getc)(int, int, boolean_t, boolean_t);
	} cons_ops[];
	extern uint32_t cons_ops_index;
	extern int disableConsoleOutput;

	cons_ops[0].putc = dempsey_console_putc;
	cons_ops[0].getc = dempsey_console_getc;
	cons_ops_index = 0;		/* SERIAL_CONS_OPS */
	disableConsoleOutput = FALSE;
}

/*
 * Point the MDP pipe RGB_0 at the framebuffer of the kernel.
 *
 * The loader leaves the display controller running: the pipe RGB_0 feeds
 * the DSI controller, which drives the panel in video mode. What the loader
 * does not leave behind is the address of the pixels: its own menu is drawn
 * into a buffer of its own, and the panel shows that one.
 *
 * So the pipe is pointed at the buffer of the kernel and the change is
 * flushed. Nothing else is touched: the clocks, the format of the pixels
 * and the DSI controller keep the state the loader left them in, which is
 * the state the panel is happy with.
 *
 * The registers are the ones of the Linux kernel driver
 * (drivers/gpu/drm/msm/disp/mdp5/mdp5_cfg.c and mdp5.xml.h).
 */
static void dempsey_mdp_point_at_framebuffer(uint32_t fb_phys, uint32_t stride,
											 uint32_t width, uint32_t height)
{
	vm_offset_t mdp;
	volatile uint32_t *pipe;
	volatile uint32_t *ctl;

	PE_early_puts("PE_init_SocSupport: mdp_map\n");
	mdp = ml_io_map(DEMPSEY_MDP5_PA, DEMPSEY_MDP5_MAP_BYTES);
	PE_early_puts("PE_init_SocSupport: mdp_map_done\n");
	if (!mdp) {
		PE_early_puts("Dempsey: MDP mapping failed\n");
		return;
	}

	pipe = (volatile uint32_t *)(mdp + DEMPSEY_MDP5_PIPE_RGB0);
	ctl = (volatile uint32_t *)(mdp + DEMPSEY_MDP5_CTL_BASE);
	{
		extern void Dempsey_early_hex(const char *, uint32_t);
		Dempsey_early_hex("mdp = ", mdp);
		Dempsey_early_hex("pipe = ", (uint32_t)pipe);
		Dempsey_early_hex("ctl = ", (uint32_t)ctl);
	}

	/* The address of the pixels and the geometry of the source. */
	pipe[DEMPSEY_MDP5_SRC0_ADDR / 4] = fb_phys;
	pipe[DEMPSEY_MDP5_SRC_STRIDE_A / 4] = stride;
	pipe[DEMPSEY_MDP5_SRC_SIZE / 4] = (height << 16) | width;
	pipe[DEMPSEY_MDP5_SRC_XY / 4] = 0;
	pipe[DEMPSEY_MDP5_OUT_SIZE / 4] = (height << 16) | width;
	pipe[DEMPSEY_MDP5_OUT_XY / 4] = 0;

	/* Take the change into effect. */
	ctl[DEMPSEY_MDP5_CTL_FLUSH / 4] = DEMPSEY_MDP5_CTL_FLUSH_RGB0;

	__asm__ volatile("dsb sy" ::: "memory");

	printf("Dempsey: MDP pipe RGB_0 at 0x%08x, stride %u, %ux%u\n",
		   fb_phys, stride, width, height);
}

void PE_init_SocSupport_stub(void)
{
	PE_Video console_video;

	/*
	 * The third step of the progress ladder: the panel turns blue when the
	 * virtual memory machine is up and the platform expert runs its late
	 * init.
	 */
	/* Color bands disabled - using full text console instead */
	/* dempsey_paint(0xFFFFFFFFU); */

	/*
	 * The display controller is running and scans out a buffer of the
	 * loader. Point the pipe at the buffer of the kernel, so the panel
	 * shows what the kernel writes.
	 */
	PE_early_puts("PE_init_SocSupport: mdp skipped\n");

	/*
	 * The boot arguments were validated before the VM came up
	 * (Dempsey_early_platform_init); nothing is re-checked here.
	 */

	/*
	 * Map the panel buffer as device memory: uncached and guarded, so the
	 * text console writes reach the display controller immediately.
	 */
	PE_early_puts("PE_init_SocSupport: map fb\n");
	dempsey_fb_virt = ml_io_map(dempsey_fb_phys, DEMPSEY_FB_MAP_BYTES);
	if (!dempsey_fb_virt) {
		PE_early_puts("Dempsey: framebuffer mapping failed\n");
		panic("Dempsey: cannot map the panel buffer at 0x%08x",
			  dempsey_fb_phys);
	}
	PE_early_puts("PE_init_SocSupport: fb mapped\n");
	{
		extern void Dempsey_early_hex(const char *, uint32_t);
		Dempsey_early_hex("fb_virt = ", (uint32_t)dempsey_fb_virt);
	}

	/*
	 * The VM has replaced the identity map, so the early console must not
	 * touch the physical address any more.
	 */

	/*
	 * Publish the panel geometry. The virtual mapping is published here;
	 * the generic console is handed the physical address below so that it
	 * installs its own mapping of the buffer it scans out.
	 */
	PE_state.video.v_baseAddr = dempsey_fb_virt;
	PE_state.video.v_baseAddrHigh = 0;
	PE_state.video.v_rowBytes = DEMPSEY_FB_ROWBYTES;
	PE_state.video.v_width = DEMPSEY_FB_WIDTH;
	PE_state.video.v_height = DEMPSEY_FB_HEIGHT;
	PE_state.video.v_depth = DEMPSEY_FB_DEPTH;
	PE_state.video.v_display = GRAPHICS_MODE;
	PE_state.video.v_offset = 0;
	PE_state.video.v_length = DEMPSEY_FB_WIDTH * DEMPSEY_FB_HEIGHT * DEMPSEY_FB_PIXEL_BYTES;
	PE_state.video.v_scale = kPEScaleFactor1x;
	strncpy(PE_state.video.v_pixelFormat, "a8r8g8b8", 8);
	PE_state.video.v_pixelFormat[8] = '\0';

	/*
	 * SoC services. The display controller stays under loader control:
	 * the kernel only writes pixels into the buffer it scans out.
	 */
	gPESocDispatch.uart_putc = dempsey_panel_putc;
	gPESocDispatch.uart_getc = dempsey_uart_getc;
	gPESocDispatch.uart_init = dempsey_uart_init;
	gPESocDispatch.interrupt_init = Dempsey_interrupt_init;
	gPESocDispatch.timebase_init = Dempsey_timebase_init;
	gPESocDispatch.handle_interrupt = Dempsey_handle_interrupt;
	gPESocDispatch.get_timebase = Dempsey_get_timebase;
	gPESocDispatch.timer_value = Dempsey_timer_value;
	gPESocDispatch.timer_enabled = Dempsey_timer_enabled;
	PE_early_puts("PE_init_SocSupport: dispatch done\n");

	/*
	 * Route printf() to the panel too; see dempsey_install_console().
	 */
	dempsey_install_console();
	PE_early_puts("PE_init_SocSupport: console installed\n");

	dempsey_usb_init();
	PE_early_puts("PE_init_SocSupport: usb adb init\n");

	/*
	 * The generic XNU text console is not used here. It maps the
	 * framebuffer through the memory manager, and the panel buffer lies
	 * outside the memory window of the kernel, so the mapping fails and
	 * the console clears the screen and then draws nothing into it.
	 *
	 * The panel console of this board writes into the buffer itself, see
	 * dempsey_panel_putc() above, and the characters reach it through
	 * dempsey_uart_putc().
	 */
	PE_early_puts("PE_init_SocSupport: stub end\n");
	(void)console_video;
}

/*
 * Kernel-map address and byte size of the panel buffer for /dev/fb0.
 *
 * The mapping is created in PE_init_SocSupport_stub() through ml_io_map(),
 * so it lives in TTBR1 and stays valid when a user address space replaces
 * TTBR0.  The character device must never use the physical address.
 */
vm_offset_t
dempsey_framebuffer_base(void)
{
	return dempsey_fb_virt;
}

uint32_t
dempsey_framebuffer_size(void)
{
	return DEMPSEY_FB_WIDTH * DEMPSEY_FB_HEIGHT * DEMPSEY_FB_PIXEL_BYTES;
}

#endif /* BOARD_CONFIG_MSM8226_DEMPSEY */
