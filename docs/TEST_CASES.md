
# Đặc tả Bộ Test Case và Bảng Đối Chiếu Yêu Cầu – SBPIPE

## 1. Giới thiệu

Tài liệu này mô tả chi tiết bộ kiểm thử chức năng của Linux Character Device Driver `sbpipe`.

Bộ kiểm thử được xây dựng nhằm đánh giá tính đúng đắn của các thao tác đọc/ghi, cơ chế đồng bộ hóa, khả năng xử lý đồng thời, quản lý tài nguyên và độ ổn định của driver trong môi trường Linux ARM64.

Các test case được thiết kế theo cấu trúc:

1. ID: Mã định danh test case.
2. Yêu cầu: Chức năng hoặc đặc tả cần kiểm tra.
3. Điều kiện đầu: Trạng thái hệ thống trước khi thực hiện.
4. Các bước thực hiện: Trình tự thao tác kiểm thử.
5. Kết quả mong đợi: Hành vi chính xác của driver.
6. Tiêu chí PASS/FAIL: Điều kiện xác định kết quả kiểm thử.

Bộ kiểm thử chính gồm 16 test case, từ `TC-01` đến `TC-16`.

### 1.1. Phân chia bộ kiểm thử

| Thành phần | Test case | Chức năng |
|---|---|---|
| `tests/test_sbpipe.c` | TC-01 đến TC-12 | Kiểm thử chức năng đọc, ghi và đồng bộ hóa |
| `tests/test_sbpipe.c` | TC-14, TC-15 | Kiểm thử tải đồng thời và tính toàn vẹn dữ liệu |
| `run_tests.sh` | TC-13 | Kiểm tra tham chiếu module và giải phóng tài nguyên |
| `run_tests.sh` | TC-16 | Kiểm tra cảnh báo và lỗi kernel |

Ngoài 16 test case chính, dự án có bài kiểm tra dung lượng Ring Buffer `CAP` được thực hiện riêng thông qua `run_capacity_test.sh`. Bài kiểm tra này không được tính là một test case bổ sung trong bộ 16 test case chính.

### 1.2. Quy ước kiểm thử

- Thiết bị mặc định: `/dev/sbpipe0` và `/dev/sbpipe1`.
- Dung lượng Ring Buffer mặc định: `4096 byte` cho mỗi thiết bị.
- Kích thước ghi nguyên tử tối đa: `64 byte`.
- Chế độ hoạt động: Blocking và `O_NONBLOCK`.
- Thời gian stress test mặc định: `65 giây`.
- Số lượng luồng trong stress test: 4 writer và 4 reader.
- Mọi thao tác kiểm tra dữ liệu đều sử dụng đối chiếu nội dung thực tế với dữ liệu đã ghi.

---

## 2. Danh sách tổng hợp Test Case

| ID | Yêu cầu kiểm tra | Nội dung kiểm thử |
|---|---|---|
| TC-01 | Cấu trúc thiết bị | Kiểm tra device node, tính độc lập và dung lượng |
| TC-02 | Stream Device | Kiểm tra `stream_open()`, `lseek()`, `pread()` và `pwrite()` |
| TC-03 | FIFO và Ring Buffer | Kiểm tra thứ tự dữ liệu, đọc một phần và wrap-around |
| TC-04 | Blocking Read | Reader chờ khi buffer rỗng nhưng vẫn còn writer |
| TC-05 | EOF | Kiểm tra EOF khi không còn writer |
| TC-06 | Partial Write | Ghi tối đa dung lượng còn trống |
| TC-07 | Blocking Write | Writer chờ khi buffer đầy |
| TC-08 | Atomic Write | Kiểm tra tính nguyên tử của thao tác ghi không quá 64 byte |
| TC-09 | O_NONBLOCK | Kiểm tra lỗi `EAGAIN` khi thao tác không thể tiếp tục |
| TC-10 | Signal | Kiểm tra tín hiệu ngắt thao tác đang chờ |
| TC-11 | EFAULT | Kiểm tra con trỏ người dùng không hợp lệ |
| TC-12 | Poll | Kiểm tra trạng thái sẵn sàng đọc/ghi |
| TC-13 | Module Lifecycle | Kiểm tra tham chiếu module và giải phóng tài nguyên |
| TC-14 | Long Stress Test | 4 writer và 4 reader trong 65 giây |
| TC-15 | Mixed-size Stress | Kiểm tra dữ liệu với nhiều kích thước ghi |
| TC-16 | Kernel Log | Kiểm tra Oops, BUG, WARNING và các lỗi kernel |

---

# 3. Đặc tả chi tiết các Test Case

## TC-01 – Kiểm tra thiết bị và tính độc lập của Ring Buffer

### 1. Yêu cầu

- Kiểm tra driver tạo thành công hai thiết bị ký tự `/dev/sbpipe0` và `/dev/sbpipe1`.
- Hai thiết bị có Ring Buffer độc lập.
- Mỗi thiết bị có dung lượng bằng tham số `capacity`.
- Dung lượng mặc định là 4096 byte.

### 2. Điều kiện đầu

- Module `sbpipe.ko` đã được nạp.
- Hai device node tồn tại.
- Hai Ring Buffer đang rỗng.
- `capacity = 4096`.

### 3. Các bước thực hiện

1. Kiểm tra sự tồn tại của `/dev/sbpipe0` và `/dev/sbpipe1`.
2. Kiểm tra kiểu thiết bị bằng `stat()` và `S_ISCHR`.
3. Mở đồng thời hai thiết bị với chế độ `O_RDWR | O_NONBLOCK`.
4. Ghi chuỗi `"DEVICE_ZERO_ONLY_DATA"` vào `/dev/sbpipe0`.
5. Ghi chuỗi `"DEVICE_ONE_DIFFERENT_PAYLOAD"` vào `/dev/sbpipe1`.
6. Đọc dữ liệu từ `/dev/sbpipe1` trước.
7. Đọc dữ liệu từ `/dev/sbpipe0`.
8. So sánh dữ liệu đọc được với dữ liệu đã ghi.
9. Tiếp tục ghi từng byte vào `/dev/sbpipe0` cho đến khi thao tác ghi trả về `EAGAIN`.
10. Đối chiếu tổng số byte đã ghi với tham số `capacity`.

### 4. Kết quả mong đợi

- Hai device node tồn tại và có kiểu Character Device.
- Dữ liệu đọc từ mỗi thiết bị phải khớp hoàn toàn với dữ liệu đã ghi.
- Dữ liệu trên `/dev/sbpipe0` không xuất hiện trên `/dev/sbpipe1` và ngược lại.
- Khi buffer đầy, thao tác ghi không blocking trả về `-1`, `errno = EAGAIN`.
- Tổng dung lượng ghi thành công bằng `capacity`.

