# Đặc tả Bộ Test Case & Bảng Đối Chiếu Yêu Cầu (`sbpipe`)

Tài liệu này mô tả chi tiết từng test case theo đúng mẫu yêu cầu trong đề bài và bảng đối chiếu độ bao phủ tới từng mục trong đặc tả kỹ thuật.

---

## 1. Bảng đối chiếu yêu cầu đặc tả ↔ Test Case

| Nhóm / Yêu cầu trong đặc tả | Test Case kiểm tra |
|---|---|
| Cấu trúc 1–3: Module `sbpipe.ko`, hai thiết bị `/dev/sbpipe0`, `/dev/sbpipe1` độc lập, tham số `capacity` (mặc định 4096) | `TC-01`, `CAP-512` |
| Cấu trúc 4: `stream_open()`, `lseek()` trả về `-ESPIPE` | `TC-02` |
| Hành vi 1: `read()` có dữ liệu → trả về tối đa số byte yêu cầu, FIFO (byte cũ nhất trước), xóa khỏi buffer | `TC-03` |
| Hành vi 2: `read()` buffer rỗng, vẫn còn tiến trình ghi mở → ngủ đến khi có dữ liệu | `TC-04` |
| Hành vi 3: `read()` buffer rỗng, không còn tiến trình ghi nào mở → trả về `0` (EOF) | `TC-05` |
| Hành vi 4: `write()` còn chỗ trống → lưu nhiều byte nhất có thể và trả về số byte đã lưu | `TC-06` |
| Hành vi 5: `write()` buffer đầy → ngủ đến khi tiến trình đọc giải phóng chỗ | `TC-07` |
| Hành vi 6: `write()` tối đa 64 byte → lưu toàn bộ một lần, không bao giờ xen kẽ với tiến trình ghi khác | `TC-08` |
| Hành vi 7: `read()` / `write()` mở với `O_NONBLOCK` và lẽ ra phải ngủ → trả về `-EAGAIN` | `TC-09` |
| Hành vi 8: `read()` / `write()` đang ngủ thì nhận tín hiệu → trả về `-ERESTARTSYS` (userspace nhận `EINTR`) | `TC-10` |
| Hành vi 9: `read()` / `write()` con trỏ user không hợp lệ → trả về `-EFAULT`, buffer không thay đổi | `TC-11` |
| Hành vi 10: `poll()` mọi trường hợp → báo đọc được khi có dữ liệu, ghi được khi còn chỗ trống | `TC-12` |
| Hành vi 11: `rmmod` khi còn file đang mở bị từ chối; sau khi đóng hết file, gỡ sạch không để lại gì | `TC-13` |
| Tính đúng đắn 1 & Stress test: ≥ 4 luồng ghi + ≥ 4 luồng đọc, ≥ 60 giây, dữ liệu tự kiểm chứng (không mất, không đọc 2 lần, không trộn lẫn) | `TC-14`, `TC-15` |
| Tính đúng đắn 2 & 3: Không ngủ khi giữ lock mà phía đánh thức cần / spinlock; `dmesg` không có oops, BUG, WARNING (kể cả kernel debug) | `TC-16` |
| Kiểm thử phát hiện lỗi thật: chạy trên driver cố ý bỏ lock (`BUG_MODE=nolock`) hoặc ngủ khi giữ lock (`BUG_MODE=sleep_lock`) | `scripts/verify_buggy.sh` (`TC-08`, `TC-14`, `TC-04`) |

---

## 2. Chi tiết từng Test Case

