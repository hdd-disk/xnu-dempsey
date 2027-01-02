/*
 * MSM8226 SDCC2 (microSD) block storage driver for the Lumia 640 (dempsey).
 *
 * The controller is driven through the legacy MCI register block in PIO mode.
 * Register semantics follow the Qualcomm LK driver in /home/hdd-disk/lk2nd
 * (platform/msm_shared/mmc.c) and the proven PIO loops of leo_sdcc.c.
 */
#include "AppleMSMSDCC.h"
#include "IOS7LabSDProtocol.h"
#include "IOS7LabStoragePersonalities.h"

#include <IOKit/IOCatalogue.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/storage/IOBlockStorageDriver.h>
#include <IOKit/storage/IOStorage.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSUnserialize.h>
#include <pexpert/pexpert.h>

extern "C" {
#include <mach/mach_time.h>
#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)
#include <machine/machine_routines.h>
int dempsey_usb_ready(void);
void dempsey_usb_poll(void);
#endif
}

#define BIT(n)          (1U << (n))
#define R1_ERROR_BITS   0xFDFFE008U

/* Diagnostic state exported to IOKitBSDInit: 0 = driver not called,
 * 1 = attached, 2 = card initialized, 3 = storage registered,
 * negative = failure stage. */
extern "C" int g_dempsey_sdcc2_state = 0;
extern "C" int dempsey_sdcc2_state(void) { return g_dempsey_sdcc2_state; }
extern "C" int g_dempsey_media_state = -1;
extern "C" int dempsey_media_state(void) { return g_dempsey_media_state; }

/* Last sector 0 seen by the block layer, exported so the root-wait panic can
 * show whether the partition probe ever read the card and what it found. */
extern "C" unsigned int g_dempsey_sector0_sig = 0;
extern "C" unsigned int g_dempsey_sector0_types = 0;
extern "C" unsigned int g_dempsey_read_count = 0;

OSDefineMetaClassAndStructors(AppleMSMSDCC, IOBlockStorageDevice)

static uint64_t dempsey_ms_to_ticks(uint32_t ms)
{
    uint64_t freq = gPEClockFrequencyInfo.timebase_frequency_hz;

    if (!freq)
        freq = 19200000ULL;
    return ((uint64_t)ms * freq) / 1000ULL;
}

static inline bool dempsey_expired(uint64_t start, uint64_t limit)
{
    return (mach_absolute_time() - start) >= limit;
}

bool AppleMSMSDCC::init(OSDictionary *properties)
{
    if (!IOBlockStorageDevice::init(properties))
        return false;

    fSDCCDesc = 0;
    fSDCCMap  = 0;
    fRegs     = 0;
    fGCCDesc  = 0;
    fGCCMap   = 0;
    fGCC      = 0;
    fTLMMDesc = 0;
    fTLMMMap  = 0;
    fTLMM     = 0;
    fLock     = 0;

    fInitialized    = false;
    fFaulted        = false;
    fHighCapacity   = false;
    fWriteProtected = false;
    fWideBus        = false;
    fRCA            = 0;
    fOCR            = 0;
    fSectorCount    = 0;
    fState          = kStateIdle;

    for (int i = 0; i < 4; i++) {
        fCID[i] = 0;
        fCSD[i] = 0;
    }

    return true;
}

void AppleMSMSDCC::free(void)
{
    teardown_mappings();
    if (fLock) {
        IOLockFree(fLock);
        fLock = 0;
    }
    IOBlockStorageDevice::free();
}

bool AppleMSMSDCC::setup_mappings(void)
{
    fSDCCDesc = IOMemoryDescriptor::withPhysicalAddress(
        MSM_SDCC2_BASE_PA, MSM_SDCC2_SIZE, kIODirectionInOut);
    if (!fSDCCDesc) {
        IOLog("AppleMSMSDCC: cannot describe SDCC2\n");
        return false;
    }
    fSDCCMap = fSDCCDesc->map(kIOMapInhibitCache);
    if (!fSDCCMap) {
        IOLog("AppleMSMSDCC: cannot map SDCC2\n");
        return false;
    }
    fRegs = (volatile uint32_t *)fSDCCMap->getVirtualAddress();

    fGCCDesc = IOMemoryDescriptor::withPhysicalAddress(
        MSM_GCC_BASE_PA, MSM_GCC_SIZE, kIODirectionInOut);
    if (!fGCCDesc) {
        IOLog("AppleMSMSDCC: cannot describe GCC\n");
        return false;
    }
    fGCCMap = fGCCDesc->map(kIOMapInhibitCache);
    if (!fGCCMap) {
        IOLog("AppleMSMSDCC: cannot map GCC\n");
        return false;
    }
    fGCC = (volatile uint32_t *)fGCCMap->getVirtualAddress();

    fTLMMDesc = IOMemoryDescriptor::withPhysicalAddress(
        MSM_TLMM_BASE_PA, MSM_TLMM_SIZE, kIODirectionInOut);
    if (!fTLMMDesc) {
        IOLog("AppleMSMSDCC: cannot describe TLMM\n");
        return false;
    }
    fTLMMMap = fTLMMDesc->map(kIOMapInhibitCache);
    if (!fTLMMMap) {
        IOLog("AppleMSMSDCC: cannot map TLMM\n");
        return false;
    }
    fTLMM = (volatile uint32_t *)fTLMMMap->getVirtualAddress();

    IOLog("AppleMSMSDCC: SDCC2=%p GCC=%p TLMM=%p\n", fRegs, fGCC, fTLMM);
    return true;
}