### 5. Tiêu chí PASS/FAIL

PASS khi tất cả điều kiện sau được thỏa mãn:

- Hai thiết bị được mở thành công.
- Dữ liệu hai thiết bị độc lập hoàn toàn.
- Dữ liệu đọc lại khớp 100%.
- Tổng số byte ghi được bằng dung lượng cấu hình.

FAIL nếu thiếu device node, dữ liệu bị trộn giữa hai thiết bị hoặc dung lượng thực tế không đúng.

---

## TC-02 – Kiểm tra stream_open() và truy cập theo vị trí

### 1. Yêu cầu

Thiết bị hoạt động theo dạng stream thông qua `stream_open()`, không hỗ trợ truy cập dữ liệu theo vị trí.

Các thao tác sau phải trả về lỗi `ESPIPE`:

- `lseek()`
- `pread()`
- `pwrite()`

### 2. Điều kiện đầu

- Module đã được nạp.
- `/dev/sbpipe0` tồn tại.
- Thiết bị có thể mở ở chế độ đọc và ghi.

### 3. Các bước thực hiện

1. Mở `/dev/sbpipe0` với `O_RDWR`.
2. Gọi `lseek(fd, 0, SEEK_SET)`.
3. Gọi `lseek(fd, 0, SEEK_CUR)`.
4. Gọi `lseek(fd, 0, SEEK_END)`.
5. Gọi `pread()` với offset bằng 0.
6. Gọi `pwrite()` với offset bằng 0.
7. Kiểm tra giá trị trả về và `errno` của từng thao tác.

### 4. Kết quả mong đợi

Cả 5 thao tác đều phải trả về:

- Giá trị trả về: `-1`.
- `errno = ESPIPE`.

### 5. Tiêu chí PASS/FAIL

PASS nếu cả 5 thao tác đều trả về `-1/ESPIPE`.

FAIL nếu bất kỳ thao tác nào thực hiện thành công hoặc trả về mã lỗi khác.

---

## TC-03 – Kiểm tra FIFO, đọc một phần và Ring Buffer Wrap-around

### 1. Yêu cầu

- Dữ liệu phải được đọc theo thứ tự FIFO.
- Hỗ trợ đọc một phần dữ liệu.
- Các chỉ số trong Ring Buffer phải quay vòng chính xác khi vượt qua cuối vùng nhớ.

### 2. Điều kiện đầu

- Module đã được nạp.
- `/dev/sbpipe0` đang rỗng.
- Dung lượng Ring Buffer đủ để thực hiện các thao tác kiểm thử.

### 3. Các bước thực hiện

Phần A – Kiểm tra FIFO và partial read:

1. Ghi chuỗi 16 byte `"0123456789ABCDEF"`.
2. Đọc 5 byte đầu tiên.
3. Đọc tiếp tối đa 20 byte.
4. Ghép hai phần dữ liệu đọc được.
5. So sánh với chuỗi ban đầu.

Phần B – Kiểm tra wrap-around:

1. Ghi 4064 byte dữ liệu mẫu.
2. Đọc 2032 byte từ đầu Ring Buffer.
3. Ghi thêm 2032 byte dữ liệu mới.
4. Thao tác ghi bổ sung buộc chỉ số ghi quay về vùng đầu Ring Buffer.
5. Đọc toàn bộ dữ liệu còn lại.
6. Đối chiếu thứ tự và nội dung dữ liệu với dữ liệu mong đợi.

### 4. Kết quả mong đợi

- Lần đọc thứ nhất trả về `"01234"`.
- Lần đọc thứ hai trả về `"56789ABCDEF"`.
- Dữ liệu sau wrap-around phải giữ nguyên thứ tự FIFO.
- Không xuất hiện mất byte, trùng byte hoặc đảo thứ tự.

### 5. Tiêu chí PASS/FAIL

PASS nếu dữ liệu đọc ra khớp hoàn toàn với dữ liệu ghi vào ở cả hai phần kiểm tra.

FAIL nếu sai thứ tự FIFO, sai nội dung hoặc sai số lượng byte.

---

## TC-04 – Kiểm tra Blocking Read khi Ring Buffer rỗng

### 1. Yêu cầu

Khi Ring Buffer rỗng nhưng vẫn còn writer đang mở, thao tác `read()` ở chế độ blocking phải chờ dữ liệu thay vì trả về ngay.

### 2. Điều kiện đầu

- Module đã được nạp.
- Ring Buffer đang rỗng.
- Có ít nhất một file descriptor mở với quyền ghi.
- Reader được mở ở chế độ blocking.

### 3. Các bước thực hiện

1. Mở `/dev/sbpipe0` với quyền ghi.
2. Mở `/dev/sbpipe0` với quyền đọc ở chế độ blocking.
3. Tạo một reader thread.
4. Reader thread gọi `read()` để đọc 32 byte.
5. Luồng chính chờ khoảng 220 ms.
6. Kiểm tra reader thread vẫn đang chờ và chưa hoàn thành.
7. Ghi chuỗi `"WAKEUP_DATA"` từ writer.
8. Chờ reader thread hoàn thành.
9. Kiểm tra số byte và nội dung nhận được.

### 4. Kết quả mong đợi

- Reader phải chuyển sang trạng thái chờ khi buffer rỗng.
- Reader không được trả về 0 khi vẫn còn writer.
- Sau khi writer ghi dữ liệu, reader phải được đánh thức.
- Reader nhận đủ 11 byte `"WAKEUP_DATA"`.

### 5. Tiêu chí PASS/FAIL

PASS nếu reader thực sự chờ ít nhất 180 ms và sau đó nhận đúng dữ liệu.

FAIL nếu reader trả về ngay, bị treo sau khi writer ghi hoặc dữ liệu không chính xác.

---

## TC-05 – Kiểm tra EOF khi không còn writer

### 1. Yêu cầu

Khi Ring Buffer rỗng và không còn writer, thao tác `read()` phải trả về 0 để thông báo EOF.

Nếu vẫn còn dữ liệu trong Ring Buffer, reader phải đọc hết dữ liệu trước khi nhận EOF.

### 2. Điều kiện đầu

- Module đã được nạp.
- Có thể mở thiết bị ở chế độ đọc và ghi.
- Ring Buffer ban đầu rỗng.

### 3. Các bước thực hiện

Phần A – Không có writer:

1. Mở thiết bị chỉ với quyền đọc ở chế độ blocking.
2. Gọi `read()`.
3. Kiểm tra giá trị trả về.
4. Thực hiện lại với file descriptor `O_NONBLOCK`.

Phần B – Writer cuối cùng đóng khi reader đang chờ:

