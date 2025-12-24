# Makefile for R528 DSP GDB Server

CC = gcc
CROSS_COMPILE ?= 
ARM_CC = $(CROSS_COMPILE)$(CC)

CFLAGS = -Wall -Wextra -O2 -g
LDFLAGS = 

# Xtensa toolchain (adjust path as needed)
XT ?= xtensa-nxp_rt700_hifi4_zephyr-elf
XT_CC = $(XT)-clang
XT_LD = $(XT)-ld
XT_OBJCOPY = $(XT)-objcopy
XT_OBJDUMP = $(XT)-objdump

.PHONY: all clean install firmware

all: r528_dsp_gdbserver

r528_dsp_gdbserver: r528_dsp_gdbserver.c
	$(ARM_CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

# Cross-compile for ARM target
arm: CROSS_COMPILE = arm-openwrt-linux-gcc-
arm: r528_dsp_gdbserver

# Build test firmware (requires Xtensa toolchain)
firmware: test_firmware.elf test_firmware.bin test_firmware.lst

test_firmware.o: test_firmware.c
	$(XT_CC) -O2 -mlongcalls -fno-builtin -c $< -o $@

startup.o: startup.S
	$(XT_CC) -c $< -o $@

test_firmware.elf: startup.o test_firmware.o dsp.ld
	$(XT_LD) -T dsp.ld $< test_firmware.o -o $@

test_firmware.bin: test_firmware.elf
	$(XT_OBJCOPY) -O binary $< $@

test_firmware.lst: test_firmware.elf
	$(XT_OBJDUMP) -d -S $< > $@

clean:
	rm -f r528_dsp_gdbserver *.o *.elf *.bin *.lst

install: r528_dsp_gdbserver
	install -m 755 r528_dsp_gdbserver /usr/local/bin/
	install -m 644 xtensa-hifi4-call0.xml /usr/local/share/gdb/
