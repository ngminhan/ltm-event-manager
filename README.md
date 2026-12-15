# Event Manager

Ứng dụng quản lý sự kiện viết bằng C cho môn Lập trình mạng. Mỗi người dùng kết nối tới server TCP từ terminal để tạo sự kiện, mời người khác hoặc xin tham gia. Người đang online nhận thông báo ngay trên terminal. SQLite lưu tài khoản, sự kiện và các mục đang chờ qua những lần khởi động server.

## Cài đặt và biên dịch

Chạy các lệnh trong thư mục chứa `Makefile`. Dự án cần trình biên dịch C11, Make, pkg-config, cJSON, SQLite và OpenSSL. Bộ kiểm thử tích hợp dùng Python 3.

**macOS với Homebrew**

```sh
brew install cjson pkgconf sqlite openssl@3
make
```

**Ubuntu hoặc Windows dùng Ubuntu trên WSL 2**

```sh
sudo apt update
sudo apt install build-essential pkg-config libcjson-dev libsqlite3-dev libssl-dev python3
make
```

Sau khi build, thư mục hiện tại có hai chương trình `./server` và `./client`.

## Chạy demo với bốn terminal

Kịch bản gồm một server và ba client. An tạo buổi học nhóm, mời Bình và duyệt yêu cầu của Chi.

### 1. Khởi động server ở terminal 1

```sh
./server 5050 demo.db
```

Khi thấy `Event Manager TCP port 5050`, giữ terminal này mở. Server tạo `demo.db` trong thư mục hiện tại nếu tệp chưa tồn tại. Mặc định server chỉ lắng nghe tại `127.0.0.1`. Để demo qua LAN, chỉ định địa chỉ IPv4 của máy chạy server, ví dụ `./server 5050 demo.db 192.168.1.10`, rồi dùng địa chỉ đó khi chạy client. Dùng mật khẩu riêng cho demo vì kết nối TCP truyền mật khẩu dạng rõ.

### 2. Mở ba client và đăng nhập

Mở terminal 2, 3 và 4 tại cùng thư mục. Chạy lệnh sau trong **mỗi terminal** để kết nối tới server.

```sh
./client 127.0.0.1 5050
```

Trong mỗi terminal, đăng ký rồi đăng nhập bằng tên tài khoản và mật khẩu tương ứng trong bảng dưới đây.

| Terminal | Tên tài khoản | Mật khẩu |
| --- | --- | --- |
| 2 | `an` | `demo-password` |
| 3 | `binh` | `demo-password` |
| 4 | `chi` | `demo-password` |

Sau khi đăng nhập, menu có tám mục:

| Số | Thao tác | Số | Tra cứu và thao tác khác |
| --- | --- | --- | --- |
| 1 | Create an event | 5 | Approve a join request |
| 2 | Invite a user to an event | 6 | View events |
| 3 | Accept an invitation | 7 | View pending invitations and join requests |
| 4 | Request to join an event | 8 | View event participants |

Mỗi trang danh sách hiển thị tối đa 5 mục. Tại `Select >`, chọn `2. Next page` hoặc `3. Previous page` khi có trang tương ứng. Với mục 2–5 và 8, chọn `1. Select an event` rồi nhập mã thật tại `Event ID >`. Trong danh sách, `0. Back` quay về màn hình trước. Từ danh sách thành viên ở mục 8, thao tác này quay về đúng trang sự kiện vừa xem. Ở menu chính, `0. Quit` thoát client.

### 3. An tạo sự kiện

Trong terminal 2, An chọn `1. Create an event` rồi nhập lần lượt theo bảng. Chọn thời điểm bắt đầu trong tương lai, có múi giờ.

| Trường | Giá trị |
| --- | --- |
| Thời điểm bắt đầu | `2027-01-15T19:00:00+07:00` |
| Địa điểm | `Thư viện` |
| Mô tả | `Học nhóm` |

Các bước sau giả sử client hiển thị `Event created. Event ID: 1.` Nếu mã khác, thay `1` bằng mã sự kiện thực tế.

### 4. Bình tham gia qua lời mời

1. **An** chọn `2. Invite a user to an event`, chọn `1. Select an event`, nhập mã sự kiện `1` và tên người nhận `binh` để gửi lời mời.
2. **Bình** nhận thông báo `an invited you to event 1 (Học nhóm).`
3. **Bình** chọn `3. Accept an invitation`, xem lời mời từ An, chọn `1. Select an event` rồi nhập mã `1` để chấp nhận.
4. **An** nhận thông báo màu tím in đậm `binh accepted your invitation to event 1 (Học nhóm).` nếu đang online.

### 5. Chi gửi yêu cầu và An duyệt

1. **Chi** chọn `4. Request to join an event`, tìm buổi học trong danh sách, chọn `1. Select an event` rồi nhập mã `1`.
2. **An** nhận thông báo `chi requested to join event 1 (Học nhóm).`
3. **An** chọn `5. Approve a join request`, chọn `1. Select an event`, nhập mã sự kiện `1` rồi nhập `chi` để duyệt. Terminal của An hiển thị `Join request approved.`
4. **Chi** nhận thông báo `an approved your request to join event 1 (Học nhóm).` nếu đang online.

## Chạy kiểm thử

```sh
make test
```

Lệnh này build chương trình, kiểm tra cách đọc khung TCP bị chia nhỏ hoặc ghép liền nhau, rồi chạy các test tích hợp. Bộ test tự mở server trên cổng riêng và dùng database tạm. Các ca tích hợp kiểm tra cả thông báo khi terminal đang chờ nhập, quyền duyệt thành viên, phân trang và gửi lại yêu cầu tạo sự kiện sau khi server khởi động lại.

## Giao thức và cách dùng CLI

Server dùng socket non-blocking và `poll()` để phục vụ nhiều kết nối. Mỗi khung TCP gồm 4 byte độ dài theo thứ tự byte mạng và tối đa 65.536 byte JSON UTF-8. Mỗi phản hồi mang ID của yêu cầu tương ứng. Thông báo có thể đến bất cứ lúc nào trong phiên.

- Gõ `HELP` trong client để xem cú pháp các lệnh. Với giá trị chứa dấu `|` hoặc khoảng trắng cần giữ nguyên, dùng mảng JSON, ví dụ `LOGIN --json ["binh"," pass | word "]`.
- Khi danh sách có `data.next_cursor`, dùng giá trị đó cho trang kế tiếp. Ví dụ, nếu cursor là `42`, nhập `LIST_EVENTS 42`, `LIST_PENDING 42` hoặc `LIST_PARTICIPANTS 1 | 42` cho đúng danh sách đang xem.
- Khi cần gửi lại lệnh tạo sau mất kết nối, thêm khóa vào cuối lệnh ngay từ lần gửi đầu, ví dụ `CREATE_EVENT 2026-12-01T09:00:00Z | Thư viện | Ôn tập | on-tap-01`. Cùng tài khoản, khóa và nội dung sẽ nhận lại cùng mã sự kiện.

Xem cấu trúc bản tin, trường dữ liệu và mã lỗi trong [đặc tả giao thức](PROTOCOL.md).
