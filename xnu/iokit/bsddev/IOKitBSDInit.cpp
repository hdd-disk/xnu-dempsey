/* HTC HD2 integration/publication changes: Garysss123, 2026-10-04. Original license notices are preserved. */
/*
 * Copyright (c) 1998-2011 Apple Inc. All rights reserved.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_START@
 * 
 * This file contains Original Code and/or Modifications of Original Code
 * as defined in and that are subject to the Apple Public Source License
 * Version 2.0 (the 'License'). You may not use this file except in
 * compliance with the License. The rights granted to you under the License
 * may not be used to create, or enable the creation or redistribution of,
 * unlawful or unlicensed copies of an Apple operating system, or to
 * circumvent, violate, or enable the circumvention or violation of, any
 * terms of an Apple operating system software license agreement.
 * 
 * Please obtain a copy of the License at
 * http://www.opensource.apple.com/apsl/ and read it before using this file.
 * 
 * The Original Code and all software distributed under the License are
 * distributed on an 'AS IS' basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES,
 * INCLUDING WITHOUT LIMITATION, ANY WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE, QUIET ENJOYMENT OR NON-INFRINGEMENT.
 * Please see the License for the specific language governing rights and
 * limitations under the License.
 * 
 * @APPLE_OSREFERENCE_LICENSE_HEADER_END@
 */
#include <sys/types.h>
#include <sys/proc.h>

#include <IOKit/IOBSD.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOCatalogue.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/storage/IOMedia.h>
#include <IOKit/storage/IOMediaBSDClient.h>
#include <IOKit/storage/IOApplePartitionScheme.h>
#include <IOKit/storage/IOFDiskPartitionScheme.h>

