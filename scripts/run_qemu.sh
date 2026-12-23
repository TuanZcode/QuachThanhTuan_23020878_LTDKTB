#!/bin/sh
# Launch the sbpipe ARM64 virtual machine using QEMU.

set -eu

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"

QEMU_BIN="${QEMU_BIN:-qemu-system-aarch64}"

# Resolve the original user's home directory when launched with sudo.
RUN_USER="${SUDO_USER:-$(id -un)}"
RUN_HOME="$(getent passwd "$RUN_USER" | cut -d: -f6)"
RUN_HOME="${RUN_HOME:-$HOME}"

KERNEL="${KERNEL:-$RUN_HOME/linux-7.0/arch/arm64/boot/Image}"
ROOTFS="${ROOTFS:-$RUN_HOME/rootfs-arm64.img}"
SHARE_DIR="${SHARE_DIR:-$PROJECT_DIR}"

CPUS="${CPUS:-4}"
MEMORY_MB="${MEMORY_MB:-2048}"
SSH_PORT="${SSH_PORT:-2222}"
CPU_MODEL="${CPU_MODEL:-cortex-a57}"

ROOT_DEV="${ROOT_DEV:-/dev/vda}"
ROOT_FSTYPE="${ROOT_FSTYPE:-ext4}"
EXTRA_APPEND="${EXTRA_APPEND:-}"

# Check required programs and files.
if ! command -v "$QEMU_BIN" >/dev/null 2>&1; then
    echo "[ERROR] QEMU not found: $QEMU_BIN" >&2
    exit 1
fi

if [ ! -f "$KERNEL" ]; then
    echo "[ERROR] Kernel not found: $KERNEL" >&2
    exit 1
fi

if [ ! -f "$ROOTFS" ]; then
    echo "[ERROR] Root filesystem not found: $ROOTFS" >&2
    exit 1
fi

if [ ! -d "$SHARE_DIR" ]; then
    echo "[ERROR] Shared directory not found: $SHARE_DIR" >&2
    exit 1
fi

if [ "$CPUS" -lt 2 ]; then
    echo "[ERROR] CPUS must be at least 2." >&2
    exit 1
fi

FMT="raw"
case "$ROOTFS" in
    *.qcow2) FMT="qcow2" ;;
esac

APPEND="console=ttyAMA0 root=$ROOT_DEV rootfstype=$ROOT_FSTYPE rw"
if [ -n "$EXTRA_APPEND" ]; then
    APPEND="$APPEND $EXTRA_APPEND"
fi

echo "=============================================="
echo " sbpipe ARM64 QEMU"
echo "=============================================="
echo "Kernel : $KERNEL"
echo "Rootfs : $ROOTFS"
echo "Share  : $SHARE_DIR"
echo "CPUs   : $CPUS"
echo "Memory : ${MEMORY_MB} MB"
echo "SSH    : localhost:$SSH_PORT"
echo "=============================================="
echo "Starting QEMU..."

exec "$QEMU_BIN" \
    -M virt \
    -cpu "$CPU_MODEL" \
    -smp "$CPUS" \
    -m "$MEMORY_MB" \
    -nographic \
    -kernel "$KERNEL" \
    -append "$APPEND" \
    -drive "file=$ROOTFS,format=$FMT,if=none,id=hd0" \
    -device virtio-blk-device,drive=hd0 \
    -netdev "user,id=net0,hostfwd=tcp::${SSH_PORT}-:22" \
    -device virtio-net-device,netdev=net0 \
    -fsdev "local,id=hostshare,path=$SHARE_DIR,security_model=none" \
    -device virtio-9p-device,fsdev=hostshare,mount_tag=hostshare
