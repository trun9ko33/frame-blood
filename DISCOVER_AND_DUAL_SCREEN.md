# Displays "Both Screens" + Discover 5 nguồn ngoài (bắt chước frame-rust `sources.rs`)

Bản v0.3.2 bổ sung 2 nhóm tính năng trong Manager (`frame-blood-ui.exe`):

1. **Displays → Both Screens**: phát cùng lúc một hình nền trên **tất cả màn hình** (mỗi màn hình một worker riêng, tự fit theo độ phân giải của màn hình đó).
2. **Discover**: thay 3 nguồn tạm thời cũ bằng đúng 5 nguồn keyless của `frame-rust` (`crates/ui/src/sources.rs`): **Wallhaven · NASA Live · Wikimedia · MotionBGs · Wallsflow** — kèm tìm kiếm, bộ lọc Wallhaven (sort / min resolution / hide anime), phân trang, ảnh preview, trang chi tiết (inspector), tải xuống + tải lại tiến độ + `project.json` + preview + thêm vào Library + áp dụng ngay.

---

## 1. Displays → "Both Screens"

Ba chế độ trong tab **Displays**:

| Chế độ | Hành vi | Worker |
|---|---|---|
| **Per-Display** | Áp dụng cho màn hình đang chọn (trong danh sách) | 1 worker `--monitor l,t,w,h` |
| **Both Screens** | Áp dụng cho **tất cả màn hình đang kết nối**, mỗi màn hình render đúng tỷ lệ của nó | 1 worker cho mỗi monitor (tối đa 8) |
| **Span** | Một cửa sổ trải rộng toàn bộ desktop ảo (dải qua cả 2 màn hình) | 1 worker `--span` |

Chi tiết triển khai (`windows/fb_ui_interactive.cpp`):

- `ActiveWorker workers[8]` thay cho 1 worker duy nhất; `launch_worker()` dựng danh sách target theo mode, sinh mỗi worker kèm `--ready-event` riêng, chờ mọi worker báo frame 1 sẵn sàng rồi mới `TerminateProcess` bộ worker cũ (zero-gap handoff giữ nguyên cho cả đa worker).
- Đổi mode trong Displays sẽ **áp dụng lại ngay** hình nền đang chạy (`active_path`) với mode mới.
- `sync_static_wp` (Windows wallpaper tĩnh) cũng set cho từng monitor khi ở Both Screens / Span.
- Trial 60s, Stop, Pause, hotkey "next wallpaper" đều tác động lên cả bộ worker.
- Sửa kèm lỗi DPI: kích thước `ID2D1HwndRenderTarget` giờ tính theo DIP (`px / dpi_scale`) khi resize / đổi DPI, nên UI hiển thị đúng khi mở trên màn hình scale ≠ 100%.

**Kiểm thử** (`--apply-test` headless tái sử dụng đúng hàm `launch_worker`):

```powershell
dist\windows-x64\frame-blood-ui.exe --apply-test wallpaper.mp4 --display-mode 1 `
    --apply-test-sec 3 --apply-test-out "$env:TEMP\apply.json"
