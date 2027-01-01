/* MSM8226 (Microsoft Lumia 640, "dempsey") interrupt controller and timebase.
 *
 * GICv2 distributor at 0xf9000000 and CPU interface at 0xf9002000
 * (qcom,msm-qgic2), plus the ARMv7 architected generic timer.
 *
 * The generic timer is reached through cp15, the same view mainline Linux
 * uses on this SoC: CNTVCT is the count, CNTV_TVAL/CNTV_CTL drive the virtual
 * timer and CNTFRQ is the rate. The virtual timer interrupt is GIC PPI 4,
 * interrupt ID 20, level-low (the "arm,armv7-timer" node lists its four
 * interrupts as PPI 2/3/4/1 for secure physical, non-secure physical,
 * virtual and hypervisor; a non-HYP ARMv7 kernel selects the virtual one,
 * which is why ID 20 is the tick line here).
 *
 * PPI 3 (ID 19, the non-secure physical timer line) is also enabled and
 * accepted as a tick source. It is the only other plausible routing of the
 * cp15 timer on this SoC, and a firmware-left-armed physical timer cannot
 * turn it into an interrupt storm: an ID 19 interrupt is only treated as a
 * tick while CNTV_CTL.ISTATUS says the virtual timer really is asserting,
 * otherwise the line is masked off for good.
 *
 * The memory-mapped timer block at 0xf9020000 is a separate instance and is
 * not used; its frame control registers are access-gated by CNTACR and its
 * frame 0 lives at 0xf9021000, not at the second (read-only) view the old
 * code mapped.
 *
 * The distributor helpers use the standard GICv2 layout: one 32-bit
 * enable/group bank per 32 interrupt IDs, one priority/target byte per ID and
 * two configuration bits per ID.
 *
 * None of this has been run on a physical Lumia 640.
 */
#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)

#include <mach/mach_types.h>
#include <mach/arm/thread_status.h>
#include <pexpert/pexpert.h>
#include <pexpert/arm/protos.h>
#include <machine/machine_routines.h>
#include <kern/debug.h>
#include <kern/etimer.h>

#include "msm8226_dempsey.h"
#include "msm8226_dempsey_timer.h"
#include "msm8226_dempsey_usb.h"

extern void rtc_configure(uint64_t hz);
extern void rtclock_intr(arm_saved_state_t *regs);

/* ------------------------------------------------------------------ */
/* cp15 generic timer accessors                                       */
/*                                                                    */
/* osfmk/arm/proc_reg.h already defines these, but it is not part of  */
/* the pexpert header exports, so the few registers needed here are   */
/* encoded locally. The encodings match ARMv7-A: CNTFRQ c14/c0/0,     */
/* CNTVCT c14 (mrrc, opcode 1), CNTV_TVAL c14/c3/0, CNTV_CTL c14/c3/1.*/
/* ------------------------------------------------------------------ */

static inline uint32_t dempsey_cntfrq_read(void)
{
	uint32_t v;
	__asm__ volatile("mrc p15, 0, %0, c14, c0, 0" : "=r"(v));
	return v;
}

static inline uint64_t dempsey_cntvct_read(void)
{
	uint64_t v;
	__asm__ volatile("mrrc p15, 1, %Q0, %R0, c14" : "=r"(v));
	return v;
}

static inline uint32_t dempsey_cntv_tval_read(void)
{
	uint32_t v;
	__asm__ volatile("mrc p15, 0, %0, c14, c3, 0" : "=r"(v));
	return v;
}

static inline void dempsey_cntv_tval_write(uint32_t v)
{
	__asm__ volatile("mcr p15, 0, %0, c14, c3, 0" :: "r"(v));
}

static inline void dempsey_cntv_ctl_write(uint32_t v)
{
	__asm__ volatile("mcr p15, 0, %0, c14, c3, 1" :: "r"(v));
}

static inline uint32_t dempsey_cntv_ctl_read(void)
{
	uint32_t v;
	__asm__ volatile("mrc p15, 0, %0, c14, c3, 1" : "=r"(v));
	return v;
}

