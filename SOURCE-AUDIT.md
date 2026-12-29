# Static source completeness audit

This source-only review covers the XNU ARM source-list paths for `QSD8250_LEO`, local include resolution, checked non-ARM source lists, and the SHA-256 manifest. It does not compile code, preprocess every target option, or establish boot or hardware acceptance.

Run from the repository root with Python 3:

```sh
python3 tools/check_source_completeness.py
```

The checker verifies manifest hashes, checks source paths in architecture-specific `files.arm` lists, follows locally resolvable includes from present common and ARM list entries, and reports absent common-list rows and potential unresolved includes. It strips C/C++ comments before scanning, but it does not evaluate target options or preprocessor conditions. A reported include is therefore a candidate reference, not proof of an active missing dependency.

The current counts below were recomputed with a bounded Node.js port of the manifest, source-list, and include-closure logic because Python 3 was not available in the review environment. The Python checker source was updated with the two additional local HD2 include roots, but that script was not executed here.

## Findings

- All 125 source paths in the checked ARM-specific lists are present. This includes the seven IOKit storage implementation files listed by `xnu/iokit/conf/files.arm`; all 13 matching IOKit storage headers are also included.
- Two additional target-local interface headers are included at `xnu/pexpert/pexpert/arm/leo_entry.h` and `leo_handoff.h`. They are source-authored headers from the Leo kernel tree, not generated outputs or replacement stubs. Their contents match the corresponding build-export copies. `pe_qsd8250_leo.c` includes both; `arm_init.c` includes `leo_entry.h`.
- The checked common `files` lists contain 43 absent rows: 39 generated-output candidates and four optional SL/TUN/PPP entries covering three distinct paths. The existing `QSD8250_LEO` configuration headers set SL, TUN, and PPP to 0. That makes the rows inactive in the inspected configuration. The source rows are at `xnu/bsd/conf/files:213-229`. An `if_tun.o` artifact is also present in the inspected target output despite TUN being disabled, so the artifact alone cannot establish whether it was stale or linked; this source-only audit does not resolve that discrepancy.
- The 39 `./...` rows are build outputs, not source files to recreate by hand: four BSD outputs (`audit_kevents.c`, `init_sysent.c`, `ioconf.c`, and `syscalls.c`) and 35 OSF/MIG outputs. The inspected target build/export output contains corresponding generated files. The public tree retains their inputs and rules, including `xnu/bsd/kern/makesyscalls.sh`, `xnu/osfmk/mach/Makefile`, and `xnu/SETUP/config/mkioconf.c`. Reproducing them requires the matching target configuration and Darwin/Mach-O ARM toolchain, which are not part of this source export.
- The comment-aware static scan visits 1,882 source/header files and reports 329 unresolved local include edges. Comparison against the existing QSD8250_LEO debug/export headers and the public source tree classifies them as follows:

| Candidate edges | Count | Evidence and interpretation |
| --- | ---: | --- |
| `mach/...` names found in target debug/export header output | 279 | These span 48 names and are generated or exported target headers, largely MIG products. The source retains the `.defs` inputs and MIG generation rules; the generated header tree is not included in the source archive. |
| `libkern/version.h` and configuration-generated headers | 16 | Seven references to `libkern/version.h` and nine references to `compat_43.h`, `ether.h`, `loop.h`, `pty.h`, and `vndevice.h`. The inspected target output has these generated headers; they are not missing source-authored files. |
| Existing public headers not found by the simple include-root resolver | 29 | Twenty-two `kxld.h`, `kxld_types.h`, and `zlib.h` references occur in non-kernel branches; `xnu/makedefs/MakeInc.def:244` supplies `-DKERNEL`. Five `mach/mach_init.h` references resolve to the existing public header under `xnu/libsyscall/mach/mach/`; the checker does not model that include root. The Yarrow non-kernel branch (`xnu/bsd/dev/random/YarrowCoreLib/src/comp.c:39-72`) also accounts for two edges to `WindowsTypesForMac.h` and `yarrowUtils.h`, which are already present under `xnu/bsd/dev/random/YarrowCoreLib/include/`. |
| Conditional or other-target references not found in the public tree | 4 | Two `IOKit/IOCFSerialize.h` / `IOCFUnserialize.h` references are guarded by `KERNEL_CF` in `xnu/osfmk/UserNotification/KUNCUserNotifications.c:47-51`; those headers were not found in the inspected source or target export. One `machine/smp.h` reference is guarded by `SMP` in `xnu/bsd/kern/kern_mib.c:77-79`. One `pe_touchpad.h` reference is guarded by `BOARD_CONFIG_MSM8960_TOUCHPAD` in `xnu/pexpert/arm/pe_apq8060.c:60,79`, an alternate board path. These are not evidence of a missing QSD8250_LEO source dependency. |
| Non-kernel branch reference not found in the public tree | 1 | `compat.h` is included in the `#else /* KERNEL */` branch of `xnu/bsd/vfs/vfs_journal.c:106`; the inspected target make definitions set `KERNEL` at `xnu/makedefs/MakeInc.def:244`. |