### `TC-01`: Kiểm tra thiết bị `/dev/sbpipe0`, `/dev/sbpipe1` độc lập và tham số `capacity`
- **Yêu cầu kiểm tra**: Cấu trúc mục 2 & 3 (hai thiết bị độc lập, không dùng chung trạng thái, dung lượng `capacity` byte).
- **Điều kiện ban đầu**: `sbpipe.ko` đã được nạp (`capacity=4096` hoặc giá trị cấu hình trong sysfs), cả hai buffer rỗng.
- **Các bước thực hiện**:
  1. Gọi `stat()` kiểm tra `/dev/sbpipe0` và `/dev/sbpipe1` tồn tại và là character device (`S_ISCHR`).
  2. Mở cả hai thiết bị với `O_RDWR | O_NONBLOCK`.
  3. Ghi `"DEVICE_ZERO_ONLY_DATA"` vào `/dev/sbpipe0` và `"DEVICE_ONE_DIFFERENT_PAYLOAD"` vào `/dev/sbpipe1`.
  4. Đọc từ `/dev/sbpipe1` trước, sau đó đọc từ `/dev/sbpipe0`.
  5. Ghi từng byte vào `/dev/sbpipe0` cho tới khi `write()` trả về `-1` (`errno == EAGAIN`).
- **Kết quả mong đợi**: Dữ liệu đọc từ mỗi thiết bị khớp đúng chuỗi đã ghi vào thiết bị đó; tổng số byte ghi được trước khi đầy bằng đúng `/sys/module/sbpipe/parameters/capacity`.
- **Tiêu chí đạt/không đạt**: Đạt nếu `memcmp` khớp 100% và `written == capacity`; ngược lại Không đạt.

### `TC-02`: Thiết bị luồng tuần tự (`stream_open`) và `lseek()` trả về `-ESPIPE`
- **Yêu cầu kiểm tra**: Cấu trúc mục 4 (`open()` gọi `stream_open()`, `lseek()` trả về `ESPIPE`).
- **Điều kiện ban đầu**: `sbpipe.ko` đã nạp.
- **Các bước thực hiện**:
  1. Mở `/dev/sbpipe0` (`O_RDWR`).
  2. Gọi `lseek(fd, 0, SEEK_SET)`, `lseek(fd, 10, SEEK_CUR)`, `lseek(fd, 0, SEEK_END)`.
  3. Gọi `pread(fd, buf, 8, 0)` và `pwrite(fd, buf, 8, 0)`.
- **Kết quả mong đợi**: Tất cả lời gọi đều trả về `-1` với `errno == ESPIPE`.
- **Tiêu chí đạt/không đạt**: Đạt nếu 5/5 lời gọi trả về `-1` và `errno == ESPIPE`; ngược lại Không đạt.

### `TC-03`: `read()` theo thứ tự FIFO, đọc một phần và vòng tròn ring buffer (wrap-around)
- **Yêu cầu kiểm tra**: Hành vi bắt buộc dòng 1 (`read()` có dữ liệu).
- **Điều kiện ban đầu**: `/dev/sbpipe0` rỗng.
- **Các bước thực hiện**:
  1. Ghi `"0123456789ABCDEF"` (16 byte). Đọc 5 byte, rồi đọc 20 byte.
  2. Ghi `capacity - 32` byte dữ liệu mẫu, đọc `(capacity - 32) / 2` byte đầu.
  3. Ghi tiếp `(capacity - 32) / 2` byte (buộc con trỏ `head` quay vòng qua cuối mảng `capacity`).
  4. Đọc toàn bộ phần còn lại và đối chiếu từng byte.
- **Kết quả mong đợi**: Lần 1 trả 5 byte `"01234"`, lần 2 trả 11 byte `"56789ABCDEF"`; toàn bộ dữ liệu sau wrap-around khớp thứ tự FIFO.
- **Tiêu chí đạt/không đạt**: Đạt nếu mọi byte đọc ra khớp chính xác chuỗi byte đã ghi; ngược lại Không đạt.

### `TC-04`: `read()` khi buffer rỗng và còn tiến trình ghi mở → ngủ đến khi có dữ liệu
- **Yêu cầu kiểm tra**: Hành vi bắt buộc dòng 2.
- **Điều kiện ban đầu**: `/dev/sbpipe0` rỗng, mở `wfd` (`O_WRONLY`) và `rfd` (`O_RDONLY`).
- **Các bước thực hiện**:
  1. Luồng đọc gọi `read(rfd, buf, 32)`.
  2. Luồng chính ngủ 220 ms và kiểm tra cờ `done == 0` (luồng đọc đang ngủ).
  3. Luồng chính ghi `"WAKEUP_DATA"` (11 byte) vào `wfd` và join luồng đọc.
