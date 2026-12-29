/*
 * Copyright 2013, winocm. <winocm@icloud.com>
 * All rights reserved.
 * 
 * Redistribution and use in source and binary forms, with or without modification,
 * are permitted provided that the following conditions are met:
 * 
 *   Redistributions of source code must retain the above copyright notice, this
 *   list of conditions and the following disclaimer.
 * 
 *   Redistributions in binary form must reproduce the above copyright notice, this
 *   list of conditions and the following disclaimer in the documentation and/or
 *   other materials provided with the distribution.
 * 
 *   If you are going to use this software in any form that does not involve
 *   releasing the source to this project or improving it, let me know beforehand.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
 * ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
 * ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */
/*
 * ARM system startup
 */

#include <arm/arch.h>
#include <arm/asm_help.h>
#include <assym.s>
#include <mach/arm/asm.h>
#include <arm/PlatformConfigs.h>

/*
 * During system initialization, there are two possible methods of
 * initial bootstrap.
 *
 * The old BootKit loader prepared the initial virtual memory mappings
 * for the kernel. When we boot using a shim loader, we don't get this
 * luxury, so we have to do it ourselves. Isn't that quite fun?
 *
 *  - r0 = kernel boot-args structure.
 *
 * The boot-args structure will be updated to then be virtual.
 */

EnterARM(_start)
#ifdef BOARD_CONFIG_MSM8226_DEMPSEY
    /* The very first instruction: the kernel is running. The panel says
     * how far it got: green band at the top here, cyan band under it when
     * the memory management unit is up. The bands are 192 rows thick, a
     * twentieth of the panel each, so that they are unmissable. The memory
     * management unit is still off, so this goes to the physical address of
     * the panel buffer. */
    ldr     r7, =0x03200000
    ldr     r8, =0xFF00FF00
    ldr     r9, =138240
dempsey_mark_enter:
    str     r8, [r7], #4
    subs    r9, r9, #1
    bne     dempsey_mark_enter
#endif

    /* First, disable interrupts so that the BL doesn't get any. */
    LOAD_ADDR(lr, arm_init)
    cpsid   if

#ifdef BOARD_CONFIG_MSM8226_DEMPSEY
    /* The memory management unit is up: paint the next band cyan. */
    /* Color bands disabled - using full text console instead */
    /* ldr     r7, =0x03287000
    ldr     r8, =0xFF00FFFF
    ldr     r9, =138240
dempsey_mark:
    str     r8, [r7], #4
    subs    r9, r9, #1
    bne     dempsey_mark */
    nop
#endif

    /* If MMU is initialized, go the quick way. */
    mrc     p15, 0, r4, c1, c0, 0
    and     r4, #0x1
    cmp     r4, #0x1
    beq     mmu_initialized

mmu_reinitialize:
    /*
     * MMU initialization part begins here. -----------------------
     *
     * Basically, all of SDRAM gets remapped to the virtual base.
     */

    /* Adjust DACR register. */
    mov     r4, #0x1

    mcr     p15, 0, r4, c3, c0, 0
#ifdef _ARM_ARCH_7
    isb     sy