extern "C" {

#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <uuid/uuid.h>
#if defined(BOARD_CONFIG_ARMPBA8)
#include <vm/vm_kern.h>
#include <vm/pmap.h>
/* Exact ARM private prototype; avoid importing C-only ledger declarations
 * from arm/pmap.h into this C++ translation unit. */
extern vm_offset_t pmap_map(vm_offset_t, vm_map_offset_t, vm_map_offset_t,
                            vm_prot_t, unsigned int);
#endif

// how long to wait for matching root device, secs
#if DEBUG
#define ROOTDEVICETIMEOUT       5
#else
#define ROOTDEVICETIMEOUT       60
#endif

/* Dempsey: timer deadline wakeups are unreliable, so we poll with IOSleep().
 * SD card initialization can take 10-20 seconds on this hardware. Use a
 * longer timeout than the generic ROOTDEVICETIMEOUT. */
#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)
#define DEMPSEY_ROOT_TIMEOUT    60
#endif

extern dev_t mdevadd(int devid, uint64_t base, unsigned int size, int phys);
extern dev_t mdevlookup(int devid);
extern void mdevremoveall(void);
extern void di_root_ramfile(IORegistryEntry * entry);

#if defined(BOARD_CONFIG_QSD8250_LEO) || defined(BOARD_CONFIG_MSM8226_DEMPSEY)
extern "C" void ios7leo_root_file_status(void);
extern "C" void ios7leo_root_file_selected(const char *, unsigned, unsigned);
#endif

#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)
extern "C" int dempsey_sdcc2_state(void);
extern "C" int dempsey_storage_stage(void);
extern "C" int dempsey_media_state(void);
extern "C" int dempsey_match_stage(void);
extern "C" unsigned int dempsey_match_gm(void);
extern "C" unsigned int ios7leo_root_file_phase(void);
extern "C" int ios7leo_root_file_locator_error(void);
extern "C" void ios7leo_root_file_probe_info(unsigned *,unsigned *,int *,
                                             unsigned *,unsigned *,unsigned *,unsigned *);
extern "C" void ios7leo_root_file_census(char *,unsigned);
extern "C" void ios7leo_root_file_note(char *,unsigned);
extern "C" unsigned int g_dempsey_sector0_sig;
extern "C" unsigned int g_dempsey_sector0_types;
extern "C" unsigned int g_dempsey_read_count;
extern "C" int gDempseyAppleARMPECtorRan;
extern "C" int gDempseyARMCPUctorRan;
extern "C" unsigned int g_dempsey_startio_meta;
extern "C" unsigned int g_dempsey_mc_seen;
extern "C" unsigned int g_dempsey_mc_added;
extern "C" unsigned int g_dempsey_mc_nostalled;
extern "C" unsigned int g_dempsey_mc_pre;
extern "C" unsigned int g_dempsey_mc_post;
extern "C" unsigned int g_dempsey_mc_stalled_count;
extern "C" unsigned int g_dempsey_mc_stalled_result;
extern "C" unsigned int g_dempsey_mc_dict_count;
extern "C" unsigned int g_dempsey_mc_result;
extern "C" unsigned int g_dempsey_mc_kext;
extern "C" unsigned int g_dempsey_mc_lookup_calls;
extern "C" unsigned int g_dempsey_mc_lookup_hits;

/* Snapshot of the state that the panic report needs, refreshed every poll so
 * that no allocation has to happen in the panic path. */
static unsigned int g_dempsey_meta_media;
static unsigned int g_dempsey_meta_bsd;
static unsigned int g_dempsey_meta_scheme;
static unsigned int g_dempsey_meta_blk;
static unsigned int g_dempsey_meta_pe;
static unsigned int g_dempsey_media_total;
static unsigned int g_dempsey_media_matched;
static unsigned int g_dempsey_media_bsd;

static const OSMetaClass *dempsey_meta_for(const char *name)
{
    const OSSymbol *sym = OSSymbol::withCString(name);
    const OSMetaClass *meta = 0;

    if (sym) {
        meta = OSMetaClass::getMetaClassWithName(sym);
        sym->release();
    }
    return meta;
}

static bool dempsey_is_storage_node(IOService *service)
{
    /* Do not use metaCast("IOMedia") here: on this port the OSMetaClass name
     * registry can be empty, which makes every name-based cast fail.  The
     * compile-time OSDynamicCast uses the class pointer chain and keeps
     * working. */
    return OSDynamicCast(IOMedia, service) != 0;
}

/* The config thread can be starved while bsd_init() spins in the root wait
 * loop, leaving whole-disk IOMedia objects without the partition scheme and
 * BSD client that the root search needs.  IOService::getMatchingServices()
 * cannot be used to find them because it only returns services that are
 * already in the matched state, and the newly registered media is not.  Walk
 * the service plane itself, collect every storage node whose config job is
 * still pending, and run those jobs in this thread.  Each match can publish
 * more nodes (partitions, BSD clients), so repeat until nothing is pending. */
static void dempsey_force_media_match(void)
{
    int pass;

    for (pass = 0; pass < 8; pass++) {
        IORegistryIterator *iter;
        OSArray *pending;
        IORegistryEntry *entry;
        bool ran = false;
        unsigned int i;

        iter = IORegistryIterator::iterateOver(gIOServicePlane,
                                               kIORegistryIterateRecursively);
        if (!iter)
            return;

        pending = OSArray::withCapacity(8);
        if (!pending) {
            iter->release();
            return;
        }

        while ((entry = iter->getNextObject())) {
            IOService *service = OSDynamicCast(IOService, entry);

            if (!service || !dempsey_is_storage_node(service))
                continue;
            pending->setObject(service);
        }
        iter->release();

        for (i = 0; i < pending->getCount(); i++) {
            IOService *service = (IOService *)pending->getObject(i);

            if (service->dempseyForceMatch(kIOServiceSynchronous)) {
                IOLog("IOFindBSDRoot: forced sync match on %s\n",
                      service->getName() ? service->getName() : "storage");
                ran = true;
            }
        }
        pending->release();

        if (!ran)
            break;
    }
}

/* Collect every IOMedia currently in the service plane.  The returned array
 * retains the media objects until it is released. */
static OSArray *dempsey_collect_media(void)
{
    OSArray *list;
    IORegistryIterator *iter;
    IORegistryEntry *entry;

    list = OSArray::withCapacity(8);
    if (!list)
        return 0;
    iter = IORegistryIterator::iterateOver(gIOServicePlane,
                                           kIORegistryIterateRecursively);
    if (!iter) {
        list->release();
        return 0;
    }
    while ((entry = iter->getNextObject())) {
        IOMedia *media = OSDynamicCast(IOMedia, entry);

        if (media)
            list->setObject(media);
    }
    iter->release();
    return list;
}

/* Directly attach, probe and start a partition scheme on a whole media.
 * Normally the catalogue does this, but on this port class-name lookups in
 * the catalogue fail, so bring the scheme up ourselves.  Both the Apple
 * Partition Map (rootfs.img from an IPSW is an APM disk image) and the FDisk
 * MBR are tried; a scheme whose signature does not match declines in probe
 * and leaves the media untouched. */
static bool dempsey_start_partition_scheme(IOMedia *media,
                                           IOPartitionScheme *scheme,
                                           const char *mask,
                                           OSDictionary *contentTable,
                                           const char *label)
{
    SInt32 score;

    if (!scheme)
        return false;
    if (!scheme->init()) {
        scheme->release();
        return false;
    }
    if (contentTable)
        scheme->setProperty("Content Table", contentTable);
    if (mask)
        scheme->setProperty("Content Mask", mask);
    if (!scheme->attach(media)) {
        scheme->release();
        return false;
    }
    score = 0;
    if (!scheme->probe(media, &score)) {
        scheme->detach(media);
        scheme->release();
        return false;
    }
    if (!scheme->start(media)) {
        scheme->detach(media);
        scheme->release();
        return false;
    }
    IOLog("IOFindBSDRoot: direct %s partition scheme started\n", label);
    scheme->release();
    return true;
}

static void dempsey_attach_partition_scheme(IOMedia *media)
{
    OSBoolean *whole;
    OSDictionary *contentTable;

    whole = OSDynamicCast(OSBoolean, media->getProperty(kIOMediaWholeKey));
    if (!whole || !whole->getValue())
        return;
    if (media->getProperty("DempseyPartitionScanned"))
        return;
    media->setProperty("DempseyPartitionScanned", kOSBooleanTrue);

    /* mdb/drvr images and IPSW rootfs images carry an Apple Partition Map. */
    dempsey_start_partition_scheme(media, new IOApplePartitionScheme,
                                   0, 0, "Apple");

    /* Supply the personality's partition-type table; without it the HFS
     * partition would get Content "0xAF" instead of "Apple_HFS". */
    contentTable = OSDictionary::withCapacity(4);
    if (contentTable) {
        static const struct {
            const char *type;
            const char *content;
        } entries[] = {
            { "0xAF", "Apple_HFS" },
            { "0xAB", "Apple_Boot" },
            { "0x0B", "DOS_FAT_32" },
            { "0x0C", "Windows_FAT_32" },
        };
        unsigned int i;

        for (i = 0; i < sizeof(entries) / sizeof(entries[0]); i++) {
            OSString *content = OSString::withCString(entries[i].content);

            if (content) {
                contentTable->setObject(entries[i].type, content);
                content->release();
            }
        }
    }
    dempsey_start_partition_scheme(media, new IOFDiskPartitionScheme,
                                   "FDisk_partition_scheme", contentTable,
                                   "FDisk");
    if (contentTable)
        contentTable->release();
}

static void dempsey_publish_bsd_clients(OSArray *list)
{
    unsigned int i;

    for (i = 0; i < list->getCount(); i++) {
        IOMedia *media = (IOMedia *) list->getObject(i);
        IOMediaBSDClient *client;

        if (!media)
            continue;
        if (media->getProperty(kIOBSDNameKey))
            continue;

        client = new IOMediaBSDClient;
        if (!client)
            continue;
        if (!client->init()) {
            client->release();
            continue;
        }
        if (!client->attach(media)) {
            client->release();
            continue;
        }
        if (!client->start(media)) {
            client->detach(media);
            client->release();
            continue;
        }
        IOLog("IOFindBSDRoot: direct BSD client for %s (%s)\n",
              media->getName() ? media->getName() : "?",
              media->getProperty(kIOBSDNameKey) ? "named" : "NO NAME");
        client->release();
    }
}

/* Bring up the partition/BSD layer without relying on the IOKit catalogue.
 * Repeat-friendly: a media that already has a BSD name is left alone. */
static void dempsey_publish_storage_nodes(void)
{
    OSArray *list;
    unsigned int i;

    list = dempsey_collect_media();
    if (list) {
        for (i = 0; i < list->getCount(); i++)
            dempsey_attach_partition_scheme((IOMedia *) list->getObject(i));
        list->release();
    }

    /* Re-collect: a successful probe above may have created partitions. */
    list = dempsey_collect_media();
    if (!list)
        return;
    dempsey_publish_bsd_clients(list);
    list->release();
}

/* Find the best root candidate by walking the registry, bypassing the
 * name-based catalogue match tables (which depend on the meta class name
 * registry).  Preference: the ROOTFS.HFS file media, then Apple_HFS,
 * then any partition, and only then any other media.
 *
 * A whole-disk media without an HFS content hint is the FAT card that
 * carries the root file.  The VFS cannot mount a FAT volume as the root,
 * so such a media is never a candidate: picking it makes vfs_mountroot()
 * fail with ENODEV and the board panic with a misleading "root mount
 * failed" message.  When no real root candidate exists the search returns
 * nothing and the caller keeps waiting for the storage stack to come up. */
static IOMedia *dempsey_find_root_media(void)
{
    OSArray *list;
    IOMedia *bestRoot = 0;
    IOMedia *bestHFS = 0;
    IOMedia *bestPartition = 0;
    IOMedia *bestAny = 0;
    IOMedia *best;
    unsigned int i;

    list = dempsey_collect_media();
    if (!list)
        return 0;

    for (i = 0; i < list->getCount(); i++) {
        IOMedia *media = (IOMedia *) list->getObject(i);
        OSString *content;
        OSString *tag;
        bool whole;

        if (!media)
            continue;
        if (!media->getProperty(kIOBSDNameKey))
            continue;
        if (!media->getProperty(kIOBSDMajorKey))
            continue;

        content = OSDynamicCast(OSString,
                                media->getProperty(kIOMediaContentKey));
        tag = OSDynamicCast(OSString,
                            media->getProperty("IOS7LeoRootFile"));
        whole = media->isWhole();

        /* The media that carries IOS7/ROOTFS.HFS is the root on this board. */
        if (!bestRoot && tag)
            bestRoot = media;
        if (!bestHFS && content &&
            (content->isEqualTo("Apple_HFS") ||
             content->isEqualTo("Apple_HFSX")))
            bestHFS = media;
        /* A partition (not the whole card) is the next best candidate: the
         * partition scheme may not have set a content hint for it. */
        if (!whole && !bestPartition)
            bestPartition = media;
        if (!whole && !bestAny)
            bestAny = media;
    }

    best = bestRoot ? bestRoot :
           (bestHFS ? bestHFS :
            (bestPartition ? bestPartition : bestAny));
    if (best) {
        OSString *content = OSDynamicCast(OSString,
                                          best->getProperty(kIOMediaContentKey));
        OSString *bsd = OSDynamicCast(OSString,
                                      best->getProperty(kIOBSDNameKey));
        OSNumber *major = OSDynamicCast(OSNumber,
                                         best->getProperty(kIOBSDMajorKey));
        OSNumber *minor = OSDynamicCast(OSNumber,
                                         best->getProperty(kIOBSDMinorKey));
        IOLog("IOFindBSDRoot: root media %s content=%s whole=%d bsd=%s dev=%d.%d\n",
              best->getName() ? best->getName() : "?",
              content ? content->getCStringNoCopy() : "?",
              best->isWhole() ? 1 : 0,
              bsd ? bsd->getCStringNoCopy() : "?",
              major ? (int)major->unsigned32BitValue() : -1,
              minor ? (int)minor->unsigned32BitValue() : -1);
        best->retain();
    }
    list->release();
    return best;
}

static void dempsey_update_diag(void)
{
    OSDictionary *mediaMatch;
    OSIterator *iter;
    IORegistryIterator *regIter;
    IORegistryEntry *entry;

    g_dempsey_meta_media  = (unsigned int)dempsey_meta_for("IOMedia");
    g_dempsey_meta_bsd    = (unsigned int)dempsey_meta_for("IOMediaBSDClient");
    g_dempsey_meta_scheme = (unsigned int)dempsey_meta_for("IOFDiskPartitionScheme");
    g_dempsey_meta_blk    = (unsigned int)dempsey_meta_for("IOBlockStorageDriver");
    g_dempsey_meta_pe     = (unsigned int)dempsey_meta_for("DempseyPlatformExpert");

    g_dempsey_media_total = 0;
    g_dempsey_media_bsd = 0;

    regIter = IORegistryIterator::iterateOver(gIOServicePlane,
                                              kIORegistryIterateRecursively);
    if (regIter) {
        while ((entry = regIter->getNextObject())) {
            IOMedia *media = OSDynamicCast(IOMedia, entry);

            if (!media)
                continue;
            g_dempsey_media_total++;
            if (media->getProperty(kIOBSDNameKey))
                g_dempsey_media_bsd++;
        }
        regIter->release();
    }

    g_dempsey_media_matched = 0;
    mediaMatch = IOService::serviceMatching("IOMedia");
    if (mediaMatch) {
        iter = IOService::getMatchingServices(mediaMatch);
        mediaMatch->release();
        if (iter) {
            while (iter->getNextObject())
                g_dempsey_media_matched++;
            iter->release();
        }
    }
}

static void dempsey_dump_media(void)
{
    IORegistryIterator *iter;
    IORegistryEntry *entry;
    bool any = false;

    iter = IORegistryIterator::iterateOver(gIOServicePlane,
                                           kIORegistryIterateRecursively);
    if (!iter) {
        IOLog("IOFindBSDRoot: no service plane\n");
        return;
    }
    while ((entry = iter->getNextObject())) {
        IOMedia *media = OSDynamicCast(IOMedia, entry);
        OSString *content;
        OSBoolean *whole;
        OSBoolean *leaf;
        OSString *bsd;

        if (!media)
            continue;
        any = true;
        content = OSDynamicCast(OSString,
                                media->getProperty(kIOMediaContentKey));
        whole = OSDynamicCast(OSBoolean,
                              media->getProperty(kIOMediaWholeKey));
        leaf = OSDynamicCast(OSBoolean,
                             media->getProperty(kIOMediaLeafKey));
        bsd = OSDynamicCast(OSString,
                            media->getProperty(kIOBSDNameKey));
        IOLog("IOFindBSDRoot: media %s content=%s whole=%d leaf=%d bsd=%s\n",
              media->getName() ? media->getName() : "?",
              content ? content->getCStringNoCopy() : "?",
              whole ? (int)whole->getValue() : -1,
              leaf ? (int)leaf->getValue() : -1,
              bsd ? bsd->getCStringNoCopy() : "?");
    }
    iter->release();

    if (!any)
        IOLog("IOFindBSDRoot: no IOMedia services\n");
}

/* Called from bsd_init() when the root mount fails.  The mount loop retries
 * forever, so ordinary IOLog output scrolls away; this runs immediately
 * before a diagnostic panic so the media map stays on screen. */
extern "C" void dempsey_dump_root_state(void)
{
    dempsey_dump_media();
}
#endif

kern_return_t
IOKitBSDInit( void )
{
    IOService::publishResource("IOBSD");

    return( kIOReturnSuccess );
}

void
IOServicePublishResource( const char * property, boolean_t value )
{
    if ( value)
        IOService::publishResource( property, kOSBooleanTrue );
    else
        IOService::getResourceService()->removeProperty( property );
}

boolean_t
IOServiceWaitForMatchingResource( const char * property, uint64_t timeout )
{
    OSDictionary *	dict = 0;
    IOService *         match = 0;
    boolean_t		found = false;
    
    do {
        
        dict = IOService::resourceMatching( property );
        if( !dict)
            continue;
        match = IOService::waitForMatchingService( dict, timeout );
        if ( match)
            found = true;
        
    } while( false );
    
    if( dict)
        dict->release();
    if( match)
        match->release();
    
    return( found );
}

boolean_t
IOCatalogueMatchingDriversPresent( const char * property )
{
    OSDictionary *	dict = 0;
    OSOrderedSet *	set = 0;
    SInt32		generationCount = 0;
    boolean_t		found = false;
    
    do {
        
        dict = OSDictionary::withCapacity(1);
        if( !dict)
            continue;
        dict->setObject( property, kOSBooleanTrue );
        set = gIOCatalogue->findDrivers( dict, &generationCount );
        if ( set && (set->getCount() > 0))
            found = true;
        
    } while( false );
    
    if( dict)
        dict->release();
    if( set)
        set->release();
    
    return( found );
}

OSDictionary * IOBSDNameMatching( const char * name )
{
    OSDictionary *	dict;
    const OSSymbol *	str = 0;

    do {

	dict = IOService::serviceMatching( gIOServiceKey );
	if( !dict)
	    continue;
        str = OSSymbol::withCString( name );
	if( !str)
	    continue;
        dict->setObject( kIOBSDNameKey, (OSObject *) str );
        str->release();

        return( dict );

    } while( false );

    if( dict)
	dict->release();
    if( str)
	str->release();

    return( 0 );
}

OSDictionary * IOUUIDMatching( void )
{
    return IOService::resourceMatching( "boot-uuid-media" );
}

OSDictionary * IONetworkNamePrefixMatching( const char * prefix )
{
    OSDictionary *	 matching;
    OSDictionary *   propDict = 0;
    const OSSymbol * str      = 0;
	char networkType[128];
	
    do {
        matching = IOService::serviceMatching( "IONetworkInterface" );
        if ( matching == 0 )
            continue;

        propDict = OSDictionary::withCapacity(1);
        if ( propDict == 0 )
            continue;

        str = OSSymbol::withCString( prefix );
        if ( str == 0 )
            continue;

        propDict->setObject( "IOInterfaceNamePrefix", (OSObject *) str );
        str->release();
        str = 0;

		// see if we're contrained to netroot off of specific network type
		if(PE_parse_boot_argn( "network-type", networkType, 128 ))
		{
			str = OSSymbol::withCString( networkType );
			if(str)
			{
				propDict->setObject( "IONetworkRootType", str);
				str->release();
				str = 0;
			}
		}

        if ( matching->setObject( gIOPropertyMatchKey,
                                  (OSObject *) propDict ) != true )
            continue;

        propDict->release();
        propDict = 0;

        return( matching );

    } while ( false );

    if ( matching ) matching->release();
    if ( propDict ) propDict->release();
    if ( str      ) str->release();

    return( 0 );
}

static bool IORegisterNetworkInterface( IOService * netif )
{
    // A network interface is typically named and registered
    // with BSD after receiving a request from a user space
    // "namer". However, for cases when the system needs to
    // root from the network, this registration task must be
    // done inside the kernel and completed before the root
    // device is handed to BSD.

    IOService *    stack;
    OSNumber *     zero    = 0;
    OSString *     path    = 0;
    OSDictionary * dict    = 0;
    char *         pathBuf = 0;
    int            len;
    enum { kMaxPathLen = 512 };

    do {
        stack = IOService::waitForService(
                IOService::serviceMatching("IONetworkStack") );
        if ( stack == 0 ) break;

        dict = OSDictionary::withCapacity(3);
        if ( dict == 0 ) break;

        zero = OSNumber::withNumber((UInt64) 0, 32);
        if ( zero == 0 ) break;

        pathBuf = (char *) IOMalloc( kMaxPathLen );
        if ( pathBuf == 0 ) break;

        len = kMaxPathLen;
        if ( netif->getPath( pathBuf, &len, gIOServicePlane )
             == false ) break;

        path = OSString::withCStringNoCopy( pathBuf );
        if ( path == 0 ) break;

        dict->setObject( "IOInterfaceUnit", zero );
        dict->setObject( kIOPathMatchKey,   path );

        stack->setProperties( dict );
    }
    while ( false );

    if ( zero ) zero->release();
    if ( path ) path->release();
    if ( dict ) dict->release();
    if ( pathBuf ) IOFree(pathBuf, kMaxPathLen);

	return ( netif->getProperty( kIOBSDNameKey ) != 0 );
}

OSDictionary * IOOFPathMatching( const char * path, char * buf, int maxLen )
{
    OSDictionary *	matching;
    OSString *		str;
    char *		comp;
    int			len;

    do {

	len = strlen( kIODeviceTreePlane ":" );
	maxLen -= len;
	if( maxLen <= 0)
	    continue;

	strlcpy( buf, kIODeviceTreePlane ":", len + 1 );
	comp = buf + len;

	len = strlen( path );
	maxLen -= len;
	if( maxLen <= 0)
	    continue;
	strlcpy( comp, path, len + 1 );

	matching = OSDictionary::withCapacity( 1 );
	if( !matching)
	    continue;

	str = OSString::withCString( buf );
	if( !str)
	    continue;
        matching->setObject( kIOPathMatchKey, str );
	str->release();

	return( matching );

    } while( false );

    if( matching)
        matching->release();

    return( 0 );
}

static int didRam = 0;
static int rootMountTries = 0;

kern_return_t IOFindBSDRoot( char * rootName, unsigned int rootNameSize,
				dev_t * root, u_int32_t * oflags )
{
    mach_timespec_t	t;
    IOService *		service;
    IORegistryEntry *	regEntry;
    OSDictionary *	matching = 0;
    OSString *		iostr;
    OSNumber *		off;
    OSData *		data = 0;

    UInt32		flags = 0;
    int			mnr, mjr;
    const char *        mediaProperty = 0;
    char *		rdBootVar;
    enum {		kMaxPathBuf = 512, kMaxBootVar = 128 };
    char *		str;
    const char *	look = 0;
    int			len;
    bool		debugInfoPrintedOnce = false;
    bool		autoMatching = false;
    const char * 	uuidStr = NULL;

    static int		mountAttempts = 0;
				
    int xchar, dchar;
                                    

    if( mountAttempts++)
	IOSleep( 5 * 1000 );

    str = (char *) IOMalloc( kMaxPathBuf + kMaxBootVar );
    if( !str)
	return( kIOReturnNoMemory );
    rdBootVar = str + kMaxPathBuf;

    if (!PE_parse_boot_argn("rd", rdBootVar, kMaxBootVar )
     && !PE_parse_boot_argn("rootdev", rdBootVar, kMaxBootVar ))
	rdBootVar[0] = 0;

    do {
	if( (regEntry = IORegistryEntry::fromPath( "/chosen", gIODTPlane ))) {
	    di_root_ramfile(regEntry);
            data = OSDynamicCast(OSData, regEntry->getProperty( "root-matching" ));
            if (data) {
               matching = OSDynamicCast(OSDictionary, OSUnserializeXML((char *)data->getBytesNoCopy()));
                if (matching) {
                    continue;
                }
            }

	    data = (OSData *) regEntry->getProperty( "boot-uuid" );
	    if( data) {
		uuidStr = (const char*)data->getBytesNoCopy();
		OSString *uuidString = OSString::withCString( uuidStr );

		// match the boot-args boot-uuid processing below
		if( uuidString) {
		    IOLog("rooting via boot-uuid from /chosen: %s\n", uuidStr);
		    IOService::publishResource( "boot-uuid", uuidString );
		    uuidString->release();
		    matching = IOUUIDMatching();
		    mediaProperty = "boot-uuid-media";
		    regEntry->release();
		    continue;
		} else {
		    uuidStr = NULL;
		}
	    }
	    regEntry->release();
	}
    } while( false );

//
//	See if we have a RAMDisk property in /chosen/memory-map.  If so, make it into a device.
//	It will become /dev/mdx, where x is 0-f. 
//

	if(!didRam) {												/* Have we already build this ram disk? */
		didRam = 1;												/* Remember we did this */
		if((regEntry = IORegistryEntry::fromPath( "/chosen/memory-map", gIODTPlane ))) {	/* Find the map node */
			data = (OSData *)regEntry->getProperty("RAMDisk");	/* Find the ram disk, if there */
			if(data) {											/* We found one */
				UInt32		*ramdParms = 0;
				ramdParms = (UInt32 *)data->getBytesNoCopy();	/* Point to the ram disk base and size */
				(void)mdevadd(-1, ml_static_ptovirt(ramdParms[0]) >> 12, ramdParms[1] >> 12, 0);	/* Initialize it and pass back the device number */
			}
			regEntry->release();								/* Toss the entry */
		}
#if defined(BOARD_CONFIG_ARMPBA8)
        /* PC-only lab storage. QEMU's extra low RAM backs an image; the
         * allocator still receives the original 512 MiB high-RAM bank.
         * This is NOT an HD2 SD driver or a 512 MiB total-VM-memory claim. */
        unsigned int labRootMiB = 0;
        if (PE_parse_boot_argn("ios7lab_root_mb", &labRootMiB,
                             sizeof(labRootMiB)) && labRootMiB) {
            if (labRootMiB < 24 || labRootMiB > 480 || (labRootMiB & 7))
                panic("IOS7LAB invalid storage image size");
            vm_offset_t labVA = 0;
            vm_size_t labBytes = labRootMiB * 1024U * 1024U;
            kern_return_t labResult = kmem_alloc_pageable(kernel_map, &labVA, labBytes);
            if (labResult != KERN_SUCCESS || !labVA)
                panic("IOS7LAB cannot reserve storage VA");
            pmap_map(labVA, 0x20000000U, 0x20000000U + labBytes,
                     VM_PROT_READ | VM_PROT_WRITE,
                     VM_MEM_COHERENT | VM_MEM_NOT_CACHEABLE | VM_MEM_GUARDED);
            if (pmap_extract(kernel_pmap, labVA) != 0x20000000U ||
                pmap_extract(kernel_pmap, labVA + labBytes - PAGE_SIZE) !=
                    0x20000000U + labBytes - PAGE_SIZE)
                panic("IOS7LAB storage mapping mismatch");
            const unsigned char *labHeader = (const unsigned char *)(labVA + 1024);
            if (labHeader[0] != 'H' || (labHeader[1] != '+' && labHeader[1] != 'X'))
                panic("IOS7LAB external image is not HFS+/HFSX");
            dev_t labDevice = mdevadd(1, ((uint64_t)labVA) >> 12, labBytes >> 12, 0);
            if (labDevice < 0)
                panic("IOS7LAB cannot register md1");
            IOLog("IOS7LAB external image: pa=0x20000000 va=0x%lx bytes=0x%lx md1; managed RAM unchanged\n",
                  (unsigned long)labVA, (unsigned long)labBytes);
        }
#endif
	}
	
//
//	Now check if we are trying to root on a memory device
//

	if((rdBootVar[0] == 'm') && (rdBootVar[1] == 'd') && (rdBootVar[3] == 0)) {
		dchar = xchar = rdBootVar[2];							/* Get the actual device */
		if((xchar >= '0') && (xchar <= '9')) xchar = xchar - '0';	/* If digit, convert */
		else {
			xchar = xchar & ~' ';								/* Fold to upper case */
			if((xchar >= 'A') && (xchar <= 'F')) {				/* Is this a valid digit? */
				xchar = (xchar & 0xF) + 9;						/* Convert the hex digit */
				dchar = dchar | ' ';							/* Fold to lower case */
			}
			else xchar = -1;									/* Show bogus */
		}
		if(xchar >= 0) {										/* Do we have a valid memory device name? */
			*root = mdevlookup(xchar);							/* Find the device number */
			if(*root >= 0) {									/* Did we find one? */

				rootName[0] = 'm';								/* Build root name */
				rootName[1] = 'd';								/* Build root name */
				rootName[2] = dchar;							/* Build root name */
				rootName[3] = 0;								/* Build root name */
				IOLog("BSD root: %s, major %d, minor %d\n", rootName, major(*root), minor(*root));
				*oflags = 0;									/* Show that this is not network */
				goto iofrootx;									/* Join common exit... */
			}
			panic("IOFindBSDRoot: specified root memory device, %s, has not been configured\n", rdBootVar);	/* Not there */
		}
	}

      if( (!matching) && rdBootVar[0] ) {
	// by BSD name
	look = rdBootVar;
	if( look[0] == '*')
	    look++;
    
	if ( strncmp( look, "en", strlen( "en" )) == 0 ) {
	    matching = IONetworkNamePrefixMatching( "en" );
	} else if ( strncmp( look, "uuid", strlen( "uuid" )) == 0 ) {
            char *uuid;
            OSString *uuidString;

            uuid = (char *)IOMalloc( kMaxBootVar );
                  
            if ( uuid ) {
                if (!PE_parse_boot_argn( "boot-uuid", uuid, kMaxBootVar )) {
                    panic( "rd=uuid but no boot-uuid=<value> specified" ); 
                } 
                uuidString = OSString::withCString( uuid );
                if ( uuidString ) {
                    IOService::publishResource( "boot-uuid", uuidString );
                    uuidString->release();
                    IOLog( "\nWaiting for boot volume with UUID %s\n", uuid );
                    matching = IOUUIDMatching();
                    mediaProperty = "boot-uuid-media";
                }
                IOFree( uuid, kMaxBootVar );
            }
	} else {
	    matching = IOBSDNameMatching( look );
	}
    }

    if( !matching) {
	OSString * astring;
	// Match any HFS media
	
        matching = IOService::serviceMatching( "IOMedia" );
        astring = OSString::withCStringNoCopy("Apple_HFS");
        if ( astring ) {
            matching->setObject("Content", astring);
            astring->release();
        }
        autoMatching = true;
    }

    if( true && matching) {
        OSSerialize * s = OSSerialize::withCapacity( 5 );

        if( matching->serialize( s )) {
            IOLog( "Waiting on %s\n", s->text() );
            s->release();
        }
    }

    /* Dempsey: timer deadline wakeups are unreliable on this port, and
     * waitForMatchingService() sleeps on a deadline (even with timeout 0),
     * which never wakes up here.  Poll the registry directly instead and
     * use IOSleep(), which is a pure spin (delay_for_interval) on this
     * port. */
    do {
#if defined(BOARD_CONFIG_QSD8250_LEO) || defined(BOARD_CONFIG_MSM8226_DEMPSEY)
        ios7leo_root_file_status();
#endif
#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)
        dempsey_publish_storage_nodes();
        dempsey_force_media_match();
        dempsey_update_diag();
#endif
        service = 0;
#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)
        /* Dempsey: the catalogue's matchInternal() checks the provider class by name
         * through the OSMetaClass registry.  If that registry is empty the
         * standard getMatchingServices() path can never return a media, so
         * walk the plane ourselves while auto-matching.  The generic match
         * is not used while auto-matching: it can only return media whose
         * content hint is unknown, and the card that carries the root file
         * is such a media - mounting it as the root can never work. */
        if (autoMatching) {
            service = (IOService *) dempsey_find_root_media();
        } else
#endif
        {
            OSIterator *iter = IOService::getMatchingServices( matching );

            if( iter ) {
                service = (IOService *) iter->getNextObject();
                if( service )
                    service->retain();
                iter->release();
            }
        }
        rootMountTries++;

        if( service ) {
            break;
        }

        /* The card may hold a whole-disk HFS+ volume (no MBR), or a
         * partition whose Content property was not set.  After a few
         * tries with Content=Apple_HFS, retry with any leaf IOMedia and
         * let the VFS probe decide. */
        if( autoMatching && (rootMountTries == 5) ) {
#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)
            /* On Dempsey the search walks the registry itself and does not
             * use the catalogue, so say what is actually missing: the media
             * that carries the root volume is created by the root file
             * mapper, and its phase tells whether it is still looking for
             * the volume or has already given up. */
            IOLog("IOFindBSDRoot: no Apple_HFS media yet, root file mapper "
                  "phase=%u locator error=%d, waiting\n",
                  ios7leo_root_file_phase(), ios7leo_root_file_locator_error());
#else
            IOLog("IOFindBSDRoot: no Apple_HFS media, "
                  "retrying any leaf IOMedia\n");
            matching->release();
            matching = IOService::serviceMatching( "IOMedia" );
            if( matching )
                matching->setObject("Leaf", kOSBooleanTrue);
#endif
        }

#if !defined(BOARD_CONFIG_MSM8226_DEMPSEY)
        /* A raw HFS+ image written to the whole card has neither an MBR nor
         * a Leaf property.  Drop the filters entirely and let the VFS probe
         * the whole-disk media. */
        if( autoMatching && (rootMountTries == 8) ) {
            IOLog("IOFindBSDRoot: no leaf media, retrying any IOMedia\n");
            matching->release();
            matching = IOService::serviceMatching( "IOMedia" );
        }
#endif

#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)
        if( rootMountTries == 3 )
            dempsey_dump_media();
        
        /* Print diagnostic state every poll */
        IOLog("IOFindBSDRoot: poll %d: sdcc2=%d storage=%d media=%d match=%d gm=%x "
              "m=%x/%x/%x/%x/%x c=%u/%u/%u sec=%04x/%02x,%02x,%02x,%02x rd=%u ctor=%d/%d "
              "startio=%x mc=%u/%u/%u pre=%u post=%u st=%x/%x dict=%x res=%x k=%u lk=%u/%u\n",
              rootMountTries,
              dempsey_sdcc2_state(), dempsey_storage_stage(),
              dempsey_media_state(), dempsey_match_stage(),
              dempsey_match_gm(),
              g_dempsey_meta_media, g_dempsey_meta_bsd,
              g_dempsey_meta_scheme, g_dempsey_meta_blk,
              g_dempsey_meta_pe,
              g_dempsey_media_total, g_dempsey_media_matched,
              g_dempsey_media_bsd,
              g_dempsey_sector0_sig, (g_dempsey_sector0_types >> 24) & 0xff,
              (g_dempsey_sector0_types >> 16) & 0xff,
              (g_dempsey_sector0_types >> 8) & 0xff,
              g_dempsey_sector0_types & 0xff,
              g_dempsey_read_count,
              gDempseyAppleARMPECtorRan, gDempseyARMCPUctorRan,
              g_dempsey_startio_meta,
              g_dempsey_mc_seen, g_dempsey_mc_added, g_dempsey_mc_nostalled,
              g_dempsey_mc_pre, g_dempsey_mc_post,
              g_dempsey_mc_stalled_count, g_dempsey_mc_stalled_result,
              g_dempsey_mc_dict_count, g_dempsey_mc_result,
              g_dempsey_mc_kext, g_dempsey_mc_lookup_calls,
              g_dempsey_mc_lookup_hits);
#endif

        /* Give up after ROOTDEVICETIMEOUT polls; each poll spins for one second.
 * For Dempsey, use the longer DEMPSEY_ROOT_TIMEOUT. */
#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)
        if( rootMountTries >= DEMPSEY_ROOT_TIMEOUT ) {
            unsigned probeLba=0,probeCount=0;
            unsigned head0=0,head1=0,head2=0,head3=0;
            int probeError=0;
            char census[256];
            char note[128];
            ios7leo_root_file_probe_info(&probeLba,&probeCount,&probeError,
                                         &head0,&head1,&head2,&head3);
            ios7leo_root_file_census(census,sizeof(census));
            ios7leo_root_file_note(note,sizeof(note));
            panic("Gave up trying to mount root (no timer) "
                  "sdcc2=%d storage=%d media=%d match=%d gm=%x "
                  "m=%x/%x/%x/%x/%x c=%u/%u/%u sec=%04x/%02x,%02x,%02x,%02x rd=%u ctor=%d/%d "
                  "startio=%x mc=%u/%u/%u pre=%u post=%u st=%x/%x dict=%x res=%x k=%u lk=%u/%u "
                  "rootfile-phase=%u rootfile-locator-error=%d "
                  "probe=%u/%u/%02x%02x%02x%02x census=%s note=%s",
                  dempsey_sdcc2_state(), dempsey_storage_stage(),
                  dempsey_media_state(), dempsey_match_stage(),
                  dempsey_match_gm(),
                  g_dempsey_meta_media, g_dempsey_meta_bsd,
                  g_dempsey_meta_scheme, g_dempsey_meta_blk,
                  g_dempsey_meta_pe,
                  g_dempsey_media_total, g_dempsey_media_matched,
                  g_dempsey_media_bsd,
                  g_dempsey_sector0_sig, (g_dempsey_sector0_types >> 24) & 0xff,
                  (g_dempsey_sector0_types >> 16) & 0xff,
                  (g_dempsey_sector0_types >> 8) & 0xff,
                  g_dempsey_sector0_types & 0xff,
                  g_dempsey_read_count,
                  gDempseyAppleARMPECtorRan, gDempseyARMCPUctorRan,
                  g_dempsey_startio_meta,
                  g_dempsey_mc_seen, g_dempsey_mc_added, g_dempsey_mc_nostalled,
                  g_dempsey_mc_pre, g_dempsey_mc_post,
                  g_dempsey_mc_stalled_count, g_dempsey_mc_stalled_result,
                  g_dempsey_mc_dict_count, g_dempsey_mc_result,
                  g_dempsey_mc_kext, g_dempsey_mc_lookup_calls,
                  g_dempsey_mc_lookup_hits,
                  ios7leo_root_file_phase(), ios7leo_root_file_locator_error(),
                  probeLba,probeCount,head0,head1,head2,head3,census,note);
        }
#else
        if( rootMountTries >= ROOTDEVICETIMEOUT ) {
            panic("Gave up trying to mount root (no timer)");
        }
#endif

        PE_display_icon( 0, "noroot");
        IOLog( "Still waiting for root device (poll %d)\n", rootMountTries );
        if( !debugInfoPrintedOnce) {
            debugInfoPrintedOnce = true;
            IOLog("\nService plane:\n");
            IOPrintPlane( gIOServicePlane );
            if( gIOKitDebug & kIOLogDTree) {
                IOLog("\nDT plane:\n");
                IOPrintPlane( gIODTPlane );
            }
            if( gIOKitDebug & kIOLogMemory)
                IOPrintMemory();
        }

        IOSleep( 1000 );  /* spin for one second */

    } while( true );

    if ( service && mediaProperty ) {
        service = (IOService *)service->getProperty(mediaProperty);
    }

    mjr = 0;
    mnr = 0;

    // If the IOService we matched to is a subclass of IONetworkInterface,
    // then make sure it has been registered with BSD and has a BSD name
    // assigned.

    if ( service
    &&   service->metaCast( "IONetworkInterface" )
    &&   !IORegisterNetworkInterface( service ) )
    {
        service = 0;
    }

    if( service) {

	len = kMaxPathBuf;
	service->getPath( str, &len, gIOServicePlane );
	IOLog( "Got boot device = %s\n", str );

	iostr = (OSString *) service->getProperty( kIOBSDNameKey );
	if( iostr)
	    strlcpy( rootName, iostr->getCStringNoCopy(), rootNameSize );
	off = (OSNumber *) service->getProperty( kIOBSDMajorKey );
	if( off)
	    mjr = off->unsigned32BitValue();
	off = (OSNumber *) service->getProperty( kIOBSDMinorKey );
	if( off)
	    mnr = off->unsigned32BitValue();

	if( service->metaCast( "IONetworkInterface" ))
	    flags |= 1;

    } else {

	IOLog( "Wait for root failed\n" );
        strlcpy( rootName, "en0", rootNameSize );
        flags |= 1;
    }

    IOLog( "BSD root: %s", rootName );
    if( mjr)
	IOLog(", major %d, minor %d\n", mjr, mnr );
    else
	IOLog("\n");

#if defined(BOARD_CONFIG_QSD8250_LEO) || defined(BOARD_CONFIG_MSM8226_DEMPSEY)
    if (service && mjr && iostr) {
        OSString *tag = OSDynamicCast(OSString, service->getProperty("IOS7LeoRootFile"));
        if (tag && tag->isEqualTo("IOS7/ROOTFS.HFS"))
            ios7leo_root_file_selected(rootName, mjr, mnr);
    }
#endif
    *root = makedev( mjr, mnr );
    *oflags = flags;

    IOFree( str,  kMaxPathBuf + kMaxBootVar );

iofrootx:
    if( (gIOKitDebug & (kIOLogDTree | kIOLogServiceTree | kIOLogMemory)) && !debugInfoPrintedOnce) {
#if 0
	IOService::getPlatform()->waitQuiet();
#endif
        if( gIOKitDebug & kIOLogDTree) {
            IOLog("\nDT plane:\n");
            IOPrintPlane( gIODTPlane );
        }
        if( gIOKitDebug & kIOLogServiceTree) {
            IOLog("\nService plane:\n");
            IOPrintPlane( gIOServicePlane );
        }
        if( gIOKitDebug & kIOLogMemory)
            IOPrintMemory();
    }

    return( kIOReturnSuccess );
}

void IOSecureBSDRoot(const char * rootName)
{
#if CONFIG_EMBEDDED
    IOReturn         result;
    IOPlatformExpert *pe;
    const OSSymbol   *functionName = OSSymbol::withCStringNoCopy("SecureRootName");
    
    while ((pe = IOService::getPlatform()) == 0) IOSleep(1 * 1000);
    
    // Returns kIOReturnNotPrivileged is the root device is not secure.
    // Returns kIOReturnUnsupported if "SecureRootName" is not implemented.
    result = pe->callPlatformFunction(functionName, false, (void *)rootName, (void *)0, (void *)0, (void *)0);
    
    functionName->release();
    
    if (result == kIOReturnNotPrivileged) mdevremoveall();
#endif
}

void *
IOBSDRegistryEntryForDeviceTree(char * path)
{
    return (IORegistryEntry::fromPath(path, gIODTPlane));
}

void
IOBSDRegistryEntryRelease(void * entry)
{
    IORegistryEntry * regEntry = (IORegistryEntry *)entry;

    if (regEntry)
	regEntry->release();
    return;
}

const void *
IOBSDRegistryEntryGetData(void * entry, char * property_name, 
			  int * packet_length)
{
    OSData *		data;
    IORegistryEntry * 	regEntry = (IORegistryEntry *)entry;

    data = (OSData *) regEntry->getProperty(property_name);
    if (data) {
	*packet_length = data->getLength();
        return (data->getBytesNoCopy());
    }
    return (NULL);
}

kern_return_t IOBSDGetPlatformUUID( uuid_t uuid, mach_timespec_t timeout )
{
    IOService * resources;
    OSString *  string;

    resources = IOService::waitForService( IOService::resourceMatching( kIOPlatformUUIDKey ), ( timeout.tv_sec || timeout.tv_nsec ) ? &timeout : 0 );
    if ( resources == 0 ) return KERN_OPERATION_TIMED_OUT;

    string = ( OSString * ) IOService::getPlatform( )->getProvider( )->getProperty( kIOPlatformUUIDKey );
    if ( string == 0 ) return KERN_NOT_SUPPORTED;

    uuid_parse( string->getCStringNoCopy( ), uuid );

    return KERN_SUCCESS;
}

kern_return_t IOBSDGetPlatformSerialNumber( char *serial_number_str, u_int32_t len )
{
    OSDictionary * platform_dict;
    IOService *platform;
    OSString *  string;

    if (len < 1) {
	    return 0;
    }
    serial_number_str[0] = '\0';

    platform_dict = IOService::serviceMatching( "IOPlatformExpertDevice" );
    if (platform_dict == NULL) {
	    return KERN_NOT_SUPPORTED;
    }

    platform = IOService::waitForService( platform_dict );
    if (platform) {
	    string = ( OSString * ) platform->getProperty( kIOPlatformSerialNumberKey );
	    if ( string == 0 ) {
		    return KERN_NOT_SUPPORTED;
	    } else {
		    strlcpy( serial_number_str, string->getCStringNoCopy( ), len );
	    }
    }
    
    return KERN_SUCCESS;
}

dev_t IOBSDGetMediaWithUUID( const char *uuid_cstring, char *bsd_name, int bsd_name_len, int timeout)
{
    dev_t dev = 0;
    OSDictionary *dictionary;
    OSString *uuid_string;

    if (bsd_name_len < 1) {
	return 0;
    }
    bsd_name[0] = '\0';
    
    dictionary = IOService::serviceMatching( "IOMedia" );
    if( dictionary ) {
	uuid_string = OSString::withCString( uuid_cstring );
	if( uuid_string ) {
	    IOService *service;
	    mach_timespec_t tv = { timeout, 0 };    // wait up to "timeout" seconds for the device

	    dictionary->setObject( "UUID", uuid_string );
	    dictionary->retain();
	    service = IOService::waitForService( dictionary, &tv );
	    if( service ) {
		OSNumber *dev_major = (OSNumber *) service->getProperty( kIOBSDMajorKey );
		OSNumber *dev_minor = (OSNumber *) service->getProperty( kIOBSDMinorKey );
		OSString *iostr = (OSString *) service->getProperty( kIOBSDNameKey );

		if( iostr)
		    strlcpy( bsd_name, iostr->getCStringNoCopy(), bsd_name_len );

		if ( dev_major && dev_minor )
		    dev = makedev( dev_major->unsigned32BitValue(), dev_minor->unsigned32BitValue() );
	    }
	    uuid_string->release();
	}
	dictionary->release();
    }

    return dev;
}


void IOBSDIterateMediaWithContent(const char *content_uuid_cstring, int (*func)(const char *bsd_dev_name, const char *uuid_str, void *arg), void *arg)
{
    OSDictionary *dictionary;
    OSString *content_uuid_string;

    dictionary = IOService::serviceMatching( "IOMedia" );
    if( dictionary ) {
	content_uuid_string = OSString::withCString( content_uuid_cstring );
	if( content_uuid_string ) {
	    IOService *service;
	    OSIterator *iter;

	    dictionary->setObject( "Content", content_uuid_string );
	    dictionary->retain();

	    iter = IOService::getMatchingServices(dictionary);
	    while (iter && (service = (IOService *)iter->getNextObject())) {
		    if( service ) {
			    OSString *iostr = (OSString *) service->getProperty( kIOBSDNameKey );
			    OSString *uuidstr = (OSString *) service->getProperty( "UUID" );
			    const char *uuid;

			    if( iostr) {
				    if (uuidstr) {
					    uuid = uuidstr->getCStringNoCopy();
				    } else {
					    uuid = "00000000-0000-0000-0000-000000000000";
				    }

				    // call the callback
				    if (func && func(iostr->getCStringNoCopy(), uuid, arg) == 0) {
					    break;
				    }
			    }
		    }
	    }
	    if (iter)
		    iter->release();
	    
	    content_uuid_string->release();
	}
	dictionary->release();
    }
}


int IOBSDIsMediaEjectable( const char *cdev_name )
{
    int ret = 0;
    OSDictionary *dictionary;
    OSString *dev_name;

    if (strncmp(cdev_name, "/dev/", 5) == 0) {
	    cdev_name += 5;
    }

    dictionary = IOService::serviceMatching( "IOMedia" );
    if( dictionary ) {
	dev_name = OSString::withCString( cdev_name );
	if( dev_name ) {
	    IOService *service;
	    mach_timespec_t tv = { 5, 0 };    // wait up to "timeout" seconds for the device

	    dictionary->setObject( kIOBSDNameKey, dev_name );
	    dictionary->retain();
	    service = IOService::waitForService( dictionary, &tv );
	    if( service ) {
		OSBoolean *ejectable = (OSBoolean *) service->getProperty( "Ejectable" );

		if( ejectable ) {
			ret = (int)ejectable->getValue();
		}

	    }
	    dev_name->release();
	}
	dictionary->release();
    }

    return ret;
}

} /* extern "C" */
