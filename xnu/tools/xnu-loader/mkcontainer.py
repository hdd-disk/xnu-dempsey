#!/usr/bin/env python3
"""Build the initrd container that lk2nd loads for the XNU kernel.

The container is the "initrd" of the extlinux entry and holds

    offset 0x000000   the container header
    offset 0x001000   the payload image (linked for this address)
    offset 0x100000   the Mach-O image of the kernel
    ...               the command line
    ...               padding up to the container size

The container size is fixed so that lk2nd always places the container at
the same physical address: lk2nd puts the initrd at
ROUNDDOWN(LK2ND_BOOT_MEM_SIZE - size, 4096) and LK2ND_BOOT_MEM_SIZE is
0x03200000 on this SoC. A 16 MiB container therefore always starts at
0x02200000, and the payload, which is linked for a fixed address, always
lands where it expects to be.
"""

import argparse
import struct
import sys

MAGIC = 0x43554E58  # "XNUC"

PAYLOAD_OFFSET = 0x1000
KERNEL_OFFSET = 0x100000

# Keep in sync with common/xnu_bootargs.h and payload/payload.lds.
#
# lk2nd loads the kernel part of the boot image at 0x00008000, ignores the
# addresses of the header and does not load the initrd, so everything has
# to be inside the kernel part.
SHIM_ADDRESS = 0x00008000
PAYLOAD_ADDRESS = 0x00698000
KERNEL_ADDRESS = 0x006A0000
TAGS_ADDRESS = 0x01E00000
CONTAINER_SIZE = 0x01000000
LK2ND_BOOT_MEM_SIZE = 0x03200000

DEFAULT_CMDLINE = "serial=3 -v cpus=1"

# The magic number of an ARM Linux zImage. lk2nd looks for it before it
# accepts an image as a kernel, so the shim carries the header even though
# it is not a compressed kernel.
ZIMAGE_MAGIC = 0x016F2818

# The offset of the device tree inside the kernel image. lk2nd reads it
# from there.
DTB_OFFSET_FIELD = 0x2C


