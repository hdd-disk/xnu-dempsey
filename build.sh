#!/bin/bash
# Rebuild the Dempsey kernel with debugging instrumentation and repackage.
set -uo pipefail

# boot.img goes to the directory the script is run from; remember it before cd.
OUT=$PWD

ROOT=~/ios_lumia/xnu-dempsey/xnu
OBJ=~/xnu-build/obj
ART=~/xnu-build/artifacts/
IMG=$OUT/boot.img
LOG=${TMPDIR:-/tmp}/xnu-dempsey-build.log

cd "$ROOT" || exit 1

# The incremental build is unreliable in this tree: force the edited files.
touch osfmk/arm/arm_init.c osfmk/arm/cpu.c osfmk/arm/locore.s \
      osfmk/arm/arm_vm_init.c osfmk/kern/sched_prim.c iokit/Kernel/IOStartIOKit.cpp \
      pexpert/arm/pe_msm8226_dempsey.c pexpert/arm/common/pe_init.c \
      iokit/KernelConfigTables.cpp iokit/Kernel/IOPlatformExpert.cpp \
      iokit/Kernel/IOService.cpp iokit/bsddev/IOKitBSDInit.cpp \
      iokit/Kernel/Storage/IOApplePartitionScheme.cpp \
      iokit/Kernel/Storage/IOMediaBSDClient.cpp \
      iokit/Drivers/KernelBuiltIn/ARM/AppleARMPlatform/AppleARMCPU.cpp \
      iokit/Drivers/KernelBuiltIn/ARM/AppleARMPlatform/AppleMSMSDCC.cpp \
      iokit/Drivers/KernelBuiltIn/ARM/AppleARMPlatform/IOS7LeoHFSFile.cpp \
      iokit/Drivers/KernelBuiltIn/ARM/AppleARMPlatform/hfs_locator.c \
      iokit/Drivers/KernelBuiltIn/ARM/AppleARMPlatform/leo_cow.c \
      pexpert/arm/msm8226_sdcc.c pexpert/arm/msm8226_dempsey_usb.c \
      pexpert/arm/msm8226_dempsey_usb.h pexpert/arm/msm8226_dempsey_timer.c \
      pexpert/conf/files.arm \
      bsd/kern/bsd_init.c \
      bsd/vfs/vfs_subr.c \
      bsd/dev/arm/conf.c \
      bsd/miscfs/devfs/devfs_vfsops.c \
      tools/xnu-loader/common/xnu_devicetree.h \
      tools/xnu-loader/common/xnu_bootargs.h \
      libkern/c++/OSRuntime.cpp \
      libkern/c++/OSMetaClass.cpp || exit 1

export PATH=~/xnu-toolchain2/bin:$PATH
export XCRUN=~/xnu-toolchain2/bin/xcrun
export LD_LIBRARY_PATH=~/xnu-toolchain2/lib

KERNEL=$OBJ/DEBUG_ARM_MSM8226_DEMPSEY/mach_kernel
KERNEL_SYS=$OBJ/DEBUG_ARM_MSM8226_DEMPSEY/mach_kernel.sys
marker=$(mktemp)
trap 'rm -f "$marker"' EXIT

make TARGET_CONFIGS="debug arm MSM8226_DEMPSEY" \
     OBJROOT=$OBJ \
     PRIVSTUB_SCRIPT=$PWD/tools/linux-toolchain/mkprivstub.sh \
     PRIVSTUB_OBJ=$OBJ/DEBUG_ARM_MSM8226_DEMPSEY/privstub.o \
     NM=~/xnu-toolchain2/root/usr/lib/llvm-19/bin/llvm-nm \
     > "$LOG" 2>&1