- **Kết quả mong đợi**: Luồng đọc ngủ cho tới sau khi ghi, tỉnh dậy và nhận đủ 11 byte `"WAKEUP_DATA"`.
- **Tiêu chí đạt/không đạt**: Đạt nếu thời gian chặn ≥ 180 ms, `n == 11` và nội dung khớp `"WAKEUP_DATA"`.

### `TC-05`: `read()` khi buffer rỗng và không còn tiến trình ghi → trả về `0` (EOF)
- **Yêu cầu kiểm tra**: Hành vi bắt buộc dòng 3.
- **Điều kiện ban đầu**: `/dev/sbpipe0` rỗng, không có writer nào mở.
- **Các bước thực hiện**:
  1. Mở `O_RDONLY` và `O_RDONLY | O_NONBLOCK` khi chưa có writer → gọi `read()`.
  2. Mở `wfd` (`O_WRONLY`) và `rfd` (`O_RDONLY`), luồng đọc chặn ở `read(rfd, ...)`; sau 180 ms luồng chính đóng `wfd`.
  3. Ghi `"TAIL"` khi `wfd` mở rồi đóng `wfd`, đọc 2 lần từ `rfd`.
- **Kết quả mong đợi**: Phần 1 trả về `0` ngay lập tức (cả blocking và `O_NONBLOCK`). Phần 2 luồng đọc tỉnh dậy và trả về `0`. Phần 3 lần đọc 1 trả `4` (`"TAIL"`), lần đọc 2 trả `0`.
- **Tiêu chí đạt/không đạt**: Đạt nếu tất cả kết quả đúng như mong đợi; ngược lại Không đạt.

### `TC-06`: `write()` khi còn chỗ trống → lưu nhiều byte nhất có thể
- **Yêu cầu kiểm tra**: Hành vi bắt buộc dòng 4.
- **Điều kiện ban đầu**: `/dev/sbpipe0` được ghi trước `prefill = 100` byte (`remain = capacity - 100`).
- **Các bước thực hiện**:
  1. Gọi một lần `write(fd, wbuf, remain + 512)` (lớn hơn 64 byte và lớn hơn chỗ trống).
  2. Đọc toàn bộ `capacity` byte ra và so sánh.
- **Kết quả mong đợi**: `write()` trả về đúng `remain`, dữ liệu đọc lại khớp `capacity` byte.
- **Tiêu chí đạt/không đạt**: Đạt nếu `n == remain` và `memcmp == 0`.

### `TC-07`: `write()` khi buffer đầy → ngủ đến khi tiến trình đọc giải phóng chỗ
- **Yêu cầu kiểm tra**: Hành vi bắt buộc dòng 5.
- **Điều kiện ban đầu**: Ghi đầy `capacity` byte vào `/dev/sbpipe0`.
- **Các bước thực hiện**:
  1. Luồng ghi gọi blocking `write(wfd, extra_buf, 128)`.
  2. Luồng chính ngủ 220 ms, kiểm tra `done == 0`.
  3. Luồng chính đọc `capacity` byte, join luồng ghi, rồi đọc tiếp 128 byte.
- **Kết quả mong đợi**: Luồng ghi ngủ khi đầy, tỉnh dậy hoàn thành đủ 128 byte sau khi reader giải phóng chỗ; toàn bộ dữ liệu khớp.
- **Tiêu chí đạt/không đạt**: Đạt nếu thời gian chặn ≥ 180 ms, `n == 128`, dữ liệu trước và sau khớp 100%.

