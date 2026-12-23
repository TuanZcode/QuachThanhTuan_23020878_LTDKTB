
#!/bin/sh
# SBPIPE - Full test suite with configurable ring-buffer capacity.
# Run inside QEMU ARM64 Linux VM as root.
#
# Usage:
#   sudo ./run_capacity_test.sh <capacity> [--quick]
#                                      [--stress-secs=N] [--no-build]
#
# Examples:
#   sudo ./run_capacity_test.sh 4096
#   sudo ./run_capacity_test.sh 512 --quick
#   sudo ./run_capacity_test.sh 8192 --stress-secs=10 --no-build
#
# Exit code: 0 if all tests pass; non-zero otherwise.

set -u

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
DRIVER_KO="$SCRIPT_DIR/driver/sbpipe.ko"
TEST_BIN="$SCRIPT_DIR/tests/test_sbpipe"
LOG_DIR="$SCRIPT_DIR/logs"

# ------------------------------------------------------------
# Arguments
# ------------------------------------------------------------

if [ "$#" -lt 1 ]; then
    echo "Usage: $0 <capacity> [--quick] [--stress-secs=N] [--no-build]"
    exit 2
fi

CAPACITY="$1"
shift

case "$CAPACITY" in
    ''|*[!0-9]*)
        echo "[FAIL] Capacity must be a positive integer."
        exit 2
        ;;
esac

if [ "$CAPACITY" -le 0 ]; then
    echo "[FAIL] Capacity must be greater than zero."
    exit 2
fi

STRESS_SECS=65
NO_BUILD=0

for arg in "$@"; do
    case "$arg" in
        --quick)
            STRESS_SECS=5
            ;;
        --stress-secs=*)
            STRESS_SECS="${arg#*=}"
            case "$STRESS_SECS" in
                ''|*[!0-9]*)
                    echo "[FAIL] Invalid stress duration."
                    exit 2
                    ;;
            esac
            if [ "$STRESS_SECS" -le 0 ]; then
                echo "[FAIL] Stress duration must be greater than 0."
                exit 2
            fi
            ;;
        --no-build)
            NO_BUILD=1
            ;;
        -h|--help)
            echo "Usage: $0 <capacity> [--quick] [--stress-secs=N] [--no-build]"
            exit 0
            ;;
        *)
            echo "[FAIL] Unknown option: $arg" >&2
            exit 2
            ;;
    esac
done

# ------------------------------------------------------------
# Root check
# ------------------------------------------------------------

if [ "$(id -u)" -ne 0 ]; then
    echo "[FAIL] Must run as root (needed for insmod, rmmod, dmesg)." >&2
    exit 1
fi

mkdir -p "$LOG_DIR"

TS="$(date +%Y%m%d_%H%M%S 2>/dev/null || echo $$)"
RUN_LOG="$LOG_DIR/capacity_test_${CAPACITY}_${TS}.log"
DMESG_LOG="$LOG_DIR/capacity_dmesg_${CAPACITY}_${TS}.log"

PIPE_FIFO="$LOG_DIR/.capacity_pipe_$$"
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

now_ms() {
    now="$(date +%s%3N 2>/dev/null || true)"
    case "$now" in
        ''|*[!0-9]*)
            echo "$(( $(date +%s) * 1000 ))"
            ;;
        *)
            echo "$now"
            ;;
    esac
}

elapsed_ms() {
    echo "$(( $2 - $1 ))"
}

# ------------------------------------------------------------
# Test result variables
# ------------------------------------------------------------

OVERALL_FAIL=0

TC13_PASS=0
TC16_PASS=0

C_PASS=0
C_FAIL=0

TC13_TIME=0
TC16_TIME=0

C_TEST_IDS="TC-01 TC-02 TC-03 TC-04 TC-05 TC-06 TC-07 TC-08 TC-09 TC-10 TC-11 TC-12 TC-14 TC-15"

RESULTS_FILE="$LOG_DIR/.capacity_results_$$"
: > "$RESULTS_FILE"

# ------------------------------------------------------------
# Header
# ------------------------------------------------------------

echo "============================================================"
echo " SBPIPE - CAPACITY TEST SUITE"
echo "============================================================"
echo "Date     : $(date 2>/dev/null || echo unknown)"
echo "Kernel   : $(uname -a)"

CPUS="$(nproc 2>/dev/null || grep -c '^processor' /proc/cpuinfo 2>/dev/null || echo 1)"

