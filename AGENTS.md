# Project Context: XNU Port for Microsoft Lumia 640 (`dempsey`)

## Hardware & Architecture
- **Target Device:** Microsoft Lumia 640 (`dempsey`)
- **SoC Family:** Qualcomm Snapdragon 400 — strictly **MSM8x26** (`msm8226`, `msm8626`, `msm8926`)
- **PMIC:** PM8226
- **Architecture:** ARMv7 (32-bit, Cortex-A7)
- **Kernel:** Apple XNU

## Workspace & Boundaries
- **Allowed Directories:** Strictly operate within `xnu-dempsey` and `xnu-build`.
- **Forbidden Actions:** Do NOT read, modify, or traverse any files or directories outside the project workspace.
- **External Knowledge:** Web search is permitted and strongly encouraged.

## Reference Drivers & Online Research
When implementing drivers, memory maps, or hardware initialization, actively search the web for open-source implementations to verify register offsets, bitmasks, clocks, and init sequences:
- **Strict SoC Scope (`msm8x26` only):** You may reference kernel/bootloader drivers from **any OEM/device** (e.g., Motorola `falcon`/`titan`, Sony `eagle`, Samsung `s3ve3g`/`ms013g`, LG `g2m`/`jagnm`, Xiaomi `armani`, Nokia/Microsoft `dempsey`) **strictly as long as they target the `msm8x26` (`msm8226`/`msm8626`/`msm8926`) SoC**. Do NOT use drivers for other Snapdragon 400 variants (like `msm8916` or `msm8930`) as their memory maps and peripherals differ.
- **SoC vs. Board Separation:** From third-party OEM `msm8x26` kernels, only adopt SoC-level blocks (UART/BLSP, QGIC, MSM timers, GCC/RPM clocks, BAM DMA, MDSS DSI/MDP, SDHCI, USB, SPMI/PM8226). Never assume third-party board-level specifics (GPIO pinouts, panel init commands, touch/sensor I2C addresses) match Lumia 640 (`dempsey`) without verifying against `dempsey`-specific sources.
- **Codebases to Search:**
  - **Linux Kernel (Mainline & Downstream):** `msm8226` / `msm8926` Device Tree files (`msm8226.dtsi`, `msm8926.dtsi`) and drivers in CodeAurora (CAF), LineageOS, PostmarketOS, and OEM kernel source drops.
  - **Bootloaders & Firmware:** Little Kernel (`lk` for `msm8226`) and Windows Phone UEFI ports (`edk2-msm8926` / Lumia 640 UEFI projects) for early bring-up, framebuffer base addresses, and PM8226 setup.
  - **Architecture Manuals:** ARMv7-A Architecture Reference Manual and Cortex-A7 TRM for MMU, cache maintenance, and GICv2 behavior.
- **Licensing & Adaptation:** Do not blindly copy-paste GPL code into XNU; use online drivers strictly as hardware documentation to write clean, XNU-idiomatic implementations.

## Build & Deploy Pipeline
To compile the kernel and boot it on the connected device, run:
```bash
rm -rfv /home/hdd-disk/xnu-build/artifacts/boot.img && ./build82.sh && fastboot boot ~/xnu-build/artifacts/boot.img
```
- Always ensure old `boot.img` artifacts are removed before building to avoid flashing stale images.
- Verify that the build succeeds cleanly before invoking `fastboot`.

## Coding & Kernel Development Rules
- **Low-Level Safety:** Keep memory alignment, MMU mappings, cache coherency, and interrupt handling strictly compliant with ARMv7 and MSM8x26 specifications.
- **Code Style:** Match the existing XNU kernel style (C / ARM Assembly). Avoid introducing external dependencies or standard userspace libraries.
- **Minimal Diffs:** Make targeted, surgical changes. Kernel debugging on hardware is expensive—explain the exact hardware/kernel impact of your changes before applying large refactors.
