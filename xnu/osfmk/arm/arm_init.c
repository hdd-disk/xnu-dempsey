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
 * ARM processor init
 */

#include <mach/mach_types.h>
#include <arm/pmap.h>
#include <arm/cpu_data.h>
#include <pexpert/arm/boot.h>
#include <pexpert/arm/protos.h>
#include <arm/armops.h>
#include <arm/misc_protos.h>
#include <kern/cpu_number.h>
#include <kern/sched_prim.h>
#include <kern/startup.h>
#include "proc_reg.h"

int debug_task;

extern uint8_t *irqstack;

extern int disableConsoleOutput, serialmode;

/**
 * arm_processor_identify
 *
 * Print out information about the currently executing processor.
 */
void arm_processor_identify(void)
{
    PE_early_puts("pi: get_cachetype_cp15\n");
    get_cachetype_cp15();
    PE_early_puts("pi: get_cachetype_cp15 ok\n");
    PE_early_puts("pi: identify_arm_cpu\n");
    identify_arm_cpu();
    PE_early_puts("pi: identify_arm_cpu ok\n");
}

/**
 * arm_init
 *
 * Initialize the core ARM subsystems, this routine is called from the
 * boot loader. A basic identity mapping is created in __start, however,
 * arm_vm_init will create new mappings.
 */
