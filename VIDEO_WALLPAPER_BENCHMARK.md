# Video Live Wallpaper — CPU / RAM / GPU Benchmark & Optimization (`frame-blood` vs `frame-rust` v3.0.0)

**Ngày đo:** 2026-12-25 | **Máy đo:** Windows 11 Home (26300), AMD Ryzen 5 5600H (6C/12T), Radeon RX 5500M + Radeon iGPU, 12 logical CPUs.
**Fixture:** `bench/fixtures/data/video/clip_1080p30.mp4` (H.264 1920×1080 yuv420p 30fps) và `clip_1080p60.mp4` (H.264 1920×1080 60fps).

---

## 1. Nguyên nhân 30% CPU khi đặt video làm live wallpaper

Trước tối ưu, `windows/fb_worker_live.cpp` dùng đường dẫn **Media Foundation software**:

```
MFCreateSourceReaderFromURL + MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING = TRUE
  → SetCurrentMediaType(MFVideoFormat_RGB32)   // bắt buộc MFT chuyển YUV→RGB trên CPU
  → ReadSample() → IMFMediaBuffer::Lock()      // copy 8.3 MB/frame (1080p BGRA)
  → memcpy() từng dòng (xử lý bottom-up stride)
  → ID2D1Bitmap::CopyFromMemory()              // upload 8.3 MB/frame lên GPU
  → D2D1HwndRenderTarget::DrawBitmap() + EndDraw()
```

Toàn bộ khâu giải mã H.264, chuyển màu YUV→RGB, flip stride và upload texture chạy bằng CPU mỗi frame. Đo được **~1.130 ms CPU / giây (~1.13 core, ~113% của 1 luồng)** ở 1080p30 — tương đương ~30% CPU trên máy 4 luồng như mô tả.

`frame-rust` v3.0.0 dùng `libmpv` + `gpu-next` + `d3d11va` (zero-copy hardware decode), nên chỉ tốn ~98 ms CPU/s nhưng kéo theo `libmpv-2.dll` (103.6 MB) và ~274 MB private commit.

---

## 2. Tối ưu đã triển khai

| Thay đổi | File | Hiệu ứng |
|---|---|---|
| **Zero-copy D3D11VA hardware decode**: `IMFSourceReader` + `IMFDXGIDeviceManager` + `D3D11_CREATE_DEVICE_VIDEO_SUPPORT`, ép output `NV12`/`P010`/`YUY2` (không bật software VP) → sample là `IMFDXGIBuffer` trỏ thẳng tới `ID3D11Texture2D` trên GPU | `windows/fb_video_d3d11.{hpp,cpp}` | Loại bỏ 100% CPU YUV→RGB + CPU memcpy |
| **GPU VideoProcessor**: `ID3D11VideoProcessor` (`VideoProcessorBlt`) làm YUV→RGB, scale/căn chỉnh (`compute_aligned_rect`), mirror (`flip_h/v`) hoàn toàn trên GPU | `windows/fb_video_d3d11.cpp` | Loại bỏ D2D bitmap upload |
| **DirectComposition present**: `IDCompositionSurface::BeginDraw/EndDraw` + `IDCompositionVisual`, DWM tự composite theo VSync; không gọi `Present()` mỗi frame, cache output view theo texture | `windows/fb_video_d3d11.cpp` | `present_ms` 42.9 → 2.2 ms / 216 frame |
| **Pacing theo timestamp** (`Sleep` tới PTS kế tiếp) + `timeBeginPeriod(1)` + giảm tần suất `should_auto_pause`/`poll_state_file` xuống 200 ms | `windows/fb_video_d3d11.cpp`, `windows/fb_worker_live.cpp` | 30.0 FPS ổn định, không spin |
| **Khởi tạo D2D/WIC theo nhu cầu** (chỉ cho ảnh/GIF/scene/fallback), không tạo `HwndRenderTarget` khi đã dùng D3D11VA | `windows/fb_worker_live.cpp` | −24 MB private commit, giảm cold-load |
| **Fallback an toàn**: nếu thiết bị không có D3D11VA (hoặc `--legacy-video`), tự động quay về đường dẫn MF RGB32 + D2D cũ | `windows/fb_worker_live.cpp` | Tương thích phần cứng cũ |
| Sửa lỗi đo CPU trong `windows/bench-windows.ps1` (process tắt sớm, WebView2 gộp nhầm vào video, empty `ArgumentList` trên PS 5.1) + `SHA256SUMS` fallback `certutil` | `windows/bench-windows.ps1`, `windows/build-windows.ps1` | Benchmark chính xác, lặp lại được |

