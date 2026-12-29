# hfs-locator-test

Host side regression test for the Dempsey root volume locator
(`xnu/iokit/Drivers/KernelBuiltIn/ARM/AppleARMPlatform/hfs_locator.c`).

The card of this board is a **raw flash of the root volume**: the HFS+ (or
HFSX) volume header sits at byte 1024 of the card and the volume covers the
card from its first sector.  There is no file system container on the card,
so the locator knows about HFS+ volumes only.

The locator runs inside the kernel and cannot be called from a test, so this
directory compiles the very same source file with the host compiler and
drives it with a synthetic volume and with a real card image.  For the card
image the sector count the card reports can be overridden, because a card
that reports fewer sectors than the image holds is the normal case (a 2 GiB
card cannot hold a 2 GiB + 1 MiB image).

## Build

    cc -O2 -Wall \
       -I../../iokit/Drivers/KernelBuiltIn/ARM/AppleARMPlatform \
       -o hlstest hlstest.c \
       ../../iokit/Drivers/KernelBuiltIn/ARM/AppleARMPlatform/hfs_locator.c

## Run

    ./hlstest                                  # synthetic volumes only
    ./hlstest sdcard-ios7.img                  # plus a real card image
    ./hlstest sdcard-ios7.img 4194304          # card reports 2 GiB

All cases must print `rc=  0`; the program exits non-zero otherwise.  A
failing case prints the sector the locator rejected and the first bytes of
that sector (`probe=<lba>/<error>/<hex>`), the same information the kernel
panic reports.

The "flaky card" case damages every third read: the locator reads a sector
twice and compares, so a marginal card that returns a damaged sector now and
the correct one a moment later is still found.
