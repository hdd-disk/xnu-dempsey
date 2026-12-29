# xnu-loader

The pieces that let an unmodified lk2nd boot the XNU kernel on the
Microsoft Lumia 640 (RM-1075, "dempsey", MSM8226).

lk2nd has no notion of an XNU boot protocol: it loads a "kernel", an
optional initrd and a device tree, and jumps into the kernel with the
Android/Linux convention. XNU instead expects a `boot_args` structure of
its own. This directory contains the small pieces that bridge the two
without touching lk2nd:

    shim      the "kernel" lk2nd loads; it finds the initrd container in
              the device tree and jumps into the payload
    payload   loads the XNU kernel image, builds the boot arguments and
              the device tree the kernel expects, and jumps into the kernel
    mkcontainer.py
              packs the payload, the kernel image and the command line
              into the initrd container lk2nd loads

## Why this works without patching lk2nd

On ARM32 lk2nd enters the next stage as

    entry(0, machtype, tags_phys)

so r2 points at the flattened device tree it just loaded. That tree
contains, under /chosen, the `linux,initrd-start` and `linux,initrd-end`
properties of the initrd lk2nd loaded and the `bootargs` command line.
The shim reads them and jumps into the payload, which sits inside the
initrd container.

The container is padded to a fixed size so that it always lands at the
same physical address: lk2nd puts the initrd at
`ROUNDDOWN(LK2ND_BOOT_MEM_SIZE - size, 4096)` and `LK2ND_BOOT_MEM_SIZE`
is 0x03200000 on this SoC, so a 16 MiB container always starts at
0x02200000 and the payload, which is linked for a fixed address, always
lands where it expects to be.

## Memory layout

    0x00000000  the kernel image (the Mach-O segments, copied by the
                payload to the addresses they are linked for)
    0x00008000  the shim, loaded by lk2nd as the "kernel"
    ...         the device tree and the boot arguments, placed by the
                payload between the kernel image and the bootstrap page
                table, so that the memory manager never hands them out
    0x02000000  the device tree lk2nd loaded
    0x02200000  the initrd container (payload, kernel image, command line)
    0x03200000  the panel buffer, scanned out by the display controller
                and outside the kernel memory window

The kernel is linked at 0x80000000 and the memory window starts at
physical 0, so a segment at virtual address V belongs at physical
`V - 0x80000000`. The window ends exactly where the panel buffer starts,
so the kernel can never allocate over it.

## Building

Needs an ARM (32 bit) bare metal toolchain:

    Debian/Ubuntu: gcc-arm-none-eabi
    Arch:           arm-none-eabi-gcc

    make CROSS=arm-none-eabi-

which produces `shim/shim.bin` and `payload/payload.bin`.

The initrd container is built from the payload and the kernel image:

    make container KERNEL=/path/to/mach_kernel

The result is `xnu-payload.bin`, 16 MiB, to be placed on the ext2
partition lk2nd scans.

## Using it

On the ext2 partition lk2nd scans, put an `extlinux/extlinux.conf`:

    label xnu
      kernel /extlinux/xnu-shim.bin
      initrd /extlinux/xnu-payload.bin
      fdt    /extlinux/dempsey.dtb
      append debug=0x14e serial=3 -v cpus=1 rd=sd0

The device tree is only needed for the boot arguments lk2nd puts into it;
the kernel itself is given a device tree of its own by the payload.

lk2nd needs a device tree for the next stage and does not take its own
built-in one in this path, so the file has to exist on the partition. The
mainline device tree of this board is the right one; it is built from
`arch/arm/boot/dts/qcom/qcom-msm8226-microsoft-dempsey.dts` of the Linux
kernel and describes the panel as `framebuffer@3200000`, 720x1280, a
stride of 2880 and the a8r8g8b8 format, which is what the kernel expects.
The tree that lk2nd itself builds for this device, `lumia.dtb`, also
works.

The panel buffer is at the physical address 0x03200000 and the display
controller has to scan it out. lk2nd programs the display controller for
its own framebuffer, so the address it uses is worth checking in its log
before the console of the kernel is expected to appear on the panel: the
kernel writes to the panel buffer at 0x03200000, and the UART3 console
carries the same messages either way.

The command line is the one the kernel expects: the memory window is
`physBase` 0 and `memSize` 0x03200000, so the panel buffer is outside the
window and is never handed to the allocator, and the root device is
`sd0a`.

## Tests

`tests/` checks the three parsers on the host, with the same code the
loader uses:

    make -C tests run

It builds a device tree with dtc, reads it back with the reader the shim
uses, builds the node list the kernel expects and walks that node list the
way `pexpert/gen/device_tree.c` walks it. It also reads a Mach-O image
and checks the entry point and the segments. The kernel image can be
given to it, and then the reader is checked against the real thing:

    XNU_KERNEL=/path/to/mach_kernel make -C tests run

For the dempsey kernel the entry point it finds is 0x8011d8e0, which is
`__start`, and the `__TEXT` segment starts at 0x80001000.

## What is not covered here

The loader has not been run on a Lumia 640. The kernel side of the port
is in `xnu/pexpert/arm/pe_msm8226_dempsey.c` and
`xnu/pexpert/arm/msm8226_dempsey_timer.c`.