void AppleMSMSDCC::teardown_mappings(void)
{
    if (fSDCCMap) { fSDCCMap->release(); fSDCCMap = 0; }
    if (fSDCCDesc) { fSDCCDesc->release(); fSDCCDesc = 0; }
    if (fGCCMap) { fGCCMap->release(); fGCCMap = 0; }
    if (fGCCDesc) { fGCCDesc->release(); fGCCDesc = 0; }
    if (fTLMMMap) { fTLMMMap->release(); fTLMMMap = 0; }
    if (fTLMMDesc) { fTLMMDesc->release(); fTLMMDesc = 0; }
    fRegs = 0;
    fGCC  = 0;
    fTLMM = 0;
}

/*
 * The MCI register block has a write pipeline.  STATUS2.MCLK_REG_WR_ACTIVE
 * stays set until the previous write has reached the controller and a write
 * issued while it is set can be lost.  LK calls mmc_mclk_reg_wr_delay() after
 * every MCI command/data register write; do the same.
 */
void AppleMSMSDCC::sd_wait_reg_write(void)
{
    for (unsigned spin = 0; spin < 100000U; spin++) {
        if (!(rd_fast(SDCC_MCI_STATUS2) & 1U))
            return;
    }
}

/*
 * Send one SD command.
 *
 * response: 0 = none, 1 = R1/R6/R7, 2 = R2 (136 bit), 3 = R3 (no CRC).
 * busy:     wait for the card to release DAT0 (R1b).
 * data:     this command starts a data transfer.
 *
 * Returns 0 on success, -2 on command timeout, -1 on any other error.
 */
int AppleMSMSDCC::sd_cmd(uint32_t cmd, uint32_t arg, uint32_t *resp,
                         int response, int busy, int data)
{
    uint32_t flags = (cmd & MCI_CMD_INDEX_MASK) | MCI_CMD_ENABLE;
    uint32_t status;
    uint64_t start;
    uint64_t limit = dempsey_ms_to_ticks(1000);
    int ret = 0;

    if (!fRegs)
        return -1;

    if (response)
        flags |= MCI_CMD_RESPONSE;
    if (response == 2)
        flags |= MCI_CMD_LONG_RESP;
    if (busy)
        flags |= MCI_CMD_PROG_ENA;
    if (data)
        flags |= MCI_CMD_DAT_CMD;

    sd_wait_reg_write();
    wr(SDCC_MCI_ARGUMENT, arg);
    sd_wait_reg_write();
    wr(SDCC_MCI_CLEAR, MCI_STATIC_STATUS);
    sd_wait_reg_write();
    wr(SDCC_MCI_CMD, flags);
    sd_wait_reg_write();

    if (cmd == 0)
        IOLog("AppleMSMSDCC: cmd0 wrote=0x%08x read=0x%08x status=0x%08x "
              "s2=0x%08x clk=0x%08x power=0x%08x\n",
              flags, rd(SDCC_MCI_CMD), rd(SDCC_MCI_STATUS),
              rd(SDCC_MCI_STATUS2), rd(SDCC_MCI_CLK), rd(SDCC_MCI_POWER));

    start = mach_absolute_time();
    for (;;) {
        status = rd(SDCC_MCI_STATUS);

        if (status & MCI_STATUS_CMD_TIMEOUT) {
            IOLog("AppleMSMSDCC: cmd%d timeout status=0x%08x\n", cmd, status);
            ret = -2;
            break;
        }
        if ((status & MCI_STATUS_CMD_CRC_FAIL) && response != 3) {
            IOLog("AppleMSMSDCC: cmd%d crc fail status=0x%08x\n", cmd, status);
            ret = -1;
            break;
        }

        if (response == 0) {
            if (status & MCI_STATUS_CMD_SENT)
                break;
        } else if (response == 3) {
            if (status & (MCI_STATUS_CMD_RESP_END |
                          MCI_STATUS_CMD_CRC_FAIL))
                break;
        } else {
            if (status & MCI_STATUS_CMD_RESP_END)
                break;
        }

        if (dempsey_expired(start, limit)) {
            IOLog("AppleMSMSDCC: cmd%d expired status=0x%08x\n", cmd, status);
            ret = -2;
            break;
        }
    }

    if ((ret == 0) && resp && response) {
        resp[0] = rd(SDCC_MCI_RESP0);
        resp[1] = rd(SDCC_MCI_RESP1);
        resp[2] = rd(SDCC_MCI_RESP2);
        resp[3] = rd(SDCC_MCI_RESP3);
    }

    if ((ret == 0) && busy) {
        start = mach_absolute_time();
        for (;;) {
            status = rd(SDCC_MCI_STATUS);
            if (status & MCI_STATUS_CMD_TIMEOUT) {
                ret = -2;
                break;
            }
            if (status & (MCI_STATUS_CMD_CRC_FAIL | MCI_STATUS_DATA_ERRORS)) {
                ret = -1;
                break;
            }
            if (status & MCI_STATUS_PROG_DONE)
                break;
            if (dempsey_expired(start, limit)) {
                ret = -2;
                break;
            }
        }
    }

    /* Clear CPSM enable after every command, as LK does.  Without the 0->1
     * transition on the next write the CPSM does not start a new command, so
     * every command after the first one would time out. */
    wr(SDCC_MCI_CMD, 0);
    sd_wait_reg_write();

    return ret;
}

void AppleMSMSDCC::sd_data_setup(uint32_t len, uint32_t blksz, int read)
{
    /* MCI_DATA_CTRL[15:4] holds the block size in bytes. For a read, DPSM is
     * armed with MCI_DATA_RX_PEND so it starts only after the read command
     * response. */
    uint32_t ctl = MCI_DATA_ENABLE |
                   ((blksz << MCI_DATA_BLOCK_SIZE_SHIFT) &
                    MCI_DATA_BLOCK_SIZE_MASK);

    if (read) {
        ctl |= MCI_DATA_DIR_READ | MCI_DATA_RX_PEND;
    }

    wr(SDCC_MCI_DATA_TIMER, 0xFFFFFFFFU);
    wr(SDCC_MCI_DATA_LENGTH, len);
    wr(SDCC_MCI_DATA_CTRL, ctl);
    sd_wait_reg_write();
}