/* The generic tree expects this symbol to exist; the HD2 board defines it
 * in its own timer file, the dempsey board defines it here. */
uint64_t clock_decrementer;

/* ------------------------------------------------------------------ */
/* GICv2                                                              */
/* ------------------------------------------------------------------ */

/* Distributor registers. */
#define GICD_CTLR        0x000U
#define GICD_TYPER       0x004U
#define GICD_IGROUPR     0x080U
#define GICD_ISENABLER   0x100U
#define GICD_ICENABLER   0x180U
#define GICD_IPRIORITYR  0x400U
#define GICD_ITARGETSR   0x800U
#define GICD_ICFGR       0xc00U
#define GICD_ISPENDR     0x200U
#define GICD_SGIR        0xf00U

/* CPU interface registers. */
#define GICC_CTLR        0x000U
#define GICC_PMR         0x004U
#define GICC_BPR         0x008U
#define GICC_IAR         0x00cU
#define GICC_EOIR        0x010U
#define GICC_HPPIR       0x018U

/* Control bits.  In the secure view bit 0 is EnableGrp0 and bit 1 is
 * EnableGrp1; in the non-secure view bit 0 is EnableGrp1.  The timer PPIs
 * are left in group 0 by the bootloader and GICD_IGROUPR0 reads back as
 * zero, so enable bit 0, exactly like mainline Linux's GICv2 driver. */
#define GICD_CTL_ENABLE       (1U << 0)
#define GICC_CTL_ENABLE       (1U << 0)

/* GICC_IAR returns 1023 for a spurious interrupt; 1020-1022 are reserved. */
#define GIC_SPURIOUS      1020U
#define GIC_MAX_IRQ       1020U

/* ------------------------------------------------------------------ */
/* ARM generic timer (cp15)                                           */
/* ------------------------------------------------------------------ */

#define CNTV_CTL_ENABLE  (1U << 0) /* IEN     */
#define CNTV_CTL_IMASK   (1U << 1) /* IMASK   */
#define CNTV_CTL_ISTATUS (1U << 2) /* ISTATUS */

/* Timer tick rate target: one interrupt per millisecond. */
#define DEMPSEY_TIMER_HZ        1000U

/* The timer value register is 32 bit wide. */
#define DEMPSEY_TIMER_MAX_TICKS 0x7fffffffU

static vm_offset_t gic_dist;
static vm_offset_t gic_cpu;

static uint32_t gic_ready;
static uint32_t timer_ready;
static uint32_t timer_tick_seen;
static uint32_t selftest_cntv_fired;
static uint32_t selftest_sgi_delivered;
static uint64_t timer_period;       /* ticks between interrupts */
static uint64_t timer_freq;         /* timer tick frequency in Hz */

static inline uint32_t gic_dist_read(uint32_t off)
{
	return *(volatile uint32_t *)(gic_dist + off);
}

static inline void gic_dist_write(uint32_t off, uint32_t value)
{
	*(volatile uint32_t *)(gic_dist + off) = value;
}

static inline uint32_t gic_cpu_read(uint32_t off)
{
	return *(volatile uint32_t *)(gic_cpu + off);
}

static inline void gic_cpu_write(uint32_t off, uint32_t value)
{
	*(volatile uint32_t *)(gic_cpu + off) = value;
}

/*
 * Enable one interrupt ID in the distributor. GICD_ISENABLER<n> covers
 * IDs 32n..32n+31, so the bank index is irq / 32, not (irq - 32) / 32.
 */
static void gic_enable_irq(uint32_t irq)
{
	gic_dist_write(GICD_ISENABLER + 4 * (irq / 32), 1U << (irq % 32));
}

static void gic_disable_irq(uint32_t irq)
{
	gic_dist_write(GICD_ICENABLER + 4 * (irq / 32), 1U << (irq % 32));
}