### `TC-08`: `write()` ≤ 64 byte là nguyên tử (lưu một lần, không xen kẽ)
- **Yêu cầu kiểm tra**: Hành vi bắt buộc dòng 6.
- **Điều kiện ban đầu**: `/dev/sbpipe0` sẵn sàng (`capacity >= 64`).
- **Các bước thực hiện**:
  1. Để trống đúng 30 byte, gọi `write(wfd_nb, buf, 64)` với `O_NONBLOCK`.
  2. Để trống 30 byte, cho luồng ghi blocking `write(wfd, buf, 64)`; kiểm tra ngủ 180 ms; đọc 34 byte (tổng trống 64 byte) → kiểm tra luồng ghi trả về 64.
  3. Mở và giữ một fd ghi (`keep_fd`) ở luồng chính để tránh luồng đọc thấy EOF trước khi các luồng ghi kịp mở thiết bị; khởi chạy 4 luồng ghi, mỗi luồng ghi 500 gói tin 64 byte (chứa `magic`, `writer_id`, `seq`, `csum`, 48 byte mẫu riêng của writer); 1 luồng đọc từng gói 64 byte (xả buffer nếu đọc lỗi để tránh luồng ghi treo).
- **Kết quả mong đợi**: Phần 1 trả `-1` (`EAGAIN`). Phần 2 đợi đủ 64 byte mới ghi toàn bộ. Phần 3 tất cả 2000 gói đọc ra đều nguyên vẹn, hợp lệ checksum và tăng dần `seq` theo từng writer.
- **Tiêu chí đạt/không đạt**: Đạt nếu không có bất kỳ partial write hay gói tin trộn byte nào.

### `TC-09`: `O_NONBLOCK` khi lẽ ra phải ngủ → trả về `-EAGAIN`
- **Yêu cầu kiểm tra**: Hành vi bắt buộc dòng 7.
- **Điều kiện ban đầu**: Writer giữ `wfd` mở.
- **Các bước thực hiện**:
  1. Buffer rỗng: gọi `read(rfd_nb, ...)` trên fd mở `O_RDONLY | O_NONBLOCK`.
  2. Ghi đầy `capacity` byte: gọi `write(wfd_nb, ..., 1)` và `write(wfd_nb, ..., 16)` trên fd mở `O_WRONLY | O_NONBLOCK`.
- **Kết quả mong đợi**: Mọi lời gọi đều trả về `-1` ngay lập tức với `errno == EAGAIN`.
- **Tiêu chí đạt/không đạt**: Đạt nếu trả về `-1` và `errno == EAGAIN` ở cả hai chiều.

### `TC-10`: Nhận tín hiệu khi đang ngủ → trả về `-ERESTARTSYS`
- **Yêu cầu kiểm tra**: Hành vi bắt buộc dòng 8.
- **Điều kiện ban đầu**: Đăng ký handler `SIGUSR1` với `sa_flags = 0` (không đặt `SA_RESTART`).
- **Các bước thực hiện**:
  1. Luồng đọc ngủ trong `read()` trên buffer rỗng (có writer mở); sau 160 ms gửi `pthread_kill(tid, SIGUSR1)`.
  2. Ghi đầy buffer; luồng ghi ngủ trong `write()`; sau 160 ms gửi `pthread_kill(tid, SIGUSR1)`.
- **Kết quả mong đợi**: Cả hai lời gọi đều thoát trạng thái ngủ, trả về `-1` với `errno == EINTR` (nhân Linux chuyển `-ERESTARTSYS` từ driver thành `EINTR` khi không có `SA_RESTART`).
- **Tiêu chí đạt/không đạt**: Đạt nếu `ret == -1`, `errno == EINTR` và handler đã được gọi.