/*
 * Stop the data path state machine and throw away whatever a previous,
 * possibly failed, transfer left behind.  Without this a single aborted
 * transfer poisons every following one with stale FIFO data and status.
 */
void AppleMSMSDCC::sd_data_reset(void)
{
    wr(SDCC_MCI_DATA_CTRL, 0);
    sd_wait_reg_write();
    wr(SDCC_MCI_CLEAR, MCI_STATIC_STATUS);

    /* W1C flags do not drain the FIFO: consume it word by word. */
    for (unsigned i = 0; i < 16U; i++) {
        if (!(rd(SDCC_MCI_STATUS) & MCI_STATUS_RXDATA_AVAIL))
            break;
        (void)rd(SDCC_MCI_FIFO);
    }

    wr(SDCC_MCI_CLEAR, MCI_STATIC_STATUS);
}

/*
 * Report a failed transfer once or twice instead of on every sector: the
 * volume locator scans thousands of blocks, so an unbounded log would hide
 * the interesting first failure.
 */
void AppleMSMSDCC::sd_note_failure(const char *what, uint32_t status,
                                   uint32_t words, uint32_t total)
{
    static unsigned reported = 0;

    if (reported >= 8U)
        return;
    reported++;
    IOLog("AppleMSMSDCC: %s status=0x%08x words=%u/%u rca=0x%08x\n",
          what, status, words, total, fRCA);
}

int AppleMSMSDCC::sd_read_data(uint8_t *buf, uint32_t len, bool wait_end)
{
    uint32_t *wbuf = (uint32_t *)buf;
    uint32_t words = 0;
    uint32_t total = len / 4;
    uint64_t start = mach_absolute_time();
    uint64_t limit = dempsey_ms_to_ticks(2000);
    unsigned idle = 0;

    for (;;) {
        uint32_t status = rd_fast(SDCC_MCI_STATUS);

        if (status & MCI_STATUS_DATA_ERRORS) {
            sd_note_failure("read data", status, words, total);
            return -1;
        }

        /* Burst 8 words when RX FIFO is at least half full (16-word FIFO). */
        if ((status & MCI_STATUS_RXFIFO_HF) && (words + 8U <= total)) {
            wbuf[words + 0] = rd_fast(SDCC_MCI_FIFO);
            wbuf[words + 1] = rd_fast(SDCC_MCI_FIFO);
            wbuf[words + 2] = rd_fast(SDCC_MCI_FIFO);
            wbuf[words + 3] = rd_fast(SDCC_MCI_FIFO);
            wbuf[words + 4] = rd_fast(SDCC_MCI_FIFO);
            wbuf[words + 5] = rd_fast(SDCC_MCI_FIFO);
            wbuf[words + 6] = rd_fast(SDCC_MCI_FIFO);
            wbuf[words + 7] = rd_fast(SDCC_MCI_FIFO);
            words += 8U;
            idle = 0;
            if (!wait_end && words == total)
                return 0;
            continue;
        }

        if (status & MCI_STATUS_RXDATA_AVAIL) {
            if (words >= total) {
                sd_note_failure("read overrun words", status, words, total);
                return -1;
            }
            wbuf[words++] = rd_fast(SDCC_MCI_FIFO);
            idle = 0;
            if (!wait_end && words == total)
                return 0;
            continue;
        }

        if (wait_end && (status & MCI_STATUS_DATA_END) &&
            !(status & MCI_STATUS_RXDATA_AVAIL)) {
            if (words == total && rd_fast(SDCC_MCI_DATA_CNT) == 0)
                return 0;
            sd_note_failure("read short", status, words, total);
            return -1;
        }

        if ((++idle & 63U) == 0U && dempsey_expired(start, limit)) {
            sd_note_failure("read timeout", status, words, total);
            return -1;
        }
    }
}

int AppleMSMSDCC::sd_write_data(const uint8_t *buf, uint32_t len)
{
    uint32_t words = 0;
    uint32_t total = len / 4;
    uint64_t start = mach_absolute_time();
    uint64_t limit = dempsey_ms_to_ticks(2000);

    for (;;) {
        uint32_t status = rd(SDCC_MCI_STATUS);

        if (status & (MCI_STATUS_DATA_ERRORS | MCI_STATUS_CMD_ERRORS)) {
            sd_note_failure("write data", status, words, total);
            return -1;
        }

        if ((status & (MCI_STATUS_TXFIFO_HE | MCI_STATUS_TXFIFO_EMPTY)) &&
            !(status & MCI_STATUS_TXFIFO_FULL) && words < total) {
            uint32_t word = 0;
            for (unsigned i = 0; i < 4; i++)
                word |= (uint32_t)buf[words * 4U + i] << (8U * i);
            wr(SDCC_MCI_FIFO, word);
            words++;
        }

        if (status & MCI_STATUS_DATA_END) {
            if (words == total && rd(SDCC_MCI_DATA_CNT) == 0)
                return 0;
            sd_note_failure("write short", status, words, total);
            return -1;
        }

        if (dempsey_expired(start, limit)) {
            sd_note_failure("write timeout", status, words, total);
            return -1;
        }
    }
}

int AppleMSMSDCC::sd_ready(void)
{
    for (unsigned attempt = 0; attempt < 1000; attempt++) {
        uint32_t resp[4];

        if (sd_cmd(13, fRCA, resp, 1, 0, 0))
            return -1;
        if (resp[0] & R1_ERROR_BITS)
            return -1;
        /* READY_FOR_DATA and TRAN state. */
        if ((resp[0] & BIT(8)) && (((resp[0] >> 9) & 0xFU) == 4U))
            return 0;
        msm_sdcc2_delay_us(1000);
    }
    return -1;
}