1. Mở một writer và một reader.
2. Tạo reader thread gọi `read()` trên buffer rỗng.
3. Chờ khoảng 180 ms để xác nhận reader đang chờ.
4. Đóng file descriptor của writer cuối cùng.
5. Chờ reader được đánh thức.
6. Kiểm tra giá trị trả về của `read()`.

Phần C – Dữ liệu còn lại trước EOF:

1. Mở writer và ghi chuỗi `"TAIL"`.
2. Đóng writer cuối cùng.
3. Reader đọc dữ liệu còn lại.
4. Gọi `read()` lần tiếp theo.

### 4. Kết quả mong đợi

- Khi không có writer và buffer rỗng, `read()` trả về 0.
- Khi writer cuối cùng đóng, reader đang chờ được đánh thức và nhận EOF.
- Nếu buffer vẫn còn dữ liệu, reader phải đọc hết dữ liệu trước.
- Với dữ liệu `"TAIL"`, lần đọc đầu trả về 4 byte và lần đọc sau trả về 0.

### 5. Tiêu chí PASS/FAIL

PASS nếu cả ba tình huống đều trả về đúng kết quả và không có dữ liệu bị bỏ sót.

FAIL nếu reader bị treo, trả về EOF khi vẫn còn dữ liệu hoặc không nhận EOF sau khi writer cuối cùng đóng.

---

## TC-06 – Kiểm tra Partial Write khi dung lượng còn trống

### 1. Yêu cầu

Đối với thao tác ghi lớn hơn 64 byte, khi Ring Buffer còn dung lượng nhưng không đủ cho toàn bộ yêu cầu, `write()` phải ghi lượng dữ liệu tối đa có thể ghi.

### 2. Điều kiện đầu

- Module đã được nạp.
- Ring Buffer có dung lượng `capacity = 4096`.
- Buffer ban đầu rỗng.

### 3. Các bước thực hiện

1. Ghi trước 100 byte dữ liệu vào Ring Buffer.
2. Tính dung lượng còn trống:

   `remain = capacity - 100`

3. Chuẩn bị vùng dữ liệu có kích thước `remain + 512`.
4. Gọi `write()` một lần với toàn bộ vùng dữ liệu.
5. Ghi nhận số byte thực tế được ghi.
6. Đọc toàn bộ dữ liệu trong Ring Buffer.
7. So sánh dữ liệu đọc được với dữ liệu ban đầu.

### 4. Kết quả mong đợi

Với `capacity = 4096`:

- Dữ liệu ghi trước: 100 byte.
- Dung lượng còn trống: 3996 byte.
- Yêu cầu ghi: 4508 byte.
- `write()` trả về 3996 byte.
- Tổng dữ liệu trong Ring Buffer là 4096 byte.

### 5. Tiêu chí PASS/FAIL

PASS nếu `write()` trả về đúng số byte còn trống và toàn bộ dữ liệu đọc lại khớp với dữ liệu đã ghi.

FAIL nếu ghi vượt dung lượng, trả về sai số byte hoặc dữ liệu bị sai lệch.

---

## TC-07 – Kiểm tra Blocking Write khi Ring Buffer đầy

### 1. Yêu cầu

Khi Ring Buffer đầy, thao tác `write()` ở chế độ blocking phải chờ đến khi reader giải phóng đủ dung lượng.

### 2. Điều kiện đầu

- Module đã được nạp.
- Ring Buffer có dung lượng 4096 byte.
- Writer được mở ở chế độ blocking.
- Reader có thể đọc dữ liệu từ cùng thiết bị.

### 3. Các bước thực hiện

1. Ghi dữ liệu cho đến khi Ring Buffer đầy 4096 byte.
2. Tạo writer thread.
3. Writer thread gọi `write()` để ghi thêm 128 byte.
4. Chờ khoảng 220 ms.
5. Kiểm tra writer thread vẫn đang chờ.
6. Reader đọc toàn bộ 4096 byte trong buffer.
7. Kiểm tra writer được đánh thức.
8. Đọc tiếp 128 byte do writer ghi.
9. So sánh dữ liệu đọc được với dữ liệu ban đầu.

### 4. Kết quả mong đợi

- Writer bị blocking khi Ring Buffer đầy.
- Writer không được trả về thành công trước khi có đủ dung lượng.
- Sau khi reader giải phóng dung lượng, writer được đánh thức.
- Writer ghi thành công đủ 128 byte.

### 5. Tiêu chí PASS/FAIL

PASS nếu writer chờ ít nhất 180 ms và tiếp tục ghi thành công sau khi reader giải phóng dung lượng.

FAIL nếu writer không chờ, bị treo vĩnh viễn hoặc ghi sai số byte.

---

## TC-08 – Kiểm tra tính nguyên tử của thao tác ghi không quá 64 byte

### 1. Yêu cầu

Các thao tác `write()` có kích thước không quá 64 byte phải được thực hiện nguyên tử.

Điều này có nghĩa là:

- Một lần ghi phải được thực hiện trọn vẹn.
- Không được ghi một phần khi dung lượng còn trống không đủ.
- Dữ liệu của nhiều writer không được xen kẽ bên trong một gói ghi nguyên tử.

### 2. Điều kiện đầu

- Module đã được nạp.
- Dung lượng Ring Buffer ít nhất 64 byte.
- Có thể mở nhiều writer đồng thời.
- Có một file descriptor writer được giữ mở để tránh EOF trong quá trình kiểm thử.

### 3. Các bước thực hiện

Phần A – Kiểm tra O_NONBLOCK:

1. Tạo trạng thái Ring Buffer chỉ còn 30 byte trống.
2. Mở file descriptor ghi với `O_NONBLOCK`.
3. Gọi `write()` với yêu cầu 64 byte.
4. Kiểm tra giá trị trả về và `errno`.

Phần B – Kiểm tra blocking write:

1. Đưa Ring Buffer về trạng thái chỉ còn 30 byte trống.
2. Tạo writer thread gọi `write()` 64 byte ở chế độ blocking.
3. Chờ khoảng 180 ms và xác nhận writer đang chờ.
4. Reader đọc 34 byte để giải phóng đủ dung lượng.
5. Kiểm tra writer được đánh thức và ghi đủ 64 byte.

Phần C – Kiểm tra nhiều writer đồng thời:

1. Tạo 4 writer thread.
2. Mỗi writer gửi 500 packet, mỗi packet có kích thước 64 byte.
3. Mỗi packet chứa các trường:
   - `magic`: giá trị nhận diện packet.
   - `writer_id`: định danh writer.
   - `seq`: số thứ tự packet.
   - `csum`: checksum.
   - Payload 48 byte được tạo theo dữ liệu riêng của writer.