### `TC-11`: Con trỏ user không hợp lệ → trả về `-EFAULT`, buffer không thay đổi
- **Yêu cầu kiểm tra**: Hành vi bắt buộc dòng 9.
- **Điều kiện ban đầu**: Tạo vùng nhớ `mmap` 2 trang, đặt trang thứ 2 là `PROT_NONE` để tạo con trỏ không hợp lệ (`bad_page`) và con trỏ nằm vắt ngang ranh giới hợp lệ/lỗi (`straddle`). Dịch con trỏ vòng về gần `capacity - 6` rồi ghi chuỗi `"SENTINEL_1234567"` (16 byte, vắt ngang cuối ring buffer).
- **Các bước thực hiện**:
  1. Gọi `read()` với `NULL`, `bad_page`, `straddle`.
  2. Gọi `write()` với `NULL`, `bad_page`, `straddle`.
  3. Đọc lại bằng buffer hợp lệ.
- **Kết quả mong đợi**: Cả 6 lời gọi lỗi đều trả `-1` (`errno == EFAULT`). Đọc lại thu được đúng 16 byte `"SENTINEL_1234567"` và không còn byte thừa.
- **Tiêu chí đạt/không đạt**: Đạt nếu 6/6 trả `EFAULT` và dữ liệu sentinel nguyên vẹn 100%.

### `TC-12`: `poll()` trong mọi trạng thái
- **Yêu cầu kiểm tra**: Hành vi bắt buộc dòng 10.
- **Điều kiện ban đầu**: Mở `wfd` (`O_WRONLY`) và `rfd` (`O_RDONLY`).
- **Các bước thực hiện**:
  1. Buffer rỗng (còn writer): `poll(POLLIN | POLLOUT)` → chỉ có `POLLOUT`.
  2. Ghi 8 byte: `poll(POLLIN | POLLOUT)` → có cả `POLLIN` và `POLLOUT`.
  3. Ghi đầy `capacity`: `poll(POLLIN | POLLOUT)` → chỉ có `POLLIN`, không có `POLLOUT`.
  4. Đọc hết buffer → `POLLIN` mất, `POLLOUT` có lại.
  5. Cho luồng phụ `poll(POLLIN)` chặn; ghi 4 byte → luồng phụ tỉnh dậy với `POLLIN`.
  6. Cho luồng phụ `poll(POLLIN)` chặn; đóng `wfd` → luồng phụ tỉnh dậy với `POLLHUP`.
- **Kết quả mong đợi**: Mặt nạ `revents` đúng ở tất cả 6 bước.
- **Tiêu chí đạt/không đạt**: Đạt nếu tất cả kiểm tra bitmask `revents` khớp.

### `TC-13`: `rmmod` khi còn file mở bị từ chối; sau khi đóng hết, gỡ sạch
- **Yêu cầu kiểm tra**: Hành vi bắt buộc dòng 11.
- **Điều kiện ban đầu**: `sbpipe.ko` đang nạp.
- **Các bước thực hiện**:
  1. Mở `/dev/sbpipe0` giữ trong tiến trình nền `( sleep 3 ) < /dev/sbpipe0 &`.
  2. Chạy `rmmod sbpipe`.
  3. Chờ tiến trình nền đóng file và thoát, chạy lại `rmmod sbpipe`.
  4. Kiểm tra `/dev/sbpipe0`, `/dev/sbpipe1`, `/proc/modules`, `/proc/devices` (số major đã được trả lại) và `/sys/class/sbpipe` (class đã bị hủy).
- **Kết quả mong đợi**: Lần `rmmod` đầu thất bại (khác 0); lần `rmmod` sau thành công (0), không còn device node, entry trong `/proc/modules`, dòng `sbpipe` trong `/proc/devices` và thư mục `/sys/class/sbpipe`.
- **Tiêu chí đạt/không đạt**: Đạt nếu đúng trình tự trên.

