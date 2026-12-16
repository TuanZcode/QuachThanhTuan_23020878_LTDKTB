#!/bin/sh
# Launch QEMU ARM64 virt VM with multi-CPU (SMP) from Linux/WSL host.
# Usage:
#   KERNEL=/path/to/Image ROOTFS=/path/to/rootfs.img ./scripts/run_qemu.sh

set -eu

QEMU_BIN="${QEMU_BIN:-qemu-system-aarch64}"
KERNEL="${KERNEL:-}"
ROOTFS="${ROOTFS:-}"
INITRD="${INITRD:-}"
CPUS="${CPUS:-4}"
MEMORY_MB="${MEMORY_MB:-2048}"
SSH_PORT="${SSH_PORT:-2222}"
CPU_MODEL="${CPU_MODEL:-cortex-a57}"
ROOT_DEV="${ROOT_DEV:-/dev/vda}"
ROOT_FSTYPE="${ROOT_FSTYPE:-ext4}"
EXTRA_APPEND="${EXTRA_APPEND:-}"

if [ -z "$KERNEL" ] || [ -z "$ROOTFS" ]; then
	echo "Usage: KERNEL=/path/to/Image ROOTFS=/path/to/rootfs.img $0" >&2
	exit 1
fi

if [ "$CPUS" -lt 2 ]; then
	echo "Error: CPUS must be >= 2 (spec forbids 1-CPU testing)." >&2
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

if [ -n "$INITRD" ]; then
	exec "$QEMU_BIN" \
		-M virt -cpu "$CPU_MODEL" -smp "$CPUS" -m "$MEMORY_MB" -nographic \
		-kernel "$KERNEL" -initrd "$INITRD" -append "$APPEND" \
		-drive "file=$ROOTFS,format=$FMT,if=none,id=hd0" \
		-device virtio-blk-device,drive=hd0 \
		-netdev "user,id=net0,hostfwd=tcp::${SSH_PORT}-:22" \
		-device virtio-net-device,netdev=net0
else
	exec "$QEMU_BIN" \
		-M virt -cpu "$CPU_MODEL" -smp "$CPUS" -m "$MEMORY_MB" -nographic \
		-kernel "$KERNEL" -append "$APPEND" \
		-drive "file=$ROOTFS,format=$FMT,if=none,id=hd0" \
		-device virtio-blk-device,drive=hd0 \
		-netdev "user,id=net0,hostfwd=tcp::${SSH_PORT}-:22" \
		-device virtio-net-device,netdev=net0
fi
