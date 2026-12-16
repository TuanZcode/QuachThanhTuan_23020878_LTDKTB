# `sbpipe` — Character device hoạt động như pipe (QEMU ARM64, Linux 7.0)

Bài tập lớn cuối học phần **Lập trình điều khiển thiết bị** (HK I, 2026–2027).
Driver `sbpipe.ko` phát triển từ `simplebuf`: hai thiết bị `/dev/sbpipe0`, `/dev/sbpipe1`, mỗi thiết bị có ring buffer, mutex và wait queue riêng; nhiều tiến trình đọc/ghi đồng thời mà không mất, không đọc đôi, không trộn byte.

---

## 0. Nền tảng đã dùng để chạy bản nộp

**Nền tảng được chọn: QEMU (ARM64 `virt`).**

| Hạng mục | Giá trị |
|---|---|
| Host | Windows + WSL2, Ubuntu 26.04 (`resolute`), x86-64 |
| QEMU | 10.2.1 (`qemu-system-aarch64`), chạy bằng giả lập TCG (không có KVM) |
| Máy ảo | `-M virt -cpu cortex-a57 -smp 4 -m 2048` (4 CPU) |
| Kernel guest | Linux **7.0.0** (`linux-7.0.tar.xz` từ kernel.org, `arm64 defconfig` + các cờ debug ở mục 3) |
| Userspace guest | Ubuntu 26.04 arm64 dựng bằng `debootstrap` |
| Cross compiler | `aarch64-linux-gnu-gcc` 15.2.0 |

Kết quả lần chạy cuối (`logs/test_run_20261215_021509.log`): `TC-01..TC-15` và `CAP-512` đều `[PASS]`, `TC-16` (dmesg sạch) `[PASS]`, `FINAL RESULT: ALL TESTS PASSED (exit 0)`.

---

## 1. Cấu trúc thư mục

```text
sbpipe_23020884/
├── driver/
│   ├── sbpipe.c             # Mã nguồn module (có BUG_MODE=nolock / sleep_lock để demo lỗi)
│   └── Makefile             # Kbuild Makefile (cross-compile hoặc native)
├── tests/
│   ├── test_sbpipe.c        # Bộ test C (pthreads, poll, sigaction, EFAULT, stress 65 giây)
│   └── Makefile
├── scripts/
│   ├── run_qemu.sh          # Khởi động QEMU ARM64 virt từ Linux/WSL
│   ├── run_qemu.ps1         # Bản PowerShell tương đương (không dùng cho bản nộp)
│   └── verify_buggy.sh      # Chứng minh bộ test phát hiện lỗi bỏ lock / ngủ giữ lock
├── docs/
│   └── TEST_CASES.md        # Đặc tả TC-01..TC-16 và bảng đối chiếu yêu cầu
├── logs/                    # Log lần chạy cuối (dùng cho phụ lục báo cáo)
├── Makefile                 # Makefile tổng (all, prebuilt-all, clean)
├── run_tests.sh             # Script duy nhất chạy toàn bộ test, exit 0 khi đạt
└── README.md
```

---

## 2. Chuẩn bị trên host (WSL Ubuntu)

```bash
sudo apt update
sudo apt install -y build-essential flex bison bc libssl-dev libelf-dev \
  gcc-aarch64-linux-gnu qemu-system-arm \
  debootstrap qemu-user-binfmt e2fsprogs dos2unix rsync
```

- Trên Ubuntu mới, `qemu-user-static` là gói ảo; gói cần cài là `qemu-user-binfmt` (chọn bản không có `-hwe`).
- Kiểm tra: `qemu-system-aarch64 --version`, `aarch64-linux-gnu-gcc --version`, và `ls /proc/sys/fs/binfmt_misc/` phải có mục `qemu-aarch64`.