### `TC-14`: Stress test đa luồng (4 writer + 4 reader, ≥ 60 giây, mặc định 65 giây)
- **Yêu cầu kiểm tra**: Độ bao phủ & Tính đúng đắn mục 1 (mỗi byte ghi được đọc đúng một lần, không mất, không đọc hai lần, không trộn lẫn).
- **Điều kiện ban đầu**: `sbpipe.ko` nạp trên máy ảo đa CPU (`nproc >= 2`).
- **Các bước thực hiện**:
  1. Giữ một fd ghi mở ở luồng chính (`keep_fd`) để tránh reader thấy EOF trước khi các writer kịp mở thiết bị; khởi chạy 4 luồng đọc và 4 luồng ghi trên `/dev/sbpipe0` chạy liên tục 65 giây.
  2. Mỗi luồng ghi tạo các gói 32 byte (≤ 64 byte) gồm `magic`, `writer_id`, `seq` tăng dần, `payload = SplitMix64(writer_id, seq)` và `csum`.
  3. Sau 65 giây, các luồng ghi dừng và đóng fd (nếu có luồng đọc thoát sớm do lỗi thì luồng chính xả buffer để luồng ghi thoát được); sau khi tất cả luồng ghi kết thúc, luồng chính đóng `keep_fd` để các luồng đọc rút hết dữ liệu còn lại rồi nhận EOF (`0`).
  4. Mỗi luồng đọc kiểm tra `n == 32`, checksum, tính tăng nghiêm ngặt của `seq` theo từng `writer_id`, và tích lũy bộ ba bất biến `(count, xor_hash, sum_hash)`.
- **Kết quả mong đợi**: Tổng số gói đọc được trên 4 luồng đọc bằng đúng tổng số gói đã ghi trên 4 luồng ghi theo từng `writer_id`, cùng `xor_hash` và `sum_hash` khớp tuyệt đối.
- **Tiêu chí đạt/không đạt**: Đạt nếu không có bất kỳ lỗi checksum/thứ tự nào và `(count, xor_hash, sum_hash)` khớp 100% cho cả 4 writer.

### `TC-15`: Kiểm thử dữ liệu hỗn hợp > 64 byte đồng thời trên `/dev/sbpipe1`
- **Yêu cầu kiểm tra**: Tính đúng đắn với `write()` kích thước lớn hơn 64 byte và hoạt động đồng thời trên thiết bị thứ hai `/dev/sbpipe1`.
- **Điều kiện ban đầu**: `/dev/sbpipe1` rỗng.
- **Các bước thực hiện**:
  1. Giữ một fd ghi mở ở luồng chính (`keep_fd`) trên `/dev/sbpipe1` để tránh reader thấy EOF trước khi writer kịp mở thiết bị.
  2. Cho 2 luồng ghi ghi liên tục các khối 17, 199, 513, 1500 byte trong 3 giây cùng 2 luồng đọc đồng thời; sau khi 2 luồng ghi thoát, đóng `keep_fd` để 2 luồng đọc rút hết dữ liệu rồi gặp EOF; thống kê tần suất 256 giá trị byte (`hist[0..255]`) ở cả hai phía.
- **Kết quả mong đợi**: Tổng byte đọc bằng tổng byte ghi và histogram 256 giá trị byte khớp nhau hoàn toàn.
- **Tiêu chí đạt/không đạt**: Đạt nếu `w_tot == r_tot > 0` và `w_hist[b] == r_hist[b]` với mọi `b`.

### `TC-16`: Theo dõi `dmesg` trong suốt quá trình kiểm thử
- **Yêu cầu kiểm tra**: Tính đúng đắn mục 2 & 3 và Yêu cầu thực hiện (`dmesg` không có oops, BUG, WARNING hay cảnh báo kernel debug).
- **Điều kiện ban đầu**: Ghi nhận mốc `dmesg` trước khi chạy test (`SBPIPE_TEST_START_...`).
- **Các bước thực hiện**: Thu thập toàn bộ dòng log mới trong `dmesg` sau toàn bộ quá trình test và rà soát các mẫu `Oops`, `BUG:`, `WARNING:`, `Call Trace`, `sleeping function called from invalid context`, `possible recursive locking`, `KASAN`, `UBSAN`.
- **Kết quả mong đợi**: Không có bất kỳ dòng cảnh báo/lỗi nào xuất hiện.
- **Tiêu chí đạt/không đạt**: Đạt nếu không khớp mẫu lỗi nào; ngược lại Không đạt.