rc=$?
echo "make rc=$rc"
tail -5 "$LOG"
# The make in this tree reports success even when a sub-make failed, so the
# log has to be checked for compile and link errors.  The symbolset step at
# the very end always fails with "-arch: not found" and is not fatal.
if grep -qE '(^|: )(error:|fatal error:)|linker command failed|Нет правила для сборки' "$LOG"; then
    echo "BUILD FAILED (see $LOG)"
    grep -nE '(^|: )(error:|fatal error:)|linker command failed|Нет правила для сборки' "$LOG" | head -10
    exit 1
fi
# The final STRIP step invokes the toolchain's cctools strip wrapper, which
# is broken in this environment ("-arch: not found"): the linker output is
# mach_kernel.sys but the STRIPED mach_kernel is never refreshed, which
# leaves the old image to be packaged into boot.img.  The loader consumes
# the Mach-O image directly, so when mach_kernel.sys is newer than
# mach_kernel, use the linker output as the kernel image.
if [ -f "$KERNEL_SYS" ] && { [ ! -f "$KERNEL" ] || [ "$KERNEL_SYS" -nt "$KERNEL" ]; }; then
    echo "NOTE: strip step did not refresh mach_kernel; using mach_kernel.sys as kernel image"
    cp -f "$KERNEL_SYS" "$KERNEL" || { echo "BUILD FAILED: copy mach_kernel.sys"; exit 1; }
fi
if [ $rc -ne 0 ]; then
    # The symbolset step at the very end calls an empty $(KEXT_CREATE_SYMBOL_SET)
    # and fails with "-arch: not found" after the kernel has been linked and
    # stripped. Accept the build when the kernel really was produced.
    if [ -f "$KERNEL_SYS" ] && [ "$KERNEL_SYS" -nt "$marker" ]; then
        echo "symbolset step failed, but the kernel was built: continuing"
    else
        echo "BUILD FAILED"
        exit $rc
    fi
fi

cd "$ROOT/tools/xnu-loader" || exit 1
# Build the freestanding loader pieces here with the clang of the
# toolchain: this environment has no arm-none-eabi-gcc, and the images are
# not kept in the repository, so packaging a prebuilt payload would put a
# stale loader into the boot image.
TC=~/xnu-toolchain2/root/usr/lib/llvm-19/bin
LCFLAGS="-marm -march=armv7-a -O2 -Wall -Wextra -Wno-unused-parameter \
	-ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie \
	-mno-unaligned-access -ffunction-sections -fdata-sections -Ifreestanding"
LLDFLAGS="-nostdlib -fuse-ld=lld -Wl,--build-id=none -Wl,-z,noexecstack"
$TC/clang --target=armv7-none-eabi $LCFLAGS $LLDFLAGS -T shim/shim.lds \
    -o shim/shim.elf shim/start.S > "$LOG.loader" 2>&1 ||
    { echo "BUILD FAILED: shim (see $LOG.loader)"; exit 1; }
$TC/llvm-objcopy -O binary shim/shim.elf shim/shim.bin || exit 1
$TC/clang --target=armv7-none-eabi $LCFLAGS $LLDFLAGS -T payload/payload.lds \
    -o payload/payload.elf payload/start.S payload/payload.c \
    > "$LOG.loader" 2>&1 ||
    { echo "BUILD FAILED: payload (see $LOG.loader)"; exit 1; }
$TC/llvm-objcopy -O binary payload/payload.elf payload/payload.bin || exit 1
echo "loader: $(ls -l shim/shim.bin payload/payload.bin | tr '\n' ' ')"
rm -f "$IMG" xnu-payload.bin
python3 mkcontainer.py \
    --payload payload/payload.bin \
    --kernel "$KERNEL" \
    --out xnu-payload.bin \
    --shim shim/shim.bin \
    --dtb "$ART/dempsey.dtb" \
    --boot-out "$IMG" || { echo "BUILD FAILED: boot image"; exit 1; }
cp -f xnu-payload.bin "$ART/xnu-payload.bin" || exit 1
echo "image: $(ls -l "$IMG" 2>/dev/null)"
