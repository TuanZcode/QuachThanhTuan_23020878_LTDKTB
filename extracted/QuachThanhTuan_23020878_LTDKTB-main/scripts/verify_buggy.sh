#!/bin/sh
# Demonstrates that the test suite catches real concurrency bugs when run
# against intentionally buggy builds of sbpipe.ko (BUG_MODE=nolock / sleep_lock).
#
# Modes:
#   ./scripts/verify_buggy.sh             # Build variants natively inside QEMU
#   ./scripts/verify_buggy.sh --no-build  # Use pre-cross-compiled:
#                                         #   driver/sbpipe_nolock.ko
#                                         #   driver/sbpipe_sleep_lock.ko
#                                         #   tests/test_sbpipe

set -u

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
DRIVER_DIR="$SCRIPT_DIR/driver"
TEST_BIN="$SCRIPT_DIR/tests/test_sbpipe"
LOG_DIR="$SCRIPT_DIR/logs"

NO_BUILD=0
for arg in "$@"; do
	case "$arg" in
		--no-build)
			NO_BUILD=1
			;;
		-h|--help)
			echo "Usage: $0 [--no-build]"
			exit 0
			;;
		*)
			echo "Unknown option: $arg" >&2
			exit 2
			;;
	esac
done

if [ "$(id -u)" -ne 0 ]; then
	echo "[ERR] Must run as root." >&2
	exit 1
fi

mkdir -p "$LOG_DIR"
LOG_FILE="$LOG_DIR/buggy_demo.log"

if [ "$NO_BUILD" -eq 1 ]; then
	NOLOCK_KO="$DRIVER_DIR/sbpipe_nolock.ko"
	SLEEPLOCK_KO="$DRIVER_DIR/sbpipe_sleep_lock.ko"
	if [ ! -f "$NOLOCK_KO" ] || [ ! -f "$SLEEPLOCK_KO" ] || [ ! -x "$TEST_BIN" ]; then
		echo "[ERR] --no-build requires prebuilt files:" >&2
		echo "      $NOLOCK_KO" >&2
		echo "      $SLEEPLOCK_KO" >&2
		echo "      $TEST_BIN" >&2
		exit 1
	fi
else
	NOLOCK_KO="$DRIVER_DIR/sbpipe.ko"
	SLEEPLOCK_KO="$DRIVER_DIR/sbpipe.ko"
fi

{
	echo "============================================================"
	echo " Buggy Driver Verification (Requirement 3 & Section 4.6)"
	echo "============================================================"

	if [ "$NO_BUILD" -eq 0 ]; then
		make -C "$SCRIPT_DIR/tests" all
	fi

	# --------------------------------------------------------
	# Demo 1: BUG_MODE=nolock (missing mutex protection)
	# --------------------------------------------------------
	echo ""
	if [ "$NO_BUILD" -eq 0 ]; then
		echo "--- [1] Building BUG_MODE=nolock ---"
		if grep -q '^sbpipe ' /proc/modules; then
			rmmod sbpipe || true
		fi
		make -C "$DRIVER_DIR" clean all BUG_MODE=nolock
	else
		echo "--- [1] Loading prebuilt $NOLOCK_KO ---"
		if grep -q '^sbpipe ' /proc/modules; then
			rmmod sbpipe || true
		fi
	fi

	insmod "$NOLOCK_KO"
	sleep 1

	echo "--- Running TC-08 and TC-14 (5s) against BUG_MODE=nolock ---"
	NOLOCK_CAUGHT=0
	if ! timeout 20 "$TEST_BIN" --only TC-08; then
		echo "[EXPECTED FAIL] TC-08 detected concurrency bug in BUG_MODE=nolock!"
		NOLOCK_CAUGHT=1
	fi
	if ! timeout 20 "$TEST_BIN" --stress-secs 5 --only TC-14; then
		echo "[EXPECTED FAIL] TC-14 detected data loss/corruption in BUG_MODE=nolock!"
		NOLOCK_CAUGHT=1
	fi
	rmmod sbpipe || true

	if [ "$NOLOCK_CAUGHT" -eq 0 ]; then
		echo "[WARN] BUG_MODE=nolock happened not to fail in short run; try longer stress."
	fi

	# --------------------------------------------------------
	# Demo 2: BUG_MODE=sleep_lock (sleep while holding mutex)
	# --------------------------------------------------------
	echo ""
	if [ "$NO_BUILD" -eq 0 ]; then
		echo "--- [2] Building BUG_MODE=sleep_lock ---"
		make -C "$DRIVER_DIR" clean all BUG_MODE=sleep_lock
	else
		echo "--- [2] Loading prebuilt $SLEEPLOCK_KO ---"
	fi

	insmod "$SLEEPLOCK_KO"
	sleep 1

	echo "--- Running TC-04 (with 8s timeout) against BUG_MODE=sleep_lock ---"
	if ! timeout 8 "$TEST_BIN" --only TC-04; then
		echo "[EXPECTED FAIL] TC-04 hung/failed due to deadlock (sleeping while holding lock)!"
	else
		echo "[WARN] TC-04 unexpectedly passed under sleep_lock."
	fi

	echo "--- Note: TC-04 deadlocked a thread in D-state; reboot QEMU before final clean run ---"
	rmmod sbpipe 2>/dev/null || echo "[INFO] Module busy due to deadlocked process (expected for sleep_lock demo)."

	# --------------------------------------------------------
	# Restore clean driver build (when building natively)
	# --------------------------------------------------------
	if [ "$NO_BUILD" -eq 0 ]; then
		echo ""
		echo "--- Restoring clean driver build (BUG_MODE=none) ---"
		make -C "$DRIVER_DIR" clean all BUG_MODE=none
	fi
	echo "Done. Log saved to $LOG_FILE"
	echo "IMPORTANT: Reboot QEMU now, then run ./run_tests.sh (or ./run_tests.sh --no-build) for the final submission log."
} 2>&1 | tee "$LOG_FILE"