4. Tạo một reader thread đọc từng packet 64 byte.
5. Kiểm tra `magic`, `writer_id`, `seq`, payload và checksum.
6. Đối chiếu số packet nhận được với tổng số packet đã gửi.

### 4. Kết quả mong đợi

- Khi chỉ còn 30 byte trống, yêu cầu ghi nguyên tử 64 byte ở chế độ `O_NONBLOCK` phải trả về `-1/EAGAIN`.
- Với chế độ blocking, writer phải chờ đến khi có đủ 64 byte trống.
- Sau khi có đủ dung lượng, thao tác ghi phải trả về 64.
- Tổng số packet phải bằng 2000.
- Không có packet bị trộn, mất, trùng hoặc sai checksum.
- Số thứ tự packet của từng writer phải hợp lệ.

### 5. Tiêu chí PASS/FAIL

PASS nếu cả ba phần kiểm tra đều đạt và 2000 packet được xác nhận toàn vẹn.

FAIL nếu thao tác ghi nguyên tử bị ghi một phần, dữ liệu bị xen kẽ hoặc packet không hợp lệ.

---

## TC-09 – Kiểm tra chế độ O_NONBLOCK

### 1. Yêu cầu

Khi file descriptor được mở với `O_NONBLOCK`, các thao tác không thể tiếp tục ngay lập tức phải trả về `EAGAIN` thay vì chuyển sang trạng thái chờ.

### 2. Điều kiện đầu

- Module đã được nạp.
- Có writer được giữ mở để buffer rỗng không bị hiểu là EOF.
- Có thể tạo trạng thái buffer rỗng và buffer đầy.

### 3. Các bước thực hiện

Phần A – Nonblocking Read:

1. Mở thiết bị với quyền đọc và `O_NONBLOCK`.
2. Đảm bảo Ring Buffer rỗng.
3. Gọi `read()`.
4. Kiểm tra giá trị trả về và `errno`.

Phần B – Nonblocking Write:

1. Đưa Ring Buffer về trạng thái đầy.
2. Mở thiết bị với quyền ghi và `O_NONBLOCK`.
3. Gọi `write()` với yêu cầu 1 byte.
4. Gọi tiếp `write()` với yêu cầu 16 byte.
5. Kiểm tra giá trị trả về của hai thao tác.

### 4. Kết quả mong đợi

- Đọc khi buffer rỗng nhưng vẫn còn writer trả về `-1/EAGAIN`.
- Ghi khi buffer đầy trả về `-1/EAGAIN`.
- Không có thao tác nào bị blocking.

### 5. Tiêu chí PASS/FAIL

PASS nếu cả ba thao tác đều trả về `-1/EAGAIN`.

FAIL nếu thao tác bị chặn hoặc trả về mã lỗi không đúng.

---

## TC-10 – Kiểm tra tín hiệu ngắt thao tác đang chờ

### 1. Yêu cầu

Các thao tác blocking phải có khả năng bị ngắt bởi tín hiệu.

Khi tín hiệu đến trong lúc tiến trình đang chờ, kernel xử lý lỗi nội bộ `-ERESTARTSYS`; ở không gian người dùng, thao tác phải biểu hiện bằng `-1/EINTR` trong điều kiện signal handler không sử dụng `SA_RESTART`.

### 2. Điều kiện đầu

- Module đã được nạp.
- Có thể tạo trạng thái reader chờ dữ liệu.
- Có thể tạo trạng thái writer chờ dung lượng.
- Signal handler cho `SIGUSR1` được cài đặt với `sa_flags = 0`.

### 3. Các bước thực hiện

Phần A – Ngắt Blocking Read:

1. Mở writer và reader.
2. Đảm bảo Ring Buffer rỗng.
3. Tạo reader thread gọi `read()`.
4. Chờ khoảng 160 ms để reader đi vào trạng thái chờ.
5. Gửi `SIGUSR1` đến reader thread bằng `pthread_kill()`.
6. Kiểm tra kết quả trả về.

Phần B – Ngắt Blocking Write:

1. Đưa Ring Buffer về trạng thái đầy.
2. Tạo writer thread gọi `write()` ở chế độ blocking.
3. Chờ khoảng 160 ms.
4. Gửi `SIGUSR1` đến writer thread.
5. Kiểm tra kết quả trả về.

### 4. Kết quả mong đợi

- Blocking Read bị ngắt và trả về `-1/EINTR`.
- Blocking Write bị ngắt và trả về `-1/EINTR`.
- Signal handler được gọi trong cả hai trường hợp.
- Không có deadlock hoặc treo tiến trình.

### 5. Tiêu chí PASS/FAIL

PASS nếu cả hai thao tác đều bị ngắt đúng cách và signal handler được gọi.

FAIL nếu thao tác không bị ngắt, bị treo hoặc trả về mã lỗi không đúng.

---

## TC-11 – Kiểm tra EFAULT và tính toàn vẹn Ring Buffer

### 1. Yêu cầu

Driver phải xử lý đúng các con trỏ người dùng không hợp lệ.

Khi `copy_to_user()` hoặc `copy_from_user()` gặp lỗi, thao tác phải trả về `EFAULT` và trạng thái Ring Buffer không được thay đổi.

### 2. Điều kiện đầu

- Module đã được nạp.
- Ring Buffer có thể chứa dữ liệu kiểm tra.
- Có thể sử dụng `mmap()` và `mprotect()` để tạo vùng nhớ không hợp lệ.

### 3. Các bước thực hiện

1. Cấp phát hai trang nhớ liên tiếp bằng `mmap()`.
2. Sử dụng `mprotect()` đặt trang thứ hai thành `PROT_NONE`.
3. Tạo các con trỏ kiểm thử:
   - Con trỏ `NULL`.
   - Con trỏ nằm trong vùng `PROT_NONE`.
   - Con trỏ bắt đầu ở cuối trang hợp lệ và vùng dữ liệu vượt sang trang không hợp lệ.
4. Đưa trạng thái Ring Buffer về vị trí gần cuối vùng nhớ, tại `capacity - 6`.
5. Ghi dữ liệu sentinel `"SENTINEL_1234567"` gồm 16 byte vào Ring Buffer.
6. Gọi `read()` với ba con trỏ không hợp lệ.
7. Gọi `write()` với ba con trỏ không hợp lệ.
8. Đọc lại dữ liệu sentinel bằng con trỏ hợp lệ.
9. Kiểm tra nội dung và trạng thái Ring Buffer.

### 4. Kết quả mong đợi

