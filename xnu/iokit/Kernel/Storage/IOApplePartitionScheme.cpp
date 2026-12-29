/*
 * Copyright (c) 1998-2009 Apple Inc. All rights reserved.
 *
 * @APPLE_LICENSE_HEADER_START@
 *
 * This file contains Original Code and/or Modifications of Original Code
 * as defined in and that are subject to the Apple Public Source License
 * Version 2.0 (the 'License'). You may not use this file except in
 * compliance with the License. Please obtain a copy of the License at
 * http://www.opensource.apple.com/apsl/ and read it before using this
 * file.
 *
 * The Original Code and all software distributed under the License are
 * distributed on an 'AS IS' basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT.
 * Please see the License for the specific language governing rights and
 * limitations under the License.
 *
 * @APPLE_LICENSE_HEADER_END@
 */

/*
 * Minimal Apple Partition Map (APM) support for the Dempsey bring-up.
 * The on-disk structures are big-endian; all fields are converted before
 * use.  Partition block addresses are expressed in units of the map's own
 * sbBlkSize, which is independent of the media's preferred block size.
 */

#include <IOKit/assert.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/storage/IOApplePartitionScheme.h>
#include <libkern/OSByteOrder.h>

#define super IOPartitionScheme
OSDefineMetaClassAndStructors(IOApplePartitionScheme, IOPartitionScheme);

bool IOApplePartitionScheme::init(OSDictionary * properties)
{
    if ( super::init(properties) == false )  return false;

    _partitions = 0;

    return true;
}

void IOApplePartitionScheme::free()
{
    if ( _partitions )  _partitions->release();

    super::free();
}

IOService * IOApplePartitionScheme::probe(IOService * provider, SInt32 * score)
{
    assert(OSDynamicCast(IOMedia, provider));

    if ( super::probe(provider, score) == 0 )  return 0;

    _partitions = scan(score);

    if ( _partitions && _partitions->getCount() == 0 )
    {
        _partitions->release();
        _partitions = 0;
    }

    return ( _partitions ) ? this : 0;
}

bool IOApplePartitionScheme::start(IOService * provider)
{
    IOMedia *    partition;
    OSIterator * partitionIterator;

    assert(_partitions);

    if ( super::start(provider) == false )  return false;

    partitionIterator = OSCollectionIterator::withCollection(_partitions);
    if ( partitionIterator == 0 )  return false;

    while ( (partition = (IOMedia *) partitionIterator->getNextObject()) )
    {
        if ( partition->attach(this) )
        {
            IOLog("IOApplePartitionScheme: publishing %s\n",
                  partition->getName() ? partition->getName() : "partition");
            attachMediaObjectToDeviceTree(partition);

            partition->registerService();
        }
    }

    partitionIterator->release();

    return true;
}

void IOApplePartitionScheme::stop(IOService * provider)
{
    IOMedia *    partition;
    OSIterator * partitionIterator;

    assert(_partitions);

    partitionIterator = OSCollectionIterator::withCollection(_partitions);

    if ( partitionIterator )
    {
        while ( (partition = (IOMedia *) partitionIterator->getNextObject()) )
        {
            detachMediaObjectFromDeviceTree(partition);
        }

        partitionIterator->release();
    }

    super::stop(provider);
}

IOReturn IOApplePartitionScheme::requestProbe(IOOptionBits options)
{
    OSSet * partitions    = 0;
    OSSet * partitionsNew;
    SInt32  score         = 0;

    partitionsNew = scan( &score );

    if ( partitionsNew )
    {
        if ( lockForArbitration( false ) )
        {
            partitions = juxtaposeMediaObjects( _partitions, partitionsNew );

            if ( partitions )
            {
                _partitions->release( );
                _partitions = partitions;
            }

            unlockForArbitration( );
        }

        partitionsNew->release( );
    }

    return partitions ? kIOReturnSuccess : kIOReturnError;
}

