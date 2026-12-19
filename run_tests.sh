
#!/bin/bash
#
# run_tests.sh - sbpipe comprehensive test runner
#
# Default mode:
#   TC-01 .. TC-24
#   TC-25: module unload protection
#   TC-26: kernel log check
#
# CAP mode:
#   Load module with selected capacity
#   Run full TC-01 .. TC-24 only
#
# Examples:
#   sudo ./run_tests.sh --no-build
#   sudo ./run_tests.sh --quick --no-build
#   sudo ./run_tests.sh --cap 512 --no-build
#   sudo ./run_tests.sh --cap 1024 --no-build

set -u
set -o pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
DRIVER_KO="$SCRIPT_DIR/driver/sbpipe.ko"
TEST_SRC="$SCRIPT_DIR/tests/test_sbpipe.c"
TEST_BIN="$SCRIPT_DIR/tests/test_sbpipe"
LOG_DIR="$SCRIPT_DIR/logs"

STRESS_SECS=65
NO_BUILD=0
QUICK=0
CAPACITY=""
MODE="default"

mkdir -p "$LOG_DIR"

usage() {
    cat <<EOF
Usage:
  sudo bash run_tests.sh [OPTIONS]

Options:
  --cap N          Run full TC-01..TC-24 with capacity N bytes
  --quick          Use shorter stress duration
  --stress-secs N  Set stress duration (default: 65)
  --no-build       Do not build driver or test program
  -h, --help       Show this help

Examples:
  sudo bash run_tests.sh --no-build
  sudo bash run_tests.sh --cap 512 --no-build
  sudo bash run_tests.sh --cap 1024 --stress-secs 10 --no-build
EOF
}

log() {
    echo "[INFO] $*"
}

fail() {
    echo "[FAIL] $*"
}

pass() {
    echo "[PASS] $*"
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --cap)
            [[ $# -ge 2 ]] || {
                echo "[ERROR] --cap requires a capacity value"
                exit 2
            }
            CAPACITY="$2"
            MODE="cap"
            shift 2
            ;;
        --quick)
            QUICK=1
            STRESS_SECS=5
            shift
            ;;
        --stress-secs)
            [[ $# -ge 2 && "$2" =~ ^[0-9]+$ ]] || {
                echo "[ERROR] Invalid stress duration"
                exit 2
            }
            STRESS_SECS="$2"
            shift 2
            ;;
        --no-build)
            NO_BUILD=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "[ERROR] Unknown option: $1"
            usage
            exit 2
            ;;
    esac
done

if [[ "$MODE" == "cap" ]]; then
    if ! [[ "$CAPACITY" =~ ^[1-9][0-9]*$ ]]; then
        echo "[ERROR] Capacity must be a positive integer"
        exit 2
    fi
fi

if [[ $EUID -ne 0 ]]; then
    echo "[ERROR] Please run this script with sudo"
    exit 1
fi

RUN_LOG="$LOG_DIR/run_$(date +%Y%m%d_%H%M%S).log"
exec > >(tee "$RUN_LOG") 2>&1

echo "============================================================"
echo " SBPIPE TEST RUNNER"
echo "============================================================"
log "Kernel: $(uname -r)"
log "Architecture: $(uname -m)"
log "CPU count: $(nproc)"
log "Stress duration: ${STRESS_SECS} seconds"
log "Mode: $MODE"

if [[ "$(uname -m)" != "aarch64" ]]; then
    echo "[ERROR] This test configuration expects aarch64"
    exit 1
fi

if [[ "$(nproc)" -lt 2 ]]; then
    echo "[ERROR] At least 2 CPUs are required"
    exit 1
fi

# ------------------------------------------------------------
# Build
# ------------------------------------------------------------

if [[ "$NO_BUILD" -eq 0 ]]; then
    log "Building kernel module..."

    KDIR="${KDIR:-/lib/modules/$(uname -r)/build}"

    if [[ ! -d "$KDIR" ]]; then
        echo "[ERROR] Kernel build directory not found: $KDIR"
        echo "[INFO] Use --no-build if the module was built on the host."
        exit 1
    fi

    make -C "$KDIR" M="$SCRIPT_DIR/driver" modules || {
        fail "Kernel module build"
        exit 1
    }

    log "Building test program..."

    gcc -Wall -Wextra -Werror -O2 -pthread \
        "$TEST_SRC" -o "$TEST_BIN" || {
        fail "Test program build"
        exit 1
    }
else
    log "Build skipped"
fi

if [[ ! -f "$DRIVER_KO" ]]; then
    fail "Driver module not found: $DRIVER_KO"
    exit 1
fi

if [[ ! -x "$TEST_BIN" ]]; then
    fail "Test binary not found or not executable: $TEST_BIN"
    exit 1
fi

# ------------------------------------------------------------
# Verify module compatibility
# ------------------------------------------------------------

VERMAGIC="$(modinfo -F vermagic "$DRIVER_KO" 2>/dev/null || true)"

if [[ -z "$VERMAGIC" ]]; then
    fail "Cannot read module vermagic"
    exit 1
fi

if [[ "$VERMAGIC" != "$(uname -r)"* ]]; then
    fail "Module kernel version mismatch"
    echo "[INFO] Module: $VERMAGIC"
    echo "[INFO] Running: $(uname -r)"
    exit 1
fi

log "Module vermagic: $VERMAGIC"

# ------------------------------------------------------------
# Remove old module and load selected configuration
# ------------------------------------------------------------

