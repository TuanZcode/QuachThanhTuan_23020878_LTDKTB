#!/bin/sh
# Master test script for sbpipe (run inside QEMU ARM64 Linux VM as root)
# Exit code: 0 if all tests (including rmmod & dmesg checks) pass; non-zero otherwise.

set -u

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
DRIVER_KO="$SCRIPT_DIR/driver/sbpipe.ko"
TEST_BIN="$SCRIPT_DIR/tests/test_sbpipe"
LOG_DIR="$SCRIPT_DIR/logs"

STRESS_SECS=65
NO_BUILD=0
SKIP_CAP_TEST=0

for arg in "$@"; do
	case "$arg" in
		--quick)
			STRESS_SECS=5
			;;
		--no-build)
			NO_BUILD=1
			;;
		--skip-cap-test)
			SKIP_CAP_TEST=1
			;;
		--stress-secs=*)
			STRESS_SECS="${arg#*=}"
			;;
		-h|--help)
			echo "Usage: $0 [--quick] [--stress-secs=N] [--no-build] [--skip-cap-test]"
			exit 0
			;;
		*)
			echo "Unknown option: $arg" >&2
			exit 2
			;;
	esac
done

if [ "$(id -u)" -ne 0 ]; then
	echo "[FAIL] Must run as root (needed for insmod, rmmod, dmesg)." >&2
	exit 1
fi

mkdir -p "$LOG_DIR"
TS="$(date +%Y%m%d_%H%M%S 2>/dev/null || echo $$)"
RUN_LOG="$LOG_DIR/test_run_${TS}.log"
DMESG_LOG="$LOG_DIR/dmesg_${TS}.log"

# Mirror stdout/stderr to RUN_LOG while preserving console output
PIPE_FIFO="$LOG_DIR/.log_pipe_$$"
rm -f "$PIPE_FIFO"
mkfifo "$PIPE_FIFO"
tee "$RUN_LOG" < "$PIPE_FIFO" &
TEE_PID=$!
exec > "$PIPE_FIFO" 2>&1

cleanup_logging() {
	exec 1>&- 2>&-
	wait "$TEE_PID" 2>/dev/null || true
	rm -f "$PIPE_FIFO"
}

OVERALL_FAIL=0

echo "============================================================"
echo " sbpipe Full Test Suite Runner"
echo "============================================================"
echo "Date     : $(date 2>/dev/null || echo unknown)"
echo "Kernel   : $(uname -a)"
CPUS="$(nproc 2>/dev/null || grep -c '^processor' /proc/cpuinfo 2>/dev/null || echo 1)"
echo "CPUs     : $CPUS"
echo "Arch     : $(uname -m)"
echo "Stress   : ${STRESS_SECS}s"
echo "Log file : $RUN_LOG"
echo "Dmesg    : $DMESG_LOG"
echo "============================================================"

if [ "$CPUS" -lt 2 ]; then
	echo "[FAIL] Detected $CPUS CPU. Specification forbids testing on a 1-CPU VM!"
	echo "       Restart QEMU with '-smp 4' (multi-CPU)."
	OVERALL_FAIL=1
fi

if [ "$NO_BUILD" -eq 0 ]; then
	echo "[INFO] Building kernel driver (BUG_MODE=none)..."
	if ! make -C "$SCRIPT_DIR/driver" clean all; then
		echo "[FAIL] Driver build failed."
		cleanup_logging
		exit 1
	fi
	echo "[INFO] Building C test suite..."
	if ! make -C "$SCRIPT_DIR/tests" clean all; then
		echo "[FAIL] Test suite build failed."
		cleanup_logging
		exit 1
	fi
fi

if [ ! -f "$DRIVER_KO" ]; then
	echo "[FAIL] Missing $DRIVER_KO"
	cleanup_logging
	exit 1
fi
if [ ! -x "$TEST_BIN" ]; then
	echo "[FAIL] Missing executable $TEST_BIN"
	cleanup_logging
	exit 1
fi

# Watchdog: a hung test (deadlock) must fail instead of blocking forever
TMO=""
CAP_TMO=""
if command -v timeout >/dev/null 2>&1; then
	TMO="timeout $((STRESS_SECS + 120))"
	CAP_TMO="timeout 30"
fi

# Record dmesg baseline
KMSG_MARKER="SBPIPE_TEST_START_${TS}_$$"
DMESG_LINE_BEFORE="$(dmesg | wc -l)"
if [ -w /dev/kmsg ]; then
	echo "$KMSG_MARKER" > /dev/kmsg 2>/dev/null || true
fi

# Ensure clean module state
if grep -q '^sbpipe ' /proc/modules; then
	echo "[INFO] Unloading previously loaded sbpipe module..."
	rmmod sbpipe || {
		echo "[FAIL] Could not unload existing sbpipe module."
		cleanup_logging
		exit 1
	}
fi

echo "[INFO] Loading $DRIVER_KO (default capacity=4096)..."
if ! insmod "$DRIVER_KO"; then
	echo "[FAIL] insmod $DRIVER_KO failed."
	cleanup_logging
	exit 1
fi
sleep 1