#endif

    /* Clean TLB and instruction cache. */
    mov     r4, #0
    mcr     p15, 0, r4, c8, c7, 0
    mcr     p15, 0, r4, c7, c5, 0
    mcr     p15, 0, r4, c2, c0, 2

    /*
     * Create a dumb mapping for right now. This mapping lies
     * at the top of kernel data.
     */
    ldr     r4, [r0, BOOT_ARGS_TOP_OF_KERNEL]
    ldr     r10, [r0, BOOT_ARGS_VIRTBASE]
    ldr     r11, [r0, BOOT_ARGS_PHYSBASE]

    /* Is it bootArgs revision 3? */
    ldrh    r12, [r0, BOOT_ARGS_VERSION]
    cmp     r12, #3

    /* Align the memory size to 1MB for compatibility. */
    ldreq   r5, [r0, BOOT_ARGS_MEMSIZE]
    andeq   r5, r5, #0xFFF000000
    streq   r5, [r0, BOOT_ARGS_MEMSIZE]

    /* Load memory size value after fixup. */
    ldr     r12, [r0, BOOT_ARGS_MEMSIZE]

    /* MMU cacheability value. */
    orr     r5, r4, #0x18

    /* Now, we have to set our TTB to this value. */
    mcr     p15, 0, r5, c2, c0, 0

    /* Make our section mappings now. */
    mov     r6, #0xE            /* This is a section descriptor */
    orr     r6, r6, #0x400      /* Permissions */

    /* Identity map UART for right now */
    LoadConstantToReg((0x7f600000), r7)
    mov     r7, r7, lsr#20
    add     r5, r4, r7, lsl#2
    mov     r7, r7, lsl#20
    orr     r8, r7, r6
    str     r8, [r5]

    mov     r7, pc, lsr#20
    add     r5, r4, r7, lsl#2   /* Make the TTE offset */

    /* God, I hope we're loaded at the beginning of SDRAM. */
    mov     r7, r7, lsl#20
    orr     r8, r7, r6

    /* Store our section mappings. */
    str     r8, [r5]

    /* Get the physical address... */
    mov     r1, r11
    add     r5, r4, r10, lsr#18
map:
    /* Just map all of SDRAM. */
    orr     r8, r1, r6
    str     r8, [r5], #4
    add     r1, r1, #_1MB
    subs    r12, r12, #_1MB
    bne     map

#ifdef BOARD_CONFIG_MSM8226_DEMPSEY
    /* The sections of the memory window are in the table: orange band. */
    /* Color bands disabled - using full text console instead */
    /* ldr     r5, =0x0341C000
    ldr     r6, =0xFFFF8000
    ldr     r7, =69120
dempsey_mark_table:
    str     r6, [r5], #4
    subs    r7, r7, #1
    bne     dempsey_mark_table */
    nop
#endif

#ifdef BOARD_CONFIG_QSD8250_LEO
    /* Entry-only device identity maps: validated SMI aperture and MDP.
     * Type=section/AP=RW; C/B/TEX=0. No inherited TRE remapping is accepted.
     * Loader zeros all4096 TTB words and checks managedVA disjointness. */
    LoadConstantToReg(0x402, r8)
    LoadConstantToReg(0x03800000, r7)
    mov r9, #3
leo_identity_smi:
    add r5, r4, r7, lsr#18
    orr r2, r7, r8
    str r2, [r5]
    add r7, r7, #_1MB
    subs r9, r9, #1
    bne leo_identity_smi
    LoadConstantToReg(0xaa200000, r7)
    add r5, r4, r7, lsr#18
    orr r2, r7, r8
    str r2, [r5]
#endif