/* Priority of one interrupt ID: eight bits per ID. */
static void gic_set_priority(uint32_t irq, uint8_t priority)
{
	uint32_t reg = GICD_IPRIORITYR + 4 * (irq / 4);
	uint32_t shift = (irq % 4) * 8;
	uint32_t value = gic_dist_read(reg);

	value &= ~(0xffU << shift);
	value |= ((uint32_t)priority) << shift;
	gic_dist_write(reg, value);
}

/* Interrupt group of one interrupt ID: 0 = group 0, 1 = group 1. */
static void gic_set_group(uint32_t irq, uint32_t group)
{
	uint32_t reg = GICD_IGROUPR + 4 * (irq / 32);
	uint32_t bit = 1U << (irq % 32);
	uint32_t value = gic_dist_read(reg);

	if (group)
		value |= bit;
	else
		value &= ~bit;
	gic_dist_write(reg, value);
}

/*
 * 64 bit virtual counter read. The hardware returns both halves in one
 * mrrc, so no high/low retry loop is needed.
 */
static uint64_t dempsey_timer_count(void)
{
	return dempsey_cntvct_read();
}

/*
 * Program the virtual timer with a down-count of ticks. Writing TVAL sets
 * CVAL = CNTVCT + ticks; the interrupt asserts when the counter reaches it.
 * A zero tick count disarms the timer.
 */
static void dempsey_timer_arm(uint32_t ticks)
{
	/* Disable while reprogramming so a stale compare cannot fire. */
	dempsey_cntv_ctl_write(0);

	if (!ticks) {
		__asm__ volatile("isb" ::: "memory");
		return;
	}

	dempsey_cntv_tval_write(ticks);
	dempsey_cntv_ctl_write(CNTV_CTL_ENABLE);
	__asm__ volatile("isb" ::: "memory");
}

/*
 * Number of ticks to load the timer with. The clock code publishes the
 * requested interval in clock_decrementer; the timer value register is 32
 * bit wide, so a larger request is clamped.
 */
static uint32_t dempsey_timer_ticks(void)
{
	uint64_t requested = clock_decrementer;

	if (!requested || requested == EndOfAllTime)
		return 0;
	if (requested > DEMPSEY_TIMER_MAX_TICKS)
		return DEMPSEY_TIMER_MAX_TICKS;
	return (uint32_t)requested;
}

/*
 * Interrupt controller bring-up. Only the interrupts this driver owns are
 * enabled; everything else stays masked at the distributor.
 */