int AppleMSMSDCC::sd_init_card(void)
{
    uint32_t resp[4] = { 0, 0, 0, 0 };
    int v2 = 0;
    int ret;
    int done = 0;
    int writeProtected = 0;

    IOLog("AppleMSMSDCC: card identification at 400 kHz\n");

    /* Let the card see at least 74 clocks before CMD0. */
    msm_sdcc2_delay_us(10000);

    ret = sd_cmd(0, 0, 0, 0, 0, 0);
    if (ret) {
        IOLog("AppleMSMSDCC: CMD0 failed (%d)\n", ret);
        return -1;
    }
    msm_sdcc2_delay_us(1000);

    for (unsigned attempt = 0; attempt < 3; attempt++) {
        ret = sd_cmd(8, 0x1AA, resp, 1, 0, 0);
        if (ret == 0) {
            if ((resp[0] & 0xFFFU) != 0x1AAU) {
                IOLog("AppleMSMSDCC: CMD8 bad echo 0x%08x\n", resp[0]);
                return -1;
            }
            v2 = 1;
            break;
        }
        if (ret != -2) {
            IOLog("AppleMSMSDCC: CMD8 error %d\n", ret);
            return -1;
        }
        msm_sdcc2_delay_us(1000);
    }
    IOLog("AppleMSMSDCC: SD %s card\n", v2 ? "v2" : "v1");

    for (unsigned attempt = 0; attempt < 100; attempt++) {
        ret = sd_cmd(55, 0, resp, 1, 0, 0);
        if (ret) {
            IOLog("AppleMSMSDCC: CMD55 failed (%d)\n", ret);
            return -1;
        }
        if ((resp[0] & R1_ERROR_BITS) || !(resp[0] & BIT(5))) {
            IOLog("AppleMSMSDCC: CMD55 status 0x%08x\n", resp[0]);
            return -1;
        }

        ret = sd_cmd(41, 0x00FF8000U | (v2 ? BIT(30) : 0U),
                     resp, 3, 0, 0);
        if (ret) {
            IOLog("AppleMSMSDCC: ACMD41 failed (%d)\n", ret);
            return -1;
        }
        if (resp[0] & BIT(31)) {
            fOCR = resp[0];
            fHighCapacity = (resp[0] & BIT(30)) ? true : false;
            done = 1;
            break;
        }
        msm_sdcc2_delay_us(10000);
    }

    if (!done) {
        IOLog("AppleMSMSDCC: card never became ready\n");
        return -1;
    }
    if (!(fOCR & 0x00FF8000U)) {
        IOLog("AppleMSMSDCC: unsupported OCR 0x%08x\n", fOCR);
        return -1;
    }
    if (!v2 && fHighCapacity) {
        IOLog("AppleMSMSDCC: SDv1 card claimed high capacity\n");
        return -1;
    }
    IOLog("AppleMSMSDCC: OCR 0x%08x, %s\n", fOCR,
          fHighCapacity ? "SDHC/SDXC" : "SDSC");

    ret = sd_cmd(2, 0, resp, 2, 0, 0);
    if (ret) {
        IOLog("AppleMSMSDCC: CMD2 failed (%d)\n", ret);
        return -1;
    }
    for (int i = 0; i < 4; i++)
        fCID[i] = resp[i];

    ret = sd_cmd(3, 0, resp, 1, 0, 0);
    if (ret) {
        IOLog("AppleMSMSDCC: CMD3 failed (%d)\n", ret);
        return -1;
    }
    if ((resp[0] & 0xE000U) || !(resp[0] & 0xFFFF0000U)) {
        IOLog("AppleMSMSDCC: CMD3 bad RCA 0x%08x\n", resp[0]);
        return -1;
    }
    fRCA = resp[0] & 0xFFFF0000U;

    ret = sd_cmd(9, fRCA, resp, 2, 0, 0);
    if (ret) {
        IOLog("AppleMSMSDCC: CMD9 failed (%d)\n", ret);
        return -1;
    }
    for (int i = 0; i < 4; i++)
        fCSD[i] = resp[i];

    IOLog("AppleMSMSDCC: CID %08x%08x%08x%08x\n",
          fCID[0], fCID[1], fCID[2], fCID[3]);
    IOLog("AppleMSMSDCC: CSD %08x%08x%08x%08x\n",
          fCSD[0], fCSD[1], fCSD[2], fCSD[3]);

    if (!ios7lab_sd_capacity(fCSD, fHighCapacity ? 1 : 0,
                             &fSectorCount, &writeProtected)) {
        IOLog("AppleMSMSDCC: cannot parse CSD\n");
        return -1;
    }
    fWriteProtected = writeProtected ? true : false;

    IOLog("AppleMSMSDCC: %llu sectors (%llu MB)%s\n",
          (unsigned long long)fSectorCount,
          (unsigned long long)((fSectorCount * 512ULL) >> 20),
          fWriteProtected ? ", write protected" : "");

    ret = sd_cmd(7, fRCA, resp, 1, 0, 0);
    if (ret) {
        IOLog("AppleMSMSDCC: CMD7 failed (%d)\n", ret);
        return -1;
    }
    if (resp[0] & R1_ERROR_BITS) {
        IOLog("AppleMSMSDCC: CMD7 status 0x%08x\n", resp[0]);
        return -1;
    }

    if (!fHighCapacity) {
        ret = sd_cmd(16, 512, resp, 1, 0, 0);
        if (ret || (resp[0] & R1_ERROR_BITS)) {
            IOLog("AppleMSMSDCC: CMD16 failed (%d, 0x%08x)\n", ret, resp[0]);
            return -1;
        }
    }

    if (sd_ready()) {
        IOLog("AppleMSMSDCC: card not ready after select\n");
        return -1;
    }

    /* Negotiate 4-bit bus width (CMD55 + ACMD6(2)); fall back to 1-bit on error. */
    fWideBus = false;
    ret = sd_cmd(55, fRCA, resp, 1, 0, 0);
    if (ret == 0 && !(resp[0] & R1_ERROR_BITS) && (resp[0] & BIT(5))) {
        ret = sd_cmd(6, 2U, resp, 1, 0, 0);
        if (ret == 0 && !(resp[0] & R1_ERROR_BITS) && sd_ready() == 0) {
            fWideBus = true;
            wr(SDCC_MCI_CLK, MCI_CLK_ENABLE | MCI_CLK_ENA_FLOW |
                              MCI_CLK_IN_FEEDBACK | MCI_CLK_WIDEBUS_4BIT);
            msm_sdcc2_delay_us(100);
        }
    }

    /* Raise card clock to 25 MHz, preserving negotiated bus width. */
    uint32_t clk_bits = MCI_CLK_ENABLE | MCI_CLK_ENA_FLOW |
                        MCI_CLK_IN_FEEDBACK |
                        (fWideBus ? MCI_CLK_WIDEBUS_4BIT : MCI_CLK_WIDEBUS_1BIT);
    if (msm_sdcc2_set_clock(MSM_SDCC_FAST_FREQ) == 0) {
        wr(SDCC_MCI_CLK, clk_bits);
        msm_sdcc2_delay_us(1000);
        if (sd_ready()) {
            IOLog("AppleMSMSDCC: card not ready at 25 MHz\n");
            return -1;
        }
        /* Try switching to High-Speed (50 MHz) via CMD6; fall back to 25 MHz. */
        if (sd_switch_high_speed() == 0 &&
            msm_sdcc2_set_clock(50000000U) == 0) {
            wr(SDCC_MCI_CLK, clk_bits);
            msm_sdcc2_delay_us(1000);
            if (sd_ready() == 0) {
                IOLog("AppleMSMSDCC: transfer clock 50 MHz, %s\n",
                      fWideBus ? "4-bit" : "1-bit");
            } else {
                (void)msm_sdcc2_set_clock(MSM_SDCC_FAST_FREQ);
                wr(SDCC_MCI_CLK, clk_bits);
                msm_sdcc2_delay_us(1000);
                IOLog("AppleMSMSDCC: 50 MHz failed, transfer clock 25 MHz, %s\n",
                      fWideBus ? "4-bit" : "1-bit");
            }
        } else {
            IOLog("AppleMSMSDCC: transfer clock 25 MHz, %s\n",
                  fWideBus ? "4-bit" : "1-bit");
        }
    } else {
        IOLog("AppleMSMSDCC: 25 MHz clock unavailable, staying at 400 kHz, %s\n",
              fWideBus ? "4-bit" : "1-bit");
    }

    return 0;
}