echo "CPUs     : $CPUS"
echo "Arch     : $(uname -m)"
echo "Capacity : $CAPACITY bytes"
echo "Stress   : ${STRESS_SECS}s"
echo "Log file : $RUN_LOG"
echo "Dmesg    : $DMESG_LOG"
echo "============================================================"

if [ "$CPUS" -lt 2 ]; then
    echo "[FAIL] Detected $CPUS CPU. Specification forbids testing on a 1-CPU VM!"
    echo "       Restart QEMU with '-smp 4' (multi-CPU)."
    OVERALL_FAIL=1
fi

# ------------------------------------------------------------
# Build driver and test executable
# ------------------------------------------------------------

if [ "$NO_BUILD" -eq 0 ]; then
    echo "[INFO] Building kernel driver (BUG_MODE=none)..."

    if ! make -C "$SCRIPT_DIR/driver" clean all; then
        echo "[FAIL] Driver build failed."
        rm -f "$RESULTS_FILE"
        cleanup_logging
        exit 1
    fi

    echo "[INFO] Building C test suite..."

    if ! make -C "$SCRIPT_DIR/tests" clean all; then
        echo "[FAIL] Test suite build failed."
        rm -f "$RESULTS_FILE"
        cleanup_logging
        exit 1
    fi
fi

if [ ! -f "$DRIVER_KO" ]; then
    echo "[FAIL] Missing $DRIVER_KO"
    rm -f "$RESULTS_FILE"
    cleanup_logging
    exit 1
fi

if [ ! -x "$TEST_BIN" ]; then
    echo "[FAIL] Missing executable $TEST_BIN"
    rm -f "$RESULTS_FILE"
    cleanup_logging
    exit 1
fi

TMO=""
if command -v timeout >/dev/null 2>&1; then
    TMO="timeout $((STRESS_SECS + 120))"
fi

# ------------------------------------------------------------
# Kernel log baseline and marker
# ------------------------------------------------------------

KMSG_MARKER="SBPIPE_CAPACITY_TEST_START_${TS}_$$"

DMESG_LINE_BEFORE="$(dmesg | wc -l)"

if [ -w /dev/kmsg ]; then
    echo "$KMSG_MARKER" > /dev/kmsg 2>/dev/null || true
fi

# ------------------------------------------------------------
# Remove an already loaded module
# ------------------------------------------------------------

if grep -q '^sbpipe ' /proc/modules; then
    echo "[INFO] Unloading previously loaded sbpipe module..."

    if ! rmmod sbpipe; then
        echo "[FAIL] Could not unload existing sbpipe module."
        rm -f "$RESULTS_FILE"
        cleanup_logging
        exit 1
    fi
fi

# ------------------------------------------------------------
# Load module with selected capacity
# ------------------------------------------------------------

echo "[INFO] Loading $DRIVER_KO (capacity=$CAPACITY)..."

if ! insmod "$DRIVER_KO" "capacity=$CAPACITY"; then
    echo "[FAIL] insmod failed with capacity=$CAPACITY."
    rm -f "$RESULTS_FILE"
    cleanup_logging
    exit 1
fi

sleep 1

echo "[INFO] Module loaded with capacity=$CAPACITY."

# ============================================================
# TC-13: Module reference count and safe unload
# ============================================================

echo
echo "[TC-13] Module reference count and safe unload"

TC13_START="$(now_ms)"

( sleep 3 ) < /dev/sbpipe0 &
HOLD_PID=$!

sleep 1

if rmmod sbpipe 2>/dev/null; then
    echo "  rmmod while device is open: unexpectedly succeeded"
    echo "  [FAIL] TC-13"
    wait "$HOLD_PID" 2>/dev/null || true
    OVERALL_FAIL=1
else
    echo "  rmmod while device is open: refused as expected"

    wait "$HOLD_PID" 2>/dev/null || true

    if ! rmmod sbpipe; then
        echo "  rmmod after file close: failed"
        echo "  [FAIL] TC-13"
        OVERALL_FAIL=1

    elif [ -e /dev/sbpipe0 ] ||
         [ -e /dev/sbpipe1 ] ||
         grep -q '^sbpipe ' /proc/modules; then

        echo "  Device nodes/module entry: still present"
        echo "  [FAIL] TC-13"
        OVERALL_FAIL=1

    elif grep -qw sbpipe /proc/devices; then
        echo "  Character device region: still registered"
        echo "  [FAIL] TC-13"
        OVERALL_FAIL=1

    elif [ -e /sys/class/sbpipe ]; then
        echo "  Sysfs class: still present"
        echo "  [FAIL] TC-13"
        OVERALL_FAIL=1

    else
        echo "  rmmod after file close: successful"
        echo "  Device nodes: removed"
        echo "  /proc/modules entry: absent"
        echo "  /proc/devices registration: absent"
        echo "  /sys/class/sbpipe: absent"

        TC13_PASS=1
    fi
