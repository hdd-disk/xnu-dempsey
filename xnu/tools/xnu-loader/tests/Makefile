#
# Host side test of the loader parsers.
#
#	make run
#
CC ?= cc
DTC ?= dtc

all: host_test

host_test: host_test.c ../common/xnu_fdt.h ../common/xnu_devicetree.h \
	../common/xnu_macho.h
	$(CC) -Wall -Wextra -Wno-unused-parameter -O1 -g -o $@ host_test.c

test.dtb: test.dts
	$(DTC) -I dts -O dtb -o $@ $<

run: host_test test.dtb
	./host_test test.dtb

clean:
	rm -f host_test test.dtb

.PHONY: all run clean