> **Lưu ý khi dán lệnh:** `sudo` hỏi mật khẩu sẽ nuốt các dòng dán tiếp theo. Chạy `sudo -v` trước, rồi chạy từng lệnh hoặc từng nhóm nhỏ.

Nếu project nằm trên ổ Windows (`/mnt/d/...`) và các script bị lỗi `bad interpreter` do xuống dòng kiểu Windows:

```bash
dos2unix run_tests.sh scripts/*.sh Makefile driver/Makefile tests/Makefile
git config core.autocrlf input
```

---

## 3. Build kernel Linux 7.0 ARM64 (có bật debug)

Đặt kernel trong ổ Linux của WSL (`~/btl`), không đặt ở `/mnt/d`.

```bash
mkdir -p ~/btl && cd ~/btl
wget https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-7.0.tar.xz
tar xf linux-7.0.tar.xz && mv linux-7.0 linux
cd linux
export ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-
make defconfig
scripts/config -e PROVE_LOCKING -e LOCKDEP -e DEBUG_ATOMIC_SLEEP \
  -e DEBUG_SPINLOCK -e DEBUG_MUTEXES -e DEBUG_LIST \
  -e MODULES -e MODULE_UNLOAD -e DEVTMPFS -e DEVTMPFS_MOUNT
make olddefconfig
grep -E "CONFIG_(PROVE_LOCKING|DEBUG_ATOMIC_SLEEP|DEBUG_MUTEXES|DEVTMPFS_MOUNT)=" .config   # 4 dòng =y
make -j$(nproc) Image modules       # 15–40 phút; nếu bị Killed (hết RAM) dùng make -j4
make modules_prepare
make -s kernelrelease               # 7.0.0
ls -lh arch/arm64/boot/Image        # khoảng 46M
```

Các cờ `PROVE_LOCKING` (lockdep) và `DEBUG_ATOMIC_SLEEP` để kernel báo lỗi nếu driver ngủ khi đang giữ spinlock hoặc khóa sai thứ tự.

---

## 4. Tạo `rootfs.img` (Ubuntu arm64 bằng debootstrap)

Chạy từng lệnh một:

```bash
cd ~/btl
truncate -s 4G rootfs.img && mkfs.ext4 -F rootfs.img
sudo mkdir -p /mnt/qemu_root
sudo mount -o loop rootfs.img /mnt/qemu_root
sudo debootstrap --arch=arm64 --foreign --include=kmod,openssh-server,gcc,make \
  resolute /mnt/qemu_root http://ports.ubuntu.com/ubuntu-ports
sudo chroot /mnt/qemu_root /debootstrap/debootstrap --second-stage   # kết thúc bằng "Base system installed successfully."
sudo chroot /mnt/qemu_root /bin/sh -c "passwd -d root"
echo '/dev/vda / ext4 defaults 0 1' | sudo tee /mnt/qemu_root/etc/fstab
echo sbpipe-vm | sudo tee /mnt/qemu_root/etc/hostname
sudo umount /mnt/qemu_root
```

- `--foreign` giải nén gói trước; giai đoạn 2 chạy trong chroot nhờ `qemu-user-binfmt` (cờ `F` của `binfmt_misc` nên không cần chép `qemu-aarch64` vào rootfs).
- Project này chỉ cần gói `kmod` (có `insmod`, `rmmod`, `modinfo`); `openssh-server`, `gcc`, `make` là tùy chọn.
- Nếu `resolute` không có trên `ports.ubuntu.com`, đổi sang `noble`.

---

## 5. Biên dịch driver và bộ test (cross-compile trên WSL)

**Build trong ổ Linux (`~/btl/build`), không build trực tiếp trên `/mnt/d`.** Build trên ổ NTFS bị lệch đồng hồ và `make` in 12 dòng `Warning: File ... has modification time ... in the future` / `Clock skew detected`.