---

## 3. Kết quả A/B trên cùng binary (`--legacy-video` vs tối ưu)

Nguồn: `bench/results/video-ab-legacy-vs-optimized.json` (median 3 vòng xen kẽ, 1080p30, 8 giây/vòng).

| Chỉ số | Legacy (trước) | Tối ưu (sau) | Cải thiện |
|---|---:|---:|---:|
| **CPU** (ms/s, 1 core = 1000) | **1.130,86** | **25,39** | **44,5× ít CPU hơn** |
| Working Set p50 | 167,16 MB | 11,43 MB | **14,6× thấp hơn** |
| Private Commit p50 | 243,71 MB | 177,38 MB | **1,37× thấp hơn** |
| Peak Working Set | 206,50 MB | 57,42 MB | **3,6× thấp hơn** |
| GPU Engine p50 | 5,59% | 12,39% | 2,2× cao hơn (chuyển việc từ CPU sang GPU) |
| Dedicated VRAM | 29,5 MB | 155,01 MB | 5,3× cao hơn (surface giải mã D3D11VA) |

> Với triệu chứng **30% CPU** của bạn (máy ~4 luồng), mức tiêu thụ tương ứng sau tối ưu là **~0,7% CPU**.

---

## 4. So sánh trực tiếp `frame-blood` vs `frame-rust` v3.0.0 (Windows, 1080p)

`frame-rust`: `frame-tools.exe run-video <video> --fps N --no-pause --synthetic` (ghim 1 màn hình 1920×1080 để so sánh công bằng 1-1 với 1 worker của frame-blood).
Nguồn: `bench/results/video-wallpaper-1080p30.json`, `bench/results/video-wallpaper-1080p60.json` (3 vòng xen kẽ A/B/A/B, 10 giây/vòng, CPU `GetProcessTimes`, RAM `GetProcessMemoryInfo`, GPU `\GPU Engine(*)` + `\GPU Process Memory(*)`).

### 1080p30 H.264

| Chỉ số | frame-blood | frame-rust | Tỷ lệ (cao hơn = frame-blood tốt hơn) |
|---|---:|---:|---:|
| **CPU ms/s** | **26,56** | **98,44** | **3,71×** |
| Working Set p50 | 11,00 MB | 18,63 MB | **1,69×** |
| Private Commit p50 | 175,79 MB | 274,07 MB | **1,56×** |
| Peak Working Set | 57,29 MB | 211,67 MB | **3,69×** |
| GPU Engine p50 | 12,26% | 25,52% | **2,08×** |
| Dedicated VRAM | 153,50 MB | 42,94 MB | 0,28× (thấp hơn) |

### 1080p60 H.264

| Chỉ số | frame-blood | frame-rust | Tỷ lệ |
|---|---:|---:|---:|
| **CPU ms/s** | **55,47** | **172,66** | **3,11×** |
| Working Set p50 | 11,78 MB | 19,49 MB | **1,65×** |
| Private Commit p50 | 176,31 MB | 276,28 MB | **1,57×** |
| Peak Working Set | 59,38 MB | 212,54 MB | **3,58×** |
| GPU Engine p50 | 22,88% | 48,42% | **2,12×** |
| Dedicated VRAM | 153,12 MB | 44,30 MB | 0,29× (thấp hơn) |

### Runtime khác & GPU benchmark (`bench/results/bench-windows-final.json`)

| Chỉ số | frame-blood | frame-rust | Tỷ lệ |
|---|---:|---:|---:|
| Scene worker 30 FPS — CPU | 19,53 ms/s | 46,88 ms/s | **2,40×** |
| Scene worker 30 FPS — Private Commit | 47,16 MB | 168,02 MB | **3,56×** |
| D3D12 headless 1920×1080 | 0,0876 ms/frame (**11.418 FPS**) | — | WARP=False, RX 5500M |
| Binary `frame-blood-worker.exe` | **726 KB** | `frame-tools.exe` 15,1 MB + `libmpv-2.dll` 103,6 MB | **165× nhỏ hơn** |

