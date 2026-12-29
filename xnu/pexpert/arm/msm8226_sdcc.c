/*
 * MSM8226 SDCC2 hardware bring-up (clocks, pads, controller reset/power).
 *
 * This file deliberately does no mapping of its own: the IOKit driver maps
 * SDCC2/GCC/TLMM once the VM is running and hands the virtual bases over.
 * The register sequences follow the Qualcomm LK driver in
 * /home/hdd-disk/lk2nd (platform/msm_shared/mmc.c,
 * platform/msm_shared/clock_lib2.c and platform/msm8226/msm8226-clock.c).
 */
#include "msm8226_sdcc.h"
#include <pexpert/pexpert.h>
#include <mach/mach_time.h>

static volatile uint32_t *g_sdcc = 0;
static volatile uint32_t *g_gcc  = 0;

static inline uint32_t sdcc_rd(uint32_t off)
{
    return g_sdcc[off / 4];
}

static inline void sdcc_wr(uint32_t off, uint32_t value)
{
    g_sdcc[off / 4] = value;
}

static uint64_t msm_ticks_for_us(uint32_t us)
{
    uint64_t freq = gPEClockFrequencyInfo.timebase_frequency_hz;

    if (!freq)
        freq = 19200000ULL;
    return ((uint64_t)us * freq) / 1000000ULL;
}

void msm_sdcc2_delay_us(uint32_t us)
{
    uint64_t start = mach_absolute_time();
    uint64_t limit = msm_ticks_for_us(us);
    uint64_t spin;

    /* A stalled timebase must not turn a short delay into a hang. */
    for (spin = 0; spin < 100000000ULL; spin++) {
        if (mach_absolute_time() - start >= limit)
            break;
    }
}

static int gcc_wait_gpll0(void)
{
    uint32_t i;

    g_gcc[GCC_APCS_GPLL_ENA_VOTE / 4] |= GCC_GPLL0_VOTE;
    for (i = 0; i < 1000000U; i++) {
        if (g_gcc[GCC_GPLL0_STATUS / 4] & GCC_GPLL0_LOCK)
            return 0;
        msm_sdcc2_delay_us(1);
    }
    return -1;
}

static int gcc_set_sdcc2_rate(uint32_t m, uint32_t n, uint32_t d, uint32_t cfg)
{
    uint32_t value;
    uint32_t i;

    g_gcc[GCC_SDCC2_M / 4] = m;
    g_gcc[GCC_SDCC2_N / 4] = n;
    g_gcc[GCC_SDCC2_D / 4] = d;

    value = g_gcc[GCC_SDCC2_CFG_RCGR / 4];
    value &= ~(GCC_CFG_SRC_SEL_MASK | GCC_CFG_SRC_DIV_MASK | GCC_CFG_MODE_MASK);
    value |= cfg;
    g_gcc[GCC_SDCC2_CFG_RCGR / 4] = value;

    value = g_gcc[GCC_SDCC2_CMD_RCGR / 4];
    value |= GCC_CMD_UPDATE;
    g_gcc[GCC_SDCC2_CMD_RCGR / 4] = value;

    for (i = 0; i < 100000U; i++) {
        if (!(g_gcc[GCC_SDCC2_CMD_RCGR / 4] & GCC_CMD_UPDATE))
            return 0;
    }
    return -1;
}

int msm_sdcc2_set_clock(uint32_t hz)
{
    if (!g_gcc)
        return -1;

    if (hz <= 400000U) {
        /* 19.2 MHz / 12 / (1/4) = 400 kHz, CXO source. */
        return gcc_set_sdcc2_rate(1U, ~3U, ~4U,
                                  0x17U | GCC_CFG_MODE_DUAL_EDGE);
    }

    if (gcc_wait_gpll0())
        return -1;

    if (hz >= 50000000U) {
        /* 600 MHz GPLL0 / 12 = 50 MHz, no MND. */
        return gcc_set_sdcc2_rate(0U, 0U, 0xFFFFFFFFU, 0x17U | (1U << 8));
    }

    /* 600 MHz GPLL0 * 1 / 2 / 12 = 25 MHz. */
    return gcc_set_sdcc2_rate(1U, ~1U, ~2U,
                              0x17U | (1U << 8) | GCC_CFG_MODE_DUAL_EDGE);
}

