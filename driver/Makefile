# Makefile for sbpipe kernel module
#
# Native build:
#   make
#
# Cross-compilation for ARM64:
#   make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- KDIR=/path/to/linux
#
# Bug demonstration:
#   make BUG_MODE=nolock
#   make BUG_MODE=sleep_lock
#
# Clean:
#   make clean

obj-m += sbpipe.o

KDIR ?= /lib/modules/$(shell uname -r)/build
PWD := $(CURDIR)

BUG_MODE ?= none

# Compiler flags
ccflags-y += -Wall

# Bug testing configurations
ifeq ($(BUG_MODE),nolock)
ccflags-y += -DSBPIPE_BUG_NOLOCK
else ifeq ($(BUG_MODE),sleep_lock)
ccflags-y += -DSBPIPE_BUG_SLEEP_IN_LOCK
else ifneq ($(BUG_MODE),none)
$(error Invalid BUG_MODE. Use none, nolock, or sleep_lock)
endif

# Kernel build arguments
MAKE_ARGS := -C $(KDIR) M=$(PWD)

ifneq ($(ARCH),)
MAKE_ARGS += ARCH=$(ARCH)
endif

ifneq ($(CROSS_COMPILE),)
MAKE_ARGS += CROSS_COMPILE=$(CROSS_COMPILE)
endif

.PHONY: all clean

# Build kernel module
all:
	$(MAKE) $(MAKE_ARGS) modules

# Clean generated files
clean:
	$(MAKE) $(MAKE_ARGS) clean