fi

TC13_END="$(now_ms)"
TC13_TIME="$(elapsed_ms "$TC13_START" "$TC13_END")"

if [ "$TC13_PASS" -eq 1 ]; then
    echo "  [PASS] TC-13 (${TC13_TIME} ms)"
else
    echo "  [FAIL] TC-13 (${TC13_TIME} ms)"
fi

printf 'TC-13 %s %s\n' \
    "$([ "$TC13_PASS" -eq 1 ] && echo PASS || echo FAIL)" \
    "$TC13_TIME" >> "$RESULTS_FILE"

# ============================================================
# Reload module with the SAME selected capacity
# ============================================================

echo
echo "[INFO] Loading sbpipe again with capacity=$CAPACITY..."

if ! insmod "$DRIVER_KO" "capacity=$CAPACITY"; then
    echo "[FAIL] Re-loading driver with capacity=$CAPACITY failed."
    OVERALL_FAIL=1

else
    sleep 1

    # --------------------------------------------------------
    # Run C functional and stress tests
    # --------------------------------------------------------

    echo
    echo "[INFO] Running C tests: TC-01..TC-12, TC-14, TC-15"
    echo "[INFO] Test capacity: $CAPACITY bytes"

    if $TMO "$TEST_BIN" --stress-secs "$STRESS_SECS"; then
        :
    else
        echo "[FAIL] C test suite reported failure(s)."
        OVERALL_FAIL=1
    fi
fi

# ============================================================
# Extract individual C test results
# ============================================================

for id in $C_TEST_IDS; do

    line="$(grep -E "^\[(PASS|FAIL)\] ${id} \([0-9]+ ms\)$" "$RUN_LOG" | tail -n 1)"

    result="FAIL"
    time_ms=0

    case "$line" in
        "[PASS] $id "*)
            result="PASS"
            time_ms="$(printf '%s\n' "$line" |
                sed -n 's/.*(\([0-9][0-9]*\) ms).*/\1/p')"
            ;;
        "[FAIL] $id "*)
            result="FAIL"
            time_ms="$(printf '%s\n' "$line" |
                sed -n 's/.*(\([0-9][0-9]*\) ms).*/\1/p')"
            ;;
        *)
            echo "[FAIL] Missing result for $id"
            OVERALL_FAIL=1
            ;;
    esac

    [ -n "$time_ms" ] || time_ms=0

    printf '%s %s %s\n' "$id" "$result" "$time_ms" >> "$RESULTS_FILE"

    if [ "$result" = "PASS" ]; then
        C_PASS=$((C_PASS + 1))
    else
        C_FAIL=$((C_FAIL + 1))
        OVERALL_FAIL=1
    fi
done

if [ "$C_PASS" -ne 14 ] || [ "$C_FAIL" -ne 0 ]; then
    OVERALL_FAIL=1
fi

# ============================================================
# Unload module after functional tests
# ============================================================

echo
echo "[INFO] Unloading sbpipe module after functional tests..."

if grep -q '^sbpipe ' /proc/modules; then
    if rmmod sbpipe; then
        echo "  Module unload: successful"
    else
        echo "  Module unload: failed"
        OVERALL_FAIL=1
    fi
else
    echo "  Module already unloaded"
fi

# ============================================================
# TC-16: Kernel warning and error scan
# ============================================================

echo
echo "[TC-16] Kernel warning and error scan"

TC16_START="$(now_ms)"

dmesg > "$LOG_DIR/capacity_dmesg_full_${TS}.log"

if grep -q "$KMSG_MARKER" "$LOG_DIR/capacity_dmesg_full_${TS}.log"; then
    awk -v m="$KMSG_MARKER" '
        found { print }
        $0 ~ m {
            found=1
            print
        }
    ' "$LOG_DIR/capacity_dmesg_full_${TS}.log" > "$DMESG_LOG"
else
    tail -n +"$((DMESG_LINE_BEFORE + 1))" \
        "$LOG_DIR/capacity_dmesg_full_${TS}.log" > "$DMESG_LOG"
fi

rm -f "$LOG_DIR/capacity_dmesg_full_${TS}.log"

BAD_PATTERNS='Oops|BUG:|WARNING:|Call Trace|sleeping function called from invalid context|possible recursive locking|possible circular locking|inconsistent lock state|KASAN|UBSAN|segfault'

