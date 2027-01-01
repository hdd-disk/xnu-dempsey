#
# xnu-loader: the pieces that let lk2nd boot the XNU kernel.
#
# The build needs an ARM (32 bit) bare metal toolchain:
#
#	Debian/Ubuntu: gcc-arm-none-eabi
#	Arch:           arm-none-eabi-gcc
#
# make CROSS=arm-none-eabi-
#
CROSS ?= arm-none-eabi-
CC := $(CROSS)gcc
NM := $(CROSS)nm
OBJCOPY := $(CROSS)objcopy
OBJDUMP := $(CROSS)objdump
PYTHON ?= python3

CFLAGS := -marm -march=armv7-a -O2 -Wall -Wextra -Wno-unused-parameter \
	  -ffreestanding -fno-builtin -fno-stack-protector -fno-pic \
	  -fno-pie -mno-unaligned-access -ffunction-sections -fdata-sections

LDFLAGS := -nostdlib -nostartfiles -Wl,--build-id=none -Wl,-z,noexecstack

SHIM_ELF := shim/shim.elf
SHIM_BIN := shim/shim.bin
PAYLOAD_ELF := payload/payload.elf
PAYLOAD_BIN := payload/payload.bin

all: $(SHIM_BIN) $(PAYLOAD_BIN)

$(SHIM_ELF): shim/start.S shim/shim.lds
	$(CC) $(CFLAGS) $(LDFLAGS) -T shim/shim.lds -o $@ shim/start.S

$(PAYLOAD_ELF): payload/payload.c payload/start.S payload/payload.lds common/xnu_bootargs.h common/xnu_uart.h common/xnu_fdt.h common/xnu_devicetree.h common/xnu_macho.h
	$(CC) $(CFLAGS) $(LDFLAGS) -T payload/payload.lds -o $@ payload/start.S payload/payload.c

$(SHIM_BIN): $(SHIM_ELF)
	$(OBJCOPY) -O binary $< $@

$(PAYLOAD_BIN): $(PAYLOAD_ELF)
	$(OBJCOPY) -O binary $< $@

# Build the initrd container lk2nd loads:
#
#	make container KERNEL=/path/to/mach_kernel
#
KERNEL ?=
CONTAINER ?= xnu-payload.bin
container: $(PAYLOAD_BIN)
	@test -n "$(KERNEL)" || { echo "usage: make container KERNEL=<mach_kernel>"; exit 1; }
	$(PYTHON) mkcontainer.py --payload $(PAYLOAD_BIN) --kernel $(KERNEL) \
		--out $(CONTAINER)

# Build the boot image for the fastboot path of lk2nd:
#
#	make bootimg KERNEL=/path/to/mach_kernel DTB=/path/to/dtb
#
# The kernel of the image is the shim with the device tree appended, and
# the initrd of the image is the container.
DTB ?=
BOOTIMG ?= boot.img
bootimg: $(SHIM_BIN) $(PAYLOAD_BIN)
	@test -n "$(KERNEL)" || { echo "usage: make bootimg KERNEL=<mach_kernel> DTB=<dtb>"; exit 1; }
	@test -n "$(DTB)" || { echo "usage: make bootimg KERNEL=<mach_kernel> DTB=<dtb>"; exit 1; }
	$(PYTHON) mkcontainer.py --payload $(PAYLOAD_BIN) --kernel $(KERNEL) \
		--out $(CONTAINER) --shim $(SHIM_BIN) --dtb $(DTB) \
		--boot-out $(BOOTIMG)

disasm: $(SHIM_ELF) $(PAYLOAD_ELF)
	$(OBJDUMP) -d $(SHIM_ELF)
	$(OBJDUMP) -d $(PAYLOAD_ELF)

clean:
	rm -f $(SHIM_ELF) $(SHIM_BIN) $(PAYLOAD_ELF) $(PAYLOAD_BIN) $(CONTAINER) $(BOOTIMG)

.PHONY: all container bootimg disasm clean
