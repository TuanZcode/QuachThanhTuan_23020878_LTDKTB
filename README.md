# SBPIPE — Character Device với Ring Buffer và Đồng bộ hóa

<p align="center">
  TRƯỜNG ĐẠI HỌC CÔNG NGHỆ – ĐHQGHN  
  KHOA ĐIỆN TỬ VIỄN THÔNG
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Platform-Linux%20Kernel-blue?style=flat-square">
  <img src="https://img.shields.io/badge/Architecture-ARM64-green?style=flat-square">
  <img src="https://img.shields.io/badge/Kernel-7.0.0-orange?style=flat-square">
  <img src="https://img.shields.io/badge/Test%20Cases-16-success?style=flat-square">
  <img src="https://img.shields.io/badge/Language-C-informational?style=flat-square">
</p>

<p align="center">
  ĐỒ ÁN HỌC PHẦN: LẬP TRÌNH ĐIỀU KHIỂN THIẾT BỊ
</p>

<p align="center">
  <strong>Sinh viên thực hiện:</strong> Quách Thanh Tuấn<br>
  <strong>Mã sinh viên:</strong> 23020878<br>
  <strong>Lớp học phần:</strong> ELT3297_1<br>
  <strong>Học kỳ:</strong> I – Năm học 2026–2027
</p>

---

## MỤC LỤC