void Dempsey_interrupt_init(void)
{
	uint32_t typer;
	uint32_t lines;
	uint32_t banks;
	uint32_t i;

	if (gic_ready)
		return;

	gic_dist = ml_io_map(DEMPSEY_GIC_DIST_PA, DEMPSEY_GIC_MAP_BYTES);
	gic_cpu = ml_io_map(DEMPSEY_GIC_CPU_PA, DEMPSEY_GIC_MAP_BYTES);
	if (!gic_dist || !gic_cpu)
		panic("Dempsey: GIC mapping failed");

	typer = gic_dist_read(GICD_TYPER);
	if (typer == 0)
		panic("Dempsey: GIC distributor does not respond");

	/* Number of interrupt lines: (ITLinesNumber + 1) * 32. */
	lines = ((typer & 0x1fU) + 1U) * 32U;
	if (lines > GIC_MAX_IRQ + 32U)
		lines = GIC_MAX_IRQ + 32U;
	banks = lines / 32U;

	/* Mask every interrupt line before touching the configuration. */
	for (i = 0; i < banks; i++)
		gic_dist_write(GICD_ICENABLER + 4 * i, 0xffffffffU);

	/* The CPU interface is configured while it is disabled. */
	gic_cpu_write(GICC_CTLR, 0);

	/*
	 * Timer interrupts: level-low PPIs.
	 *
	 * PPIs are banked per CPU: GICD_ITARGETSR and GICD_ICFGR are read-only
	 * for IDs 16-31, so only the priority and the group are programmed.
	 * GICD_IGROUPR0 reads back as zero, i.e. the PPIs stay in group 0, so
	 * the group writes below are best-effort and the enables at the end
	 * use bit 0.
	 *
	 * Both the virtual timer PPI and the non-secure physical timer PPI are
	 * enabled. Only the virtual timer is ever armed, so the physical line
	 * stays silent unless firmware left it running; the handler masks it
	 * off in that case.
	 */
	gic_set_group(DEMPSEY_TIMER_IRQ, 0);
	gic_set_priority(DEMPSEY_TIMER_IRQ, 0x80);
	gic_set_group(DEMPSEY_TIMER_IRQ_ALT, 0);
	gic_set_priority(DEMPSEY_TIMER_IRQ_ALT, 0x80);

	/* HS-USB OTG controller (GIC SPI 134, level-high, CPU0). */
	if (DEMPSEY_USB_IRQ < lines) {
		uint32_t treg = GICD_ITARGETSR + 4U * (DEMPSEY_USB_IRQ / 4U);
		uint32_t tshift = (DEMPSEY_USB_IRQ % 4U) * 8U;
		uint32_t creg = GICD_ICFGR + 4U * (DEMPSEY_USB_IRQ / 16U);
		uint32_t cshift = (DEMPSEY_USB_IRQ % 16U) * 2U;
		uint32_t val;

		gic_set_group(DEMPSEY_USB_IRQ, 0);
		gic_set_priority(DEMPSEY_USB_IRQ, 0x80);
		val = gic_dist_read(treg);
		val &= ~(0xffU << tshift);
		val |= (0x01U << tshift);
		gic_dist_write(treg, val);
		val = gic_dist_read(creg);
		val &= ~(0x3U << cshift);	/* level-sensitive */
		gic_dist_write(creg, val);
		gic_enable_irq(DEMPSEY_USB_IRQ);
	}

	/* Enable the CPU interface and the distributor. */
	gic_dist_write(GICD_CTLR, GICD_CTL_ENABLE);
	gic_cpu_write(GICC_PMR, 0xf0);
	gic_cpu_write(GICC_BPR, 0);
	gic_cpu_write(GICC_CTLR, GICC_CTL_ENABLE);
	__asm__ volatile("dsb sy" ::: "memory");

	printf("Dempsey: GICv2 typer 0x%08x, %u lines, timer PPI %u (alt %u)\n",
	       typer, lines, DEMPSEY_TIMER_IRQ, DEMPSEY_TIMER_IRQ_ALT);
	printf("Dempsey: GIC enabled: gicd_ctl 0x%08x gicc_ctl 0x%08x pmr 0x%08x\n",
	       gic_dist_read(GICD_CTLR), gic_cpu_read(GICC_CTLR),
	       gic_cpu_read(GICC_PMR));

	gic_ready = 1;
}

/*
 * Polled self-tests, run once from timebase_init while interrupts are still
 * disabled. The serial log cannot tell "the cp15 timer never asserts" apart
 * from "the GIC never forwards", and a hardware test is expensive, so both
 * halves are checked directly here.
 */
static void dempsey_timer_selftest(void)
{
	uint64_t start, now;
	uint32_t istatus = 0;
	uint32_t iar, got = 0;
	uint32_t i;

	/*
	 * 1. Virtual timer. Load a short compare with the interrupt masked so
	 * no exception can be taken, then poll ISTATUS. The poll is bounded
	 * to 10 ms worth of counter ticks.
	 */
	dempsey_cntv_ctl_write(0);
	dempsey_cntv_tval_write(1000);
	dempsey_cntv_ctl_write(CNTV_CTL_ENABLE | CNTV_CTL_IMASK);
	start = dempsey_cntvct_read();
	now = start;
	while (now - start < (timer_freq / 100U)) {
		if (dempsey_cntv_ctl_read() & CNTV_CTL_ISTATUS) {
			istatus = 1;
			break;
		}
		now = dempsey_cntvct_read();
	}
	dempsey_cntv_ctl_write(0);

	printf("Dempsey: selftest cntv %s, counter advanced %llu ticks\n",
	       istatus ? "FIRED" : "DID NOT FIRE", now - start);
	selftest_cntv_fired = istatus;

	/*
	 * 2. GIC. Raise SGI 0 on this CPU and read it back from the CPU
	 * interface. Interrupts are disabled, so this exercises the
	 * distributor and the CPU interface only, not the exception vector.
	 */
	gic_set_group(0, 0);
	gic_set_priority(0, 0x80);
	gic_enable_irq(0);
	__asm__ volatile("dsb sy" ::: "memory");
	gic_dist_write(GICD_SGIR, (1U << 16) | 0U);	/* target CPU 0, SGI 0 */
	__asm__ volatile("dsb sy" ::: "memory");
	for (i = 0; i < 100000U; i++) {
		iar = gic_cpu_read(GICC_IAR);
		if ((iar & 0x3ffU) == 0U) {
			got = 1;
			gic_cpu_write(GICC_EOIR, iar);
			break;
		}
	}
	gic_disable_irq(0);
	printf("Dempsey: selftest sgi %s\n",
	       got ? "DELIVERED" : "NOT DELIVERED");
	selftest_sgi_delivered = got;
}