The classification accounts for the 329 reported edges. `tools/check_source_completeness.py` removes comments before scanning, so the commented-out `machine/in_cksum.h` text in `xnu/bsd/netinet/ip_fw2.c` does not appear as a potential include. It also models the `xnu/osfmk/kern` and `xnu/osfmk/ipc` include roots used by the restored HD2 headers. These static findings do not replace preprocessing the exact target configuration. In particular, the `SMP` and `KERNEL_CF` defines were not established for every possible out-of-tree build variant.

No additional source-authored public dependency was found to restore after reviewing the target source-list and generated/export-header evidence. The Yarrow headers are already included in the public tree with their existing notices; generated outputs, external CoreFoundation headers, and alternate-board headers were not copied into it.

- Other-architecture diagnostics are out of scope for the HD2 target: `files.arm64` refers to absent `osfmk/arm/machroutines.c`, and i386/x86_64 each refer to absent optional `osfmk/kern/etap_map.c`. They were not present in the inspected source base.

The source tree preserves imported XNU and IOKit license notices. The two Leo interface headers have no individual license block; `LICENSE-NOTICE.md` describes the repository's notice policy and assigns no additional blanket license. A complete source-list check and valid manifest do not prove compiler, linker, QEMU, or physical-device success.

## 070 source-input follow-up

A targeted include review of the 070 source and retained-parent files found three source-authored HD2 headers absent from the public tree: `xnu/bsd/dev/arm/ios7leo_signal_metadata037.h`, `xnu/iokit/Drivers/KernelBuiltIn/ARM/AppleARMPlatform/IOS7LeoPresentCost.h`, and `xnu/iokit/Drivers/KernelBuiltIn/ARM/AppleARMPlatform/leo_touch_release_watch.h`. They have been added at their include paths. The two logger headers match source inputs recorded in the 070 build plan; the signal metadata header comes from the earlier HD2 source overlay. No other HD2-specific quoted include edge in this targeted 070 review remains unresolved.

The whole-tree audit was recomputed on the current public source tree after the 070 follow-up. It visits 1,882 files and reports 329 unresolved candidate edges: 279 generated `mach/...` headers, 16 configuration-generated headers, 29 existing public headers outside the modeled include roots or in non-kernel branches, four conditional/other-target references, and one non-kernel branch reference. The count is unchanged from the prior audit by coincidence: the expanded closure reaches 20 additional files and the two newly exposed local HD2 header edges now resolve through their `osfmk/kern` and `osfmk/ipc` roots. The 43 absent common-list rows and 125 present ARM-specific paths are unchanged. The source manifest has 3,861 entries; its README hash row was corrected to match the tracked file. Generated/configuration-dependent headers, target configuration, and external toolchain requirements remain. When this whole-tree audit was first prepared, it did not compare against an independent 070 build-source tree or per-file input manifest. The bounded comparison of the 74 recorded 070 inputs is documented below; it narrows that gap but does not cover every source file or prove the origin of every retained object. This source review does not establish a clean rebuild or hardware acceptance.

## 070 build-input provenance follow-up

A bounded source-to-plan comparison recovered the original 070 plan and compared all 74 recorded source/header inputs with their local source files and the public tree. Every local file matched its SHA-256 recorded in the plan (74/74). The comparison covered each planned input, not every source file in the full XNU base tree.

At the pre-correction public revision, the 74 inputs classified as 47 raw byte matches, 23 copies differing only by the exact first-line dated publication notice, one neutralized diagnostic nonce, one public-neutral diagnostic identity example, one raw-byte-identical header relocated to its include path, and one substantive touch-observation header difference. The local plan input was touch-observation version 2 (192 bytes); the public header was version 1 (112 bytes). The public 070 logger already consumed version 2 fields such as queue epoch, last-Up timing, and notification status. The public HID touch implementation also remained version 1 and did not populate those additional observations.

That source inconsistency is corrected in this revision. The public touch-observation header and HID touch implementation now match the 036 source snapshot recorded in the 070 build lineage, with the dated publication notice added. The matching `IOS7LeoTouchQueueProtocol.h` dependency is included. These three source changes restore the version 2 interface and its producer dependency. This is a source-coherence correction only; it has not been rebuilt or runtime-validated in this review.