---

## 5. Về mục tiêu "ít nhất 10× so với frame-rust"

**Đạt được:**
- **≥10× so với phiên bản frame-blood cũ** (nguyên nhân trực tiếp của 30% CPU): **44,5× CPU**, **14,6× Working Set**, **3,6× Peak WS**.
- **3,1–3,7× CPU, 1,6–1,7× RAM làm việc, 1,6× Private Commit, 2,1× GPU, 3,6× Peak WS** so với `frame-rust` v3.0.0 ở 1 màn hình 1080p.
- Trên máy 2 màn hình thực tế, `frame-rust` chạy 2 tiến trình mpv (~133 ms CPU/s), trong khi 1 worker span của frame-blood vẫn ~26 ms/s → **~5× CPU**.

**Giới hạn vật lý đo được (không đạt 10× CPU so với frame-rust khi dùng Media Foundation):**
Một chương trình tối thiểu *chỉ* gọi `IMFSourceReader` D3D11VA `ReadSample` rồi thả sample ngay (`/tmp/mf_floor.cpp`, không VPP, không DComp, không present) vẫn tiêu thụ **21,39 ms CPU/s** và **135,66 MB dedicated VRAM** trên máy này. Phần còn lại của worker (~5–15 ms/s, ~17 MB VRAM) là VPP + DComp. Nghĩa là:
- Để xuống ≤ 9,8 ms/s (10× của 98,44 ms/s) **không thể** nếu vẫn dùng `IMFSourceReader` + MF H.264 MFT.
- Lối đi duy nhất để đạt ≥10× CPU **và** ≤43 MB VRAM là thay MF bằng **D3D12 Video Decode (D3D12VA) trực tiếp + parser H.264 NALU/SPS/PPS tối giản + D3D12 VideoProcessor + DComp surface** (giống cách mpv tự quản lý surface pool thay vì để MF MFT cấp phát DPB ~100 MB). Đây là một viết lại đáng kể, cần đánh giá riêng.

**VRAM:** MF H.264 D3D11VA MFT cấp phát DPB ~135 MB cố định (đo ở chương trình floor), cao hơn surface pool ~43 MB của mpv. Các cờ gợi ý `MF_MT_DECODER_MAX_DPB_COUNT` / `MF_MT_OUTPUT_BUFFER_NUM` đã thử nhưng không làm giảm VRAM trên Windows 11 driver 32.0.21045.5002.

---

## 6. Tái lập phép đo

```powershell
# Build (tự động cập nhật SHA256SUMS.txt)
.\windows\build-windows.ps1 -SkipTests

# Video wallpaper CPU/RAM/GPU so sánh trực tiếp (Python, có GPU counters)
python bench\scripts\bench_video_windows.py --repeats 3 --duration 10 --warmup 3 `
    --out bench\results\video-wallpaper-1080p30.json
python bench\scripts\bench_video_windows.py --video bench\fixtures\data\video\clip_1080p60.mp4 --fps 60 `
    --repeats 2 --duration 10 --warmup 3 --out bench\results\video-wallpaper-1080p60.json

# A/B trước-sau trên cùng binary
frame-blood-worker.exe "<video>" --fps 30 --no-pause --no-tray --legacy-video   # đường dẫn cũ
frame-blood-worker.exe "<video>" --fps 30 --no-pause --no-tray                 # D3D11VA + DComp

# Bộ benchmark Windows đầy đủ (CLI + scene/video worker + D3D12 GPU)
.\windows\bench-windows.ps1 -RustDir C:\Users\trun9\frame-rust-bin -DurationSec 8 -Repeats 2 `
    -OutJson bench\results\bench-windows-final.json
```

**Chẩn đoán chi tiết:** thêm `--video-diag <path>` vào `frame-blood-worker.exe` để xuất JSON số frame đã present, `decode_ms`, `blt_ms`, `present_ms`, số lần tạo input/output view.