```bash
mkdir -p /home/student/btl/build
rsync -a --delete --exclude .git --exclude logs /mnt/d/GitHub_Project/sbpipe_23020884/ /home/student/btl/build/
ls /home/student/btl/build          # phải thấy Makefile, driver, tests, scripts, run_tests.sh ...
```

> Dùng **đường dẫn đầy đủ** (có dấu `/` ở cuối nguồn). Nếu một biến như `$PRJ` rỗng, lệnh `rsync` sẽ chép cả thư mục gốc `/`.

```bash
cd /home/student/btl/build
export ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- KDIR=/home/student/btl/linux
make clean
make prebuilt-all 2>&1 | tee /tmp/build.log
```

`prebuilt-all` tạo ra: `driver/sbpipe.ko` (bản sạch), `driver/sbpipe_nolock.ko`, `driver/sbpipe_sleep_lock.ko` (hai bản lỗi cố ý) và `tests/test_sbpipe`.

Kiểm tra không có cảnh báo và đúng phiên bản kernel:

```bash
grep -ci "warning" /tmp/build.log                                              # 0
grep -cE "\.(c|h):[0-9]+(:[0-9]+)?: (warning|error)" /tmp/build.log            # 0
ls -lh driver/*.ko tests/test_sbpipe
modinfo driver/sbpipe.ko | grep -E "vermagic|^name"                            # vermagic: 7.0.0 SMP preempt mod_unload aarch64
```

> **Phải truyền `KDIR`.** Nếu quên, `driver/Makefile` dùng `/lib/modules/$(uname -r)/build` của WSL (kernel `...-microsoft-standard-WSL2`) và báo `No rule to make target 'clean'` hoặc tạo module sai phiên bản. Nếu `insmod` báo `Invalid module format`, so sánh `modinfo driver/sbpipe.ko | grep vermagic` với `uname -r` trong máy ảo.

---

## 6. Chép project vào `rootfs.img`

Máy ảo trong cấu hình này **không có mạng** (`eth0` luôn `DOWN`), nên không dùng `scp`. Chép bằng cách mount `rootfs.img` khi QEMU **đã tắt**. Thư mục `/root` trong rootfs chỉ cho root đọc, nên mọi lệnh đụng tới nó đều cần `sudo` (kể cả dấu `*`):

```bash
sudo mount -o loop /home/student/btl/rootfs.img /mnt/qemu_root
sudo rm -rf /mnt/qemu_root/root/sbpipe
sudo mkdir -p /mnt/qemu_root/root/sbpipe
sudo cp -r /home/student/btl/build/. /mnt/qemu_root/root/sbpipe/
sudo sh -c 'chmod +x /mnt/qemu_root/root/sbpipe/run_tests.sh /mnt/qemu_root/root/sbpipe/scripts/*.sh'
sudo ls -l /mnt/qemu_root/root/sbpipe/driver /mnt/qemu_root/root/sbpipe/tests
sudo umount /mnt/qemu_root
```

Phải thấy `sbpipe.ko`, `sbpipe_nolock.ko`, `sbpipe_sleep_lock.ko` và `test_sbpipe`.

---

## 7. Khởi động máy ảo

Bản nộp được chạy bằng lệnh QEMU dưới đây (**kernel boot thẳng vào `bash`, không qua systemd**):

```bash
qemu-system-aarch64 -M virt -cpu cortex-a57 -smp 4 -m 2048 -nographic \
  -kernel /home/student/btl/linux/arch/arm64/boot/Image \
  -append "console=ttyAMA0 root=/dev/vda rootfstype=ext4 rw init=/bin/bash" \
  -drive file=/home/student/btl/rootfs.img,format=raw,if=none,id=hd0 \
  -device virtio-blk-device,drive=hd0
```

Lý do dùng `init=/bin/bash`: với rootfs debootstrap tối giản, dịch vụ `serial-getty@ttyAMA0` có thể hết thời gian chờ thiết bị (`Timed out waiting for device dev-ttyAMA0.device`) và console không hiện dấu nhắc đăng nhập, dù kernel và hệ thống vẫn boot. Boot thẳng vào `bash` luôn cho dấu nhắc ngay.

