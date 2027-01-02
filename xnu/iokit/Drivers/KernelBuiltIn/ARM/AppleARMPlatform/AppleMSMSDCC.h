/*
 * MSM8226 SDCC2 (microSD) block storage driver for the Lumia 640 (dempsey).
 *
 * PIO only, one bit bus, polled status.  The controller is programmed through
 * the legacy MCI register block at 0xF98A4000; the GCC clocks and the SDC2
 * pad drive/pull register are mapped separately.
 */
#ifndef _APPLE_MSM_SDCC_H_
#define _APPLE_MSM_SDCC_H_

#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
/* Private machine header; the IOKit component only exports pexpert/pexpert.h,
 * so reach the SDCC register definitions through the source tree. */
#include "../../../../../pexpert/arm/msm8226_sdcc.h"

class AppleMSMSDCC : public IOBlockStorageDevice
{
    OSDeclareDefaultStructors(AppleMSMSDCC)

    IOMemoryDescriptor *fSDCCDesc;
    IOMemoryMap        *fSDCCMap;
    volatile uint32_t  *fRegs;

    IOMemoryDescriptor *fGCCDesc;
    IOMemoryMap        *fGCCMap;
    volatile uint32_t  *fGCC;

    IOMemoryDescriptor *fTLMMDesc;
    IOMemoryMap        *fTLMMMap;
    volatile uint32_t  *fTLMM;

    IOLock *fLock;

    bool     fInitialized;
    bool     fFaulted;
    bool     fHighCapacity;
    bool     fWriteProtected;
    bool     fWideBus;
    uint32_t fRCA;              /* already shifted: RCA << 16 */
    uint32_t fOCR;
    uint32_t fCID[4];
    uint32_t fCSD[4];
    UInt64   fSectorCount;

    enum {
        kStateIdle = 0,
        kStateReady,
        kStateError
    } fState;

    /* Register accessors. */
    inline uint32_t rd(uint32_t off) const
    {
        __asm__ __volatile__("dsb sy" ::: "memory");
        uint32_t value = fRegs[off / 4];
        __asm__ __volatile__("dsb sy" ::: "memory");
        return value;
    }

    inline void wr(uint32_t off, uint32_t value)
    {
        __asm__ __volatile__("dsb sy" ::: "memory");
        fRegs[off / 4] = value;
        __asm__ __volatile__("dsb sy" ::: "memory");
    }

    inline uint32_t rd_fast(uint32_t off) const
    {
        return fRegs[off / 4];
    }

    inline void wr_fast(uint32_t off, uint32_t value)
    {
        fRegs[off / 4] = value;
    }

    bool     setup_mappings(void);
    void     teardown_mappings(void);

    void     sd_wait_reg_write(void);
    int      sd_cmd(uint32_t cmd, uint32_t arg, uint32_t *resp,
                    int response, int busy, int data);
    void     sd_data_setup(uint32_t len, uint32_t blksz, int read);
    void     sd_data_reset(void);
    void     sd_note_failure(const char *what, uint32_t status,
                             uint32_t words, uint32_t total);
    int      sd_read_data(uint8_t *buf, uint32_t len, bool wait_end = true);
    int      sd_write_data(const uint8_t *buf, uint32_t len);
    int      sd_ready(void);
    int      sd_init_card(void);
    int      sd_switch_high_speed(void);
    int      sd_read_sector(uint64_t sector, uint8_t *buf);
    int      sd_read_multi(uint64_t sector, uint32_t count,
                           IOMemoryDescriptor *buffer, UInt64 dstOffset,
                           UInt64 *sectorsDone);
    int      sd_write_sector(uint64_t sector, const uint8_t *buf);

public:
    virtual bool init(OSDictionary *properties = 0);
    virtual bool start(IOService *provider);
    virtual void free(void);

    virtual IOReturn doAsyncReadWrite(IOMemoryDescriptor *buffer,
                                      UInt64 byteStart,
                                      UInt64 byteCount,
                                      IOStorageAttributes *attributes,
                                      IOStorageCompletion *completion);

    virtual IOReturn doEjectMedia(void);
    virtual IOReturn doFormatMedia(UInt64 byteCount);
    virtual UInt32   doGetFormatCapacities(UInt64 *capacities,
                                           UInt32 maxCount) const;
    virtual IOReturn doLockUnlockMedia(bool lock);
    virtual IOReturn doSynchronizeCache(void);

    virtual IOReturn reportBlockSize(UInt64 *blockSize);
    virtual IOReturn reportMaxValidBlock(UInt64 *maxBlock);
    virtual IOReturn reportEjectability(bool *ejectable);
    virtual IOReturn reportLockability(bool *lockable);
    virtual IOReturn reportRemovability(bool *removable);
    virtual IOReturn reportMediaState(bool *mediaPresent, bool *changed);
    virtual IOReturn reportPollRequirements(bool *poll, bool *pollAlways);
    virtual IOReturn reportWriteProtection(bool *protectedMedia);

    virtual char *getVendorString(void);
    virtual char *getProductString(void);
    virtual char *getRevisionString(void);
    virtual char *getAdditionalDeviceInfoString(void);
};

#endif /* _APPLE_MSM_SDCC_H_ */
