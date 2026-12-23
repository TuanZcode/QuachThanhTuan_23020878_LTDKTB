# Makefile for sbpipe user-space test suite
# Native (inside QEMU):  make
# Cross-compile (host):  make CC=aarch64-linux-gnu-gcc
#                        or make CROSS_COMPILE=aarch64-linux-gnu-

ifeq ($(origin CC),default)
ifdef CROSS_COMPILE
CC := $(CROSS_COMPILE)gcc
endif
endif

CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -Werror -std=gnu11
LDFLAGS ?= -pthread

TARGET := test_sbpipe
SRCS   := test_sbpipe.c

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRCS)
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

clean:
	rm -f $(TARGET)