Boot mất khoảng 1–2 phút (TCG). Khi thấy `root@(none):/#` (hai dòng `cannot set terminal process group` và `no job control` là bình thường), gõ từng dòng:

```bash
mount -t proc proc /proc
mount -t sysfs sysfs /sys
export HOME=/root TERM=linux PATH=/usr/sbin:/usr/bin:/sbin:/bin
hostname sbpipe-vm
exec bash
cd /root/sbpipe
```

Phải mount cả `proc` lẫn `sysfs`: `TC-13` đọc `/proc/modules`, `/proc/devices` và kiểm tra `/sys/class/sbpipe`.

Kiểm tra nền tảng (đưa vào báo cáo mục 1):

```bash
uname -r                                          # 7.0.0
nproc                                             # 4  (đề cấm kiểm thử trên 1 CPU)
ls /proc/lockdep_stats                            # tồn tại khi CONFIG_PROVE_LOCKING=y
dmesg | grep -i "lock dependency validator"
```

Ghi chú vận hành:

- Vì `bash` là tiến trình `init` và không có terminal điều khiển, **`Ctrl-C` không có tác dụng**.
- Tắt máy ảo bình thường: `sync` rồi `poweroff -f`, đợi `reboot: Power down` và QEMU tự thoát. Tắt đột ngột: `Ctrl-A` rồi nhả ra, bấm `X`.
- **Không mount `rootfs.img` trên host khi QEMU còn chạy.**
- `scripts/run_qemu.sh` khởi động cùng cấu hình máy ảo (biến `KERNEL`, `ROOTFS`, `CPUS`, `MEMORY_MB`, `EXTRA_APPEND`) nhưng gắn thêm card mạng `virtio-net` và không đặt `init=/bin/bash`; lần chạy nộp dùng lệnh QEMU trực tiếp ở trên.

---

## 8. Chạy kiểm thử chuẩn

Thứ tự cố định: chạy demo bản lỗi **trước**, rồi **tắt và bật lại máy ảo**, và chạy bản đầy đủ **sau cùng** trên máy vừa khởi động để lần chạy cuối là driver sạch.

### Bước A: Chứng minh bộ test phát hiện được lỗi thật (`logs/buggy_demo.log`)

Trong máy ảo:

```bash
cd /root/sbpipe
./scripts/verify_buggy.sh --no-build
```

Script nạp lần lượt `sbpipe_nolock.ko` (bỏ lock: `TC-08`, `TC-14` phải thất bại, in `[EXPECTED FAIL]`) và `sbpipe_sleep_lock.ko` (ngủ khi giữ lock: `TC-04` treo, bị `timeout 8` bắt lại, in `[EXPECTED FAIL]`), rồi lưu `logs/buggy_demo.log`. Sau đó `sync`, `poweroff -f`, và boot lại như mục 7.

### Bước B: Chạy toàn bộ bộ test lần cuối (stress 65 giây ≥ 60 giây)

```bash
cd /root/sbpipe
./run_tests.sh --no-build
echo "Exit code: $?"
```

Mất khoảng 2–3 phút. Sau dòng `FINAL RESULT: ALL TESTS PASSED (exit 0)`, dấu nhắc trở về và `Exit code: 0`.

| Tùy chọn của `run_tests.sh` | Ý nghĩa |
|---|---|
| `--no-build` | Dùng module và `test_sbpipe` đã biên dịch ở host (cách dùng cho bản nộp) |
| `--quick` | Stress 5 giây, chỉ để thử nhanh, **không dùng cho bản nộp** |
| `--stress-secs=N` | Đặt thời gian stress |
| `--skip-cap-test` | Bỏ phần kiểm tra tham số `capacity=512` |