int AppleMSMSDCC::sd_switch_high_speed(void)
{
    uint32_t resp[4];
    uint8_t status[64] __attribute__((aligned(4)));
    int ret;

    sd_data_reset();
    sd_data_setup(sizeof(status), sizeof(status), 1);

    /* CMD6 SWITCH_FUNC: mode=1 (switch), group 1 = 1 (High-Speed 50 MHz). */
    ret = sd_cmd(6, 0x80FFFFF1U, resp, 1, 0, 1);
    if (ret || (resp[0] & R1_ERROR_BITS)) {
        sd_data_reset();
        return -1;
    }

    ret = sd_read_data(status, sizeof(status), true);
    sd_data_reset();
    if (ret)
        return -1;

    /* Bits [379:376] = status[16] & 0x0F reports the selected group 1 function. */
    return ((status[16] & 0x0FU) == 1U) ? 0 : -1;
}

int AppleMSMSDCC::sd_read_sector(uint64_t sector, uint8_t *buf)
{
    uint32_t arg = 0;
    uint32_t resp[4];
    int ret;

    if (!ios7lab_sd_command_address(sector, fHighCapacity ? 1 : 0, &arg))
        return -1;

    sd_data_reset();

    uint32_t status = rd(SDCC_MCI_STATUS);
    if (status & (MCI_STATUS_CMD_ACTIVE | MCI_STATUS_TX_ACTIVE |
                  MCI_STATUS_RX_ACTIVE | MCI_STATUS_RXDATA_AVAIL)) {
        IOLog("AppleMSMSDCC: read_sector bus busy status=0x%08x\n", status);
        sd_data_reset();
        return -1;
    }

    sd_data_setup(512, 512, 1);

    ret = sd_cmd(17, arg, resp, 1, 0, 1);
    if (ret) {
        sd_data_reset();
        return -1;
    }
    if (resp[0] & R1_ERROR_BITS) {
        sd_note_failure("cmd17 r1", resp[0], 0, 0);
        sd_data_reset();
        return -1;
    }

    ret = sd_read_data(buf, 512, true);
    sd_data_reset();
    return ret;
}