def build_boot_image(shim, payload, kernel, dtb, cmdline, out):
    """Write the boot image lk2nd takes through its fastboot path.

    lk2nd loads the "kernel" of the image at 0x00008000, ignores the
    addresses of the header and does not load the initrd, so everything
    has to be inside the kernel part of the image:

        0x00008000   the shim
        0x00698000   the payload
        0x006A0000   the Mach-O image of the kernel
        the end      the device tree

    The payload has to sit behind the memory window of the kernel, because
    the kernel image is copied over that window: the window ends at
    0x00697000.
    """
    parts = [
        (SHIM_ADDRESS, shim),
        (PAYLOAD_ADDRESS, payload),
        (KERNEL_ADDRESS, kernel),
    ]

    # The device tree goes behind everything, and its offset is written
    # into the header of the shim, because that is where lk2nd reads it.
    dtb_at = max(addr + len(data) for addr, data in parts)
    dtb_at = (dtb_at + 4095) & ~4095

    image = bytearray()
    for addr, data in parts:
        at = addr - SHIM_ADDRESS
        if len(image) < at:
            image += bytearray(at - len(image))
        image[at:at + len(data)] = data
    if len(image) < dtb_at - SHIM_ADDRESS:
        image += bytearray(dtb_at - SHIM_ADDRESS - len(image))
    image += dtb

    if len(image) <= DTB_OFFSET_FIELD:
        print("the shim is too small to hold the device tree offset",
              file=sys.stderr)
        raise SystemExit(1)

    struct.pack_into("<I", image, DTB_OFFSET_FIELD, dtb_at - SHIM_ADDRESS)

    # The magic of a zImage sits behind the eight words of the header and
    # the branch over it, at the offset 0x24.
    if image[0x24:0x28] != struct.pack("<I", ZIMAGE_MAGIC):
        print("the shim does not carry the zImage magic number",
              file=sys.stderr)
        raise SystemExit(1)

    # The boot image header of the first version, page size 2048.
    page_size = 2048
    cmd = cmdline.encode() + b"\0"

    def pad(n):
        return (n + page_size - 1) & ~(page_size - 1)

    header = struct.pack(
        "<8s10I16s512s8I1024s",
        b"ANDROID!",
        len(image), SHIM_ADDRESS,		# kernel size and address
        0, 0,				# no initrd
        0, 0,				# second stage
        TAGS_ADDRESS, page_size,		# tags address and page size
        0, 0,				# header version and os version
        b"dempsey".ljust(16, b"\0"),
        cmd.ljust(512, b"\0"),
        0, 0, 0, 0, 0, 0, 0, 0,		# the id of the image
        b"\0" * 1024,			# the extra command line
    )
    assert len(header) == 1632

    out_bytes = bytearray()
    out_bytes += header
    out_bytes += b"\0" * (pad(len(header)) - len(header))
    out_bytes += image
    out_bytes += b"\0" * (pad(len(image)) - len(image))

    with open(out, "wb") as f:
        f.write(out_bytes)

    print(
        "boot image %s: kernel %d bytes (shim at 0x%08x, payload at 0x%08x, "
        "kernel image at 0x%08x, device tree at 0x%08x), cmdline \"%s\""
        % (out, len(image), SHIM_ADDRESS, PAYLOAD_ADDRESS, KERNEL_ADDRESS,
           dtb_at, cmdline)
    )


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--payload", required=True, help="payload image (raw binary)")
    ap.add_argument("--kernel", required=True, help="Mach-O image of the kernel")
    ap.add_argument("--out", required=True, help="container to write")
    ap.add_argument("--cmdline", default=DEFAULT_CMDLINE)
    ap.add_argument("--size", type=lambda s: int(s, 0), default=CONTAINER_SIZE)
    ap.add_argument("--shim", help="shim image, for the boot image")
    ap.add_argument("--dtb", help="device tree, for the boot image")
    ap.add_argument("--boot-out", help="boot image to write")
    args = ap.parse_args()

    with open(args.payload, "rb") as f:
        payload = f.read()
    with open(args.kernel, "rb") as f:
        kernel = f.read()

    if len(payload) > KERNEL_OFFSET:
        print("payload does not fit before the kernel image", file=sys.stderr)
        return 1

    cmdline = args.cmdline.encode() + b"\0"
    cmdline_offset = KERNEL_OFFSET + len(kernel)
    cmdline_offset = (cmdline_offset + 15) & ~15

    end = cmdline_offset + len(cmdline)
    if end > args.size:
        print("the container does not fit into the requested size", file=sys.stderr)
        return 1

    # Where the extlinux path of lk2nd puts the initrd.
    container_base = LK2ND_BOOT_MEM_SIZE - args.size
    if container_base != PAYLOAD_ADDRESS - PAYLOAD_OFFSET:
        print(
            "warning: the container starts at 0x%08x but the payload is linked "
            "for 0x%08x" % (container_base, PAYLOAD_ADDRESS),
            file=sys.stderr,
        )

    header = struct.pack(
        "<6I10I",
        MAGIC,
        PAYLOAD_OFFSET,
        len(payload),
        KERNEL_OFFSET,
        len(kernel),
        cmdline_offset,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    )
    assert len(header) == 64

    buf = bytearray(args.size)
    buf[0 : len(header)] = header
    buf[PAYLOAD_OFFSET : PAYLOAD_OFFSET + len(payload)] = payload
    buf[KERNEL_OFFSET : KERNEL_OFFSET + len(kernel)] = kernel
    buf[cmdline_offset : cmdline_offset + len(cmdline)] = cmdline

    with open(args.out, "wb") as f:
        f.write(buf)

    print(
        "container %s: %d bytes, container at 0x%08x, payload at 0x%08x, "
        "kernel at 0x%08x (%d bytes), cmdline \"%s\""
        % (
            args.out,
            len(buf),
            container_base,
            container_base + PAYLOAD_OFFSET,
            container_base + KERNEL_OFFSET,
            len(kernel),
            args.cmdline,
        )
    )

    if args.boot_out:
        if not args.shim or not args.dtb:
            print("the boot image needs the shim and the device tree",
                  file=sys.stderr)
            return 1
        with open(args.shim, "rb") as f:
            shim = f.read()
        with open(args.dtb, "rb") as f:
            dtb = f.read()
        build_boot_image(shim, payload, kernel, dtb, args.cmdline,
                         args.boot_out)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