Script chỉ chạy được bằng `root`. Phần biên dịch ngay trong máy ảo (không có `--no-build`) cần `gcc`, `make` và kernel build tree; lần chạy nộp không dùng cách này.

### Xem nhanh bảng đạt/không đạt

```bash
grep -E "^\[(PASS|FAIL)\]|FINAL RESULT" logs/latest_test_run.log
```

`TC-01`, `TC-03`, `TC-08` xuất hiện hai lần trong log vì được chạy lại với `capacity=512` (phần `CAP-512`).

---

## 9. Lấy log ra khỏi máy ảo

Khi QEMU đã tắt hẳn (`reboot: Power down`), trong WSL, chạy từng lệnh:

```bash
sudo mount -o loop /home/student/btl/rootfs.img /mnt/qemu_root
sudo sh -c 'cp /mnt/qemu_root/root/sbpipe/logs/*.log /mnt/d/GitHub_Project/sbpipe_23020884/logs/'
sudo umount /mnt/qemu_root
ls -l /mnt/d/GitHub_Project/sbpipe_23020884/logs/
```

Chép **từng file `.log`**, không dùng `cp -r`: nếu một lần chạy bị ngắt giữa chừng, thư mục `logs/` còn file FIFO tạm `.log_pipe_<pid>` và ổ NTFS không tạo được loại file này (`cannot create fifo ... Operation not permitted`). Xóa nó bằng `sudo rm -f /mnt/qemu_root/root/sbpipe/logs/.log_pipe_*`.

Log của lần chạy cuối:

| File | Nội dung |
|---|---|
| `logs/test_run_20261215_021509.log`, `logs/latest_test_run.log` | Kết quả toàn bộ test case |
| `logs/dmesg_20261215_021509.log`, `logs/latest_dmesg.log` | `dmesg` phát sinh trong lần chạy test |
| `logs/buggy_demo.log` | Kết quả chạy bản driver lỗi cố ý |

---

## 10. Nạp / gỡ module thủ công

```bash
insmod driver/sbpipe.ko                    # capacity mặc định 4096
insmod driver/sbpipe.ko capacity=512       # hoặc đặt dung lượng khác
ls -l /dev/sbpipe0 /dev/sbpipe1
cat /sys/module/sbpipe/parameters/capacity
dmesg | tail -n 10
rmmod sbpipe                               # báo "Device or resource busy" nếu còn file đang mở
```

---

## 11. Các test case

Chi tiết từng test case (mã số, yêu cầu được kiểm tra, điều kiện ban đầu, các bước, kết quả mong đợi, tiêu chí đạt/không đạt) và bảng đối chiếu với đặc tả nằm trong [`docs/TEST_CASES.md`](docs/TEST_CASES.md).

`TC-13` kiểm tra: `rmmod` bị từ chối khi còn file mở; sau khi đóng hết file, `rmmod` thành công và không còn `/dev/sbpipe*`, dòng trong `/proc/modules`, dòng `sbpipe` trong `/proc/devices` và thư mục `/sys/class/sbpipe`.

---

## 12. Thiết kế đồng thời (tóm tắt)