int AppleMSMSDCC::sd_read_multi(uint64_t sector, uint32_t count,
                                IOMemoryDescriptor *buffer, UInt64 dstOffset,
                                UInt64 *sectorsDone)
{
    uint32_t arg = 0;
    uint32_t resp[4];
    uint8_t data[512] __attribute__((aligned(4)));
    uint32_t done = 0;
    int ret;

    *sectorsDone = 0;
    if (!count || !ios7lab_sd_command_address(sector, fHighCapacity ? 1 : 0, &arg))
        return -1;

    sd_data_reset();

    uint32_t status = rd(SDCC_MCI_STATUS);
    if (status & (MCI_STATUS_CMD_ACTIVE | MCI_STATUS_TX_ACTIVE |
                  MCI_STATUS_RX_ACTIVE | MCI_STATUS_RXDATA_AVAIL)) {
        sd_data_reset();
        return -1;
    }

    sd_data_setup(count * 512U, 512U, 1);

    ret = sd_cmd(18, arg, resp, 1, 0, 1);
    if (ret || (resp[0] & R1_ERROR_BITS)) {
        if (ret == 0)
            sd_note_failure("cmd18 r1", resp[0], 0, 0);
        sd_data_reset();
        return -1;
    }

    for (done = 0; done < count; done++) {
        bool last = (done + 1U == count);

        if (sd_read_data(data, 512U, last)) {
            ret = -1;
            break;
        }
        g_dempsey_read_count++;
        if (sector == 0 && done == 0) {
            g_dempsey_sector0_sig =
                ((unsigned int)data[511] << 8) | data[510];
            g_dempsey_sector0_types =
                ((unsigned int)data[450] << 24) |
                ((unsigned int)data[466] << 16) |
                ((unsigned int)data[482] << 8) |
                (unsigned int)data[498];
            IOLog("AppleMSMSDCC: sector0 sig=%02x%02x "
                  "types=%02x,%02x,%02x,%02x\n",
                  data[511], data[510], data[450], data[466],
                  data[482], data[498]);
        }
        if (buffer->writeBytes((IOByteCount)(dstOffset + (UInt64)done * 512U),
                               data, 512) != 512) {
            ret = -2;
            break;
        }
#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)
        if (dempsey_usb_ready()) {
            boolean_t prev = ml_set_interrupts_enabled(FALSE);
            dempsey_usb_poll();
            ml_set_interrupts_enabled(prev);
        }
#endif
    }

    /* Stop open-ended multi-block read; CMD12 after CMD18 does not use PROG_ENA. */
    if (sd_cmd(12, 0, resp, 1, 0, 0))
        ret = ret ? ret : -1;
    sd_data_reset();

    *sectorsDone = done;
    return ret;
}

int AppleMSMSDCC::sd_write_sector(uint64_t sector, const uint8_t *buf)
{
    uint32_t arg = 0;
    uint32_t resp[4];
    int ret;

    if (fWriteProtected)
        return -1;
    if (!ios7lab_sd_command_address(sector, fHighCapacity ? 1 : 0, &arg))
        return -1;

    sd_data_reset();

    if (sd_ready())
        return -1;

    sd_data_setup(512, 512, 0);

    ret = sd_cmd(24, arg, resp, 1, 0, 1);
    if (ret) {
        sd_data_reset();
        return -1;
    }
    if (resp[0] & R1_ERROR_BITS) {
        sd_note_failure("cmd24 r1", resp[0], 0, 0);
        sd_data_reset();
        return -1;
    }

    ret = sd_write_data(buf, 512);
    sd_data_reset();
    if (ret)
        return ret;

    return sd_ready();
}

bool AppleMSMSDCC::start(IOService *provider)
{
    int ret;

    if (!IOBlockStorageDevice::start(provider))
        return false;

    IOLog("AppleMSMSDCC::start\n");

    fLock = IOLockAlloc();
    if (!fLock) {
        IOLog("AppleMSMSDCC: cannot allocate lock\n");
        return false;
    }

    if (!setup_mappings())
        return false;

    ret = msm_sdcc2_hw_init(fRegs, fGCC, fTLMM);
    IOLog("AppleMSMSDCC: hw_init=%d\n", ret);
    if (ret) {
        g_dempsey_sdcc2_state = -1;
        return false;
    }

    IOLog("AppleMSMSDCC: regs power=0x%08x clk=0x%08x status=0x%08x "
          "hc=0x%08x\n",
          rd(SDCC_MCI_POWER), rd(SDCC_MCI_CLK), rd(SDCC_MCI_STATUS),
          rd(SDCC_MCI_HC_MODE));

    IOLog("AppleMSMSDCC: gcc bcr=0x%08x apps=0x%08x ahb=0x%08x "
          "cmd=0x%08x cfg=0x%08x\n",
          fGCC[GCC_SDCC2_BCR / 4], fGCC[GCC_SDCC2_APPS_CBCR / 4],
          fGCC[GCC_SDCC2_AHB_CBCR / 4], fGCC[GCC_SDCC2_CMD_RCGR / 4],
          fGCC[GCC_SDCC2_CFG_RCGR / 4]);
    IOLog("AppleMSMSDCC: gcc mnd=0x%08x,0x%08x,0x%08x ver=0x%08x "
          "s2=0x%08x fifo=0x%08x\n",
          fGCC[GCC_SDCC2_M / 4], fGCC[GCC_SDCC2_N / 4],
          fGCC[GCC_SDCC2_D / 4], rd(0x050), rd(0x06C), rd(0x044));
    IOLog("AppleMSMSDCC: sdhci state=0x%08x clk=0x%08x caps=0x%08x "
          "hc=0x%08x vendor=0x%08x\n",
          rd(0x924), rd(0x92C), rd(0x940), rd(0x928), rd(0x10C));

    IOLockLock(fLock);
    ret = sd_init_card();
    if (ret == 0) {
        fInitialized = true;
        fState = kStateReady;
    } else {
        fFaulted = true;
        fState = kStateError;
    }
    IOLockUnlock(fLock);

    if (fInitialized)
        IOLog("AppleMSMSDCC: card initialized, %llu sectors\n",
              (unsigned long long)fSectorCount);
    else
        IOLog("AppleMSMSDCC: card initialization failed (%d)\n", ret);

    if (!fInitialized) {
        wr(SDCC_MCI_HC_MODE, 1);
        IOLog("AppleMSMSDCC: hc write1 read=0x%08x\n",
              rd(SDCC_MCI_HC_MODE));
        wr(SDCC_MCI_HC_MODE, 0);
        IOLog("AppleMSMSDCC: hc write0 read=0x%08x\n",
              rd(SDCC_MCI_HC_MODE));
    }

    g_dempsey_sdcc2_state = fInitialized ? 2 : -2;

    return true;
}