if lsmod | awk '{print $1}' | grep -qx "sbpipe"; then
    log "Removing previously loaded sbpipe module..."

    if ! rmmod sbpipe; then
        fail "Cannot remove existing sbpipe module"
        exit 1
    fi
fi

if [[ "$MODE" == "cap" ]]; then
    log "Loading sbpipe with capacity=${CAPACITY} bytes"

    insmod "$DRIVER_KO" "capacity=$CAPACITY" || {
        fail "Cannot load module with capacity=$CAPACITY"
        exit 1
    }

    ACTUAL_CAPACITY="$(cat /sys/module/sbpipe/parameters/capacity 2>/dev/null || true)"

    if [[ "$ACTUAL_CAPACITY" != "$CAPACITY" ]]; then
        fail "Capacity verification failed"
        echo "[INFO] Expected: $CAPACITY"
        echo "[INFO] Actual: $ACTUAL_CAPACITY"
        rmmod sbpipe 2>/dev/null || true
        exit 1
    fi

    pass "CAPACITY=$ACTUAL_CAPACITY B"
else
    log "Loading sbpipe with default capacity..."

    insmod "$DRIVER_KO" || {
        fail "Cannot load sbpipe module"
        exit 1
    }

    ACTUAL_CAPACITY="$(cat /sys/module/sbpipe/parameters/capacity 2>/dev/null || true)"
    log "Default capacity: ${ACTUAL_CAPACITY:-unknown} bytes"
fi

# ------------------------------------------------------------
# Run TC-01 .. TC-24
# ------------------------------------------------------------

echo
echo "============================================================"
if [[ "$MODE" == "cap" ]]; then
    echo " CAPACITY TEST: ${CAPACITY} BYTES"
else
    echo " DEFAULT CAPACITY TEST"
fi
echo "============================================================"

log "Running full TC-01..TC-24"

C_START="$(date +%s)"

if "$TEST_BIN" --stress-secs "$STRESS_SECS"; then
    C_RESULT=0
else
    C_RESULT=1
fi

C_END="$(date +%s)"
C_TIME=$(( (C_END - C_START) * 1000 ))

if [[ "$C_RESULT" -ne 0 ]]; then
    fail "TC-01..TC-24 | Test program reported failure"
    echo "[SUMMARY] TC-01..TC-24 | FAIL | TIME=${C_TIME} ms"
    rmmod sbpipe 2>/dev/null || true
    exit 1
fi

pass "TC-01..TC-24 | FULL SUITE | TIME=${C_TIME} ms"

# ------------------------------------------------------------
# CAP mode ends after TC-01 .. TC-24
# ------------------------------------------------------------

if [[ "$MODE" == "cap" ]]; then
    echo
    echo "============================================================"
    pass "CAPACITY TEST COMPLETED"
    echo "[SUMMARY] CAPACITY=${CAPACITY} B | TC-01..TC-24 | PASS"
    echo "============================================================"

    log "Removing sbpipe module..."
    rmmod sbpipe || {
        fail "Cannot remove sbpipe module"
        exit 1
    }

    log "Log file: $RUN_LOG"
    exit 0
fi

# ------------------------------------------------------------
# TC-25: module unload protection
# ------------------------------------------------------------

echo
echo "============================================================"
echo " TC-25: MODULE UNLOAD PROTECTION"
echo "============================================================"

if [[ ! -e /dev/sbpipe0 ]]; then
    fail "TC-25 | /dev/sbpipe0 does not exist"
    exit 1
fi

(
    exec 3</dev/sbpipe0
    sleep 3
) &
HOLDER_PID=$!

sleep 1

if rmmod sbpipe 2>/dev/null; then
    fail "TC-25 | Module unloaded while device was open"
    wait "$HOLDER_PID" 2>/dev/null || true
    exit 1
else
    pass "TC-25 | rmmod rejected while device is open"
fi

wait "$HOLDER_PID" 2>/dev/null || true
sleep 1

if rmmod sbpipe; then
    if [[ ! -e /sys/module/sbpipe ]]; then
        pass "TC-25 | Module unloaded cleanly after close"
    else
        fail "TC-25 | Module still present after unload"
        exit 1
    fi
else
    fail "TC-25 | Cannot unload module after device close"
    exit 1
fi

# ------------------------------------------------------------
# TC-26: kernel log check
# ------------------------------------------------------------

echo
echo "============================================================"
echo " TC-26: KERNEL LOG CHECK"
echo "============================================================"

DMESG_FILE="$LOG_DIR/dmesg_current.log"

dmesg > "$DMESG_FILE" 2>/dev/null || {
    fail "TC-26 | Cannot read kernel log"
    exit 1
}

ERROR_PATTERN='Oops|BUG:|WARNING:|Call Trace|sleeping function called from invalid context|possible recursive locking|possible circular locking|inconsistent lock state|KASAN|UBSAN|general protection fault|kernel panic|unable to handle kernel'

if grep -Ein "$ERROR_PATTERN" "$DMESG_FILE"; then
    fail "TC-26 | Kernel error pattern detected"
    exit 1
else
    pass "TC-26 | No configured kernel error patterns detected"
fi

# ------------------------------------------------------------
# Final summary
# ------------------------------------------------------------

echo
echo "============================================================"
echo " FINAL RESULT"
echo "============================================================"
pass "TC-01..TC-24 | Full test suite"
pass "TC-25 | Module unload protection"
pass "TC-26 | Kernel log check"
echo "[SUMMARY] DEFAULT MODE | TC-01..TC-26 | PASS" 
echo "[INFO] Log file: $RUN_LOG"
echo "============================================================"

exit 0