- Cả ba trường hợp `read()` đều trả về `-1/EFAULT`.
- Cả ba trường hợp `write()` đều trả về `-1/EFAULT`.
- Dữ liệu sentinel 16 byte vẫn được giữ nguyên.
- Không xuất hiện dữ liệu thừa hoặc mất dữ liệu.
- Trạng thái Ring Buffer không bị thay đổi bởi các thao tác lỗi.

### 5. Tiêu chí PASS/FAIL

PASS nếu cả 6 thao tác đều trả về `EFAULT` và dữ liệu sentinel được bảo toàn 100%.

FAIL nếu có thao tác trả về sai mã lỗi hoặc dữ liệu trong Ring Buffer bị thay đổi.

---

## TC-12 – Kiểm tra poll() và trạng thái sẵn sàng

### 1. Yêu cầu

Hàm `poll()` phải thông báo chính xác trạng thái sẵn sàng đọc và ghi của thiết bị.

Các trạng thái cần kiểm tra:

- `POLLIN`: Có dữ liệu để đọc.
- `POLLOUT`: Có dung lượng để ghi.
- `POLLHUP`: Trạng thái kết thúc khi không còn writer.

### 2. Điều kiện đầu

- Module đã được nạp.
- Có writer và reader mở trên cùng thiết bị.
- Ring Buffer ban đầu rỗng.

### 3. Các bước thực hiện

1. Kiểm tra poll khi Ring Buffer rỗng và vẫn còn writer.
2. Ghi 8 byte dữ liệu vào buffer.
3. Kiểm tra poll khi buffer có dữ liệu nhưng chưa đầy.
4. Ghi tiếp cho đến khi buffer đầy.
5. Kiểm tra poll khi buffer đầy.
6. Reader đọc toàn bộ dữ liệu.
7. Kiểm tra poll sau khi buffer được giải phóng.
8. Tạo một thread gọi `poll(POLLIN)` khi buffer rỗng.
9. Ghi 4 byte để đánh thức poll thread.
10. Tạo một poll thread khác chờ `POLLIN`.
11. Đóng writer cuối cùng.
12. Kiểm tra sự kiện được trả về.

### 4. Kết quả mong đợi

| Trạng thái | POLLIN | POLLOUT |
|---|---:|---:|
| Buffer rỗng, còn writer | 0 | 1 |
| Buffer có dữ liệu, còn chỗ | 1 | 1 |
| Buffer đầy | 1 | 0 |
| Buffer được đọc hết | 0 | 1 |

Ngoài ra:

- Poll đang chờ đọc phải được đánh thức khi writer ghi dữ liệu.
- Khi writer cuối cùng đóng, poll phải thông báo `POLLHUP`.

### 5. Tiêu chí PASS/FAIL

PASS nếu tất cả trạng thái poll và sự kiện đánh thức được kiểm tra đúng.

FAIL nếu các cờ readiness không phản ánh đúng trạng thái Ring Buffer hoặc poll không được đánh thức.

---

## TC-13 – Kiểm tra tham chiếu module và giải phóng tài nguyên

### 1. Yêu cầu

Driver phải ngăn việc gỡ module khi vẫn còn file descriptor đang mở.

Sau khi tất cả file descriptor được đóng, module phải được gỡ thành công và giải phóng đầy đủ tài nguyên.

### 2. Điều kiện đầu

- Module `sbpipe.ko` đã được nạp.
- Hai device node đã được tạo.
- Không có tiến trình khác đang sử dụng thiết bị.

### 3. Các bước thực hiện

1. Mở `/dev/sbpipe0` trong một tiến trình chạy nền.
2. Giữ file descriptor mở trong khoảng 3 giây.
3. Thực hiện `rmmod sbpipe`.
4. Kiểm tra kết quả của lệnh gỡ module.
5. Chờ tiến trình nền kết thúc và đóng file descriptor.
6. Thực hiện lại `rmmod sbpipe`.
7. Kiểm tra các tài nguyên sau khi unload:
   - Device node `/dev/sbpipe0`.
   - Device node `/dev/sbpipe1`.
   - Entry trong `/proc/modules`.
   - Đăng ký major number trong `/proc/devices`.
   - Thư mục `/sys/class/sbpipe`.

### 4. Kết quả mong đợi

- Lần `rmmod` đầu tiên phải bị từ chối khi file descriptor còn mở.
- Sau khi file descriptor được đóng, `rmmod` phải thành công.
- Hai device node được xóa.
- Module không còn trong `/proc/modules`.
- Major number được giải phóng khỏi `/proc/devices`.
- `/sys/class/sbpipe` không còn tồn tại.

### 5. Tiêu chí PASS/FAIL

PASS nếu module không thể bị gỡ khi thiết bị đang được sử dụng và có thể unload sạch sau khi đóng file descriptor.

FAIL nếu module bị gỡ khi vẫn còn file đang mở hoặc tài nguyên còn tồn tại sau khi unload.

---

## TC-14 – Kiểm tra tải đồng thời 4 writer và 4 reader trong 65 giây

### 1. Yêu cầu

Kiểm tra tính toàn vẹn dữ liệu và khả năng đồng bộ hóa khi nhiều tiến trình đọc và ghi hoạt động đồng thời trong thời gian dài.

Đây là stress test chính nhằm đánh giá:

- Tính an toàn khi truy cập Ring Buffer đồng thời.
- Không mất dữ liệu.
- Không trùng dữ liệu.
- Không sai thứ tự packet.
- Không xảy ra race condition.

### 2. Điều kiện đầu

- Module đã được nạp.
- `/dev/sbpipe0` hoạt động bình thường.
- Môi trường có ít nhất 2 CPU khả dụng.
- Có 4 writer thread và 4 reader thread.
- Thời gian kiểm thử mặc định là 65 giây.

### 3. Các bước thực hiện

1. Mở một file descriptor writer được giữ trong luồng chính để tránh EOF trước khi các writer khác hoàn tất.
2. Tạo 4 reader thread.
3. Tạo 4 writer thread.
4. Mỗi writer tạo các packet có kích thước 32 byte.
5. Mỗi packet bao gồm:
   - `magic`: Giá trị nhận diện packet.
   - `writer_id`: Định danh writer.
   - `sequence`: Số thứ tự packet.
   - `payload`: Dữ liệu được tạo từ hàm SplitMix64.
   - `checksum`: Giá trị kiểm tra tính toàn vẹn.
6. Các writer liên tục ghi packet vào `/dev/sbpipe0`.
7. Các reader đồng thời đọc packet và kiểm tra:
   - Kích thước packet.
   - Giá trị magic.
   - Writer ID.
   - Sequence.
   - Payload.
   - Checksum.