IOReturn AppleMSMSDCC::doAsyncReadWrite(IOMemoryDescriptor *buffer,
                                        UInt64 block,
                                        UInt64 count,
                                        IOStorageAttributes *attributes,
                                        IOStorageCompletion *completion)
{
    UInt64 bytes = 0;
    UInt64 completed = 0;
    IOReturn result = kIOReturnSuccess;
    IOStorageCompletion copied;
    IODirection direction;
    bool writing;
    UInt8 data[512] __attribute__((aligned(4)));

    if (!buffer || !completion || !completion->action || !fInitialized)
        return kIOReturnNotReady;
    /* block and count are in 512 byte sectors, not bytes. */
    if (!ios7lab_sd_request_range(fSectorCount, block, count,
                                  buffer->getLength(), &bytes))
        return kIOReturnBadArgument;

    direction = buffer->getDirection();
    if (direction != kIODirectionIn && direction != kIODirectionOut)
        return kIOReturnBadArgument;
    if (attributes && (attributes->options || attributes->reserved0032 ||
                       attributes->reserved0064))
        return kIOReturnUnsupported;

    writing = (direction == kIODirectionOut);
    copied = *completion;

    IOLog("AppleMSMSDCC: I/O block=%llu count=%llu %s\n",
          (unsigned long long)block, (unsigned long long)count,
          writing ? "write" : "read");

    IOLockLock(fLock);
    if (!fInitialized || fState != kStateReady) {
        IOLockUnlock(fLock);
        return kIOReturnNotReady;
    }

    UInt64 index = 0;
    if (!writing && count > 1) {
        while (index < count) {
            UInt64 rem = count - index;
            uint32_t batch = (rem > 64U) ? 64U : (uint32_t)rem;
            UInt64 done = 0;
            int mret = sd_read_multi(block + index, batch, buffer,
                                     completed, &done);

            index += done;
            completed += done * 512ULL;
            if (mret == -2) {
                result = kIOReturnUnderrun;
                break;
            }
            if (mret != 0)
                break; /* fall back to single-sector CMD17 with retries */
        }
    }

    for (; result == kIOReturnSuccess && index < count; index++) {
        if (writing) {
            if (buffer->readBytes((IOByteCount)completed, data, 512) != 512) {
                result = kIOReturnUnderrun;
                break;
            }
            if (sd_write_sector(block + index, data)) {
                result = kIOReturnIOError;
                break;
            }
        } else {
            /* A marginal card fails a transfer now and then; retry before
             * giving the read up to the caller. */
            int tries = 0;
            do {
                if (sd_read_sector(block + index, data))
                    result = kIOReturnIOError;
                else
                    result = kIOReturnSuccess;
            } while (result != kIOReturnSuccess && ++tries < 3);
            if (result != kIOReturnSuccess)
                break;
            g_dempsey_read_count++;
            if ((block == 0) && (index == 0)) {
                /* Diagnostic: show the MBR signature and partition types so
                 * the root-media matching problem is visible in the log and
                 * in the root-wait panic. */
                g_dempsey_sector0_sig =
                    ((unsigned int)data[511] << 8) | data[510];
                g_dempsey_sector0_types =
                    ((unsigned int)data[450] << 24) |
                    ((unsigned int)data[466] << 16) |
                    ((unsigned int)data[482] << 8) |
                    (unsigned int)data[498];
                IOLog("AppleMSMSDCC: sector0 sig=%02x%02x "
                      "types=%02x,%02x,%02x,%02x\n",
                      data[511], data[510], data[450], data[466],
                      data[482], data[498]);
            }
            if (buffer->writeBytes((IOByteCount)completed, data, 512) != 512) {
                result = kIOReturnUnderrun;
                break;
            }
        }
        completed += 512;
#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)
        if (dempsey_usb_ready()) {
            boolean_t prev = ml_set_interrupts_enabled(FALSE);
            dempsey_usb_poll();
            ml_set_interrupts_enabled(prev);
        }
#endif
    }

    if (result != kIOReturnSuccess) {
        /* Remember that the card misbehaved for the report, but do not use
         * it as a gate: one unreadable sector must not turn every later
         * request into "request failed to start!".  A transfer that works
         * clears the flag again. */
        fFaulted = true;
        IOLog("AppleMSMSDCC: block %llu %s failed (%08x) after %llu bytes\n",
              (unsigned long long)block, writing ? "write" : "read",
              (unsigned)result, (unsigned long long)completed);
    } else {
        fFaulted = false;
    }

    IOLockUnlock(fLock);

    IOStorage::complete(&copied, result, completed);
    return kIOReturnSuccess;
}

IOReturn AppleMSMSDCC::doEjectMedia(void)
{
    return kIOReturnUnsupported;
}

IOReturn AppleMSMSDCC::doFormatMedia(UInt64 byteCount)
{
    return kIOReturnUnsupported;
}

UInt32 AppleMSMSDCC::doGetFormatCapacities(UInt64 *capacities, UInt32 maxCount) const
{
    return 0;
}

IOReturn AppleMSMSDCC::doLockUnlockMedia(bool lock)
{
    return kIOReturnUnsupported;
}

IOReturn AppleMSMSDCC::doSynchronizeCache(void)
{
    IOReturn result;

    if (!fInitialized)
        return kIOReturnNotReady;

    IOLockLock(fLock);
    result = sd_ready() ? kIOReturnIOError : kIOReturnSuccess;
    IOLockUnlock(fLock);

    return result;
}