/*
 * Timebase bring-up. The frequency is taken from the timer itself, never
 * assumed: CNTFRQ holds the real tick rate of the generic timer.
 */
void Dempsey_timebase_init(void)
{
	uint32_t freq;

	if (!gic_ready)
		panic("Dempsey: timebase before interrupt controller initialization");
	if (timer_ready)
		return;

	freq = dempsey_cntfrq_read();
	if (freq < 1000000U)
		panic("Dempsey: timer frequency readback 0x%08x", freq);
	timer_freq = freq;

	timer_period = timer_freq / DEMPSEY_TIMER_HZ;
	if (!timer_period)
		timer_period = 1;

	clock_decrementer = timer_period;
	gPEClockFrequencyInfo.timebase_frequency_hz = timer_freq;
	gPEClockFrequencyInfo.dec_clock_rate_hz = timer_freq;
	rtc_configure(timer_freq);

	/* Publish the timebase before the first interrupt can arrive. */
	timer_ready = 1;

	dempsey_timer_selftest();

	/*
	 * One shot mode: the counter is loaded with one period, interrupts
	 * when it reaches zero and is reloaded by the handler.
	 */
	dempsey_timer_arm((uint32_t)timer_period);
	gic_enable_irq(DEMPSEY_TIMER_IRQ);
	gic_enable_irq(DEMPSEY_TIMER_IRQ_ALT);

	printf("Dempsey: timer %llu Hz, %llu ticks per interrupt, IRQ %u\n",
	       timer_freq, timer_period, DEMPSEY_TIMER_IRQ);
	/* One line of state so a serial log alone shows whether the GIC and
	 * the timer really took the programming. */
	printf("Dempsey: gicd_ctl 0x%08x igroupr0 0x%08x isen0 0x%08x gicc_ctl 0x%08x pmr 0x%08x cntv_ctl 0x%08x tval 0x%08x\n",
	       gic_dist_read(GICD_CTLR),
	       gic_dist_read(GICD_IGROUPR),
	       gic_dist_read(GICD_ISENABLER),
	       gic_cpu_read(GICC_CTLR),
	       gic_cpu_read(GICC_PMR),
	       dempsey_cntv_ctl_read(),
	       dempsey_cntv_tval_read());
}

/*
 * The generic timer interrupt. Only the timer IDs are owned here; every other
 * ID is reported and released without a handler.
 */