8. Duy trì kiểm thử trong 65 giây.
9. Dừng các writer và đóng file descriptor tương ứng.
10. Đóng file descriptor writer được giữ trong luồng chính để reader có thể nhận EOF sau khi đọc hết dữ liệu còn lại.
11. Tổng hợp số packet, XOR hash và sum hash của từng writer.
12. So sánh thống kê phía ghi và phía đọc.

### 4. Kết quả mong đợi

- 4 writer và 4 reader hoạt động đồng thời trong ít nhất 60 giây.
- Không xuất hiện packet sai magic hoặc checksum.
- Không xuất hiện packet bị trộn dữ liệu.
- Sequence hợp lệ theo từng writer.
- Tổng số packet đọc bằng tổng số packet ghi.
- XOR hash và sum hash giữa phía ghi và phía đọc khớp nhau.

### 5. Tiêu chí PASS/FAIL

PASS nếu toàn bộ dữ liệu được xác nhận hợp lệ, số packet và các giá trị hash khớp nhau.

FAIL nếu phát hiện packet sai định dạng, sai checksum, sai sequence hoặc số liệu thống kê không khớp.

---

## TC-15 – Kiểm tra truyền dữ liệu với nhiều kích thước khác nhau

### 1. Yêu cầu

Kiểm tra tính toàn vẹn dữ liệu khi nhiều writer và reader hoạt động đồng thời với các kích thước ghi lớn hơn 64 byte.

Test case này tập trung vào tính bảo toàn dữ liệu theo byte, không yêu cầu bảo toàn ranh giới giữa các lần ghi lớn hơn 64 byte.

### 2. Điều kiện đầu

- Module đã được nạp.
- `/dev/sbpipe1` đang hoạt động.
- Có 2 writer và 2 reader.
- Có một file descriptor writer được giữ mở trong luồng chính để tránh EOF quá sớm.

### 3. Các bước thực hiện

1. Mở `/dev/sbpipe1`.
2. Tạo 2 writer thread.
3. Tạo 2 reader thread.
4. Các writer ghi dữ liệu với các kích thước khác nhau:
   - 17 byte.
   - 199 byte.
   - 513 byte.
   - 1500 byte.
5. Duy trì hoạt động trong khoảng 3 giây.
6. Thống kê số byte đã ghi theo từng giá trị byte từ 0 đến 255.
7. Sau khi writer kết thúc, đóng file descriptor writer được giữ trong luồng chính.
8. Reader tiếp tục đọc hết dữ liệu còn lại cho đến EOF.
9. Thống kê số byte đã đọc theo từng giá trị byte.
10. So sánh tổng số byte và histogram của hai phía.

### 4. Kết quả mong đợi

- Hai writer và hai reader hoạt động đồng thời.
- Có dữ liệu được ghi và đọc trong suốt quá trình kiểm thử.
- Tổng số byte ghi bằng tổng số byte đọc.
- Histogram của 256 giá trị byte giữa phía ghi và phía đọc khớp nhau.
- Không xuất hiện mất hoặc trùng dữ liệu.

### 5. Tiêu chí PASS/FAIL

PASS nếu tổng số byte và toàn bộ histogram đều khớp nhau.

FAIL nếu có sai lệch số byte hoặc bất kỳ giá trị histogram nào không trùng khớp.

---

## TC-16 – Kiểm tra cảnh báo và lỗi phát sinh trong kernel

### 1. Yêu cầu

Kiểm tra log kernel sau quá trình kiểm thử nhằm phát hiện các lỗi nghiêm trọng hoặc cảnh báo liên quan đến driver.

Các nhóm lỗi cần kiểm tra:

- `Oops`
- `BUG:`
- `WARNING:`
- `Call Trace`
- `lockdep`
- `KASAN`
- `UBSAN`
- `segfault`

### 2. Điều kiện đầu

- Môi trường kiểm thử đang chạy trên kernel ARM64.
- Có quyền đọc `dmesg`.
- Các test case chức năng đã hoàn thành.
- Có thể tạo dấu mốc bắt đầu quá trình kiểm thử trong kernel log.

### 3. Các bước thực hiện

1. Ghi dấu mốc bắt đầu kiểm thử vào kernel log, ví dụ `SBPIPE_TEST_START`.
2. Chạy toàn bộ bộ kiểm thử chức năng.
3. Thu thập log kernel sau khi các test case kết thúc.
4. Lọc các dòng log xuất hiện sau dấu mốc.
5. Tìm kiếm các từ khóa:
   - `Oops`
   - `BUG:`
   - `WARNING:`
   - `Call Trace`
   - `lockdep`
   - `KASAN`
   - `UBSAN`
   - `segfault`
6. Đếm số lần xuất hiện của từng nhóm lỗi.
7. Ghi kết quả vào log kiểm thử.

### 4. Kết quả mong đợi

Không xuất hiện lỗi hoặc cảnh báo thuộc các nhóm cần kiểm tra.

Các bộ đếm lỗi phải bằng 0.

### 5. Tiêu chí PASS/FAIL

PASS nếu tất cả nhóm lỗi được kiểm tra đều có số lần xuất hiện bằng 0.

FAIL nếu phát hiện bất kỳ lỗi hoặc cảnh báo nào thuộc phạm vi kiểm tra.

---

# 4. Bảng truy vết yêu cầu và Test Case

Bảng dưới đây thể hiện mối liên hệ giữa các yêu cầu của đề bài và các test case tương ứng.

| Mã yêu cầu | Nội dung yêu cầu | Test case |
|---|---|---|
| H1–H3 | `read()`: có dữ liệu thì đọc; buffer rỗng nhưng còn writer thì chờ; buffer rỗng và hết writer thì EOF | TC-03, TC-04, TC-05 |
| H4–H5 | `write()`: còn chỗ thì ghi tối đa có thể; buffer đầy thì chờ | TC-06, TC-07 |
| H6 | Ghi không quá 64 byte phải nguyên tử, không bị xen kẽ giữa các writer | TC-08, TC-14 |
| H7 | Hỗ trợ chế độ `O_NONBLOCK` | TC-09 |
| H8 | Tín hiệu có thể ngắt thao tác đang chờ | TC-10 |
| H9 | Xử lý con trỏ người dùng không hợp lệ và bảo toàn buffer | TC-11 |
| H10 | Thông báo trạng thái qua `poll()` | TC-12 |
| H11 | Từ chối `rmmod` khi còn file đang mở và giải phóng tài nguyên sau đó | TC-13 |
| Đ1 | Nhiều reader và writer không làm mất hoặc sai lệch dữ liệu | TC-14, TC-15 |
| Đ2 | Không ngủ khi giữ spinlock hoặc mutex mà tiến trình đánh thức cần lấy | TC-16, TC-04, TC-07 |
| Đ3 | Kernel không phát sinh Oops, BUG hoặc WARNING | TC-16 |
| C1–C4 | Module, hai thiết bị, Ring Buffer riêng, khóa riêng, wait queue riêng, capacity cấu hình được và stream device | TC-01, TC-02, TC-13 |
| K1 | Stress test tối thiểu 60 giây với ít nhất 4 writer và 4 reader | TC-14 |
| K2 | Bộ kiểm thử phát hiện được các lỗi chủ động cài vào driver | TC-08, TC-14 và mục 6 |