After correction, the same 74 planned inputs classify as 47 raw byte matches, 24 notice-only matches, one neutralized nonce, one neutral public identity example, and one relocated raw-byte match. The nonce comparison removes the one exact public neutral-example comment and replaces the single 16-byte initializer on each side with the same comparison placeholder; raw hashes were retained. The identity example remains a raw difference and was not normalized. The relocated `IOS7LeoPresentCost.h` is byte-identical at its public include path.

A broader comparison covered 140 source/header observations across the 033, 034, 036, 067, and 070 overlay snapshots. Repeated paths in different snapshots are counted separately. At the corrected public tree these observations comprise 113 raw matches, three notice-only matches, five neutralized nonce observations, one relocated raw match, two intentionally neutralized identity examples, 15 content differences between historical snapshots and the public tree, and one path absent from the public tree. Those 15 differences include superseded or staged versions and should not be read as 15 missing 070 inputs. The remaining absent path, `leo_scanout_row.c`, occurs in the 036 snapshot but not the 070 input list; it was not copied as part of this correction.

The raw per-file SHA-256 values and comparison classifications are preserved in a local private audit record and are not part of this repository. The current exhaustive manifest has 3,862 entries for 3,863 tracked files (the manifest itself is excluded); all rows matched current file hashes with no missing, extra, or duplicate paths. The plan records two newly compiled source rows; matching its 74 source/header inputs does not independently prove the origin of every retained object or establish that this source tree reproduces the final kernel binary. A standalone rebuild still requires the external Darwin/Mach-O ARM toolchain and generated target headers described above. No build, test, emulator, or device operation was performed for this source review.


## Lumia 640 (dempsey) board source addition

A second ARM board, `MSM8226_DEMPSEY`, was added for the Microsoft Lumia 640 (RM-1075, Snapdragon 400 / MSM8226, Cortex-A7). It is selected with `MACHINE_CONFIG=MSM8226_DEMPSEY`, which the build turns into `-DBOARD_CONFIG_MSM8226_DEMPSEY` and `-arch armv7` (`xnu/makedefs/MakeInc.def`).

The new sources are `xnu/pexpert/arm/msm8226_dempsey.h`, `xnu/pexpert/arm/pe_msm8226_dempsey.c`, `xnu/pexpert/arm/msm8226_dempsey_timer.c` and `xnu/pexpert/arm/msm8226_dempsey_timer.h`. The two `.c` files are listed in `xnu/pexpert/conf/files.arm`. The HD2 sources are unchanged except for shared code that now also covers the new board: the VFP enable and feature-register readback in `xnu/osfmk/arm/armv/vfp.s` and `xnu/osfmk/arm/arm_init.c`, the early console sink in `xnu/pexpert/arm/common/pe_bringup.c`, the panel state setup in `xnu/pexpert/arm/common/pe_init.c`, the panel identity map in `xnu/osfmk/arm/locore.s` and the 1 GiB TTBR0 split in `xnu/osfmk/mach/arm/vm_param.h`. The HD2 board keeps its own behaviour in every one of those places.

Panel geometry, the physical memory window and the SoC register addresses were taken from the public mainline Linux device trees for this board (`qcom-msm8226-microsoft-common.dtsi`, `qcom-msm8226.dtsi`) and from the Android MSM `arm_arch_timer` and `msm_serial` drivers. The loader and the kernel must agree on the framebuffer address, the stride, the depth, `physBase` and `memSize`; the platform expert refuses to continue when they differ, because a larger memory window would let the allocator hand the panel buffer out.

The Cortex-A7 identification the board needs was already present in this tree: `CPU_ID_CORTEXA7` (`0x410fc070`) in `xnu/osfmk/arm/proc_reg.h` and the matching entry in the `cpuids` table in `xnu/osfmk/arm/cpu.c`. The cache sizes are read from the chip (CLIDR) rather than assumed. No change to the CPU identification code was needed for this board.

After the addition the whole-tree audit visits 1,886 files and still reports the same 329 candidate unresolved local include edges, so the new includes (`msm8226_dempsey.h`, `msm8226_dempsey_timer.h`, `<arm/proc_reg.h>`, `<kern/misc_protos.h>`, `<string.h>`) all resolve inside the public tree. `files.arm` now has 127 source rows with none missing; the other architecture lists and the 43 absent common-list rows are unchanged. The manifest has 3,889 entries and all rows match the current files.

The hardware paths in the new board are not verified. The GICv2 programming, the generic timer and the UART follow published register documentation, but no build with the external Darwin/Mach-O ARM toolchain and no run on a physical Lumia 640 was performed for this addition. The GIC group configuration assumes a non-secure kernel, and the timer interrupt ID is learned at run time because the device tree lists two candidates for it.