int msm_sdcc2_hw_init(volatile uint32_t *sdcc,
                      volatile uint32_t *gcc,
                      volatile uint32_t *tlmm)
{
    uint32_t value;

    if (!sdcc || !gcc || !tlmm)
        return -1;

    g_sdcc = sdcc;
    g_gcc  = gcc;

    /* SDC2 uses dedicated pads: CLK 16 mA, CMD 10 mA, DATA 6 mA, CMD/DATA
     * pulled up.  These bits live in the SDC2 HDRV/PULL register, not in the
     * per-GPIO configuration registers. */
    value = tlmm[TLMM_SDC2_HDRV_PULL_CTL / 4];
    value &= ~((7U << TLMM_SDC2_DATA_HDRV_SHIFT) |
               (7U << TLMM_SDC2_CMD_HDRV_SHIFT)  |
               (7U << TLMM_SDC2_CLK_HDRV_SHIFT)  |
               (3U << TLMM_SDC2_DATA_PULL_SHIFT) |
               (3U << TLMM_SDC2_CMD_PULL_SHIFT)  |
               (3U << TLMM_SDC2_CLK_PULL_SHIFT));
    value |= (TLMM_HDRV_6MA  << TLMM_SDC2_DATA_HDRV_SHIFT) |
             (TLMM_HDRV_10MA << TLMM_SDC2_CMD_HDRV_SHIFT)  |
             (TLMM_HDRV_16MA << TLMM_SDC2_CLK_HDRV_SHIFT)  |
             (TLMM_PULL_UP    << TLMM_SDC2_DATA_PULL_SHIFT) |
             (TLMM_PULL_UP    << TLMM_SDC2_CMD_PULL_SHIFT)  |
             (TLMM_PULL_NONE  << TLMM_SDC2_CLK_PULL_SHIFT);
    tlmm[TLMM_SDC2_HDRV_PULL_CTL / 4] = value;

    /* Make sure the SDCC2 block is out of reset, then turn on the bus
     * clocks before touching the controller. */
    g_gcc[GCC_SDCC2_BCR / 4] = 0;
    g_gcc[GCC_SDCC2_AHB_CBCR / 4]  |= GCC_CBCR_ENABLE;
    g_gcc[GCC_SDCC2_APPS_CBCR / 4] |= GCC_CBCR_ENABLE;
    msm_sdcc2_delay_us(100);

    /* Identification clock: 400 kHz. */
    if (msm_sdcc2_set_clock(MSM_SDCC_INIT_FREQ))
        return -2;

    /* Use the legacy MCI register block, not the SDHCI window. */
    sdcc_wr(SDCC_MCI_HC_MODE, 0);
    sdcc_wr(SDCC_MCI_CLK, 0);
    sdcc_wr(SDCC_MCI_POWER, MCI_POWER_OFF);
    msm_sdcc2_delay_us(1000);

    /* Core soft reset. */
    sdcc_wr(SDCC_MCI_POWER, MCI_POWER_CORE_SW_RST);
    msm_sdcc2_delay_us(1000);
    sdcc_wr(SDCC_MCI_POWER, MCI_POWER_OFF);
    msm_sdcc2_delay_us(1000);

    /* Power up the bus. */
    sdcc_wr(SDCC_MCI_POWER, MCI_POWER_UP);
    msm_sdcc2_delay_us(1000);
    sdcc_wr(SDCC_MCI_POWER, MCI_POWER_UP | MCI_POWER_ON);
    msm_sdcc2_delay_us(1000);

    /* Acknowledge any pending PMIC power handshake (the LK SDHCI path does
     * the same before enabling the power IRQ). */
    value = sdcc_rd(SDCC_HC_PWRCTL_STATUS);
    sdcc_wr(SDCC_HC_PWRCTL_CLEAR, value);
    value = sdcc_rd(SDCC_HC_PWRCTL_CTL);
    if (value & (SDCC_HC_BUS_ON | SDCC_HC_BUS_OFF))
        value |= SDCC_HC_BUS_ON_OFF_SUCC;
    sdcc_wr(SDCC_HC_PWRCTL_CTL, value);
    sdcc_wr(SDCC_HC_PWRCTL_MASK, 0);

    /* No interrupts: this driver is polled. */
    sdcc_wr(SDCC_MCI_CMD, 0);
    sdcc_wr(SDCC_MCI_MASK0, 0);
    sdcc_wr(SDCC_MCI_MASK1, 0);
    sdcc_wr(SDCC_MCI_CLEAR, MCI_STATIC_STATUS);
    sdcc_wr(SDCC_MCI_DATA_TIMER, 0xFFFFFFFFU);
    sdcc_wr(SDCC_MCI_DATA_LENGTH, 0);
    sdcc_wr(SDCC_MCI_DATA_CTRL, 0);

    /* One bit, flow control on, feedback clock (same value LK uses). */
    sdcc_wr(SDCC_MCI_CLK, MCI_CLK_ENABLE | MCI_CLK_ENA_FLOW |
                          MCI_CLK_IN_FEEDBACK);
    msm_sdcc2_delay_us(100);

    return 0;
}