---

# 5. Kiểm tra dung lượng Ring Buffer – CAP

## 5.1. Mục đích

Ngoài 16 test case chính, dự án cung cấp bài kiểm tra riêng nhằm đánh giá khả năng hoạt động của driver với các giá trị `capacity` khác nhau.

Bài kiểm tra này xác nhận:

- Module nhận đúng tham số dung lượng.
- Mỗi thiết bị được cấp phát đúng dung lượng.
- Các thao tác đọc/ghi vẫn hoạt động với dung lượng đã cấu hình.
- Driver xử lý đúng trạng thái đầy và rỗng.

## 5.2. Các mức dung lượng kiểm thử

| Cấu hình | Dung lượng Ring Buffer |
|---|---:|
| CAP-512 | 512 byte |
| CAP-1024 | 1024 byte |
| CAP-4096 | 4096 byte |
| CAP-8192 | 8192 byte |

## 5.3. Cách thực hiện

Chạy riêng từng mức dung lượng bằng script:

```bash
sudo ./run_capacity_test.sh 512
sudo ./run_capacity_test.sh 1024
sudo ./run_capacity_test.sh 4096
sudo ./run_capacity_test.sh 8192
```

Mỗi lần chạy script tự quản lý quá trình nạp module với tham số `capacity` tương ứng và thực hiện các kiểm tra được định nghĩa trong chương trình.

## 5.4. Tiêu chí đánh giá

PASS nếu driver khởi tạo đúng dung lượng, các thao tác kiểm tra hoạt động chính xác và tài nguyên được giải phóng sau khi kết thúc.

Lưu ý: Các cấu hình dung lượng quá nhỏ có thể không đáp ứng yêu cầu ghi nguyên tử 64 byte hoặc các điều kiện của một số test case. Vì vậy, cần phân biệt kết quả kiểm tra tham số `capacity` với kết quả của bộ 16 test case chính.

---

# 6. Kiểm chứng khả năng phát hiện lỗi đồng bộ hóa

## 6.1. Mục đích

Dự án xây dựng hai biến thể driver có lỗi chủ động nhằm đánh giá khả năng phát hiện lỗi của bộ kiểm thử:

1. `BUG_MODE=nolock`: Bỏ cơ chế bảo vệ mutex.
2. `BUG_MODE=sleep_lock`: Giữ mutex trong khi tiến trình đi vào trạng thái chờ.

Các biến thể này được sử dụng riêng cho mục đích kiểm thử. Không sử dụng chúng làm phiên bản driver chính thức.

## 6.2. Biến thể NOLOCK – Thiếu bảo vệ mutex

### Hiện tượng

Khi không có mutex bảo vệ, nhiều writer và reader có thể đồng thời cập nhật các biến dùng chung:

- `head`
- `tail`
- `count`
- `buf`

Điều này có thể gây race condition, mất cập nhật, ghi đè dữ liệu hoặc làm sai thứ tự packet.

### Test case phát hiện

| Test case | Hiện tượng |
|---|---|
| TC-08 | Phát hiện packet sai cấu trúc, sai checksum hoặc sai thứ tự |
| TC-14 | Phát hiện packet bị trộn và thống kê phía ghi/đọc không khớp |

### Tiêu chí xác nhận lỗi

Biến thể NOLOCK được xem là đã bị phát hiện nếu các test case kiểm tra tính nguyên tử hoặc tính toàn vẹn dữ liệu thất bại.

## 6.3. Biến thể SLEEP_LOCK – Giữ mutex khi chờ

### Hiện tượng

Khi tiến trình gọi `wait_event_interruptible()` nhưng vẫn giữ mutex, tiến trình khác không thể lấy khóa để thay đổi trạng thái và đánh thức tiến trình đang chờ.

Ví dụ:

- Reader giữ mutex khi buffer rỗng, khiến writer không thể lấy khóa để ghi dữ liệu.
- Writer giữ mutex khi buffer đầy, khiến reader không thể lấy khóa để giải phóng dung lượng.

Kết quả là các tiến trình có thể chờ lẫn nhau và gây deadlock.

### Test case phát hiện

| Test case | Hiện tượng |
|---|---|
| TC-04 | Reader bị timeout khi chờ dữ liệu |
| TC-07 | Writer bị timeout khi chờ dung lượng trống |

### Tiêu chí xác nhận lỗi

Biến thể SLEEP_LOCK được xem là đã bị phát hiện nếu các thao tác blocking không thể tiếp tục và vượt quá thời gian timeout của test.

## 6.4. Chạy kiểm chứng các biến thể lỗi

Chạy script kiểm chứng:

```bash
sudo ./scripts/demo_bugs.sh --no-build
```

Script thực hiện:

1. Nạp biến thể NOLOCK.
2. Chạy TC-08 và TC-14.
3. Ghi nhận các lỗi dữ liệu.
4. Gỡ module biến thể.
5. Nạp biến thể SLEEP_LOCK.
6. Chạy TC-04 và TC-07.
7. Ghi nhận các trường hợp timeout.
8. Gỡ module và lưu log.

Sau khi hoàn tất kiểm chứng, cần khởi động lại QEMU trước khi chạy lại bộ kiểm thử driver chính thức để bảo đảm môi trường sạch.

---

# 7. Cách chạy bộ kiểm thử

## 7.1. Chạy toàn bộ 16 test case

```bash
sudo ./run_tests.sh --no-build
```

Script tự động quản lý quá trình nạp và gỡ module, thực hiện toàn bộ 16 test case và tổng hợp kết quả.

## 7.2. Chạy chế độ nhanh

```bash
sudo ./run_tests.sh --quick
```

Chế độ nhanh phù hợp để kiểm tra chức năng trong quá trình phát triển. Thời gian stress test được rút ngắn theo cấu hình của script.

## 7.3. Tùy chỉnh thời gian stress test

Ví dụ chạy stress test trong 30 giây:

```bash
sudo ./run_tests.sh --stress-secs=30
```

Lưu ý: Đây là cấu hình kiểm tra nhanh, không thay thế lần chạy stress test tối thiểu 60 giây theo yêu cầu.

## 7.4. Kết hợp các tùy chọn

```bash
sudo ./run_tests.sh --quick --no-build
```