1. [Giới thiệu đề tài](#1-giới-thiệu-đề-tài)
2. [Mục tiêu thực hiện](#2-mục-tiêu-thực-hiện)
3. [Kiến trúc và nguyên lý hoạt động](#3-kiến-trúc-và-nguyên-lý-hoạt-động)
4. [Các chức năng chính](#4-các-chức-năng-chính)
5. [Môi trường phát triển và kiểm thử](#5-môi-trường-phát-triển-và-kiểm-thử)
6. [Cấu trúc thư mục dự án](#6-cấu-trúc-thư-mục-dự-án)
7. [Cài đặt và biên dịch](#7-cài-đặt-và-biên-dịch)
8. [Khởi chạy QEMU và kết nối thư mục](#8-khởi-chạy-qemu-và-kết-nối-thư-mục)
9. [Chạy bộ kiểm thử tự động](#9-chạy-bộ-kiểm-thử-tự-động)
10. [Kiểm thử các phiên bản lỗi](#10-kiểm-thử-các-phiên-bản-lỗi)
11. [Kiểm thử dung lượng Ring Buffer](#11-kiểm-thử-dung-lượng-ring-buffer)
12. [Kết quả thực nghiệm](#12-kết-quả-thực-nghiệm)
13. [Log kiểm thử](#13-log-kiểm-thử)
14. [Xử lý lỗi thường gặp](#14-xử-lý-lỗi-thường-gặp)
15. [Hạn chế và hướng phát triển](#15-hạn-chế-và-hướng-phát-triển)
16. [Tài liệu tham khảo](#16-tài-liệu-tham-khảo)

---

## 1. GIỚI THIỆU ĐỀ TÀI

SBPIPE là một Linux Character Device Driver được xây dựng nhằm tìm hiểu cơ chế lập trình điều khiển thiết bị trong nhân Linux.

Driver cung cấp hai thiết bị ký tự độc lập:

- `/dev/sbpipe0`
- `/dev/sbpipe1`

Mỗi thiết bị sử dụng một Ring Buffer riêng để lưu trữ dữ liệu. Các tiến trình có thể thực hiện thao tác đọc và ghi thông qua giao diện file thông thường của Linux.

Để bảo đảm an toàn khi nhiều tiến trình cùng truy cập, driver sử dụng Mutex và Wait Queue để đồng bộ hóa các thao tác đọc, ghi và chờ dữ liệu.

Dự án được biên dịch và kiểm thử trên môi trường QEMU ARM64 chạy Debian GNU/Linux 12 với Linux Kernel 7.0.0.

Repository: https://github.com/TuanZcode/QuachThanhTuan_23020878_LTDKTB

---

## 2. MỤC TIÊU THỰC HIỆN

Các mục tiêu chính của đề tài:

1. Tìm hiểu cấu trúc và nguyên lý hoạt động của Linux Character Device Driver.
2. Xây dựng driver hỗ trợ nhiều thiết bị ký tự độc lập.
3. Cài đặt Ring Buffer để lưu trữ dữ liệu theo cơ chế FIFO.
4. Sử dụng Mutex để bảo vệ dữ liệu khi có nhiều tiến trình truy cập đồng thời.
5. Sử dụng Wait Queue để triển khai cơ chế đọc và ghi có chờ.
6. Hỗ trợ các chế độ Blocking và Non-blocking I/O.
7. Triển khai giao diện `poll()` để theo dõi trạng thái thiết bị.
8. Xây dựng bộ kiểm thử tự động gồm 16 test case.
9. Thử nghiệm các phiên bản driver có chủ đích chứa lỗi đồng bộ hóa.

---

## 3. KIẾN TRÚC VÀ NGUYÊN LÝ HOẠT ĐỘNG

### 3.1. Kiến trúc tổng thể

Hệ thống được tổ chức thành các thành phần:

- User Space: Các chương trình ứng dụng thực hiện đọc và ghi dữ liệu.
- Character Device Interface: Cung cấp giao diện `/dev/sbpipe0` và `/dev/sbpipe1`.
- SBPIPE Driver: Xử lý các thao tác `open()`, `read()`, `write()`, `poll()` và `release()`.
- Ring Buffer: Lưu trữ dữ liệu trung gian.
- Synchronization: Sử dụng Mutex và Wait Queue để đồng bộ hóa truy cập.

### 3.2. Ring Buffer

Mỗi thiết bị sở hữu một Ring Buffer độc lập với dung lượng mặc định 4096 byte.

Ring Buffer sử dụng hai chỉ số:

- `head`: Vị trí ghi dữ liệu tiếp theo.
- `tail`: Vị trí đọc dữ liệu tiếp theo.

Dữ liệu được xử lý theo nguyên tắc FIFO (First In, First Out).

Khi chỉ số đạt cuối vùng nhớ, nó quay trở lại vị trí đầu tiên, tạo thành bộ đệm vòng.

### 3.3. Cơ chế đồng bộ hóa

Mutex

Mutex bảo vệ các thao tác truy cập và cập nhật trạng thái Ring Buffer, tránh Race Condition khi nhiều tiến trình đọc và ghi đồng thời.

Wait Queue

Wait Queue được sử dụng để xử lý các trường hợp:

- Tiến trình đọc phải chờ khi bộ đệm đang rỗng.
- Tiến trình ghi phải chờ khi bộ đệm đã đầy.
- Tiến trình được đánh thức khi trạng thái bộ đệm thay đổi.

### 3.4. Luồng hoạt động

1. Tiến trình mở thiết bị bằng `open()`.
2. Driver xác định thiết bị tương ứng.
3. Tiến trình ghi dữ liệu thông qua `write()`.
4. Dữ liệu được đưa vào Ring Buffer.
5. Wait Queue đánh thức tiến trình đang chờ đọc.
6. Tiến trình đọc dữ liệu thông qua `read()`.
7. Khi dữ liệu được lấy ra, vùng đệm được giải phóng.
8. Tiến trình ghi đang chờ có thể tiếp tục hoạt động.
9. Khi đóng thiết bị, driver xử lý trạng thái file và tài nguyên liên quan.

---

## 4. CÁC CHỨC NĂNG CHÍNH

| Chức năng | Mô tả |
|:---|:---|
| Character Device | Cung cấp hai thiết bị ký tự độc lập |
| Ring Buffer | Lưu trữ dữ liệu theo FIFO |
| `open()` | Mở thiết bị |
| `read()` | Đọc dữ liệu từ bộ đệm |
| `write()` | Ghi dữ liệu vào bộ đệm |
| `release()` | Đóng thiết bị |
| Blocking I/O | Chờ khi bộ đệm rỗng hoặc đầy |
| Non-blocking I/O | Trả về ngay khi không thể thực hiện thao tác |
| `poll()` | Theo dõi khả năng đọc và ghi |
| Mutex | Bảo vệ dữ liệu khi truy cập đồng thời |
| Wait Queue | Đồng bộ hóa các tiến trình đang chờ |
| EOF | Xử lý trạng thái kết thúc dữ liệu khi không còn writer |

Driver sử dụng `stream_open()` để thiết lập cơ chế truy cập dạng luồng, không hỗ trợ truy cập dữ liệu theo vị trí.

---

## 5. MÔI TRƯỜNG PHÁT TRIỂN VÀ KIỂM THỬ

| Nhóm thông số | Thành phần | Giá trị |
|:---|:---|:---|
| Máy chủ | Hệ điều hành | Windows 11 |
| Máy chủ | Môi trường Linux | WSL2 Ubuntu |
| Máy chủ | Kiến trúc | x86_64 |
| Ảo hóa | Công cụ | QEMU 10.2.1 |
| Ảo hóa | Machine | `virt` |
| Ảo hóa | CPU | Cortex-A57 |
| Ảo hóa | Số lượng CPU | 4 vCPU |
| Ảo hóa | Bộ nhớ RAM | 2048 MB |
| Ảo hóa | Phương thức tăng tốc | TCG |
| Máy ảo | Hệ điều hành | Debian GNU/Linux 12 |
| Máy ảo | Kiến trúc | ARM64 (aarch64) |
| Máy ảo | Linux Kernel | 7.0.0 |
| Biên dịch | Cross Compiler | `aarch64-linux-gnu-gcc` |
| Biên dịch | Phiên bản Compiler | 15.2.0 |
| Kết nối | Giao thức chia sẻ | Virtio 9p |
| Kết nối | Phiên bản giao thức | 9p2000.L |
| Driver | Số thiết bị | 2 |
| Driver | Dung lượng Ring Buffer mặc định | 4096 byte/thiết bị |

---

## 6. CẤU TRÚC THƯ MỤC DỰ ÁN

```text
QuachThanhTuan_23020878_LTDKTB/
│
├── driver/
│   ├── sbpipe.c
│   └── Makefile
│
├── tests/
│   └── test_sbpipe.c
│
├── scripts/
│   ├── run_qemu.sh
│   └── demo_bugs.sh
│
├── docs/
│   └── TEST_CASES.md
│
├── logs/
│
├── run_tests.sh
├── run_capacity_test.sh
├── Makefile
└── README.md
```

### Mô tả các thành phần

| Thành phần | Vai trò |
|:---|:---|
| `driver/sbpipe.c` | Mã nguồn Linux Character Device Driver |
| `driver/Makefile` | Cấu hình biên dịch Kernel Module |
| `tests/test_sbpipe.c` | Chương trình kiểm thử 16 test case |
| `scripts/run_qemu.sh` | Khởi chạy máy ảo QEMU |
| `scripts/demo_bugs.sh` | Trình diễn hai phiên bản driver có lỗi |
| `docs/TEST_CASES.md` | Tài liệu mô tả các test case |
| `logs/` | Lưu kết quả và log kiểm thử |
| `run_tests.sh` | Tự động chạy bộ kiểm thử chính và quản lý vòng đời module |
| `run_capacity_test.sh` | Kiểm thử các mức dung lượng Ring Buffer |
| `Makefile` | Các mục tiêu biên dịch tổng thể |
| `README.md` | Tài liệu hướng dẫn dự án |

---

## 7. CÀI ĐẶT VÀ BIÊN DỊCH

### 7.1. Clone repository

```bash
git clone https://github.com/TuanZcode/QuachThanhTuan_23020878_LTDKTB.git
```

### 7.2. Truy cập thư mục dự án

```bash
cd QuachThanhTuan_23020878_LTDKTB
```

### 7.3. Cài đặt các công cụ cần thiết trên Ubuntu WSL2

```bash
sudo apt update
```

```bash
sudo apt install -y build-essential gcc make git qemu-system-arm gcc-aarch64-linux-gnu
```

### 7.4. Biên dịch Kernel Module

Sử dụng Kernel Source Linux 7.0 đã được chuẩn bị trong môi trường WSL2.

```bash
make prebuilt-all KDIR=$HOME/linux-7.0 ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-
```

Sau khi biên dịch thành công, các Kernel Module được tạo ra để sử dụng trong môi trường QEMU.

---

## 8. KHỞI CHẠY QEMU VÀ KẾT NỐI THƯ MỤC

### 8.1. Khởi chạy máy ảo

Từ thư mục dự án trên WSL2, thực hiện:

```bash
sudo ./scripts/run_qemu.sh
```

Máy ảo khởi động Debian GNU/Linux 12 trên kiến trúc ARM64.

Đăng nhập bằng tài khoản đã được cấu hình trong máy ảo.

### 8.2. Kết nối thư mục dự án qua Virtio 9p

Trong máy ảo Debian, tạo thư mục mount:

```bash
sudo mkdir -p /mnt/host
```

Mount thư mục chia sẻ:

```bash
sudo mount -t 9p -o trans=virtio,version=9p2000.L hostshare /mnt/host
```

### 8.3. Truy cập mã nguồn

Nếu thư mục dự án nằm bên trong thư mục chia sẻ:

```bash
cd /mnt/host/QuachThanhTuan_23020878_LTDKTB
```

Nếu thư mục dự án được mount trực tiếp vào `/mnt/host`:

```bash
cd /mnt/host
```

### 8.4. Biên dịch chương trình kiểm thử

```bash
gcc -Wall -Wextra -O2 -pthread tests/test_sbpipe.c -o tests/test_sbpipe
```

---

## 9. CHẠY BỘ KIỂM THỬ TỰ ĐỘNG

### 9.1. Tổng quan

Dự án xây dựng bộ kiểm thử tự động gồm 16 test case, từ TC-01 đến TC-16.

Script `run_tests.sh` chịu trách nhiệm điều phối quá trình kiểm thử, bao gồm quản lý vòng đời nạp và gỡ Kernel Module. Người dùng không cần tự thực hiện `insmod` hoặc `rmmod` trong quy trình kiểm thử thông thường.

### 9.2. Chạy toàn bộ 16 test case

```bash
sudo ./run_tests.sh --no-build
```

Tùy chọn `--no-build` sử dụng các tệp đã được biên dịch sẵn, không thực hiện lại bước build.

### 9.3. Các tùy chọn kiểm thử

Chạy chế độ nhanh:

```bash
sudo ./run_tests.sh --quick
```

Chạy với thời gian stress tùy chỉnh:

```bash
sudo ./run_tests.sh --stress-secs=30
```

Chạy bộ kiểm thử bằng các tệp đã biên dịch:

```bash
sudo ./run_tests.sh --no-build
```

Thời gian stress mặc định của bộ kiểm thử là 65 giây.

### 9.4. Danh sách 16 test case

| Test case | Nội dung kiểm thử |
|:---:|:---|
| TC-01 | Kiểm tra thiết bị và thao tác mở |
| TC-02 | Kiểm tra đọc và ghi dữ liệu |
| TC-03 | Kiểm tra tính độc lập và FIFO |
| TC-04 | Kiểm tra Blocking Read |
| TC-05 | Kiểm tra Blocking Write |
| TC-06 | Kiểm tra EOF |
| TC-07 | Kiểm tra trạng thái bộ đệm đầy |
| TC-08 | Kiểm tra Atomic Write và tính toàn vẹn dữ liệu |
| TC-09 | Kiểm tra Non-blocking I/O |
| TC-10 | Kiểm tra xử lý tín hiệu |
| TC-11 | Kiểm tra lỗi truy cập bộ nhớ EFAULT |
| TC-12 | Kiểm tra giao diện poll |
| TC-13 | Kiểm tra tham chiếu module và giải phóng tài nguyên |
| TC-14 | Kiểm thử đồng thời kéo dài |
| TC-15 | Kiểm tra nhiều kích thước gói dữ liệu |
| TC-16 | Kiểm tra cảnh báo và lỗi Kernel |

Chi tiết từng trường hợp kiểm thử được trình bày trong `docs/TEST_CASES.md`.

---

## 10. KIỂM THỬ CÁC PHIÊN BẢN LỖI

### 10.1. Mục đích

Ngoài phiên bản driver hoạt động bình thường, dự án xây dựng hai phiên bản có chủ đích chứa lỗi để đánh giá khả năng phát hiện lỗi đồng bộ hóa.

### 10.2. Phiên bản nolock

Phiên bản `nolock` loại bỏ cơ chế bảo vệ Mutex tại các vị trí cần đồng bộ hóa.

Hậu quả có thể xảy ra:

- Race Condition khi nhiều tiến trình truy cập đồng thời.
- Dữ liệu đọc và ghi không nhất quán.
- Mất dữ liệu hoặc sai lệch dữ liệu.
- Không bảo đảm tính toàn vẹn của Ring Buffer.

### 10.3. Phiên bản sleep_lock

Phiên bản `sleep_lock` tạo tình huống tiến trình phải ngủ trong khi vẫn giữ Mutex.

Hậu quả có thể xảy ra:

- Tiến trình khác không thể lấy được Mutex.
- Hoạt động đọc và ghi có thể bị đình trệ.
- Có nguy cơ gây Deadlock hoặc tình trạng chờ kéo dài.

### 10.4. Chạy chương trình trình diễn lỗi

```bash
sudo ./scripts/demo_bugs.sh --no-build
```

Script sử dụng các phiên bản Kernel Module lỗi đã được biên dịch sẵn và chương trình kiểm thử để trình diễn những vấn đề đồng bộ hóa.

---

## 11. KIỂM THỬ DUNG LƯỢNG RING BUFFER

### 11.1. Mục đích

Ngoài bộ kiểm thử chính gồm 16 test case, dự án cung cấp script riêng để kiểm tra khả năng hoạt động của Ring Buffer với các mức dung lượng khác nhau.

Phần kiểm thử này độc lập với `run_tests.sh` và không được tính vào tổng số 16 test case.

### 11.2. Thực hiện kiểm thử

Kiểm thử dung lượng 512 byte:

```bash
sudo ./run_capacity_test.sh 512
```

Kiểm thử dung lượng 1024 byte:

```bash
sudo ./run_capacity_test.sh 1024
```

Kiểm thử dung lượng 4096 byte:

```bash
sudo ./run_capacity_test.sh 4096
```

Kiểm thử dung lượng 8192 byte:

```bash
sudo ./run_capacity_test.sh 8192
```

### 11.3. Ý nghĩa

Việc thay đổi dung lượng giúp đánh giá:

- Khả năng xử lý khi Ring Buffer có kích thước nhỏ.
- Hoạt động khi bộ đệm đầy hoặc rỗng.
- Tính đúng đắn của cơ chế vòng.
- Tính ổn định của thao tác đọc và ghi với nhiều dung lượng khác nhau.

---

## 12. KẾT QUẢ THỰC NGHIỆM

### 12.1. Kết quả tổng quát

Bộ kiểm thử chính được thiết kế với 16 test case, bao phủ các chức năng cơ bản, cơ chế đồng bộ hóa, xử lý lỗi và kiểm thử đồng thời.

| Chỉ tiêu | Giá trị |
|:---|---:|
| Tổng số test case | 16 |
| Số test PASS | 16 |
| Số test FAIL | 0 |
| Tỷ lệ thành công | 100% |
| Kết quả tổng thể | PASS |

### 12.2. Kết quả kiểm thử đồng thời TC-14

TC-14 thực hiện kiểm thử đồng thời với nhiều tiến trình đọc và ghi trong thời gian 65 giây.

| Nhóm thông số | Chỉ tiêu | Kết quả |
|:---|:---|---:|
| Cấu hình | Số Writer | 4 |
| Cấu hình | Số Reader | 4 |
| Cấu hình | Kích thước packet | 32 byte |
| Thời gian | Thời gian kiểm thử | 65 giây |
| Dữ liệu | Tổng packet ghi | 1.389.644 |
| Dữ liệu | Tổng packet đọc | 1.389.644 |
| Dữ liệu | Tổng byte ghi | 44.468.608 byte |
| Dữ liệu | Tổng byte đọc | 44.468.608 byte |
| Đối chiếu | Tính toàn vẹn dữ liệu | MATCH |

Kết quả cho thấy số lượng dữ liệu ghi và đọc khớp nhau trong lần thực nghiệm được ghi nhận.

### 12.3. Kiểm tra trạng thái Kernel

| Thành phần kiểm tra | Ý nghĩa | Kết quả ghi nhận |
|:---|:---|:---:|
| Kernel Oops | Lỗi nghiêm trọng trong Kernel | Không phát hiện |
| BUG | Phát hiện lỗi nội bộ Kernel | Không phát hiện |
| WARNING | Cảnh báo Kernel | Không phát hiện |
| Lockdep | Phát hiện vấn đề khóa và đồng bộ | Không phát hiện |
| KASAN | Phát hiện lỗi truy cập bộ nhớ | Không phát hiện |
| UBSAN | Phát hiện hành vi không xác định | Không phát hiện |

---

## 13. LOG KIỂM THỬ

### 13.1. Vị trí lưu log

Các tệp log được lưu trong thư mục:

```text
logs/
```

Log giúp theo dõi:

- Kết quả từng test case.
- Thời gian thực hiện.
- Thông tin đọc và ghi dữ liệu.
- Kết quả kiểm thử đồng thời.
- Thông báo lỗi và cảnh báo Kernel.

### 13.2. Kiểm tra danh sách log

```bash
ls -lh logs/
```

### 13.3. Xem nội dung log

```bash
cat logs/test_run_20261222_084320.log
```

### 13.4. Theo dõi log theo thời gian thực

```bash
tail -f logs/test_run_20261222_084320.log
```

Tên tệp trên là ví dụ cho lần chạy kiểm thử được ghi nhận ngày 22/12/2026.

---

## 14. XỬ LÝ LỖI THƯỜNG GẶP

Phần này tổng hợp các sự cố có thể phát sinh trong quá trình biên dịch, khởi chạy QEMU, kết nối thư mục chia sẻ và thực hiện kiểm thử SBPIPE.

### 14.1. Không tìm thấy thiết bị `/dev/sbpipe0` hoặc `/dev/sbpipe1`

| Nội dung | Mô tả |
|:---|:---|
| Biểu hiện | `No such file or directory` khi truy cập `/dev/sbpipe0` hoặc `/dev/sbpipe1`. |
| Nguyên nhân | Kernel Module chưa được nạp, quá trình khởi tạo Character Device thất bại hoặc thiết bị chưa được tạo trong `/dev`. |
| Kiểm tra | `ls -l /dev/sbpipe*` |
| Kiểm tra module | `lsmod \| grep sbpipe` |
| Khắc phục | Kiểm tra log Kernel bằng `dmesg \| tail -n 50`, sau đó kiểm tra lại quá trình khởi tạo module và script kiểm thử. |

Lưu ý: Trong quy trình chạy bộ kiểm thử chính, `run_tests.sh` tự quản lý việc nạp và gỡ module. Không cần tự thực hiện `insmod` hoặc `rmmod`.

### 14.2. Kernel Module không tương thích với Kernel đang chạy

| Nội dung | Mô tả |
|:---|:---|
| Biểu hiện | `Invalid module format` khi nạp module. |
| Nguyên nhân | Module được biên dịch bằng Kernel Header hoặc cấu hình Kernel không tương ứng với Kernel đang chạy trong máy ảo. |
| Kiểm tra Kernel | `uname -r` |
| Kiểm tra module | `modinfo driver/sbpipe.ko` |
| Khắc phục | Biên dịch lại module với đúng Kernel Source và cấu hình ARM64 tương ứng với Kernel trong QEMU. |

Kiểm tra phiên bản Kernel:

```bash
uname -a
```

### 14.3. Không tìm thấy Kernel Build Directory

| Nội dung | Mô tả |
|:---|:---|
| Biểu hiện | `No such file or directory: /lib/modules/$(uname -r)/build`. |
| Nguyên nhân | Máy ảo chưa có thư mục chứa Kernel Header hoặc liên kết `build` tương ứng với Kernel đang chạy. |
| Kiểm tra | `ls -l /lib/modules/$(uname -r)/build` |
| Khắc phục | Sử dụng Kernel Source đã chuẩn bị trên máy chủ WSL2 để biên dịch module trước khi chạy QEMU. |

Kiểm tra thư mục Kernel Source trên WSL2:

```bash
ls -ld $HOME/linux-7.0
```

Kiểm tra Makefile của Kernel Source:

```bash
ls $HOME/linux-7.0/Makefile
```

Biên dịch module trên WSL2:

```bash
make prebuilt-all KDIR=$HOME/linux-7.0 ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-
```

### 14.4. Không tìm thấy trình biên dịch Cross Compiler

| Nội dung | Mô tả |
|:---|:---|
| Biểu hiện | `aarch64-linux-gnu-gcc: command not found`. |
| Nguyên nhân | Chưa cài đặt Cross Compiler hoặc chương trình biên dịch chưa nằm trong biến môi trường `PATH`. |
| Kiểm tra | `which aarch64-linux-gnu-gcc` |
| Khắc phục | Cài đặt gói `gcc-aarch64-linux-gnu` trên Ubuntu WSL2. |

Cài đặt:

```bash
sudo apt install -y gcc-aarch64-linux-gnu
```

Kiểm tra phiên bản:

```bash
aarch64-linux-gnu-gcc --version
```

### 14.5. Không thể khởi chạy QEMU

| Nội dung | Mô tả |
|:---|:---|
| Biểu hiện | `qemu-system-aarch64: command not found` hoặc QEMU thoát ngay sau khi khởi chạy. |
| Nguyên nhân | Chưa cài QEMU, thiếu file Kernel/Image hoặc cấu hình khởi chạy trong script không chính xác. |
| Kiểm tra | `qemu-system-aarch64 --version` |
| Khắc phục | Cài đặt QEMU và kiểm tra các đường dẫn Kernel, ổ đĩa và tham số trong `scripts/run_qemu.sh`. |

Cài đặt QEMU:

```bash
sudo apt install -y qemu-system-arm
```

Kiểm tra phiên bản:

```bash
qemu-system-aarch64 --version
```

### 14.6. Không thể kết nối thư mục chia sẻ Virtio 9p

| Nội dung | Mô tả |
|:---|:---|
| Biểu hiện | `mount: special device hostshare does not exist` hoặc lỗi mount filesystem 9p. |
| Nguyên nhân | QEMU chưa cấu hình chia sẻ thư mục, tên share không khớp hoặc máy ảo chưa hỗ trợ thành phần 9p cần thiết. |
| Kiểm tra | `mount \| grep 9p` |
| Khắc phục | Kiểm tra tham số chia sẻ thư mục trong `scripts/run_qemu.sh`, bảo đảm tên share là `hostshare` và mount đúng phiên bản giao thức. |

Tạo thư mục mount:

```bash
sudo mkdir -p /mnt/host
```

Thực hiện mount:

```bash
sudo mount -t 9p -o trans=virtio,version=9p2000.L hostshare /mnt/host
```

Kiểm tra kết quả:

```bash
mount | grep /mnt/host
```

### 14.7. Không tìm thấy thư mục dự án sau khi mount

| Nội dung | Mô tả |
|:---|:---|
| Biểu hiện | `cd: /mnt/host/QuachThanhTuan_23020878_LTDKTB: No such file or directory`. |
| Nguyên nhân | Thư mục dự án được chia sẻ trực tiếp vào `/mnt/host` thay vì nằm trong một thư mục con hoặc đường dẫn mount không đúng. |
| Kiểm tra | `ls -la /mnt/host` |
| Khắc phục | Xác định cấu trúc thư mục thực tế rồi truy cập đúng đường dẫn. |

Nếu dự án nằm trực tiếp trong thư mục mount:

```bash
cd /mnt/host
```

Nếu dự án nằm trong thư mục con:

```bash
cd /mnt/host/QuachThanhTuan_23020878_LTDKTB
```

### 14.8. Không có quyền thực thi script

| Nội dung | Mô tả |
|:---|:---|
| Biểu hiện | `Permission denied` khi chạy `run_tests.sh`, `run_qemu.sh` hoặc `demo_bugs.sh`. |
| Nguyên nhân | Các script chưa được cấp quyền thực thi hoặc thư mục chia sẻ không cho phép thực thi theo cách hiện tại. |
| Kiểm tra | `ls -l run_tests.sh scripts/` |
| Khắc phục | Cấp quyền thực thi cho các script. |

Cấp quyền:

```bash
chmod +x run_tests.sh scripts/run_qemu.sh scripts/demo_bugs.sh run_capacity_test.sh
```

Nếu vẫn gặp lỗi do quyền thực thi trên thư mục chia sẻ, có thể gọi script thông qua Bash:

```bash
sudo bash ./run_tests.sh --no-build
```

### 14.9. Không tìm thấy chương trình kiểm thử

| Nội dung | Mô tả |
|:---|:---|
| Biểu hiện | `No such file or directory` khi script chạy chương trình `tests/test_sbpipe`. |
| Nguyên nhân | Chưa biên dịch chương trình kiểm thử hoặc file thực thi chưa nằm đúng vị trí. |
| Kiểm tra | `ls -l tests/test_sbpipe` |
| Khắc phục | Biên dịch lại chương trình kiểm thử bằng GCC trong máy ảo Debian ARM64. |

Biên dịch:

```bash
gcc -Wall -Wextra -O2 -pthread tests/test_sbpipe.c -o tests/test_sbpipe
```

Kiểm tra file:

```bash
file tests/test_sbpipe
```

### 14.10. Bộ kiểm thử không thể nạp hoặc gỡ Kernel Module

| Nội dung | Mô tả |
|:---|:---|
| Biểu hiện | Script báo lỗi khi nạp module, gỡ module hoặc không thể tiếp tục các test case. |
| Nguyên nhân | Module đang được tiến trình sử dụng, thiết bị chưa đóng, module không tương thích hoặc quá trình kiểm thử trước chưa kết thúc sạch. |
| Kiểm tra tiến trình | `ps aux \| grep test_sbpipe` |
| Kiểm tra module | `lsmod \| grep sbpipe` |
| Kiểm tra log | `dmesg \| tail -n 80` |
| Khắc phục | Kiểm tra tiến trình còn hoạt động, trạng thái file thiết bị và thông báo lỗi trong log trước khi chạy lại script. |

Không nên cố gắng gỡ module khi vẫn còn tiến trình đang sử dụng thiết bị.

### 14.11. Kiểm thử bị treo tại Blocking Read hoặc Blocking Write

| Nội dung | Mô tả |
|:---|:---|
| Biểu hiện | Tiến trình không tiếp tục khi đọc bộ đệm rỗng hoặc ghi vào bộ đệm đầy. |
| Nguyên nhân | Có thể liên quan đến điều kiện đánh thức Wait Queue, trạng thái bộ đệm hoặc lỗi đồng bộ hóa trong phiên bản driver đang chạy. |
| Kiểm tra tiến trình | `ps -ef \| grep test_sbpipe` |
| Kiểm tra log Kernel | `dmesg \| tail -n 100` |
| Khắc phục | Kiểm tra điều kiện chờ, điều kiện đánh thức và thứ tự cập nhật trạng thái Ring Buffer trong `read()` và `write()`. |

Cần bảo đảm tiến trình đang chờ được đánh thức khi bộ đệm chuyển từ rỗng sang có dữ liệu hoặc từ đầy sang còn chỗ trống.

### 14.12. Lỗi dữ liệu khi kiểm thử đồng thời

| Nội dung | Mô tả |
|:---|:---|
| Biểu hiện | Số byte ghi và đọc không khớp, packet bị sai hoặc kết quả kiểm tra checksum thất bại. |
| Nguyên nhân | Có thể xuất hiện Race Condition, cập nhật sai `head`/`tail`, lỗi xử lý dữ liệu hoặc thiếu đồng bộ hóa. |
| Kiểm tra | Xem kết quả TC-14 và thông tin packet trong log kiểm thử. |
| Khắc phục | Kiểm tra vùng bảo vệ Mutex, thao tác cập nhật Ring Buffer và tính nguyên tử của các lần ghi dữ liệu. |

Cần đặc biệt kiểm tra cơ chế Atomic Write đối với các lần ghi có kích thước không vượt quá giới hạn quy định.

### 14.13. Kiểm thử báo lỗi `Invalid argument` hoặc `Operation not permitted`

| Nội dung | Mô tả |
|:---|:---|
| Biểu hiện | Script trả về `Invalid argument`, `Operation not permitted` hoặc lỗi quyền truy cập. |
| Nguyên nhân | Tham số truyền vào không hợp lệ, người dùng không đủ quyền hoặc cấu hình thiết bị không đúng. |
| Kiểm tra quyền | `id` |
| Kiểm tra tham số | Đọc thông báo lỗi và tham số trong script tương ứng. |
| Khắc phục | Sử dụng đúng tham số, đúng môi trường và quyền thực thi theo yêu cầu của script. |

### 14.14. Phát hiện Kernel WARNING, Oops hoặc lỗi đồng bộ hóa

| Nội dung | Mô tả |
|:---|:---|
| Biểu hiện | Log xuất hiện `WARNING`, `BUG`, `Oops`, `possible circular locking dependency` hoặc thông báo bất thường từ Kernel. |
| Nguyên nhân | Có thể do lỗi truy cập bộ nhớ, sai quy trình khóa Mutex, giải phóng tài nguyên không đúng hoặc lỗi trong quá trình đồng bộ hóa. |
| Kiểm tra | `dmesg \| tail -n 150` |
| Khắc phục | Xác định vị trí phát sinh lỗi từ log Kernel, kiểm tra lại đường đi thực thi trong driver và chạy lại các test case liên quan. |

Xem log Kernel:

```bash
dmesg | tail -n 150
```

Lọc các cảnh báo thường gặp:

```bash
dmesg | grep -Ei 'BUG|WARNING|Oops|lockdep|KASAN|UBSAN'
```

### 14.15. Bảng tổng hợp lệnh chẩn đoán nhanh

| Mục đích | Lệnh |
|:---|:---|
| Kiểm tra Kernel | `uname -a` |
| Kiểm tra kiến trúc | `uname -m` |
| Kiểm tra module | `lsmod \| grep sbpipe` |
| Kiểm tra thiết bị | `ls -l /dev/sbpipe*` |
| Kiểm tra QEMU | `qemu-system-aarch64 --version` |
| Kiểm tra Compiler | `aarch64-linux-gnu-gcc --version` |
| Kiểm tra thư mục mount | `mount \| grep /mnt/host` |
| Kiểm tra chương trình test | `file tests/test_sbpipe` |
| Kiểm tra tiến trình test | `ps aux \| grep test_sbpipe` |
| Xem log Kernel | `dmesg \| tail -n 100` |
| Lọc cảnh báo Kernel | `dmesg \| grep -Ei 'BUG\|WARNING\|Oops'` |
| Xem danh sách log | `ls -lh logs/` |

---

## 15. HẠN CHẾ VÀ HƯỚNG PHÁT TRIỂN

### 15.1. Hạn chế

- Driver hiện tập trung vào chức năng truyền dữ liệu thông qua Ring Buffer.
- Chưa triển khai cơ chế quản lý dữ liệu phức tạp.
- Chưa đánh giá hiệu năng trên nhiều nền tảng phần cứng vật lý.
- Các kết quả thực nghiệm phụ thuộc vào cấu hình QEMU và môi trường kiểm thử.

### 15.2. Hướng phát triển

- Tối ưu hiệu năng đọc và ghi dữ liệu.
- Mở rộng khả năng hỗ trợ nhiều thiết bị.
- Bổ sung các cơ chế đồng bộ hóa và kiểm thử chuyên sâu.
- Đánh giá hiệu năng trên phần cứng ARM64 thực tế.
- Mở rộng khả năng giám sát trạng thái và thống kê hoạt động của driver.

---

## 16. Tài liệu tham khảo

[1] Trường Đại học Công nghệ, Đại học Quốc gia Hà Nội, *Tài liệu thực hành Lập trình điều khiển thiết bị*, Khoa Điện tử Viễn thông, Hà Nội, Việt Nam.

[2] H. G. Hung, *Slide bài giảng và mã nguồn tham khảo (Reference Code) môn Lập trình điều khiển thiết bị*, học phần ELT3297, Khoa Điện tử Viễn thông, Trường Đại học Công nghệ, Đại học Quốc gia Hà Nội, Hà Nội, Việt Nam.

[3] J. Corbet, A. Rubini, and G. Kroah-Hartman, *Linux Device Drivers*, 3rd ed. Sebastopol, CA, USA: O’Reilly Media, 2005.

[4] The Linux Kernel Documentation, “Building External Modules.” [Online]. Available: https://docs.kernel.org/kbuild/modules.html.

[5] The Linux Kernel Documentation, “Driver Basics.” [Online]. Available: https://docs.kernel.org/driver-api/basics.html.

[6] The Linux Kernel Documentation, “The Linux Device Model.” [Online]. Available: https://docs.kernel.org/driver-api/driver-model/.

[7] The Linux Kernel Documentation, “Mutex Design.” [Online]. Available: https://docs.kernel.org/locking/mutex-design.html.

[8] The Linux Kernel Documentation, “Runtime Lock Dependency Validator (lockdep).” [Online]. Available: https://docs.kernel.org/locking/lockdep-design.html.

[9] The Linux Kernel Documentation, “Kernel Memory Allocation Guide.” [Online]. Available: https://docs.kernel.org/core-api/memory-allocation.html.

[10] Linux man-pages project, “pipe(7) – Overview of Pipes and FIFOs.” [Online]. Available: https://man7.org/linux/man-pages/man7/pipe.7.html.

[11] Linux man-pages project, “read(2) – Read from a File Descriptor.” [Online]. Available: https://man7.org/linux/man-pages/man2/read.2.html.

[12] Linux man-pages project, “poll(2) – Monitor File Descriptors for Readiness.” [Online]. Available: https://man7.org/linux/man-pages/man2/poll.2.html.

[13] QEMU Project, *QEMU System Emulation User’s Guide*. [Online]. Available: https://www.qemu.org/docs/master/system/.

---

<p align="center">
  QUÁCH THANH TUẤN  
  Mã sinh viên: 23020878  
  Khoa Điện tử Viễn thông  
  Trường Đại học Công nghệ – ĐHQGHN
</p>

<p align="center">
  SBPIPE – Linux Character Device Driver
</p>