OOPS_COUNT="$(grep -Eic 'Oops' "$DMESG_LOG" 2>/dev/null || true)"
BUG_COUNT="$(grep -Eic 'BUG:' "$DMESG_LOG" 2>/dev/null || true)"
WARNING_COUNT="$(grep -Eic 'WARNING:' "$DMESG_LOG" 2>/dev/null || true)"
TRACE_COUNT="$(grep -Eic 'Call Trace' "$DMESG_LOG" 2>/dev/null || true)"

LOCKDEP_COUNT="$(grep -Eic \
    'sleeping function called from invalid context|possible recursive locking|possible circular locking|inconsistent lock state' \
    "$DMESG_LOG" 2>/dev/null || true)"

KASAN_COUNT="$(grep -Eic 'KASAN' "$DMESG_LOG" 2>/dev/null || true)"
UBSAN_COUNT="$(grep -Eic 'UBSAN' "$DMESG_LOG" 2>/dev/null || true)"
SEGFAULT_COUNT="$(grep -Eic 'segfault' "$DMESG_LOG" 2>/dev/null || true)"

echo "  Oops       : $OOPS_COUNT"
echo "  BUG        : $BUG_COUNT"
echo "  WARNING    : $WARNING_COUNT"
echo "  Call Trace : $TRACE_COUNT"
echo "  lockdep    : $LOCKDEP_COUNT"
echo "  KASAN      : $KASAN_COUNT"
echo "  UBSAN      : $UBSAN_COUNT"
echo "  segfault   : $SEGFAULT_COUNT"

if grep -Ei "$BAD_PATTERNS" "$DMESG_LOG"; then
    echo "  [FAIL] TC-16: kernel error/warning pattern detected"
    OVERALL_FAIL=1
else
    TC16_PASS=1
    echo "  [PASS] TC-16: no matching kernel errors or warnings"
fi

TC16_END="$(now_ms)"
TC16_TIME="$(elapsed_ms "$TC16_START" "$TC16_END")"

if [ "$TC16_PASS" -eq 1 ]; then
    echo "  [PASS] TC-16 (${TC16_TIME} ms)"
else
    echo "  [FAIL] TC-16 (${TC16_TIME} ms)"
fi

printf 'TC-16 %s %s\n' \
    "$([ "$TC16_PASS" -eq 1 ] && echo PASS || echo FAIL)" \
    "$TC16_TIME" >> "$RESULTS_FILE"

# ============================================================
# Final summary
# ============================================================

TOTAL_PASS=$((C_PASS + TC13_PASS + TC16_PASS))
TOTAL_FAIL=$((C_FAIL + (1 - TC13_PASS) + (1 - TC16_PASS)))

TOTAL_TESTS=16

echo
echo "============================================================"
echo " CAPACITY TEST SUMMARY"
echo "============================================================"
echo "Capacity : $CAPACITY bytes"
echo
echo "TC     RESULT  TIME"

for id in TC-01 TC-02 TC-03 TC-04 TC-05 TC-06 TC-07 TC-08 TC-09 TC-10 TC-11 TC-12 TC-14 TC-15 TC-13 TC-16; do

    row="$(awk -v id="$id" '
        $1 == id {
            result=$2
            time=$3
            found=1
        }
        END {
            if (found)
                print result, time
            else
                print "FAIL 0"
        }
    ' "$RESULTS_FILE")"

    set -- $row

    printf "%-6s %-6s %s ms\n" "$id" "$1" "$2"
done

echo "------------------------------------------------------------"
echo " Passed tests : $TOTAL_PASS"
echo " Failed tests : $TOTAL_FAIL"
echo " Total tests  : $TOTAL_TESTS"

if [ "$OVERALL_FAIL" -eq 0 ] && [ "$TOTAL_FAIL" -eq 0 ]; then
    echo " FINAL RESULT : ALL TESTS PASSED"
    EXIT_CODE=0
else
    echo " FINAL RESULT : SOME TESTS FAILED"
    EXIT_CODE=1
fi

echo " EXIT CODE    : $EXIT_CODE"
echo "============================================================"

# ------------------------------------------------------------
# Save latest logs
# ------------------------------------------------------------

cp "$RUN_LOG" "$LOG_DIR/latest_capacity_test.log" 2>/dev/null || true
cp "$DMESG_LOG" "$LOG_DIR/latest_capacity_dmesg.log" 2>/dev/null || true

rm -f "$RESULTS_FILE"

cleanup_logging
exit "$EXIT_CODE"
