
#!/bin/bash
# SBPIPE - Demonstrate detection of synchronization bugs.
#
# Bug modes:
#   nolock     - Missing mutex protection.
#   sleep_lock - Sleeping while holding mutex.
#
# Usage:
#   sudo ./scripts/demo_bugs.sh
#   sudo ./scripts/demo_bugs.sh --no-build
#
# Prebuilt files required for --no-build:
#   driver/sbpipe_nolock.ko
#   driver/sbpipe_sleep_lock.ko
#   tests/test_sbpipe

set -u

SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
DRIVER_DIR="$SCRIPT_DIR/driver"
TEST_BIN="$SCRIPT_DIR/tests/test_sbpipe"
LOG_DIR="$SCRIPT_DIR/logs"
LOG_FILE="$LOG_DIR/buggy_demo.log"

STRESS_SECS=5
TC_TIMEOUT=8
KILL_GRACE=2

NO_BUILD=0

for arg in "$@"; do
    case "$arg" in
        --no-build)
            NO_BUILD=1
            ;;
        -h|--help)
            echo "Usage: sudo $0 [--no-build]"
            exit 0
            ;;
        *)
            echo "[ERR] Unknown option: $arg" >&2
            exit 2
            ;;
    esac
done

if [ "$(id -u)" -ne 0 ]; then
    echo "[ERR] Must run as root."
    exit 1
fi

for cmd in make timeout insmod rmmod tee; do
    if ! command -v "$cmd" >/dev/null 2>&1; then
        echo "[ERR] Missing command: $cmd"
        exit 1
    fi
done

mkdir -p "$LOG_DIR"

if [ "$NO_BUILD" -eq 1 ]; then
    NOLOCK_KO="$DRIVER_DIR/sbpipe_nolock.ko"
    SLEEPLOCK_KO="$DRIVER_DIR/sbpipe_sleep_lock.ko"

    for file in "$NOLOCK_KO" "$SLEEPLOCK_KO" "$TEST_BIN"; do
        if [ ! -f "$file" ]; then
            echo "[ERR] Missing required file: $file"
            exit 1
        fi
    done

    if [ ! -x "$TEST_BIN" ]; then
        echo "[ERR] Test binary is not executable."
        exit 1
    fi
else
    NOLOCK_KO="$DRIVER_DIR/sbpipe.ko"
    SLEEPLOCK_KO="$DRIVER_DIR/sbpipe.ko"
fi

TOTAL_FAIL=0

NOLOCK_TC08="NOT RUN"
NOLOCK_TC14="NOT RUN"
SLEEP_TC04="NOT RUN"
SLEEP_TC07="NOT RUN"

# ------------------------------------------------------------
# Unload previous module
# ------------------------------------------------------------

unload_sbpipe()
{
    if grep -q '^sbpipe ' /proc/modules; then
        rmmod sbpipe 2>/dev/null || true
    fi
}

# ------------------------------------------------------------
# Load module variant
# ------------------------------------------------------------

load_variant()
{
    ko="$1"

    unload_sbpipe

    if ! insmod "$ko"; then
        echo "[ERR] Cannot load $(basename "$ko")."
        return 1
    fi

    sleep 1
    echo "[LOAD] $(basename "$ko")"
    return 0
}

# ------------------------------------------------------------
# Run one test
# ------------------------------------------------------------

run_tc()
{
    tc="$1"
    description="$2"
    shift 2

    tc_log="$LOG_DIR/${tc}.log"

    echo ""
    echo "[RUN ] $tc - $description"

    start_ns=$(date +%s%N)

    timeout -k "$KILL_GRACE" "$TC_TIMEOUT" \
        "$TEST_BIN" "$@" > "$tc_log" 2>&1

    rc=$?

    end_ns=$(date +%s%N)
    elapsed_ms=$(( (end_ns - start_ns) / 1000000 ))

    case "$rc" in
        0)
            status="PASS"
            ;;
        124)
            status="TIMEOUT"
            ;;
        137)
            status="KILLED"
            ;;
        *)
            status="FAIL"
            ;;
    esac

    echo "[$status] $tc (${elapsed_ms} ms)"

    # Display available test statistics.
    grep -Ei \
        'writer|reader|write.*(byte|ops)|read.*(byte|ops)|packet|mismatch|corrupt|checksum|sequence|integrity|timeout|duration|wait|wakeup|error' \
        "$tc_log" | head -n 12 || true

    echo "$status"
    return "$rc"
}

# ------------------------------------------------------------
# Header
# ------------------------------------------------------------

