/*
 * MSM8226 SDCC (SD/MMC controller) definitions for the Lumia 640 (dempsey).
 *
 * Addresses and register offsets are taken from the Qualcomm LK sources in
 * /home/hdd-disk/lk2nd (platform/msm8226/include/platform/iomap.h,
 * platform/msm8226/msm8226-clock.c and platform/msm_shared/mmc.c), which run
 * on this exact SoC.  SDC2 is the microSD slot.
 */
#ifndef _PEXPERT_ARM_MSM8226_SDCC_H_
#define _PEXPERT_ARM_MSM8226_SDCC_H_

#include <stdint.h>

/* Physical addresses (MSM8226). */
#define MSM_SDCC2_BASE_PA        0xF98A4000U  /* SDC2 legacy MCI block */
#define MSM_SDCC2_SIZE           0x00001000U
#define MSM_GCC_BASE_PA          0xFC400000U  /* Global Clock Controller */
#define MSM_GCC_SIZE             0x00010000U
#define MSM_TLMM_BASE_PA         0xFD510000U  /* pin control */
#define MSM_TLMM_SIZE            0x00004000U

/* SDCC legacy MCI register offsets. */
#define SDCC_MCI_POWER           0x0000U
#define SDCC_MCI_CLK             0x0004U
#define SDCC_MCI_ARGUMENT        0x0008U
#define SDCC_MCI_CMD             0x000CU
#define SDCC_MCI_RESP_CMD        0x0010U
#define SDCC_MCI_RESP0           0x0014U
#define SDCC_MCI_RESP1           0x0018U
#define SDCC_MCI_RESP2           0x001CU
#define SDCC_MCI_RESP3           0x0020U
#define SDCC_MCI_DATA_TIMER      0x0024U
#define SDCC_MCI_DATA_LENGTH     0x0028U
#define SDCC_MCI_DATA_CTRL       0x002CU
#define SDCC_MCI_DATA_CNT        0x0030U
#define SDCC_MCI_STATUS          0x0034U
#define SDCC_MCI_CLEAR           0x0038U
#define SDCC_MCI_MASK0           0x003CU
#define SDCC_MCI_MASK1           0x0040U
#define SDCC_MCI_FIFO_CNT        0x0044U
#define SDCC_MCI_VERSION         0x0050U
#define SDCC_MCI_STATUS2         0x006CU
#define SDCC_MCI_HC_MODE         0x0078U
#define SDCC_MCI_FIFO            0x0080U  /* 16 word window, 0x80..0xBC */

/* SDCC power-control handshake with the PMIC (SDHCI window). */
#define SDCC_HC_PWRCTL_STATUS    0x00DCU
#define SDCC_HC_PWRCTL_MASK      0x00E0U
#define SDCC_HC_PWRCTL_CLEAR     0x00E4U
#define SDCC_HC_PWRCTL_CTL       0x00E8U
#define SDCC_HC_BUS_ON           (1U << 0)
#define SDCC_HC_BUS_OFF          (1U << 1)
#define SDCC_HC_BUS_ON_OFF_SUCC  (1U << 0)

/* MCI_POWER */
#define MCI_POWER_OFF            0x00000000U
#define MCI_POWER_UP             0x00000002U
#define MCI_POWER_ON             0x00000003U
#define MCI_POWER_CORE_SW_RST    (1U << 7)

/* MCI_CLK */
#define MCI_CLK_ENABLE           (1U << 8)
#define MCI_CLK_PWRSAVE          (1U << 9)
#define MCI_CLK_WIDEBUS_MASK     (3U << 10)
#define MCI_CLK_WIDEBUS_1BIT     (0U << 10)
#define MCI_CLK_WIDEBUS_4BIT     (2U << 10)
#define MCI_CLK_WIDEBUS_8BIT     (1U << 10)
#define MCI_CLK_ENA_FLOW         (1U << 12)
#define MCI_CLK_INVERT_OUT       (1U << 13)
#define MCI_CLK_IN_FEEDBACK      (2U << 14)
#define MCI_CLK_DIV_MASK         0x000000FFU

