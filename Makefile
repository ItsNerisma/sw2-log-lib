DEVKITPRO ?= /opt/devkitpro
export DEVKITPRO
SDK := $(DEVKITPRO)/libounce
CC := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-gcc
AR := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-gcc-ar
HOST_CC ?= cc
HOST_AR ?= ar
.DEFAULT_GOAL := all
include $(SDK)/switch2_cpu.mk

WARNINGS := -Wall -Wextra -Werror
CFLAGS := $(SWITCH2_CPU) -mtp=soft -fPIE -O2 $(WARNINGS) \
          -ffunction-sections -fdata-sections -D__SWITCH__ -D__SWITCH2__ \
          -I$(SDK)/include -Iinclude
HOST_CFLAGS := -std=c11 -O2 $(WARNINGS) -Iinclude
INPUTS := src/log.c include/sw2log.h Makefile

.PHONY: all check clean
all: build/libsw2log.a build/host/libsw2log.a

check:
	$(CC) $(CFLAGS) -fsyntax-only src/log.c
	$(HOST_CC) $(HOST_CFLAGS) -fsyntax-only src/log.c

build/log.o: $(INPUTS)
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@

build/host/log.o: $(INPUTS)
	mkdir -p $(@D)
	$(HOST_CC) $(HOST_CFLAGS) -c $< -o $@

build/libsw2log.a: build/log.o
	rm -f $@
	$(AR) rcs $@ $^

build/host/libsw2log.a: build/host/log.o
	rm -f $@
	$(HOST_AR) rcs $@ $^

clean:
	rm -rf build