Tùy chọn `--no-build` sử dụng các file đã biên dịch sẵn, không thực hiện biên dịch lại.

---

# 8. Kết quả kiểm thử tham chiếu

Lần chạy kiểm thử cuối cùng được thực hiện trên môi trường Debian 12 ARM64, kernel Linux 7.0.0, với dung lượng Ring Buffer mặc định 4096 byte.

## 8.1. Kết quả 16 test case

| Test ID | Kết quả | Nội dung xác nhận |
|---|---|---|
| TC-01 | PASS | Hai thiết bị độc lập, dung lượng 4096 byte |
| TC-02 | PASS | 3 lseek, 1 pread và 1 pwrite trả về ESPIPE |
| TC-03 | PASS | FIFO, partial read và wrap-around |
| TC-04 | PASS | Reader được đánh thức sau 234 ms |
| TC-05 | PASS | EOF đúng thời điểm, dữ liệu TAIL được đọc hết |
| TC-06 | PASS | Ghi đúng 3996 byte còn trống |
| TC-07 | PASS | Writer được đánh thức sau khi buffer được giải phóng |
| TC-08 | PASS | 2000 packet 64 byte toàn vẹn |
| TC-09 | PASS | Các thao tác nonblocking trả về EAGAIN |
| TC-10 | PASS | Read và write bị ngắt bằng SIGUSR1 |
| TC-11 | PASS | 6 thao tác lỗi trả về EFAULT, sentinel không đổi |
| TC-12 | PASS | Các trạng thái POLLIN, POLLOUT và POLLHUP chính xác |
| TC-13 | PASS | Module được gỡ an toàn, tài nguyên được giải phóng |
| TC-14 | PASS | 4 writer và 4 reader trong 65 giây |
| TC-15 | PASS | Dữ liệu nhiều kích thước được bảo toàn |
| TC-16 | PASS | Không phát hiện lỗi kernel thuộc phạm vi kiểm tra |

## 8.2. Số liệu stress test

| Thông số | TC-14 | TC-15 |
|---|---:|---:|
| Thiết bị | `/dev/sbpipe0` | `/dev/sbpipe1` |
| Writer | 4 | 2 |
| Reader | 4 | 2 |
| Thời gian | 65 giây | 3 giây |
| Kích thước packet | 32 byte | 17, 199, 513, 1500 byte |
| Tổng dữ liệu ghi | 44.468.608 byte | 27.252.699 byte |
| Tổng dữ liệu đọc | 44.468.608 byte | 27.252.699 byte |
| Kết quả | MATCH | MATCH |

TC-14 ghi nhận 1.389.644 packet được truyền thành công. Tổng số byte ghi và đọc khớp nhau.

TC-15 xác nhận tổng số byte ghi và đọc khớp nhau, đồng thời histogram của dữ liệu hai phía được đối chiếu thành công.

## 8.3. Kết quả kiểm tra kernel

| Nhóm lỗi | Số lần xuất hiện |
|---|---:|
| Oops | 0 |
| BUG | 0 |
| WARNING | 0 |
| Call Trace | 0 |
| lockdep | 0 |
| KASAN | 0 |
| UBSAN | 0 |
| segfault | 0 |

<badge-placeholder/>

Kết quả tổng hợp lần chạy cuối:

| Chỉ tiêu | Kết quả |
|---|---:|
| Tổng số test case | 16 |
| PASS | 16 |
| FAIL | 0 |
| Exit code | 0 |
| Kết luận | ALL TESTS PASSED |

## 8.4. Kết quả kiểm chứng biến thể lỗi

| Biến thể | Test case | Kết quả quan sát |
|---|---|---|
| NOLOCK | TC-08 | FAIL – Lỗi tính toàn vẹn packet |
| NOLOCK | TC-14 | FAIL – Packet bị trộn, thống kê không khớp |
| SLEEP_LOCK | TC-04 | TIMEOUT – Reader không được đánh thức |
| SLEEP_LOCK | TC-07 | TIMEOUT – Writer không thể tiếp tục |

Bộ kiểm thử đã phát hiện được cả hai nhóm lỗi đồng bộ hóa được chủ động tạo ra.

---

# 9. Tiêu chí kết luận

Bộ kiểm thử SBPIPE được xem là đạt yêu cầu khi thỏa mãn các điều kiện:

1. Cả 16 test case chính đều đạt.
2. Hai thiết bị hoạt động độc lập.
3. Dữ liệu được truyền theo đúng thứ tự FIFO.
4. Các thao tác blocking và nonblocking hoạt động đúng đặc tả.
5. Các thao tác ghi không quá 64 byte bảo đảm tính nguyên tử.
6. Dữ liệu không bị mất hoặc sai lệch khi có nhiều reader và writer.
7. Module không thể bị gỡ khi vẫn còn file descriptor đang mở.
8. Tài nguyên được giải phóng sau khi unload.
9. Kernel không phát sinh các lỗi hoặc cảnh báo thuộc phạm vi kiểm tra.
10. Bộ kiểm thử phát hiện được các biến thể lỗi NOLOCK và SLEEP_LOCK.

---

# 10. Nhật ký kiểm thử

Các tệp log được lưu trong thư mục `logs/`.

| Tệp | Nội dung |
|---|---|
| `test_run_20261222_084320.log` | Log lần chạy cuối của 16 test case |
| `dmesg_20261222_084320.log` | Log kernel trong lần kiểm thử cuối |
| `buggy_demo.log` | Log kiểm chứng hai biến thể lỗi đồng bộ hóa |

Các log này được sử dụng làm bằng chứng đối chiếu kết quả thực tế với đặc tả trong tài liệu.

---

# 11. Tài liệu liên quan

- [README.md](../README.md) – Hướng dẫn tổng quan, biên dịch và chạy dự án.
- [Linux Kernel Documentation – Building External Modules](https://docs.kernel.org/kbuild/modules.html)
- [Linux Kernel Documentation – Driver Basics](https://docs.kernel.org/driver-api/basics.html)
- [Linux Kernel Documentation – Mutex Design](https://docs.kernel.org/locking/mutex-design.html)
- [Linux man-pages – read(2)](https://man7.org/linux/man-pages/man2/read.2.html)
- [Linux man-pages – poll(2)](https://man7.org/linux/man-pages/man2/poll.2.html)
- [Linux man-pages – pipe(7)](https://man7.org/linux/man-pages/man7/pipe.7.html)

---

Tài liệu: `docs/TEST_CASES.md`  
Dự án: SBPIPE – Character Device với Ring Buffer và Đồng bộ hóa  
Sinh viên: Quách Thanh Tuấn – 23020878  
Trường Đại học Công nghệ – ĐHQGHN