#ifdef BOARD_CONFIG_QSD8250_LEO
#include <pexpert/arm/leo_entry.h>
#endif
#if defined(BOARD_CONFIG_QSD8250_LEO) || defined(BOARD_CONFIG_MSM8226_DEMPSEY)
/* Standard ARM leaf readers avoid the old soft-float C inline-ASM backend. */
extern unsigned int ios7leo_read_fpsid(void);
extern unsigned int ios7leo_read_mvfr0(void);
#endif
void arm_init(boot_args * args)
{
    cpu_data_t *bootProcessorData;
    processor_t bootProcessor;
    uint32_t baMaxMem;
    uint64_t maxMem;
    thread_t thread;

    /*
     * We are in. 
     */
    PE_early_puts("arm_init: starting up\n");

    /*
     * Several early subsystems (the mcache and mbuf layers in particular)
     * size their per-CPU arrays from ml_get_max_cpus().  On this port the
     * IOKit CPU services are not matched/started before BSD init, so
     * ml_init_max_cpus() has never been called and the value is zero.
     * That makes those arrays zero-length and the first per-CPU access
     * runs off the end of the allocation (observed as a data abort in
     * mcache_free_ext with DFAR=4).  Account for the boot CPU now; the
     * platform can still raise the value later when SMP comes up.
     */
    {
        extern int ml_get_max_cpus(void);
        extern void ml_init_max_cpus(unsigned long);

        if (ml_get_max_cpus() < 1) {
            PE_early_puts("arm_init: max_cpus was 0, setting 1\n");
            ml_init_max_cpus(1);
        }
    }
#ifdef BOARD_CONFIG_QSD8250_LEO
    ios7leo_checkpoint(args,6);
#endif

#ifdef BOARD_CONFIG_MSM8226_DEMPSEY
    /*
     * DEBUG: the large struct copy in thread_bootstrap hung when it was
     * compiled into a call of the optimised memcpy, while a byte loop over
     * the same memory worked. Walk over the cases of the copy to see which
     * one the assembly memcpy cannot do on this processor.
     */
    /* Color bands disabled - using full text console instead */
#if 0
    {
        static unsigned char mc_src[1600];
        static unsigned char mc_dst[1600];
        volatile unsigned long mlen;
        unsigned int i;

        for (i = 0; i < sizeof(mc_src); i++)
            mc_src[i] = (unsigned char)(i * 7 + 1);

        PE_early_puts("mt: 1 small\n");
        mlen = 16;
        memcpy(mc_dst, mc_src, mlen);
        PE_early_puts("mt: 1 ok\n");

        PE_early_puts("mt: 2 mid\n");
        mlen = 128;
        memcpy(mc_dst, mc_src, mlen);
        PE_early_puts("mt: 2 ok\n");

        PE_early_puts("mt: 3 big\n");
        mlen = 1436;
        memcpy(mc_dst, mc_src, mlen);
        PE_early_puts("mt: 3 ok\n");

        PE_early_puts("mt: 4 big off 12\n");
        mlen = 1436;
        memcpy(mc_dst + 12, mc_src, mlen);
        PE_early_puts("mt: 4 ok\n");

        PE_early_puts("mt: 5 big off 8\n");
        mlen = 1436;
        memcpy(mc_dst + 8, mc_src, mlen);
        PE_early_puts("mt: 5 ok\n");

        for (i = 0; i < 1436; i++) {
            if (mc_dst[8 + i] != mc_src[i])
                break;
        }
        if (i == 1436)
            PE_early_puts("mt: check ok\n");
        else
            PE_early_puts("mt: check BAD\n");
    }
#endif
#endif

    /*
     * arm_init is only called on processor #0, the others will enter using arm_slave_init. 
     */
    bootProcessor = cpu_processor_alloc(TRUE);
    if (!bootProcessor) {
        panic("cpu_processor_alloc failed\n");
    }

    /*
     * Pin the processor information to CPU #0. 
     */
    PE_early_puts("arm_init: calling cpu_bootstrap\n");
    cpu_bootstrap();

    /*
     * Initialize core processor data. 
     */
    bootProcessorData = current_cpu_datap();

    bootProcessorData->cpu_number = 0;
    bootProcessorData->cpu_active_stack = (vm_offset_t)&irqstack;
    bootProcessorData->cpu_phys_number = 0;
    bootProcessorData->cpu_preemption_level = 1;
    bootProcessorData->cpu_interrupt_level = 0;
    bootProcessorData->cpu_running = 1;
    bootProcessorData->cpu_pending_ast = AST_NONE;

    /*
     * Initialize the core thread subsystem (This sets up a template
     * which will then be used to initialize the rest of the thread
     * system later.)
     *
     * Additionally, this also sets the current kernel thread register
     * to our bootstrap thread.
     */
    PE_early_puts("arm_init: calling thread_bootstrap\n");
    thread_bootstrap();

    /*
     * CPU initialization. 
     */
    PE_early_puts("arm_init: calling cpu_init\n");
    cpu_init();
#ifdef BOARD_CONFIG_QSD8250_LEO
    ios7leo_checkpoint(args,7);
#endif

    /*
     * Mach processor bootstrap. 
     */
    PE_early_puts("arm_init: calling processor_bootstrap\n");
    {
        extern void Dempsey_early_hex(const char *, uint32_t);
        cpu_data_t *cdp = cpu_datap(0);

        Dempsey_early_hex("pb: cpu_datap(0)    = ", (uint32_t)cdp);
        Dempsey_early_hex("pb: cpu_processor   = ",
            cdp ? (uint32_t)cdp->cpu_processor : 0);
        Dempsey_early_hex("pb: &BootProcessor  = ", (uint32_t)&BootProcessor);
        Dempsey_early_hex("pb: cpu_number      = ", cdp ? cdp->cpu_number : 0);
        Dempsey_early_hex("pb: master_cpu      = ", (uint32_t)master_cpu);
    }

    extern const struct sched_dispatch_table *sched_current_dispatch;
    extern const struct sched_dispatch_table sched_traditional_dispatch;
    sched_current_dispatch = &sched_traditional_dispatch;

    extern processor_t master_processor;
    master_processor = bootProcessor;

    PE_early_puts("arm_init: before processor_bootstrap\n");
    PE_early_puts("arm_init: before processor_bootstrap call\n");
    processor_bootstrap();
    PE_early_puts("arm_init: after processor_bootstrap call\n");
    PE_early_puts("arm_init: calling PE_init_platform\n");
    PE_init_platform(FALSE, (void *) args);

    PE_early_puts("arm_init: PE_init_platform(FALSE) done\n");

    /*
     * Initialize kprintf, but no VM is running yet.
     */
    PE_early_puts("arm_init: calling PE_init_kprintf\n");
    PE_init_kprintf(FALSE);
    PE_early_puts("arm_init: PE_init_kprintf done\n");

    /*
     * Set maximum memory size based on boot-args. 
     */
    if (!PE_parse_boot_argn("maxmem", &baMaxMem, sizeof(baMaxMem)))
        maxMem = 0;
    else
        maxMem = (uint64_t) baMaxMem *(1024 * 1024);

    /*
     * After this, we'll no longer be using physical mappings created by the bootloader. 
     */
#ifdef BOARD_CONFIG_QSD8250_LEO
    ios7leo_checkpoint(args,8);
    ios7leo_forget_early_maps();
#endif
    PE_early_puts("arm_init: calling arm_vm_init\n");
    {
        extern void Dempsey_early_hex(const char *, uint32_t);
        extern void (*PE_kputc)(char);
        Dempsey_early_hex("PE_kputc = ", (uint32_t)PE_kputc);
    }
    arm_vm_init(maxMem, args);
    PE_early_puts("arm_init: arm_vm_init done\n");
#ifdef BOARD_CONFIG_MSM8226_DEMPSEY
    {
        /*
         * locore.s installs debug vectors that report the kind of fault and
         * the registers on the panel, then stop.  That is what we want while
         * the VM is coming up, but those vectors cannot service an
         * exception: every recoverable data abort - the copyin/copyout
         * faults TH_RECOVER exists for, and the lazy page faults the VM
         * takes for a user mapping - would hang the machine instead of
         * being faulted in and retried.  The page tables, the kernel stacks
         * and the thread register are all up now, so hand exceptions back
         * to the kernel's own vector table; sleh_abort() then resolves the
         * fault and restarts the faulting instruction.
         */
        extern void *ExceptionVectorsBase;
        uint32_t vbar = (uint32_t)(uintptr_t) &ExceptionVectorsBase;

        __asm__ volatile("mcr p15, 0, %0, c12, c0, 0" :: "r"(vbar) : "memory");
        __asm__ volatile("dsb sy" ::: "memory");
        __asm__ volatile("isb sy" ::: "memory");
        PE_early_puts("arm_init: kernel exception vectors installed\n");
    }
#endif
#ifdef BOARD_CONFIG_MSM8226_DEMPSEY
    {
        /*
         * The VM has replaced the identity map of the panel buffer, so the
         * early console must not write to the physical address any more.
         */
        extern void Dempsey_early_console_fini(void);
        PE_early_puts("arm_init: calling Dempsey_early_console_fini\n");
        Dempsey_early_console_fini();
        PE_early_puts("arm_init: Dempsey_early_console_fini done\n");
    }
#endif

    /*
     * Kernel early bootstrap. 
     */
    PE_early_puts("arm_init: calling kernel_early_bootstrap\n");
    kernel_early_bootstrap();
    PE_early_puts("arm_init: kernel_early_bootstrap done\n");

    /*
     * PE platform init. 
     */
    PE_init_platform(TRUE, (void *) args);
    PE_early_puts("arm_init: PE_init_platform(TRUE) done\n");
#ifdef BOARD_CONFIG_QSD8250_LEO
    ios7leo_checkpoint(args,10);
    /* Continue through the original kernel boot; this screen is not userspace. */
    ios7leo_kernel_continuing();
#endif

    /*
     * Enable I+D cache. 
     */
    char tempbuf[16];

    PE_early_puts("arm_init: calling PE_parse_boot_argn\n");
    if (PE_parse_boot_argn("-no-cache", tempbuf, sizeof(tempbuf))) {
        kprintf("cache: No caching enabled (I+D).\n");
    } else {
        kprintf("cache: initializing i+dcache ... ");
        PE_early_puts("arm_init: calling cache_initialize\n");
        cache_initialize();
        PE_early_puts("arm_init: cache_initialize done\n");
        {
            extern void Dempsey_early_hex(const char *, uint32_t);
            extern uint32_t cons_ops_index;
            extern struct { void (*putc)(int, int, int); int (*getc)(void); } cons_ops[];

            Dempsey_early_hex("PE_kputc   = ", (uint32_t)(vm_offset_t)PE_kputc);
            Dempsey_early_hex("cons_index = ", cons_ops_index);
            Dempsey_early_hex("cons1.putc = ", (uint32_t)(vm_offset_t)cons_ops[1].putc);
            Dempsey_early_hex("cons0.putc = ", (uint32_t)(vm_offset_t)cons_ops[0].putc);
        }
        PE_early_puts("arm_init: before kprintf done\n");
        kprintf("done\n");
        PE_early_puts("arm_init: after kprintf done\n");
    }

    /*
     * Specify serial mode. 
     */
    serialmode = 0;
    PE_early_puts("arm_init: before serial bootarg\n");
    if (PE_parse_boot_argn("serial", &serialmode, sizeof(serialmode))) {
        /*
         * We want a serial keyboard and/or console 
         */
        PE_early_puts("arm_init: serial bootarg found\n");
        kprintf("Serial mode specified: %08X\n", serialmode);
        PE_early_puts("arm_init: after serial kprintf\n");
    }
    PE_early_puts("arm_init: after serial bootarg\n");

    if (serialmode & 1) {
        PE_early_puts("arm_init: before switch_to_serial_console\n");
        (void) switch_to_serial_console();
        PE_early_puts("arm_init: after switch_to_serial_console\n");
        disableConsoleOutput = FALSE;   /* Allow printfs to happen */
    }
    PE_early_puts("arm_init: before thread setup\n");

    /*
     * Start system timers.
     */
    thread = current_thread();
    thread->machine.preempt_count = 1;
    thread->machine.cpu_data = cpu_datap(cpu_number());
    thread->kernel_stack = (vm_offset_t)irqstack;
    PE_early_puts("arm_init: before timer_start\n");
    timer_start(&thread->system_timer, mach_absolute_time());
    PE_early_puts("arm_init: after timer_start\n");

    /*
     * Processor identification.
     */
    PE_early_puts("arm_init: before arm_processor_identify\n");
    arm_processor_identify();
    PE_early_puts("arm_init: after arm_processor_identify\n");

    /*
     * VFP/float initialization. 
     */
    PE_early_puts("arm_init: before init_vfp\n");
    init_vfp();
    PE_early_puts("arm_init: after init_vfp\n");
#if defined(BOARD_CONFIG_QSD8250_LEO) || defined(BOARD_CONFIG_MSM8226_DEMPSEY)
    {
#if defined(BOARD_CONFIG_QSD8250_LEO)
        const char *board = "Leo";
#else
        const char *board = "Dempsey";
#endif
        unsigned int fpsid, mvfr0, cpacr;
        __asm__ volatile("mrc p15,0,%0,c1,c0,2" : "=r"(cpacr));
        if ((cpacr & 0xf00000U) != 0xf00000U || (cpacr & (1U << 30)))
            panic("%s VFP access unavailable CPACR=%08x", board, cpacr);
        fpsid = ios7leo_read_fpsid();
        /* This kernel's context routines use d0..d31. Require actual VFPv3
         * feature registers and a32-register bank before those routines run. */
        if (((fpsid >> 16) & 0x7fU) < 2U)
            panic("%s VFP architecture unsupported FPSID=%08x", board, fpsid);
        mvfr0 = ios7leo_read_mvfr0();
        kprintf("%s actual VFP FPSID=%08x MVFR0=%08x CPACR=%08x\n",
                board, fpsid, mvfr0, cpacr);
        if ((mvfr0 & 0xfU) != 2U || (cpacr & 0xf00000U) != 0xf00000U ||
            (cpacr & (1U << 30)))
            panic("%s VFP D32 unavailable MVFR0=%08x CPACR=%08x", board,
                  mvfr0, cpacr);
    }
#endif

    /*
     * Machine startup. 
     */
    PE_early_puts("arm_init: before machine_startup\n");
    machine_startup();
    PE_early_puts("arm_init: after machine_startup\n");

    /*
     * If we return, something very bad is happening. 
     */
    panic("20:02:14 <DHowett> wwwwwwwat is HAAAAAAAPPENING\n");

    /*
     * Last chance. 
     */
    while (1) ;
}