void Dempsey_handle_interrupt(void *context)
{
	uint32_t iar, irq;
	uint32_t budget;

	if (!gic_ready || !timer_ready)
		panic("Dempsey: interrupt before controller/timebase initialization");

	for (budget = 0; budget < 64U; budget++) {
		iar = gic_cpu_read(GICC_IAR);
		irq = iar & 0x3ffU;
		if (irq >= GIC_SPURIOUS)
			return; /* spurious or reserved */

		if (irq == DEMPSEY_TIMER_IRQ ||
		    irq == DEMPSEY_TIMER_IRQ_ALT) {
			/*
			 * The alternate line belongs to the physical timer.
			 * Treat it as a tick only while the virtual timer is
			 * the thing that is actually asserting; if firmware
			 * left the physical timer armed this keeps the line
			 * from becoming an interrupt storm.
			 */
			if (irq == DEMPSEY_TIMER_IRQ_ALT &&
			    !(dempsey_cntv_ctl_read() & CNTV_CTL_ISTATUS)) {
				gic_disable_irq(irq);
				printf("Dempsey: masking idle timer line %u\n",
				       irq);
				gic_cpu_write(GICC_EOIR, iar);
				continue;
			}

			/* Reload the timer before the acknowledgement: the
			 * interrupt is level triggered and stays asserted
			 * until the timer is loaded again. */
			dempsey_timer_arm(dempsey_timer_ticks());
			if (!timer_tick_seen) {
				timer_tick_seen = 1;
				printf("Dempsey: first timer tick, IRQ %u\n",
				       irq);
			}
			dempsey_usb_poll();
			rtclock_intr((arm_saved_state_t *)context);
		} else if (irq == DEMPSEY_USB_IRQ) {
			dempsey_usb_poll();
		} else {
			printf("Dempsey: unexpected interrupt ID %u\n", irq);
		}

		gic_cpu_write(GICC_EOIR, iar);
	}
}

/*
 * Current timebase value in timer ticks. The tree converts ticks to
 * nanoseconds with the frequency published by the timebase setup.
 */
uint64_t Dempsey_get_timebase(void)
{
	if (!timer_ready)
		return 0;
	return dempsey_timer_count();
}

/*
 * Ticks left until the next timer interrupt.
 */
uint64_t Dempsey_timer_value(void)
{
	int32_t remaining;

	if (!timer_ready)
		return 0;
	remaining = (int32_t)dempsey_cntv_tval_read();
	return remaining > 0 ? (uint32_t)remaining : 0;
}

void Dempsey_timer_enabled(int enable)
{
	if (!timer_ready)
		panic("Dempsey: timer enabled before timebase initialization");
	if (enable) {
		/* Load the timer with the number of ticks the clock code
		 * asked for. In tickless mode this is the deadline that was
		 * just programmed into clock_decrementer. */
		dempsey_timer_arm(dempsey_timer_ticks());
	} else {
		dempsey_timer_arm(0);
	}
}

/*
 * One-shot diagnostic, called from the idle loop before the first wfi.
 * Reports the state the early boot log can no longer show.
 */
void Dempsey_timer_debug(void)
{
	uint32_t cpsr;

	__asm__ volatile("mrs %0, cpsr" : "=r"(cpsr));

	printf("Dempsey: tdbg gic=%u tmr=%u tick=%u selftest cntv=%u sgi=%u cpsr=%08x\n",
	       gic_ready, timer_ready, timer_tick_seen,
	       selftest_cntv_fired, selftest_sgi_delivered, cpsr);
	printf("Dempsey: tdbg freq=%llu period=%llu dec=%llx cntv_ctl=%08x tval=%08x cnt=%08x\n",
	       timer_freq, timer_period, clock_decrementer,
	       dempsey_cntv_ctl_read(), dempsey_cntv_tval_read(),
	       (uint32_t)dempsey_cntvct_read());

	if (!gic_ready)
		return;

	printf("Dempsey: tdbg gicd ctl=%08x isen0=%08x ispen0=%08x igrp0=%08x pri5=%08x\n",
	       gic_dist_read(GICD_CTLR), gic_dist_read(GICD_ISENABLER),
	       gic_dist_read(GICD_ISPENDR), gic_dist_read(GICD_IGROUPR),
	       gic_dist_read(GICD_IPRIORITYR + 4 * (DEMPSEY_TIMER_IRQ / 4)));
	printf("Dempsey: tdbg gicc ctl=%08x pmr=%08x hppir=%08x\n",
	       gic_cpu_read(GICC_CTLR), gic_cpu_read(GICC_PMR),
	       gic_cpu_read(GICC_HPPIR));
}

#endif /* BOARD_CONFIG_MSM8226_DEMPSEY */