# → {"ok":true,"display_mode":1,"monitors":2,"workers":2,"pids":[...],
#    "monitor_rects":["1920,-72,1920,1080","0,0,1920,1080"]}
```

Đã chụp màn hình xác nhận cả 2 màn hình cùng hiển thị video `wallpaper.mp4` (và cả ảnh tĩnh) với 2 worker riêng.

---

## 2. Discover — 5 nguồn ngoài giống frame-rust

Nguồn: `windows/fb_discover.{hpp,cpp}` + `windows/fb_json.hpp` (JSON DOM tối giản) + Manager UI.
Mạng: WinHTTP shim sẵn có `pkg/ui/c/winhttp_win.c` (allowlist host HTTPS, redirect được kiểm tra).

### Các nguồn

| # | Provider | Endpoint | Loại | Ghi chú |
|---|---|---|---|---|
| 0 | **Wallhaven** | `wallhaven.cc/api/v1/search` | Ảnh (Image) | `categories=111` (hoặc `101` khi bật Hide Anime), `purity=100`, `sorting=toplist|views|favorites|date_added|random`, `topRange=1M`, `q=`, `atleast=<res>`, `page=` |
| 1 | **NASA Live** | `images-api.nasa.gov/search?media_type=video` | Video (Public Domain) | `page_size=24`; khi tải sẽ resolve manifest `/asset/<nasa_id>` → ưu tiên `~medium.mp4`, `~large.mp4`, `~orig.mp4`, `~small.mp4` |
| 2 | **Wikimedia** | `commons.wikimedia.org/w/api.php` | Video (CC0/PD/CC-BY) | Mặc định duyệt 6 category (Time-lapse, Looped, Clouds, Water, Nature, Night skies — mỗi page = 1 category); có query thì `filetype:video <q>` + `gsroffset`; lọc license mở + bỏ file > 150 MB; id FNV‑1a `wm-<12hex>` |
| 3 | **MotionBGs** | `motionbgs.com` (HTML) | Video 4K | Tự dò pagination (`/2/` hoặc `page=2`), parse thẻ `<a>` với `class=ttl/frm`, ảnh preview `/i/c/...`; khi tải mở trang item tìm link `/dl/...` rồi tải (redirect tương đối `/dl/4k/<id>` → `/dl/4k/<id>/`) |
| 4 | **Wallsflow** | `wallsflow.com/live-wallpapers/` (HTML) | Video | Parse `<article class="story..." data-video-src ...>` + `<h2>` + `<img>` (webp); **chỉ duyệt** (giống frame-rust): nút "Open on Wallsflow" mở trang gốc trên trình duyệt |

Mọi item có: `id`, `source`, `title`, `description`, `preview_url`, `download_url`, `source_url`, `author`, `license`, `wallpaper_type`, `resolution`, `tags`, `file_size_bytes`, `installed`.

### Hạ tầng tải xuống (giống `download_external_wallpaper_into`)

- `fb_http_download_to_file_https()` mới trong `winhttp_win.c`: stream thẳng ra file, **theo dõi redirect** (tuyệt đối, scheme‑relative, root‑relative, path‑relative), trả `Content-Type`, callback tiến độ byte; từ chối >150 MB; xóa file dở khi lỗi.
- Sửa TLS: bật tường minh **TLS 1.2 + TLS 1.3** cho WinHTTP (`WINHTTP_OPTION_SECURE_PROTOCOLS`). Mặc định của WinHTTP trên máy không gồm TLS 1.3 nên các host chỉ hỗ trợ TLS 1.3 (Cloudflare, vd. `cloud.wallsflow.com`) trước đây fail `12175` — giờ tải được thumbnail Wallsflow.
- Cấu trúc lưu: `%LOCALAPPDATA%\frame-blood\downloads\<id>\`
  - `wallpaper.<ext>` (media, có kiểm tra magic bytes: ảnh/video; MotionBGs bắt buộc là video)
  - `preview.<ext>` (thumbnail, tùy chọn)
  - `project.json` (title/type/file/preview/description kèm Credit/License/Source, contentrating, tags, workshopid, source, source_url, resolution)
- Sau khi tải xong: thêm vào Library (title + thumbnail thật), lưu `library.json`, đánh dấu `Installed` trên mọi card trùng id, rồi **áp dụng ngay** qua `launch_worker` (tuân theo chế độ hiển thị hiện tại, kể cả Both Screens).
- Khởi động lại: `scan_folder_recursive` đọc `project.json` trong thư mục tải về, đăng ký đúng file media + title + preview (thay vì coi là Scene như trước).
- Item đã tải: nút đổi thành **Apply Installed Wallpaper** (không tải lại).

### Giao diện Discover mới

- Hàng tab 5 nguồn: `Wallhaven | NASA Live | Wikimedia | MotionBGs | Wallsflow`.
- Ô tìm kiếm + Search (Enter cũng chạy) cho từng nguồn (Wallsflow ẩn ô tìm kiếm vì chỉ duyệt).
- Bộ lọc Wallhaven: nút xoay vòng **Sort** (Top List / Most Views / Most Favorited / Latest / Random), **Min** (Any / 1080p+ / 1440p+ / 4K+), toggle **Hide Anime**.
- Dòng thông tin nguồn + **phân trang** `< Prev | Page X / Y | Next >` + tổng số kết quả; lỗi mạng hiện đỏ + nút **Retry**.
- Lưới card 2–5 cột (tự theo bề rộng), cuộn bằng con lăn, mỗi card: thumbnail thật (async, cache `%LOCALAPPDATA%\frame-blood\cache\thumbs\`, giải mã WIC kể cả WebP), badge `Video/Image`, badge `Installed`, tiêu đề, tác giả + resolution, nút `Download` / `Apply` / `Open Page` + dung lượng.
- Click card → **Inspector bên phải** (giống frame-rust): ảnh preview lớn, tiêu đề, chip loại/resolution/dung lượng, tác giả · license, mô tả (word-wrap), nút chính (`Download & Apply` / `Apply Installed Wallpaper` / `Open on Wallsflow`), `Open Source Page`, ID, chip tags; khi đang tải hiển thị **progress bar** + % + MB + giai đoạn (Connecting → Downloading → Finalizing & launching).

### Kiểm thử đã chạy

| Hạng mục | Kết quả |
|---|---|
| Parse trực tiếp 5 nguồn qua `--probe-discover <0..4>` (chạy trong `frame-blood-ui.exe`) | ✅ Wallhaven 24 item/trang (104 trang), NASA 24/6 trang, Wikimedia 13 item, MotionBGs 60 item/2 trang, Wallsflow 12 item/149 trang |
| Tải thật qua engine tải mới | ✅ Wallhaven JPG 1,7 MB, NASA MP4 16 MB (resolve manifest), Wikimedia WebM 35 MB, MotionBGs MP4 37 MB (redirect tương đối); Wallsflow → `browse_only` |
| Worker phát các file đã tải | ✅ MP4 (MotionBGs/NASA) + WebM (Wikimedia) chạy qua D3D11VA (`d3d11_active=true`), ảnh JPG qua D2D |
| UI thực tế (chụp màn hình) | ✅ từng nguồn: card + thumbnail, inspector, phân trang; Wallhaven/NASA/MotionBGs/Wikimedia/Wallsflow |
| Luồng **Download & Apply** trong UI | ✅ tải NASA Artemis → progress → thêm Library (title + thumb) → worker phát ngay → card đổi `Installed`/`Apply`, sidebar báo "Playing" |
| Library sau khi tải lại | ✅ item hiện đúng tiêu đề + thumbnail + dung lượng, bấm Apply phát lại |
| Khởi động lại (scan `downloads`) | ✅ đọc `project.json` → nhận đúng Video/Image + preview |
| TLS 1.3-only host (`cloud.wallsflow.com`) | ✅ thumbnail Wallsflow decode được sau khi bật TLS1.2+1.3 |

### Cờ chẩn đoán mới (frame-blood-ui.exe)

```powershell
# Probe 1 nguồn (ghi text report, exit 0 nếu không lỗi)
frame-blood-ui.exe --probe-discover 0 --probe-out out.txt [--search Q --sort toplist --res 3840x2160 --hide-anime --page N]
# Test chế độ hiển thị (trial-launch, không ghi đè settings)
frame-blood-ui.exe --apply-test <file> --display-mode 0|1|2 --apply-test-sec N --apply-test-out out.json
# Test UI có ảnh chụp: mở sẵn tab/nguồn, giữ N giây rồi tự thoát
frame-blood-ui.exe --gui-smoke --gui-hold 8 --start-screen 1 --start-provider 1 --discover-select 0 --window-pos 1920,0
```

---

## 3. File thay đổi chính

| File | Nội dung |
|---|---|
| `windows/fb_discover.{hpp,cpp}` | 5 provider (fetch/parse HTML+JSON), resolve NASA/MotionBGs, download + project.json + preview, sniff media |
| `windows/fb_json.hpp` | JSON DOM parser tối giản (không phụ thuộc) |
| `pkg/ui/c/winhttp_win.{h,c}` | `fb_http_download_to_file_https` (stream + progress + redirect tương đối + Content-Type), redirect resolver dùng chung, bật TLS 1.2/1.3 |
| `windows/fb_ui_interactive.cpp` | Displays "Both Screens" + multi-worker, Discover UI mới (5 tab, filter, pager, grid thumbnail, inspector, download/progress, installed), scan `project.json` trong downloads, sửa DPI render target, cờ test |
| `windows/build-windows.ps1` | Link `fb_discover.obj` vào `frame-blood-ui.exe` |
