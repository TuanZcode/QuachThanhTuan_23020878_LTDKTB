# Makefile for sbpipe kernel module
# Supports native build inside QEMU ARM64 VM as well as cross-compilation:
#   Native (inside QEMU):  make
#   Cross-compile (host):  make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- KDIR=/path/to/linux
#   Buggy demo variants:   make BUG_MODE=nolock  |  make BUG_MODE=sleep_lock

obj-m += sbpipe.o

KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(shell pwd)

BUG_MODE ?= none

ccflags-y := -Wall
ifeq ($(BUG_MODE),nolock)
ccflags-y += -DSBPIPE_BUG_NOLOCK
endif
ifeq ($(BUG_MODE),sleep_lock)
ccflags-y += -DSBPIPE_BUG_SLEEP_IN_LOCK
endif

MAKE_ARGS := -C $(KDIR) M=$(PWD)
ifdef ARCH
MAKE_ARGS += ARCH=$(ARCH)
endif
ifdef CROSS_COMPILE
MAKE_ARGS += CROSS_COMPILE=$(CROSS_COMPILE)
endif

.PHONY: all clean

all:
	$(MAKE) $(MAKE_ARGS) modules

clean:
	$(MAKE) $(MAKE_ARGS) clean
