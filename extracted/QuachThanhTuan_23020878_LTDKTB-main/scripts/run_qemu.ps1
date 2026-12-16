<#
.SYNOPSIS
    Launch QEMU 10.2.1 ARM64 virt VM with multi-CPU (SMP) for sbpipe testing.

.EXAMPLE
    .\scripts\run_qemu.ps1 -KernelImage "D:\vm\Image" -Rootfs "D:\vm\rootfs.img"
    .\scripts\run_qemu.ps1 -KernelImage "D:\vm\Image" -Rootfs "D:\vm\rootfs.img" -Cpus 4 -MemoryMB 2048 -SshPort 2222
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$KernelImage,

    [Parameter(Mandatory = $true)]
    [string]$Rootfs,

    [string]$Initrd = "",
    [int]$Cpus = 4,
    [int]$MemoryMB = 2048,
    [int]$SshPort = 2222,
    [string]$CpuModel = "cortex-a57",
    [string]$RootDev = "/dev/vda",
    [string]$RootFsType = "ext4",
    [string]$ExtraAppend = "",
    [string]$QemuBin = ""
)

if ($Cpus -lt 2) {
    Write-Error "Spec requires multi-CPU testing (Cpus >= 2). Do not test on a 1-CPU VM."
    exit 1
}

if ([string]::IsNullOrWhiteSpace($QemuBin)) {
    $cmd = Get-Command "qemu-system-aarch64.exe" -ErrorAction SilentlyContinue
    if ($cmd) {
        $QemuBin = $cmd.Source
    } elseif (Test-Path "C:\Program Files\qemu\qemu-system-aarch64.exe") {
        $QemuBin = "C:\Program Files\qemu\qemu-system-aarch64.exe"
    } else {
        Write-Error "qemu-system-aarch64.exe not found. Pass -QemuBin or add QEMU to PATH."
        exit 1
    }
}

if (-not (Test-Path $KernelImage)) {
    Write-Error "Kernel image not found: $KernelImage"
    exit 1
}
if (-not (Test-Path $Rootfs)) {
    Write-Error "Rootfs image not found: $Rootfs"
    exit 1
}

$append = "console=ttyAMA0 root=$RootDev rootfstype=$RootFsType rw"
if (-not [string]::IsNullOrWhiteSpace($ExtraAppend)) {
    $append = "$append $ExtraAppend"
}

$imgFormat = "raw"
if ($Rootfs -match "\.qcow2$") {
    $imgFormat = "qcow2"
}

$argsList = @(
    "-M", "virt",
    "-cpu", $CpuModel,
    "-smp", "$Cpus",
    "-m", "$MemoryMB",
    "-nographic",
    "-kernel", $KernelImage,
    "-append", $append,
    "-drive", "file=$Rootfs,format=$imgFormat,if=none,id=hd0",
    "-device", "virtio-blk-device,drive=hd0",
    "-netdev", "user,id=net0,hostfwd=tcp::$SshPort-:22",
    "-device", "virtio-net-device,netdev=net0"
)

if (-not [string]::IsNullOrWhiteSpace($Initrd)) {
    if (-not (Test-Path $Initrd)) {
        Write-Error "Initrd not found: $Initrd"
        exit 1
    }
    $argsList += @("-initrd", $Initrd)
}

Write-Host "Starting QEMU:" -ForegroundColor Cyan
Write-Host "  Binary : $QemuBin"
Write-Host "  Machine: virt | CPU: $CpuModel | SMP: $Cpus | RAM: ${MemoryMB}MB"
Write-Host "  SSH fwd: localhost:$SshPort -> guest:22"
Write-Host "  Exit   : Ctrl-A then X"
Write-Host ""

& $QemuBin @argsList