OSSet * IOApplePartitionScheme::scan(SInt32 * score)
{
    IOBufferMemoryDescriptor * buffer           = 0;
    UInt32                     bufferSize       = 0;
    UInt32                     partitionBlockSize = 0;
    UInt32                     mapEntries       = 0;
    UInt32                     index;
    Block0 *                   block0           = 0;
    DPME *                     dpme             = 0;
    IOMedia *                  media            = getProvider();
    UInt64                     mediaBlockSize   = media->getPreferredBlockSize();
    bool                       mediaIsOpen      = false;
    OSSet *                    partitions       = 0;
    IOReturn                   status           = kIOReturnError;

    if ( media->isFormatted() == false )  goto scanErr;
    if ( mediaBlockSize == 0 || (mediaBlockSize & (mediaBlockSize - 1)) )  goto scanErr;

    IOLog("IOApplePartitionScheme: scan %s size=%llu blk=%llu\n",
          media->getName() ? media->getName() : "media",
          (unsigned long long)media->getSize(),
          (unsigned long long)mediaBlockSize);

    // Read block zero to obtain the Apple driver descriptor map.

    bufferSize = IORound(sizeof(Block0), mediaBlockSize);
    buffer     = IOBufferMemoryDescriptor::withCapacity(
                                       /* capacity      */ bufferSize,
                                       /* withDirection */ kIODirectionIn );
    if ( buffer == 0 )  goto scanErr;

    mediaIsOpen = open(this, 0, kIOStorageAccessReader);
    if ( mediaIsOpen == false )  goto scanErr;

    status = media->read(this, 0, buffer);
    if ( status != kIOReturnSuccess )  goto scanErr;

    block0 = (Block0 *) buffer->getBytesNoCopy();

    if ( OSSwapBigToHostInt16(block0->sbSig) != BLOCK0_SIGNATURE )  goto scanErr;

    partitionBlockSize = OSSwapBigToHostInt16(block0->sbBlkSize);

    IOLog("IOApplePartitionScheme: sbSig=0x%04x blkSize=%u blkCount=%u\n",
          (unsigned)OSSwapBigToHostInt16(block0->sbSig),
          (unsigned)partitionBlockSize,
          (unsigned)OSSwapBigToHostInt32(block0->sbBlkCount));

    if ( partitionBlockSize < sizeof(DPME) )  goto scanErr;
    if ( (partitionBlockSize & (partitionBlockSize - 1)) )  goto scanErr;
    if ( (partitionBlockSize % mediaBlockSize) )  goto scanErr;
    if ( (UInt64)partitionBlockSize > media->getSize() )  goto scanErr;

    // Reuse the buffer for partition map entries.

    buffer->release();
    buffer = 0;

    bufferSize = IORound(sizeof(DPME), partitionBlockSize);
    buffer     = IOBufferMemoryDescriptor::withCapacity(
                                       /* capacity      */ bufferSize,
                                       /* withDirection */ kIODirectionIn );
    if ( buffer == 0 )  goto scanErr;

    status = media->read(this, partitionBlockSize, buffer);
    if ( status != kIOReturnSuccess )  goto scanErr;

    dpme = (DPME *) buffer->getBytesNoCopy();

    if ( OSSwapBigToHostInt16(dpme->dpme_signature) != DPME_SIGNATURE )  goto scanErr;

    mapEntries = OSSwapBigToHostInt32(dpme->dpme_map_entries);
    if ( mapEntries == 0 || mapEntries > 128 )  goto scanErr;

    partitions = OSSet::withCapacity(4);
    if ( partitions == 0 )  goto scanErr;

    for ( index = 1; index <= mapEntries; index++ )
    {
        status = media->read(this, (UInt64)index * partitionBlockSize, buffer);
        if ( status != kIOReturnSuccess )  goto scanErr;

        dpme = (DPME *) buffer->getBytesNoCopy();

        if ( OSSwapBigToHostInt16(dpme->dpme_signature) != DPME_SIGNATURE )
            continue;

        {
            char dbgType[DPISTRLEN + 1];
            memcpy(dbgType, dpme->dpme_type, DPISTRLEN);
            dbgType[DPISTRLEN] = 0;
            IOLog("IOApplePartitionScheme: entry %u type=%s start=%u "
                  "count=%u flags=0x%08x\n",
                  (unsigned)index, dbgType,
                  (unsigned)OSSwapBigToHostInt32(dpme->dpme_pblock_start),
                  (unsigned)OSSwapBigToHostInt32(dpme->dpme_pblocks),
                  (unsigned)OSSwapBigToHostInt32(dpme->dpme_flags));
        }

        if ( isPartitionCorrupt(dpme, index, partitionBlockSize) )
            goto scanErr;

        if ( isPartitionInvalid(dpme, index, partitionBlockSize) )
            continue;

        IOMedia * newMedia = instantiateMediaObject(dpme, index,
                                                    partitionBlockSize);
        if ( newMedia )
        {
            partitions->setObject(newMedia);
            newMedia->release();
        }
    }

    close(this);
    buffer->release();

    return partitions;

scanErr:

    if ( mediaIsOpen )  close(this);
    if ( partitions )   partitions->release();
    if ( buffer )       buffer->release();

    return 0;
}

bool IOApplePartitionScheme::isPartitionCorrupt( dpme * partition,
                                                 UInt32 partitionID,
                                                 UInt32 partitionBlockSize )
{
    return false;
}

bool IOApplePartitionScheme::isPartitionInvalid( dpme * partition,
                                                 UInt32 partitionID,
                                                 UInt32 partitionBlockSize )
{
    IOMedia * media          = getProvider();
    UInt64    mediaSize      = media->getSize();
    UInt32    flags          = OSSwapBigToHostInt32(partition->dpme_flags);
    UInt32    start          = OSSwapBigToHostInt32(partition->dpme_pblock_start);
    UInt32    count          = OSSwapBigToHostInt32(partition->dpme_pblocks);
    char      type[DPISTRLEN + 1];

    if ( (flags & (DPME_FLAGS_VALID | DPME_FLAGS_ALLOCATED)) !=
         (DPME_FLAGS_VALID | DPME_FLAGS_ALLOCATED) )
        return true;

    if ( start == 0 || count == 0 )
        return true;

    memcpy(type, partition->dpme_type, DPISTRLEN);
    type[DPISTRLEN] = 0;

    if ( strcmp(type, "Apple_Free") == 0 )
        return true;
    if ( strcmp(type, "Apple_partition_map") == 0 )
        return true;
    if ( strncmp(type, "Apple_Driver", 12) == 0 )
        return true;

    if ( (UInt64)start * partitionBlockSize >= mediaSize )
        return true;

    return false;
}