# ------------------------------------------------------------
# TC-13: rmmod while open rejected; clean unload after close
# ------------------------------------------------------------
echo "[RUN ] TC-13: rmmod rejected while file open, clean unload after close"
( sleep 3 ) < /dev/sbpipe0 &
HOLD_PID=$!
sleep 1

if rmmod sbpipe 2>/dev/null; then
	echo "[FAIL] TC-13: rmmod succeeded while /dev/sbpipe0 was still open!"
	wait "$HOLD_PID" 2>/dev/null || true
	OVERALL_FAIL=1
else
	wait "$HOLD_PID" 2>/dev/null || true
	if ! rmmod sbpipe; then
		echo "[FAIL] TC-13: rmmod failed after all files were closed!"
		OVERALL_FAIL=1
	elif [ -e /dev/sbpipe0 ] || [ -e /dev/sbpipe1 ] || grep -q '^sbpipe ' /proc/modules; then
		echo "[FAIL] TC-13: leftovers remain after rmmod (device node or /proc/modules)!"
		OVERALL_FAIL=1
	elif grep -qw sbpipe /proc/devices; then
		echo "[FAIL] TC-13: char device region still listed in /proc/devices after rmmod!"
		OVERALL_FAIL=1
	elif [ -e /sys/class/sbpipe ]; then
		echo "[FAIL] TC-13: /sys/class/sbpipe still exists after rmmod!"
		OVERALL_FAIL=1
	else
		echo "[PASS] TC-13: rmmod rejected when open and unloaded cleanly after close"
	fi
fi

# Reload module for functional + stress tests
if ! insmod "$DRIVER_KO"; then
	echo "[FAIL] Re-loading $DRIVER_KO failed."
	OVERALL_FAIL=1
fi
sleep 1

# ------------------------------------------------------------
# Functional & Multi-thread Stress Tests (TC-01..TC-12, TC-14, TC-15)
# ------------------------------------------------------------
if ! $TMO "$TEST_BIN" --stress-secs "$STRESS_SECS"; then
	echo "[FAIL] C test suite reported failure(s)."
	OVERALL_FAIL=1
fi

# ------------------------------------------------------------
# Custom capacity parameter test (capacity=512)
# ------------------------------------------------------------
if [ "$SKIP_CAP_TEST" -eq 0 ]; then
	echo "[RUN ] CAP-512: Testing custom module parameter capacity=512"
	if rmmod sbpipe && insmod "$DRIVER_KO" capacity=512; then
		sleep 1
		if $CAP_TMO "$TEST_BIN" --only TC-01 && $CAP_TMO "$TEST_BIN" --only TC-03 && $CAP_TMO "$TEST_BIN" --only TC-08; then
			echo "[PASS] CAP-512: Custom capacity=512 verified"
		else
			echo "[FAIL] CAP-512: Failed with capacity=512"
			OVERALL_FAIL=1
		fi
		rmmod sbpipe || OVERALL_FAIL=1
	else
		echo "[FAIL] CAP-512: Could not reload module with capacity=512"
		OVERALL_FAIL=1
	fi
else
	rmmod sbpipe || OVERALL_FAIL=1
fi

# ------------------------------------------------------------
# TC-16: Inspect dmesg for Oops, BUG, WARNING, lockdep, sleep-in-atomic
# ------------------------------------------------------------
echo "[RUN ] TC-16: Checking dmesg for Oops, BUG, WARNING, and kernel debug alerts"
dmesg > "$LOG_DIR/dmesg_full_${TS}.log"
if grep -q "$KMSG_MARKER" "$LOG_DIR/dmesg_full_${TS}.log"; then
	awk -v m="$KMSG_MARKER" 'found{print} $0 ~ m {found=1; print}' \
		"$LOG_DIR/dmesg_full_${TS}.log" > "$DMESG_LOG"
else
	tail -n +"$((DMESG_LINE_BEFORE + 1))" "$LOG_DIR/dmesg_full_${TS}.log" > "$DMESG_LOG"
fi
rm -f "$LOG_DIR/dmesg_full_${TS}.log"

BAD_PATTERNS='Oops|BUG:|WARNING:|Call Trace|sleeping function called from invalid context|possible recursive locking|possible circular locking|inconsistent lock state|KASAN|UBSAN|segfault'
if grep -E "$BAD_PATTERNS" "$DMESG_LOG"; then
	echo "[FAIL] TC-16: Kernel errors/warnings detected in dmesg! See $DMESG_LOG"
	OVERALL_FAIL=1
else
	echo "[PASS] TC-16: dmesg clean (no oops, BUG, WARNING, or lock debug alerts)"
fi

echo "============================================================"
if [ "$OVERALL_FAIL" -eq 0 ]; then
	echo " FINAL RESULT: ALL TESTS PASSED (exit 0)"
else
	echo " FINAL RESULT: SOME TESTS FAILED (exit 1)"
fi
echo "============================================================"

# Keep copies at latest paths for convenience
cp "$RUN_LOG" "$LOG_DIR/latest_test_run.log" 2>/dev/null || true
cp "$DMESG_LOG" "$LOG_DIR/latest_dmesg.log" 2>/dev/null || true

cleanup_logging
exit "$OVERALL_FAIL"