/* MCI_CMD */
#define MCI_CMD_RESPONSE         (1U << 6)
#define MCI_CMD_LONG_RESP        (1U << 7)
#define MCI_CMD_INTERRUPT        (1U << 8)
#define MCI_CMD_PENDING          (1U << 9)
#define MCI_CMD_ENABLE           (1U << 10)
#define MCI_CMD_PROG_ENA         (1U << 11)
#define MCI_CMD_DAT_CMD          (1U << 12)
#define MCI_CMD_INDEX_MASK       0x0000003FU

/* MCI_DATA_CTRL
 *
 * Bits 15:4 hold the transfer block size in bytes, not its base-2 logarithm
 * (Linux msm_sdcc: "datactrl = MCI_DPSM_ENABLE | (data->blksz << 4)").  For a
 * read the DPSM is armed with RX_DATA_PEND so that it starts only after the
 * response of the read command; DATA_PEND does the same for block writes. */
#define MCI_DATA_ENABLE          (1U << 0)
#define MCI_DATA_DIR_READ        (1U << 1)
#define MCI_DATA_MODE_STREAM     (1U << 2)
#define MCI_DATA_DMA_ENABLE      (1U << 3)
#define MCI_DATA_BLOCK_SIZE_SHIFT 4
#define MCI_DATA_BLOCK_SIZE_MASK (0x0FFFU << 4)
#define MCI_DATA_PEND            (1U << 17)
#define MCI_DATA_AUTO_PROG_DONE  (1U << 19)
#define MCI_DATA_RX_PEND         (1U << 20)

/* MCI_STATUS / MCI_CLEAR */
#define MCI_STATUS_CMD_CRC_FAIL   (1U << 0)
#define MCI_STATUS_DATA_CRC_FAIL  (1U << 1)
#define MCI_STATUS_CMD_TIMEOUT    (1U << 2)
#define MCI_STATUS_DATA_TIMEOUT   (1U << 3)
#define MCI_STATUS_TX_UNDERRUN    (1U << 4)
#define MCI_STATUS_RX_OVERRUN     (1U << 5)
#define MCI_STATUS_CMD_RESP_END   (1U << 6)
#define MCI_STATUS_CMD_SENT       (1U << 7)
#define MCI_STATUS_DATA_END       (1U << 8)
#define MCI_STATUS_START_BIT_ERR  (1U << 9)
#define MCI_STATUS_DATA_BLOCK_END (1U << 10)
#define MCI_STATUS_CMD_ACTIVE     (1U << 11)
#define MCI_STATUS_TX_ACTIVE      (1U << 12)
#define MCI_STATUS_RX_ACTIVE      (1U << 13)
#define MCI_STATUS_TXFIFO_HE      (1U << 14)
#define MCI_STATUS_RXFIFO_HF      (1U << 15)
#define MCI_STATUS_TXFIFO_FULL    (1U << 16)
#define MCI_STATUS_RXFIFO_FULL    (1U << 17)
#define MCI_STATUS_TXFIFO_EMPTY   (1U << 18)
#define MCI_STATUS_RXFIFO_EMPTY   (1U << 19)
#define MCI_STATUS_TXDATA_AVAIL   (1U << 20)
#define MCI_STATUS_RXDATA_AVAIL   (1U << 21)
#define MCI_STATUS_SDIO_INT       (1U << 22)
#define MCI_STATUS_PROG_DONE      (1U << 23)
#define MCI_STATUS_ATA_CMD_CMPL   (1U << 24)
#define MCI_STATUS_CCS_TIMEOUT    (1U << 26)

#define MCI_STATUS_CMD_ERRORS     (MCI_STATUS_CMD_CRC_FAIL | MCI_STATUS_CMD_TIMEOUT)
#define MCI_STATUS_DATA_ERRORS    (MCI_STATUS_DATA_CRC_FAIL | MCI_STATUS_DATA_TIMEOUT | \
                                   MCI_STATUS_TX_UNDERRUN | MCI_STATUS_RX_OVERRUN)