IOMedia * IOApplePartitionScheme::instantiateMediaObject(
                                                 dpme * partition,
                                                 UInt32 partitionID,
                                                 UInt32 partitionBlockSize )
{
    IOMedia * media          = getProvider();
    UInt64    mediaBlockSize = media->getPreferredBlockSize();
    UInt64    partitionBase  = (UInt64)OSSwapBigToHostInt32(
                                             partition->dpme_pblock_start) *
                                             partitionBlockSize;
    UInt64    partitionSize  = (UInt64)OSSwapBigToHostInt32(
                                             partition->dpme_pblocks) *
                                             partitionBlockSize;
    char      name[DPISTRLEN + 1];
    char      type[DPISTRLEN + 1];

    if ( partitionBase >= media->getSize() )
        return 0;

    if ( partitionBase + partitionSize > media->getSize() )
        partitionSize = media->getSize() - partitionBase;

    memcpy(name, partition->dpme_name, DPISTRLEN);
    name[DPISTRLEN] = 0;
    memcpy(type, partition->dpme_type, DPISTRLEN);
    type[DPISTRLEN] = 0;

    if ( name[0] == 0 )
        snprintf(name, sizeof(name), "Untitled %d", (int)partitionID);

    IOMedia * newMedia = instantiateDesiredMediaObject(partition, partitionID,
                                                       partitionBlockSize);

    if ( newMedia )
    {
        if ( newMedia->init(
                /* base               */ partitionBase,
                /* size               */ partitionSize,
                /* preferredBlockSize */ mediaBlockSize,
                /* attributes         */ media->getAttributes(),
                /* isWhole            */ false,
                /* isWritable         */ media->isWritable(),
                /* contentHint        */ type ) )
        {
            newMedia->setName(name);

            /* HFSX is the case-sensitive variant of HFS+; expose it under the
             * same Content hint so the ordinary Apple_HFS root matching path
             * (and dempsey_find_root_media) selects it without a delay. */
            if (strcmp(type, "Apple_HFSX") == 0)
                newMedia->setProperty(kIOMediaContentKey, "Apple_HFS");

            char location[12];
            snprintf(location, sizeof(location), "%d", (int)partitionID);
            newMedia->setLocation(location);

            newMedia->setProperty(kIOMediaPartitionIDKey, partitionID, 32);
        }
        else
        {
            newMedia->release();
            newMedia = 0;
        }
    }

    return newMedia;
}

IOMedia * IOApplePartitionScheme::instantiateDesiredMediaObject(
                                                 dpme * partition,
                                                 UInt32 partitionID,
                                                 UInt32 partitionBlockSize )
{
    return new IOMedia;
}

#ifndef __LP64__
bool IOApplePartitionScheme::attachMediaObjectToDeviceTree(IOMedia * media)
{
    return super::attachMediaObjectToDeviceTree(media);
}

void IOApplePartitionScheme::detachMediaObjectFromDeviceTree(IOMedia * media)
{
    super::detachMediaObjectFromDeviceTree(media);
}
#endif /* !__LP64__ */

OSMetaClassDefineReservedUnused(IOApplePartitionScheme,  0);
OSMetaClassDefineReservedUnused(IOApplePartitionScheme,  1);
OSMetaClassDefineReservedUnused(IOApplePartitionScheme,  2);
OSMetaClassDefineReservedUnused(IOApplePartitionScheme,  3);
OSMetaClassDefineReservedUnused(IOApplePartitionScheme,  4);
OSMetaClassDefineReservedUnused(IOApplePartitionScheme,  5);
OSMetaClassDefineReservedUnused(IOApplePartitionScheme,  6);
OSMetaClassDefineReservedUnused(IOApplePartitionScheme,  7);
OSMetaClassDefineReservedUnused(IOApplePartitionScheme,  8);
OSMetaClassDefineReservedUnused(IOApplePartitionScheme,  9);
OSMetaClassDefineReservedUnused(IOApplePartitionScheme, 10);
OSMetaClassDefineReservedUnused(IOApplePartitionScheme, 11);
OSMetaClassDefineReservedUnused(IOApplePartitionScheme, 12);
OSMetaClassDefineReservedUnused(IOApplePartitionScheme, 13);
OSMetaClassDefineReservedUnused(IOApplePartitionScheme, 14);
OSMetaClassDefineReservedUnused(IOApplePartitionScheme, 15);
