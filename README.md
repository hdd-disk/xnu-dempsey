# XNU for Microsoft Lumia 640

XNU kernel and board-support source for the Microsoft Lumia 640 (dempsey, MSM8x26).

`xnu/` contains the kernel tree; HD2 sources are under `xnu/pexpert/arm/` and `xnu/iokit/Drivers/KernelBuiltIn/ARM/AppleARMPlatform/`. `nokextd/` and `network-port/` contain source-side compatibility headers. The target is `QSD8250_LEO`, ARMv7 Thumb. This is not a standalone build package: building requires an external Darwin/Mach-O ARM toolchain, generated XNU headers, and the matching target configuration. The static audit checks source-list paths and available local include closure; it does not establish that the tree compiles, boots, or runs on hardware. See `SOURCE-AUDIT.md` for generated and configuration-dependent gaps. The diagnostic nonce header contains a neutral example configuration.

A second board is present: `MSM8226_DEMPSEY`, the Microsoft Lumia 640 (RM-1075, "dempsey", Snapdragon 400 / MSM8226, Cortex-A7). Its panel, memory window and SoC register blocks are in `xnu/pexpert/arm/msm8226_dempsey.h`; the platform expert is `xnu/pexpert/arm/pe_msm8226_dempsey.c` and the interrupt controller and timebase are `xnu/pexpert/arm/msm8226_dempsey_timer.c`. The board expects a loader that hands over the framebuffer at physical `0x03200000` as 720x1280 ARGB8888 with a stride of 2880, and a 50 MiB kernel memory window (`physBase` 0, `memSize` 0x03200000) so that the panel buffer is never handed to the allocator. The panel geometry matches the mainline Linux device tree for this board. The hardware paths (GICv2, generic timer, UART) follow published register documentation and have not been run on a device.

The dempsey target builds on a Linux host. `xnu/tools/linux-toolchain/` assembles a toolchain that needs no Apple installation: LLVM 19 for the compiler and the assembler, Apple's ld64 from the cctools port for the Mach-O link, Apple's Mach Interface Generator from a cross platform port and tcsh for `doconf`. `xnu/tools/xnu-loader/` holds the pieces that let an unmodified lk2nd start the kernel: a shim that lk2nd loads as the "kernel", a payload that loads the Mach-O image and builds the boot arguments and the device tree, and the container that packs them for lk2nd's initrd. See `xnu/tools/linux-toolchain/README.md` and `xnu/tools/xnu-loader/README.md`, and `SOURCE-AUDIT.md` for the build result and what it does not establish.

This repository contains source only. Apple userland, root filesystems, caches, firmware, boot images, SDKs, toolchain binaries, runtime logs, and card identities are excluded.

Existing per-file licenses apply. See `xnu/APPLE_LICENSE`, `xnu/LICENSE`, and `LICENSE-NOTICE.md`. No additional blanket license is assigned to files without a license notice.

The kernel boots via lk2nd. To install lk2nd, follow the instructions on the https://wiki.nura.eco/wiki/Microsoft_Lumia_640_(microsoft-dempsey).