## Linux build of the dempsey target

The `MSM8226_DEMPSEY` target was built on a Linux host with the toolchain
that `xnu/tools/linux-toolchain/build-linux-toolchain.sh` assembles: LLVM
19 for the compiler, the assembler and the archive tools, Apple's ld64
from the cctools port for the Mach-O link, Apple's Mach Interface
Generator from a cross platform port, and tcsh for the `doconf` script.
All components compile, the Mach-O objects are produced, the file lists
are generated and the kernel links:

| component | objects |
| --- | ---: |
| osfmk | 199 |
| bsd | 348 |
| pexpert | 27 |
| iokit | 6 |
| libkern | 49 |
| libsa | 1 |
| security | 21 |

The link produces `mach_kernel.sys` (9,819,120 bytes, with the symbols)
and the stripped `mach_kernel` (8,058,716 bytes). The image is a 32 bit
ARM Mach-O executable whose `__TEXT` segment starts at the virtual address
0x80001000, and its entry point is `__start` at 0x8011d8e0.

Two things were needed to make the link work on this host. Apple's ld64
does not come with the distribution, so it is built from the cctools port,
which needs Apple's TAPI library and a `libdispatch`; the port uses
dispatch only in its bitcode paths, so the toolchain provides a serial
implementation of the calls it makes. And in the C++ ABI the library
functions are replaceable, so a compiler emits private references to
them; those references are satisfied by the C++ runtime archive
(`libcc_kext.a`) that an Apple installation provides and that this tree
does not have. `xnu/tools/linux-toolchain/mkprivstub.sh` generates the
missing definitions before the link, and the link rule calls it when
`PRIVSTUB_SCRIPT` is set, so a build on a Mac is unaffected.

`xnu/tools/linux-toolchain/README.md` describes the toolchain and the
source changes that the current compiler needed.

Those source changes are mechanical and do not alter what the code does:
the C and C++ dialects are stated explicitly, the C++ files do not use the
stack protector because the Mach-O linker has no relocation for the
absolute reference a static initialiser needs, the integer to pointer
conversion diagnostics are not errors, the standalone assembler is gone so
the flag that asked for it is gone as well, the user mode load and store
variants and the double word load in `osfmk/arm/bcopyinout.s` were
replaced with the instructions that exist on ARMv7-A, the old "ldmfd" and
"stmfd" suffixes became "ldmdb" and "stmdb", the "sed" that extracts the
assembler symbols needs its "#" escaped, "kdp" was listed twice in the
exported header list of `osfmk/Makefile`, the publication notice at the
top of `libkern/libkern/version.h.template` was a preprocessor directive
rather than a comment, a function definition in
`osfmk/vm/vm_pageout.c` did not match its declaration, the attribute list
in `libkern/kxld/kxld_object.h` needed a comma, `libkern/c++` gained a
stub for `__cxa_atexit` and `osfmk/ipc` a compatibility function for the
name the GSS code still uses for `ipc_kmsg_destroy`,
`iokit/IOKit/storage` was in the exported header list without a Makefile,
and the shebang of `SETUP/config/doconf` needed a tcsh that is in the path.

The `config` component does not finish on this host: it builds a symbol
set with `kextsymboltool`, an Apple tool that is not part of the cctools
port. That step fails and the `allsymbols` file is not produced. The
kernel image itself is complete and unaffected.

## The loader

The chain from the installed lk2nd to the kernel is in
`xnu/tools/xnu-loader`. It has two parts: a small shim, which is what
lk2nd loads as the "kernel", and a payload, which loads the Mach-O
kernel, builds the boot arguments and the device tree, and enters the
kernel. The two parts and the kernel image are packed into one container
that lk2nd loads as the initrd.

The container layout is fixed: the container itself at 0x02200000, the
payload at 0x02201000, the kernel image at 0x02300000 and the kernel
command line right after it. The kernel is copied to its physical
addresses, which are the virtual addresses minus 0x80000000, the boot
arguments and the device tree are placed between the end of the image and
the top of the kernel data, and the translation table is set up there.

The loader and the kernel have to agree on the memory window and on the
panel geometry, because the platform expert refuses to continue when they
differ. The loader reads the kernel image itself, so the entry point and
the segment layout come from the image and not from a constant.

The Mach-O reader was checked against the linked kernel image: it finds
the entry point 0x8011d8e0, which is `__start`, and the seven segments
of the image. The reader is in the tree and its test
(`xnu/tools/xnu-loader/tests`) passes with the real image.