- **Khóa**: mỗi thiết bị (`struct sbpipe_dev`) có một `struct mutex lock` riêng bảo vệ `buf`, `head`, `tail`, `count`, `readers`, `writers`; hai thiết bị không dùng chung trạng thái.
- **Vì sao `mutex` thay cho `spinlock`**: `copy_to_user()` và `copy_from_user()` có thể gây page fault và ngủ; gọi chúng khi giữ spinlock vi phạm ngữ cảnh atomic (`BUG: sleeping function called from invalid context`). Với mutex, việc kiểm tra điều kiện, chép dữ liệu và cập nhật `head`/`tail`/`count` nằm trong một đoạn được khóa, nên `-EFAULT` không làm đổi buffer (dữ liệu được chép vào/ra trước khi cập nhật chỉ số).
- **Trình tự ngủ/đánh thức**: `mutex_unlock()` **trước** `wait_event_interruptible()`, sau khi tỉnh `mutex_lock_interruptible()` rồi **kiểm tra lại điều kiện** trong vòng `while`. `wake_up_interruptible()` được gọi **sau khi nhả mutex**, nên không ngủ khi giữ lock mà phía đánh thức cần.
- **Hai wait queue**: `read_wq` (đánh thức khi `write()` thêm dữ liệu hoặc khi `release()` đưa `writers` về 0) và `write_wq` (khi `read()` giải phóng chỗ).
- **Bất biến của ring buffer**: `0 ≤ count ≤ capacity`; `head`, `tail` luôn `< capacity`; buffer đầy (`count == capacity`) được phân biệt với rỗng (`count == 0`) bằng `count`, vì khi đó `head == tail`.
- **Ghi chú kỹ thuật**:
  - `lseek()` trả `-ESPIPE`: `stream_open()` trong `sbpipe_open()` xóa `FMODE_LSEEK`; không gán `.llseek = no_llseek` (đã bị gỡ từ Linux 6.12).
  - `write()` ≤ 64 byte là nguyên tử (chờ đủ chỗ trống rồi ghi một lần). Nếu `capacity < 64`, `write()` có `len > capacity` không thể chứa trọn nên driver hạ điều kiện xuống 1 byte để tránh deadlock; tính nguyên tử tuyệt đối áp dụng khi `capacity ≥ 64` (mặc định 4096).
  - `poll()` báo `EPOLLIN | EPOLLRDNORM` khi `count > 0`, `EPOLLOUT | EPOLLWRNORM` khi còn chỗ trống, và `EPOLLHUP` cho đầu đọc khi `writers == 0`.
  - `write()` khi không còn reader vẫn lưu vào buffer (đề không yêu cầu hành vi `EPIPE`).

---

## 13. Sự cố thường gặp khi chạy trên WSL + QEMU

| Hiện tượng | Nguyên nhân và cách xử lý |
|---|---|
| `Package 'qemu-user-static' has no installation candidate` | Gói đã đổi tên; cài `qemu-user-binfmt`. |
| `make` báo `No rule to make target 'clean'` với đường dẫn `...-microsoft-standard-WSL2` | Quên `KDIR`; truyền `KDIR=/home/student/btl/linux`. |
| 12 dòng `Warning: File ... in the future` / `Clock skew detected` | Build trên ổ NTFS (`/mnt/d`); build trong `~/btl/build`. |
| `bad interpreter` / `^M` khi chạy script | Xuống dòng kiểu Windows; chạy `dos2unix`. |
| `sudo` bị lỗi hoặc các lệnh dán sau đó biến mất | `sudo` hỏi mật khẩu nuốt các dòng dán; chạy `sudo -v` trước, rồi chạy từng lệnh. |
| `ls`/`chmod` với `/root/sbpipe` báo `Permission denied` hoặc `No such file or directory` | `/root` của rootfs chỉ cho root; dùng `sudo`, và `sudo sh -c '... *.sh'` khi có dấu `*`. |
| Console dừng ở `graphical.target`, không có dấu nhắc đăng nhập | Dịch vụ `serial-getty` hết thời gian chờ; boot với `init=/bin/bash` (mục 7). |
| Trong máy ảo `eth0` luôn `DOWN`, `scp` bị `Connection reset` | Không có mạng trong cấu hình này; chép file bằng cách mount `rootfs.img` (mục 6, 9). |
| `cp: cannot create fifo ... .log_pipe_...` | Chép từng file `*.log` thay vì `cp -r` (mục 9). |
| Dòng `hrtimer: interrupt took ... ns` trong `dmesg` (có thể xuất hiện lúc stress) | Thông báo `pr_warn_once` của kernel khi giả lập TCG chậm; không phải oops/BUG/WARNING, và `TC-16` không coi là lỗi. |
