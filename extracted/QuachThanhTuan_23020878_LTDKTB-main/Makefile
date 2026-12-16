# Top-level Makefile for sbpipe project

.PHONY: all driver tests prebuilt-all clean test test-quick

all: driver tests

driver:
	$(MAKE) -C driver all

tests:
	$(MAKE) -C tests all

# Build test_sbpipe + clean sbpipe.ko + prebuilt buggy variants for --no-build
prebuilt-all: tests
	mkdir -p .prebuilt
	$(MAKE) -C driver BUG_MODE=nolock clean all
	cp driver/sbpipe.ko .prebuilt/sbpipe_nolock.ko
	$(MAKE) -C driver BUG_MODE=sleep_lock clean all
	cp driver/sbpipe.ko .prebuilt/sbpipe_sleep_lock.ko
	$(MAKE) -C driver BUG_MODE=none clean all
	cp .prebuilt/sbpipe_nolock.ko .prebuilt/sbpipe_sleep_lock.ko driver/
	rm -rf .prebuilt

clean:
	$(MAKE) -C driver clean
	$(MAKE) -C tests clean
	rm -rf .prebuilt driver/sbpipe_nolock.ko driver/sbpipe_sleep_lock.ko

test:
	./run_tests.sh

test-quick:
	./run_tests.sh --quick