run_demo()
{
    echo "============================================================"
    echo " SBPIPE - SYNCHRONIZATION BUG DEMONSTRATION"
    echo "============================================================"
    date
    uname -a

    echo ""
    echo "Stress duration : ${STRESS_SECS}s"
    echo "TC timeout      : ${TC_TIMEOUT}s"
    echo "Build mode      : $([ "$NO_BUILD" -eq 1 ] && echo PREBUILT || echo NATIVE)"

    # --------------------------------------------------------
    # Build test executable
    # --------------------------------------------------------

    if [ "$NO_BUILD" -eq 0 ]; then
        echo ""
        echo "[BUILD] Test executable"

        if ! make -C "$SCRIPT_DIR/tests" all; then
            echo "[ERR] Test build failed."
            return 1
        fi
    fi

    # ========================================================
    # DEMO 1: NOLOCK
    # ========================================================

    echo ""
    echo "============================================================"
    echo " [1] BUG_MODE=nolock - Missing mutex protection"
    echo "============================================================"

    if [ "$NO_BUILD" -eq 0 ]; then
        unload_sbpipe

        echo "[BUILD] BUG_MODE=nolock"

        if ! make -C "$DRIVER_DIR" clean all BUG_MODE=nolock; then
            echo "[ERR] Cannot build nolock variant."
            return 1
        fi
    else
        echo "[BUILD] Using prebuilt nolock module"
    fi

    if load_variant "$NOLOCK_KO"; then

        if run_tc TC-08 "Concurrent atomic write integrity" \
            --only TC-08; then
            NOLOCK_TC08="PASS"
        else
            rc=$?
            NOLOCK_TC08="FAIL ($rc)"
            TOTAL_FAIL=$((TOTAL_FAIL + 1))
        fi

        if run_tc TC-14 "Multi-thread stress" \
            --stress-secs "$STRESS_SECS" --only TC-14; then
            NOLOCK_TC14="PASS"
        else
            rc=$?
            NOLOCK_TC14="FAIL ($rc)"
            TOTAL_FAIL=$((TOTAL_FAIL + 1))
        fi

    else
        NOLOCK_TC08="MODULE LOAD ERROR"
        NOLOCK_TC14="MODULE LOAD ERROR"
        TOTAL_FAIL=$((TOTAL_FAIL + 1))
    fi

    unload_sbpipe

    # ========================================================
    # DEMO 2: SLEEP_LOCK
    # ========================================================

    echo ""
    echo "============================================================"
    echo " [2] BUG_MODE=sleep_lock - Sleeping while holding mutex"
    echo "============================================================"

    if [ "$NO_BUILD" -eq 0 ]; then
        echo "[BUILD] BUG_MODE=sleep_lock"

        if ! make -C "$DRIVER_DIR" clean all BUG_MODE=sleep_lock; then
            echo "[ERR] Cannot build sleep_lock variant."
            return 1
        fi
    else
        echo "[BUILD] Using prebuilt sleep_lock module"
    fi

    if load_variant "$SLEEPLOCK_KO"; then

        if run_tc TC-04 "Blocking reader" --only TC-04; then
            SLEEP_TC04="PASS"
        else
            rc=$?
            SLEEP_TC04="FAIL ($rc)"
            TOTAL_FAIL=$((TOTAL_FAIL + 1))
        fi

        if run_tc TC-07 "Blocking writer" --only TC-07; then
            SLEEP_TC07="PASS"
        else
            rc=$?
            SLEEP_TC07="FAIL ($rc)"
            TOTAL_FAIL=$((TOTAL_FAIL + 1))
        fi

    else
        SLEEP_TC04="MODULE LOAD ERROR"
        SLEEP_TC07="MODULE LOAD ERROR"
        TOTAL_FAIL=$((TOTAL_FAIL + 1))
    fi

    # --------------------------------------------------------
    # Cleanup
    # --------------------------------------------------------

    echo ""
    echo "[CLEANUP] Removing buggy module"

    if grep -q '^sbpipe ' /proc/modules; then
        if rmmod sbpipe 2>/dev/null; then
            echo "[PASS] Module unloaded."
        else
            echo "[WARN] Module is busy."
            echo "[WARN] Reboot QEMU before running normal tests."
        fi
    fi

    # --------------------------------------------------------
    # Restore clean build
    # --------------------------------------------------------

    if [ "$NO_BUILD" -eq 0 ]; then
        echo ""
        echo "[RESTORE] Building clean driver"

        unload_sbpipe

        if make -C "$DRIVER_DIR" clean all BUG_MODE=none; then
            echo "[PASS] Clean driver restored."
        else
            echo "[ERR] Cannot restore clean driver."
            TOTAL_FAIL=$((TOTAL_FAIL + 1))
        fi
    fi

    # ========================================================
    # SUMMARY
    # ========================================================

    echo ""
    echo "============================================================"
    echo " SUMMARY"
    echo "============================================================"

    echo "NOLOCK - Missing mutex"
    echo "  TC-08 : $NOLOCK_TC08"
    echo "  TC-14 : $NOLOCK_TC14"

    echo ""
    echo "SLEEP_LOCK - Sleeping while holding mutex"
    echo "  TC-04 : $SLEEP_TC04"
    echo "  TC-07 : $SLEEP_TC07"

    echo ""
    echo "Total failed tests : $TOTAL_FAIL"
    echo "Log directory      : $LOG_DIR"
    echo "Main log           : $LOG_FILE"

    echo ""
    echo "[IMPORTANT] Reboot QEMU before the final clean test run."
    echo "============================================================"

    return 0
}

run_demo 2>&1 | tee "$LOG_FILE"
exit "${PIPESTATUS[0]}"