/* All write-one-to-clear status bits (same mask used by the LK driver). */
#define MCI_STATIC_STATUS         0x07C007FFU

/* GCC SDCC2 clock control (offsets from MSM_GCC_BASE_PA). */
#define GCC_SDCC2_BCR             0x00000500U
#define GCC_SDCC2_APPS_CBCR       0x00000504U
#define GCC_SDCC2_AHB_CBCR        0x00000508U
#define GCC_SDCC2_INACTIVITY_CBCR 0x0000050CU
#define GCC_SDCC2_CMD_RCGR        0x00000510U
#define GCC_SDCC2_CFG_RCGR        0x00000514U
#define GCC_SDCC2_M               0x00000518U
#define GCC_SDCC2_N               0x0000051CU
#define GCC_SDCC2_D               0x00000520U
#define GCC_APCS_GPLL_ENA_VOTE    0x00001480U
#define GCC_GPLL0_STATUS          0x0000001CU

#define GCC_CBCR_ENABLE           (1U << 0)
#define GCC_CBCR_OFF              (1U << 31)
#define GCC_GPLL0_VOTE            (1U << 0)
#define GCC_GPLL0_LOCK            (1U << 17)
#define GCC_CFG_SRC_DIV_MASK      0x0000001FU
#define GCC_CFG_SRC_SEL_MASK      (0x7U << 8)
#define GCC_CFG_MODE_MASK         (0x3U << 12)
#define GCC_CFG_MODE_DUAL_EDGE    (0x2U << 12)
#define GCC_CMD_UPDATE            (1U << 0)

/* TLMM SDC2 drive strength / pull register (dedicated SDC2 pins).
 *
 * Layout from the msm8226 pinctrl SDC_PINGROUP entries: drive fields are 3
 * bits at 0/3/6, pull fields are 2 bits at 9/11/14 (bit 13 is reserved). */
#define TLMM_SDC2_HDRV_PULL_CTL   0x00002048U
#define TLMM_SDC2_DATA_HDRV_SHIFT 0
#define TLMM_SDC2_CMD_HDRV_SHIFT  3
#define TLMM_SDC2_CLK_HDRV_SHIFT  6
#define TLMM_SDC2_DATA_PULL_SHIFT 9
#define TLMM_SDC2_CMD_PULL_SHIFT  11
#define TLMM_SDC2_CLK_PULL_SHIFT  14
#define TLMM_HDRV_2MA             0U
#define TLMM_HDRV_6MA             2U
#define TLMM_HDRV_10MA            4U
#define TLMM_HDRV_16MA            7U
#define TLMM_PULL_NONE            0U
#define TLMM_PULL_UP              3U

/* Clock rates used during bring-up. */
#define MSM_SDCC_INIT_FREQ        400000U
#define MSM_SDCC_FAST_FREQ        25000000U

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Attach the already mapped SDCC2 / GCC / TLMM register blocks, configure the
 * SDC2 pads, enable the controller clocks, reset the controller and power the
 * bus.  Must only be called after the VM is up (from the IOKit driver).
 * Returns 0 on success.
 */
int  msm_sdcc2_hw_init(volatile uint32_t *sdcc,
                       volatile uint32_t *gcc,
                       volatile uint32_t *tlmm);

/* Reprogram the SDCC2 applications clock.  Only 400 kHz, 25 MHz and 50 MHz
 * are supported.  Returns 0 on success. */
int  msm_sdcc2_set_clock(uint32_t hz);

/* Busy-wait delay, used only for the short power/reset/poll pauses. */
void msm_sdcc2_delay_us(uint32_t us);

#ifdef __cplusplus
}
#endif

#endif /* _PEXPERT_ARM_MSM8226_SDCC_H_ */