#ifdef BOARD_CONFIG_MSM8226_DEMPSEY
    /* Panel buffer identity map: 4MiB starting at the address the boot
     * arguments name (Video.v_baseAddr, offset 20). The loader may use a
     * framebuffer of its own, so the address is not a constant here.
     * Type=section/AP=RW, TEX=0, C=0, B=1 -> device-nGnRE. The early console
     * writes straight into the buffer the display controller scans out, so
     * the text is visible without waiting for the VM and without the data
     * cache holding the pixels back. */
    ldr     r7, [r0, #20]
    LoadConstantToReg(0x402, r8)
    mov r9, #4
dempsey_identity_fb:
    add r5, r4, r7, lsr#18
    orr r2, r7, r8
    str r2, [r5]
    add r7, r7, #_1MB
    subs r9, r9, #1
    bne dempsey_identity_fb
#endif

#ifdef BOARD_CONFIG_MSM8226_DEMPSEY
    /* The panel buffer is mapped too: violet band, the last one before the
     * memory management unit is turned on. */
    /* Color bands disabled - using full text console instead */
    /* ldr     r5, =0x0345F800
    ldr     r6, =0xFF8000FF
    ldr     r7, =69120
dempsey_mark_before_mmu:
    str     r6, [r5], #4
    subs    r7, r7, #1
    bne     dempsey_mark_before_mmu */
    nop
#endif

    /*
     * Program the short-descriptor memory attribute configuration before
     * translation starts.
     *
     * The boot firmware hands the kernel over with TEX remap disabled but
     * PRRR/NMRR cleared, which is not the architectural reset state that the
     * TEX/C/B decode in every descriptor the kernel writes assumes.  On a
     * Cortex-A7 the hardware table walk reads through the data cache when
     * TTBR0 marks the walk cacheable (it does: IRGN=RGN=write-back), so a
     * mismatch here means the stores that fill in a fresh pmap's translation
     * tables never reach the line the walker reads: the walk keeps seeing
     * the invalid descriptor it cached and the same translation fault
     * repeats forever.  Restore the reset values from ARM DDI0406 so that
     * the descriptors decode as documented (linear map and page tables both
     * Outer and Inner Write-Through, no Write-Allocate) and keep TEX remap
     * disabled.
     */
    mrc     p15, 0, r5, c1, c0, 0
    bic     r5, r5, #(1 << 28)          @ SCTLR.TRE = 0
    mcr     p15, 0, r5, c1, c0, 0
    LoadConstantToReg(0x00098AA4, r5)   @ PRRR reset value
    mcr     p15, 0, r5, c10, c2, 0
    LoadConstantToReg(0x44E048E0, r5)   @ NMRR reset value
    mcr     p15, 0, r5, c10, c2, 1
    isb     sy

    /* Start MMU. */
    mrc     p15, 0, r3, c1, c0, 0
    orr     r3, r3, #1
    mcr     p15, 0, r3, c1, c0, 0
#ifdef BOARD_CONFIG_MSM8226_DEMPSEY
    /* The memory management unit is on: magenta band. */
    /* Color bands disabled - using full text console instead */
    /* ldr     r5, =0x0330E000
    ldr     r6, =0xFFFF00FF
    ldr     r7, =138240
dempsey_mark_mmu:
    str     r6, [r5], #4
    subs    r7, r7, #1
    bne     dempsey_mark_mmu */
    nop
#endif

    /*
     * Hopefully, if we got here, things are looking good and we
     * are running in VM mode.
     */

     /*
      * xxx KASLR: we need to jump to a trampoline.
      * The address in r3 is relative, we convert it to a KVA and jump.
      */
    adr     r3, start_trampoline
    sub     r3, r3, r11
    add     r3, r3, r10
    bx      r3
start_trampoline:
    nop     

fix_boot_args_hack_for_bootkit:
    /* Fix up boot-args */
    sub     r0, r0, r11
    add     r0, r0, r10

    /* Goddamn section offset. */
    LOAD_ADDR(r12, sectionOffset)
    mov     sp, #0
    str     sp, [r12]

#ifdef _ARM_ARCH_7
    /*
     * VBAR Note:
     * The exception vectors are mapped high also at 0xFFFF0000 for compatibility purposes.
     */

    /* Set low vectors. */
    mrc     p15, 0, r4, c1, c0, 0
    bic     r4, r4, #(1 << 13)
    mcr     p15, 0, r4, c1, c0, 0

    /* Set NS-VBAR to ExceptionVectorsBase */
#ifdef BOARD_CONFIG_MSM8226_DEMPSEY
    /* DEBUG: our own vectors print the fault on the panel. */
    ldr     r4, =EXT(dempsey_vectors)
#else
    LOAD_ADDR(r4, ExceptionVectorsBase)
#endif
    mcr     p15, 0, r4, c12, c0, 0

#else

    /* Now, the vectors could be mapped low. Fix that. */
    mrc     p15, 0, r4, c1, c0, 0
    orr     r4, r4, #(1 << 13)
    mcr     p15, 0, r4, c1, c0, 0

#endif

    /*
     * MMU initialization end. ------------------------------------
     */

mmu_initialized:
    /*
     * Zero out the frame pointer so that the kernel fp tracer
     * doesn't go farther than it needs to.
     */
    mov     r7, #0

#if __ARM_PROCESSOR_CLASS_CORTEX_A9__
    /* Enable automatic-clock gating. */
    mrc     p15, 0, r4, c15, c0, 0
    orr     r4, r4, #1
    mcr     p15, 0, r4, c15, c0, 0
#endif

    /* Enable unaligned memory access and caching */
    mrc     p15, 0, r4, c1, c0, 0
    orr     r4, r4, #(1 << 22)  /* Force unaligned accesses, fixes OMAP boot. */
    bic     r4, r4, #(1 << 1)
    orr     r4, r4, #(1 << 23)  /* Unaligned memory access */
    orr     r4, r4, #(1 << 12)  /* Enable I-cache */
    mcr     p15, 0, r4, c1, c0, 0

    /* Invalid Data/Inst TLB */
    mov     r4, #0
    mcr     p15, 0, r4, c8, c7, 0

    /* Invalidate caches */
    mcr     p15, 0, r4, c7, c5, 0

    /* Set CONTEXIDR to 0, kernel ASID. */
    mcr     p15, 0, r4, c13, c0, 1

    /* Set up initial sp. */
    LOAD_ADDR(sp, intstack_top)

#ifdef BOARD_CONFIG_MSM8226_DEMPSEY
    /* The kernel is about to enter arm_init: yellow band. */
    /* Color bands disabled - using full text console instead */
    /* ldr     r5, =0x03395000
    ldr     r6, =0xFFFFFF00
    ldr     r7, =138240
dempsey_mark_to_init:
    str     r6, [r5], #4
    subs    r7, r7, #1
    bne     dempsey_mark_to_init */
    nop
#endif

    /* Boot to ARM init. */
    bx      lr

/**
 * sleep_test
 */
EnterARM(sleep_test)
    /* Get physical base. */
    ldr     r8, [r1, BOOT_ARGS_PHYSBASE]
    ldr     r9, [r1, BOOT_ARGS_VIRTBASE]
    ldr     r4, [r1, BOOT_ARGS_TOP_OF_KERNEL]

    /* Set new page tables. (kernel bootstrap page table) */
    orr     r6, r4, #0x18
    mcr     p15, 0, r6, c2, c0, 0
    mcr     p15, 0, r6, c2, c0, 1

    sub     r4, r4, r8
    add     r4, r4, r9

    /* Create boot page table entry for trampoline. */
    ldr     r10, [r1, BOOT_ARGS_MEMSIZE]
    mov     r6, #0xE
    mov     r1, #1
    orr     r6, r6, r1, lsl#10
    add     r5, r4, r8, lsr#18
    orr     r11, r8, r6
    str     r11, [r5]

    /* Clear unified TLB */
    mov     r1, #0
    mcr     p15, 0, r1, c8, c7, 0
#ifdef _ARM_ARCH_7
    isb     sy
#endif

    /* Clear MMU-EN bit in SCTLR */
    mrc     p15, 0, r11, c1, c0, 0
    bic     r11, r11, #1
#ifdef _ARM_ARCH_7
    isb     sy
#endif

    /* Jump to physical trampoline. */
    adr     r4, sleep_tramp
    sub     r4, r4, r9
    add     r4, r4, r8
    bx      r4
sleep_tramp:
    cpsid   if, #0x13
    mcr     p15, 0, r11, c1, c0, 0
    nop
    nop
    nop
    nop
    bx      r2


    .ltorg
/*
 * Early exception vectors: they put the kind of the fault and the
 * addresses the processor reports on the panel before the kernel can
 * print anything. A fault during the early boot would otherwise look
 * exactly like a hang.
 */
#ifdef BOARD_CONFIG_MSM8226_DEMPSEY
    .align  12
    .globl  EXT(dempsey_vectors)
LEXT(dempsey_vectors)
    b       dempsey_fault_other             /* reset */
    b       dempsey_fault_undef
    b       dempsey_fault_other             /* supervisor call */
    b       dempsey_fault_prefetch
    b       dempsey_fault_data
    b       dempsey_fault_other             /* interrupt */
    b       dempsey_fault_other             /* fast interrupt */
    b       dempsey_fault_other

/*
 * Save the whole register file of the context that failed before touching
 * anything: the registers are the best clue to what went wrong.  LR and
 * SPSR are only meaningful in the mode the exception was taken in, so they
 * are read before any mode switch.  The stack of that mode may well be the
 * one that just failed, so use a stack of our own (the stack pointer is
 * banked per mode, so this does not disturb the failed context).
 */
dempsey_fault_undef:
    ldr     sp, =dempsey_fault_stack_top
    stmfd   sp!, {r0-r12, lr}
    mov     r0, #1
    b       dempsey_fault_saved
dempsey_fault_prefetch:
    ldr     sp, =dempsey_fault_stack_top
    stmfd   sp!, {r0-r12, lr}
    mov     r0, #2
    b       dempsey_fault_saved
dempsey_fault_data:
    ldr     sp, =dempsey_fault_stack_top
    stmfd   sp!, {r0-r12, lr}
    mov     r0, #3
    b       dempsey_fault_saved
dempsey_fault_other:
    ldr     sp, =dempsey_fault_stack_top
    stmfd   sp!, {r0-r12, lr}
    mov     r0, #0
    b       dempsey_fault_saved

dempsey_fault_saved:
    mov     r4, lr                          /* where the fault was taken */
    mrs     r5, spsr                        /* what we were doing */
    mov     r6, sp                          /* saved r0..r12, lr */
    cps     #0x13                           /* supervisor: its stack pointer */
    mov     r7, sp
    cps     #0x17                           /* abort mode: a privileged mode */
    /*
     * The saved register block lives on dempsey_fault_stack.  The C
     * handler must run on a different stack: if it reused the top of
     * the same stack its own frame would overwrite the saved registers
     * and the register dump below would be garbage.
     */
    ldr     sp, =dempsey_handler_stack_top
    ldr     r12, =EXT(dempsey_fault_sp)
    /*
     * r6 was loaded in abort mode before the mode switch, so it points at
     * the saved register block on dempsey_fault_stack.  r7 is the stack
     * pointer of the context that was running in supervisor mode, so it is
     * the stack the dump in the C handler has to walk.
     */
    str     r7, [r12]
    mov     r1, r4
    mov     r2, r5
    mov     r3, r6
    LOAD_ADDR(r12, dempsey_early_fault)
    blx     r12
1:  b       1b
#endif
/*
 * Initial stack
 */
.data
.align 4
.globl _intstack_top
.globl _intstack
_intstack:
.space (8192), 0
_intstack_top:

#ifdef BOARD_CONFIG_MSM8226_DEMPSEY
/*
 * Stack of the early exception handlers: the stack of the mode that took
 * the exception may be the one that just failed.
 */
.align 12
dempsey_fault_stack:
.space (4096), 0
dempsey_fault_stack_top:
/* Separate stack for the C handler, so it cannot clobber the saved registers. */
.align 12
dempsey_handler_stack:
.space (4096), 0
dempsey_handler_stack_top:
/* Stack pointer of the context that failed, filled in by the vectors. */
.align 2
.globl  EXT(dempsey_fault_sp)
LEXT(dempsey_fault_sp)
.long 0
#endif

/*
 * ARM SMP stack.
 */
.globl _debstack_top
.globl _debstack
_debstack:
.space (8192), 0
_debstack_top:

LOAD_ADDR_GEN_DEF(ExceptionVectorsBase)
LOAD_ADDR_GEN_DEF(dempsey_early_fault)
LOAD_ADDR_GEN_DEF(arm_init)
LOAD_ADDR_GEN_DEF(intstack_top)
LOAD_ADDR_GEN_DEF(intstack)
LOAD_ADDR_GEN_DEF(sectionOffset)