IOReturn AppleMSMSDCC::reportBlockSize(UInt64 *blockSize)
{
    if (!blockSize)
        return kIOReturnBadArgument;
    *blockSize = 512;
    return kIOReturnSuccess;
}

IOReturn AppleMSMSDCC::reportMaxValidBlock(UInt64 *maxBlock)
{
    if (!maxBlock)
        return kIOReturnBadArgument;
    if (!fInitialized || !fSectorCount)
        return kIOReturnNotReady;
    *maxBlock = fSectorCount - 1;
    return kIOReturnSuccess;
}

IOReturn AppleMSMSDCC::reportEjectability(bool *ejectable)
{
    if (!ejectable)
        return kIOReturnBadArgument;
    *ejectable = false;
    return kIOReturnSuccess;
}

IOReturn AppleMSMSDCC::reportLockability(bool *lockable)
{
    if (!lockable)
        return kIOReturnBadArgument;
    *lockable = false;
    return kIOReturnSuccess;
}

IOReturn AppleMSMSDCC::reportRemovability(bool *removable)
{
    if (!removable)
        return kIOReturnBadArgument;
    *removable = true;
    return kIOReturnSuccess;
}

IOReturn AppleMSMSDCC::reportMediaState(bool *mediaPresent, bool *changed)
{
    if (!mediaPresent || !changed)
        return kIOReturnBadArgument;
    *mediaPresent = fInitialized;
    *changed = false;
    g_dempsey_media_state = fInitialized ? 1 : 0;
    IOLog("AppleMSMSDCC: reportMediaState=%d\n", (int)fInitialized);
    return kIOReturnSuccess;
}

IOReturn AppleMSMSDCC::reportPollRequirements(bool *poll, bool *pollAlways)
{
    if (!poll || !pollAlways)
        return kIOReturnBadArgument;
    *poll = false;
    *pollAlways = false;
    return kIOReturnSuccess;
}

IOReturn AppleMSMSDCC::reportWriteProtection(bool *protectedMedia)
{
    if (!protectedMedia)
        return kIOReturnBadArgument;
    *protectedMedia = fWriteProtected;
    return kIOReturnSuccess;
}

char *AppleMSMSDCC::getVendorString(void)
{
    static char text[] = "Qualcomm";
    return text;
}

char *AppleMSMSDCC::getProductString(void)
{
    static char text[] = "MSM8226 SDCC2 SD";
    return text;
}

char *AppleMSMSDCC::getRevisionString(void)
{
    static char text[] = "1.0";
    return text;
}

char *AppleMSMSDCC::getAdditionalDeviceInfoString(void)
{
    static char text[] = "Lumia 640 microSD";
    return text;
}

/*
 * Create the device, start it, register the standard storage personalities and
 * publish the service.  Called from DempseyPlatformExpert::start() so that the
 * card is ready before bsd_init() looks for the root device.
 */
#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)
extern "C" bool dempsey_attach_leo_hfs(IORegistryEntry *rawMedia);
#endif

extern "C" void dempsey_register_sdcc2(IOService *platform)
{
    AppleMSMSDCC *device = new AppleMSMSDCC;
    bool attached = false;
    bool success = false;

    if (!device) {
        IOLog("AppleMSMSDCC: allocation failed\n");
        return;
    }

    if (device->init())
        attached = device->attach(platform);
    IOLog("AppleMSMSDCC: attach=%d\n", (int)attached);
    if (attached)
        g_dempsey_sdcc2_state = 1;

    if (attached && device->start(platform)) {
        OSObject *decoded = OSUnserializeXML(ios7labStoragePersonalities);
        OSArray *drivers = OSDynamicCast(OSArray, decoded);

        if (drivers && gIOCatalogue->addDrivers(drivers, false)) {
            /* Asynchronous, exactly like the proven PL181/Leo wrappers: the
             * media stack is published while the rest of bsd_init() runs. */
            device->registerService();
            IOLog("AppleMSMSDCC: registered storage device\n");
            if (g_dempsey_sdcc2_state == 2)
                g_dempsey_sdcc2_state = 3;

            /* The IOBlockStorageDriver meta class is missing from the
             * OSMetaClass registry on this port, so catalogue matching fails
             * at alloc.  Instantiate and start the generic driver directly;
             * IOMedia and the partition/BSD personalities below it still use
             * the normal catalogue. */
            IOBlockStorageDriver *driver = new IOBlockStorageDriver;
            if (driver) {
                /* init() must run before setName(): a freshly allocated
                 * IORegistryEntry has fRegistryTable == NULL and setName()
                 * dereferences it. */
                bool started = driver->init();
                if (started) {
                    driver->setName("AppleMSMSDCCStorage");
                    started = driver->attach(device) && driver->start(device);
                }
                if (started) {
                    IORegistryEntry *media =
                        driver->getChildEntry(gIOServicePlane);
                    IOLog("AppleMSMSDCC: direct storage driver started "
                          "media=%s\n",
                          media && media->getName() ? media->getName() : "none");
                    success = true;
#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)
                    if (media) {
                        /* Publish the root volume media so bsd_init()
                         * has a real Apple_HFS candidate. */
                        if (!dempsey_attach_leo_hfs(media))
                            IOLog("AppleMSMSDCC: root file mapper failed\n");
                    }
#endif
                } else {
                    IOLog("AppleMSMSDCC: direct storage driver failed\n");
                }
            } else {
                IOLog("AppleMSMSDCC: direct storage driver alloc failed\n");
            }
        } else {
            IOLog("AppleMSMSDCC: storage catalogue registration failed\n");
        }
        if (decoded)
            decoded->release();
    }

    if (!success && attached)
        device->detach(platform);

    device->release();
}
