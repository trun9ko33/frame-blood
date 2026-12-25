# Video Live Wallpaper — Sửa lỗi "video đen" & Benchmark CPU / RAM / GPU

**Ngày đo:** 2026-12-26 | **Máy đo:** Windows 11 Home (26300), AMD Ryzen 5 5600H (6C/12T), Radeon RX 5500M + Radeon iGPU, 12 logical CPUs.
**Fixture:** `wallpaper.mp4` (H.264 Main 4.1, 1920×1080, 30 fps, 47,5 s, 19,4 MB, H.264 có B-frame = 0), `bench/fixtures/data/video/clip_1080p30.mp4`, `clip_1080p60.mp4` (H.264 1920×1080, 30/60 fps).

---

## 1. Kết luận nhanh

- **Video đen sau bản v0.3.0 là do lỗi hiển thị của đường dẫn D3D11VA mới**, không phải do video hay bộ giải mã. Chương trình vẫn giải mã + blit ~30 fps nhưng cửa sổ video là **WS_EX_LAYERED** (chế độ layered GDI của đường dẫn D2D cũ), trong khi DirectComposition và swapchain flip-model **không thể hiển thị trên layered child window**, nên người dùng chỉ thấy một ô đen (hoặc nền tĩnh phía sau tuỳ z-order).
- Đã sửa: cửa sổ video giờ được attach ở chế độ **`WS_EX_NOREDIRECTIONBITMAP`** (`direct_comp = true`), bỏ DComposition (không hỗ trợ cho `WS_CHILD`), dùng **swapchain `DXGI_SWAP_EFFECT_FLIP_DISCARD`** trên chính cửa sổ đó.
- Sửa kèm 6 nhóm lỗi/thiếu sót khác được phát hiện khi kiểm thử thực tế: chuyển đổi màu (full-range/BT.709), tỷ lệ khung (Fill bị VPP từ chối khi lệch aspect), xoay (rotation metadata), pixel aspect ratio, bộ lọc màu GPU (brightness/contrast/saturation/hue/gamma), đồng hồ phát lại (pause/speed/EOF loop), resize.
- Đã test trực tiếp trên đúng file `wallpaper.mp4` ở cả 2 màn hình (1920×1080, 1536×864) và chế độ span: video hiển thị đúng màu, đúng hướng, chạy đủ 30 fps, lặp lại khi hết phim.

---

## 2. Nguyên nhân "video đen thui" (root cause)

Luồng attach cửa sổ worker trước đây (`windows/fb_worker_live.cpp`):

```
CreateWindowExW(... WS_POPUP ...)
fb_desktop_attach_window(hwnd, &target, ..., direct_comp = false, visible = true)
    → SetParent(hwnd, Progman)
    → thêm WS_EX_LAYERED  (chế độ GDI redirection của đường dẫn Direct2D cũ)
```

v0.3.0 thêm đường dẫn video mới (`windows/fb_video_d3d11.cpp`) nhưng vẫn chạy sau bước attach trên:

1. `D3d11CreateDevice` + `MFCreateDXGIDeviceManager` + `IMFSourceReader` (D3D11VA) → `IMFDXGIBuffer` — **giải mã OK**.
2. `ID3D11VideoProcessor::VideoProcessorBlt` — **blit OK**.
3. `IDCompositionDevice::CreateTargetForHwnd` — **chỉ hỗ trợ top-level window**; cửa sổ worker là `WS_CHILD` của `Progman` nên DComp không composite gì cả.
4. Swapchain `FLIP_DISCARD` trên cửa sổ `WS_EX_LAYERED` — DWM chỉ lấy nội dung từ redirection surface GDI; nội dung DXGI/D3D **không bao giờ hiện ra**.

→ Kết quả: worker báo `frames=412`, `d3d11_active=true`, CPU/GPU đều chạy, nhưng pixel trên màn hình là **đen tuyền**.
Trên `wallpaper.mp4` (1920×1080, tỷ lệ 16:9) khớp màn hình 1920×1080 nên lỗi biểu hiện đúng là "đen thui"; khi thử với video 4:3 còn lộ thêm lỗi VPP `E_INVALIDARG` (xem §3.3).

---

## 3. Các sửa đổi đã thực hiện

### 3.1 Hiển thị (nguyên nhân chính)

| Thay đổi | File |
|---|---|
| Video worker attach cửa sổ bằng chế độ direct-composition: **`WS_EX_NOREDIRECTIONBITMAP`**, bỏ `WS_EX_LAYERED`. Fallback về layered khi D3D11VA không khả dụng. | `windows/fb_worker_live.cpp` |
| `fb_desktop_attach_window(..., direct_comp = true)` đặt `WS_EX_NOREDIRECTIONBITMAP` cho **mọi** embed mode (kể cả Windows 10 WorkerW sibling), thay vì chỉ mode 24H2. | `pkg/desktop/c/desktop_win.c` |
| Bỏ hẳn `IDCompositionTarget` (không dùng được cho `WS_CHILD`); present bằng swapchain flip-discard `Present(1, 0)`. | `windows/fb_video_d3d11.{hpp,cpp}` |

### 3.2 Màu sắc (chuyển đổi YUV → RGB)

- Mặc định VPP coi nguồn là **full-range** → ảnh bị bạc màu (đen bị kéo lên xám).
- Đã đặt tường minh `ID3D11VideoContext1::VideoProcessorSetStreamColorSpace1` + `SetOutputColorSpace1`:
  - Nguồn: **BT.709 studio (16–235)** cho HD, **BT.601 studio** cho SD, theo `MF_MT_YUV_MATRIX / MF_MT_VIDEO_NOMINAL_RANGE / MF_MT_TRANSFER_FUNCTION / MF_MT_VIDEO_PRIMARIES` nếu decoder cung cấp; hỗ trợ full-range, BT.2020, PQ (HDR10), HLG.
  - Đích: `RGB_FULL_G22_NONE_P709` (desktop SDR).
  - Fallback `VideoProcessorSetStreamColorSpace` / `SetOutputColorSpace` cho Windows 8.x.
- Đo kiểm chứng (test pattern tĩnh, so với ffmpeg decode BT.709 limited): lệch ≤ 3 mức 8-bit ở tất cả thanh màu.

### 3.3 Hình học / tỷ lệ / xoay

- **Fill** trước đây đặt dest-rect tràn viền output → `VideoProcessorBlt` trả `0x80070057` (dest rect phải nằm trong output) → video 4:3/portrait bị đứng hình/đen. Đã sửa: **crop nguồn bằng `VideoProcessorSetStreamSourceRect`** (căn giữa, làm tròn chẵn cho 4:2:0) rồi scale kín output.
- **Fit / Center / Stretch** tính dest-rect trong biên output; nền thư viện dùng `VideoProcessorSetOutputBackgroundColor` = `0x0b0e17` giống đường dẫn Direct2D cũ.
- **Rotation**: đọc `MF_MT_VIDEO_ROTATION` (điện thoại quay dọc), gọi `VideoProcessorSetStreamRotation`, hoán đổi tỷ lệ hiển thị. Đã kiểm chứng với video có display matrix 90°.
- **Pixel aspect ratio**: đọc `MF_MT_PIXEL_ASPECT_RATIO`, áp vào tỷ lệ hiển thị.
- **Flip H/V**: `VideoProcessorSetStreamMirror` (luôn set cả khi tắt để tắt mirror còn dính từ frame trước).
- **Resize** (`WM_SIZE`): tạo lại swapchain + VideoProcessor + view cache; đã test thu nhỏ 1536×864 → 768×432.

### 3.4 Bộ lọc màu GPU (brightness / contrast / saturation / hue / gamma)

- Đường dẫn D2D cũ áp dummy CPU `fb::apply_color_adjust_bgra`; đường dẫn mới trước đây **bỏ qua** các slider của Manager.
- Đã thêm pass GPU: `VPP → texture trung gian → pixel shader` (tam giác full-screen dùng `SV_VertexID`, bytecode DXBC biên dịch sẵn bằng `fxc`, nhúng trong `windows/fb_color_vs.h`, `fb_color_ps.h` — **không cần d3dcompiler lúc chạy**). Nguồn HLSL: `windows/fb_color.hlsl`.
- Shader chỉ vẽ đúng vùng video (`dest rect`), vùng letterbox không bị chỉnh màu; **khi thông số là identity thì bỏ hẳn pass** (VPP blit thẳng ra backbuffer).
- Kiểm chứng: cùng state file, ảnh GPU-adjust so với legacy CPU-adjust lệch trung bình ~2,2 mức/8-bit (khác do scaler VPP vs D2D ở biên thanh màu) — công thức khớp.

### 3.5 Đồng hồ phát lại, pause, loop, độ bền

- Pacing theo **timestamp gốc của frame** (không trôi theo thời gian xử lý): đủ 30,0 fps trên 34 s (1021 frame), 60 fps với clip 60p, 2× speed → 60 fps, 0,5× → 15 fps.
- **Pause/resume** (state file hoặc auto-pause fullscreen): dừng CPU (~0 ms/s), `shift_clock` bù thời gian pause khi resume để không bị "tua nhanh bù".
- **Hết phim** → `SetCurrentPosition(0)` và lặp liền mạch; lỗi decode → retry 50–250 ms, tự seek về 0 sau 20 lần lỗi, không spin CPU.
- Vòng chờ dùng `MsgWaitForMultipleObjectsEx` → phản hồi WM_SIZE/WM_CLOSE/Stop ngay cả khi đang chờ tới PTS.
- Fallback: nếu D3D11VA không mở được (file không có video, codec không hỗ trợ…) → trả cửa sổ về `WS_EX_LAYERED`, chạy lại đường dẫn MF RGB32 + Direct2D cũ; không mở được nữa → nền ambient (blob) như trước.

---

## 4. Kết quả kiểm thử chức năng (trên máy thật)

| Hạng mục | Kết quả |
|---|---|
| `wallpaper.mp4` trên màn hình chính 1920×1080 (sau khi minimize che) | ✅ hiển thị đúng nhân vật tím, đổi frame liên tục, sau icon desktop |
| `wallpaper.mp4` trên màn hình phụ 1536×864 | ✅ đúng màu (khớp ffmpeg BT.709 limited), 30,0 fps |
| Chế độ span (`--span`, 3456×1152) | ✅ trải cả 2 màn hình |
| Fill / Fit / Center / Stretch (video 4:3 800×600 trên 1536×864) | ✅ Fill crop kín, Fit pillarbox 192×…, Center 800×600 giữa màn hình, nền `0x0b0e17` |
| Video xoay 90° (display matrix) | ✅ hiển thị dọc đúng hướng (so khớp với ffmpeg auto-rotate) |
| Flip H | ✅ ảnh lật đúng (PSNR 36,8 dB so với hflip của ảnh gốc) |
| Brightness 1.4 / Contrast 1.2 / Sat 0.4 / Hue 40° / Gamma 1.3 | ✅ áp dụng, `adjust_frames == frames`, khớp bản legacy |
| Pause → Resume qua state file | ✅ hình đứng yên khi pause, CPU 0 ms/s; resume phát tiếp không nhảy |
| Speed 2× / 0,5× | ✅ 60 fps / 15 fps (đo frame count) |
| Lặp lại cuối phim (clip 3 s chạy 8 s) | ✅ 364 frame / 12 s, không gián đoạn |
| Resize cửa sổ (WM_SIZE) | ✅ swapchain + VPP tạo lại, hình vẫn đúng |
| `--legacy-video` (đường dẫn cũ) | ✅ vẫn hoạt động (fallback layered) |
| File chỉ có audio (không decode video được) | ✅ rơi về ambient wallpaper, không đen |
| `--ready-event` (bàn giao không chớp của Manager) | ✅ báo sau 276 ms, sau khi frame 1 đã Present |
| Chạy dài 34 s `wallpaper.mp4` | ✅ 1021 frame (30,03 fps), RAM/handle/thread phẳng (Priv ~173–175 MB, Handle 1336, Thread 28) |

---

## 5. Benchmark sau khi sửa

Điều kiện: máy đang chạy thêm Manager UI + worker ảnh của người dùng nên CPU nền cao hơn lần đo trước; các số dưới đây là **số đo lại sau khi hình đã hiển thị thật** (bản v0.3.0 trước đây hiển thị đen, số cũ không còn hiệu lực).
`frame-rust`: `frame-tools.exe run-video … --no-pause --synthetic` (1 màn 1920×1080).

### A/B trên cùng binary: `--legacy-video` (cũ) vs D3D11VA + swapchain (mới) — 1080p30, 3 vòng

Nguồn: `bench/results/video-ab-legacy-vs-optimized.json`.

| Chỉ số | Legacy (D2D, CPU convert) | Mới (D3D11VA + VPP) | Cải thiện |
|---|---:|---:|---:|
| CPU ms/s | 910,16 | **33,20** | **27,4×** |
| Working Set p50 | 166,76 MB | **10,88 MB** | **15,3×** |
| Private Commit p50 | 239,84 MB | **177,25 MB** | 1,35× |
| Peak Working Set | 207,43 MB | **56,86 MB** | 3,65× |
| GPU Engine p50 | 10,28% | 18,69% | dùng GPU nhiều hơn (đúng thiết kế) |
| Dedicated VRAM | 29,5 MB | 155,0 MB | cao hơn (DPB của MF) |

### So với `frame-rust` v3.0.0

Nguồn: `bench/results/video-wallpaper-1080p30.json`, `bench/results/video-wallpaper-1080p60.json` (xen kẽ A/B/A/B, 10 s/vòng).

| Chỉ số | 1080p30 frame-blood | 1080p30 frame-rust | Tỷ lệ | 1080p60 frame-blood | 1080p60 frame-rust | Tỷ lệ |
|---|---:|---:|---:|---:|---:|---:|
| CPU ms/s | **39,06** | 71,88 | **1,84×** | **72,66** | 127,34 | **1,75×** |
| Working Set p50 | **10,99 MB** | 18,48 MB | **1,68×** | **11,51 MB** | 19,59 MB | **1,70×** |
| Private Commit p50 | **177,59 MB** | 274,05 MB | **1,54×** | **178,35 MB** | 276,17 MB | **1,55×** |
| Peak Working Set | **52,16 MB** | 211,72 MB | **4,06×** | **59,06 MB** | 212,49 MB | **3,60×** |
| GPU Engine p50 | **18,68%** | 25,30% | **1,35×** | **36,49%** | 44,67% | **1,22×** |
| Dedicated VRAM | 155,0 MB | 42,95 MB | 0,28× | 155,0 MB | 44,34 MB | 0,29× |

Ghi chú trung thực: tỷ lệ CPU so với `frame-rust` giảm từ 3,7× (đo trên bản lỗi màn hình đen, máy rảnh) xuống ~1,8× khi đã Present thật và máy đang có tải; phần CPU còn lại chủ yếu là thread giải mã của MFT H.264 (~9,8 ms/s) + `VideoProcessorBlt` + `Present`. **Mục tiêu 10× CPU so với frame-rust không đạt với Media Foundation** (đã giải thích trong báo cáo trước: floor của `IMFSourceReader` D3D11VA ~21 ms/s + 135 MB VRAM); hướng đạt 10× là tự viết đường D3D12 Video Decode + parser H.264 như đã nêu.

---

## 6. Cờ chẩn đoán & cách tái lập

```powershell
# Build lại toàn bộ (tự cập nhật dist\windows-x64\SHA256SUMS.txt)
.\windows\build-windows.ps1 -SkipTests

# Chạy thử trực tiếp với wallpaper.mp4
dist\windows-x64\frame-blood-worker.exe wallpaper.mp4 --fps 30 --seconds 10 --no-pause --no-tray
# → thêm --video-diag <json> để xem stream_cs/output_cs/rotation/frames/adjust_frames/...
# → thêm --legacy-video để ép đường dẫn MF RGB32 + Direct2D cũ (đối chứng)
# → --align 0..3 (0 Fill, 1 Fit, 2 Stretch, 3 Center), --flip-h/--flip-v, --speed 2.0

# Benchmark video CPU/RAM/GPU so với frame-rust
python bench\scripts\bench_video_windows.py --repeats 3 --duration 10 --warmup 3 `
    --out bench\results\video-wallpaper-1080p30.json
python bench\scripts\bench_video_windows.py --video bench\fixtures\data\video\clip_1080p60.mp4 --fps 60 `
    --repeats 2 --duration 10 --warmup 3 --out bench\results\video-wallpaper-1080p60.json
```

`--video-diag` xuất JSON: `d3d11_active`, `d3d11_error`, `frames`, `swapchain_frames`, `adjust_frames`, `rotation_deg`, `stream_cs`, `output_cs`, `decode_ms`, `blt_ms`, `present_ms`, `out_view_creates`, `in_view_creates`.

Biên dịch lại shader màu (chỉ khi sửa `windows/fb_color.hlsl`):
```powershell
fxc /nologo /T vs_5_0 /E VSMain /O3 /WX /Vn kFbColorVS /Fh fb_color_vs.h fb_color.hlsl
fxc /nologo /T ps_5_0 /E PSMain /O3 /WX /Vn kFbColorPS /Fh fb_color_ps.h fb_color.hlsl
```

### File thay đổi chính

| File | Nội dung |
|---|---|
| `windows/fb_video_d3d11.{hpp,cpp}` | Viết lại đường dẫn video: swapchain flip-discard, màu sắc, crop/letterbox, xoay, PAR, shader chỉnh màu, đồng hồ PTS, pause/speed/loop/resize |
| `windows/fb_color.hlsl`, `windows/fb_color_{vs,ps}.h` | Shader chỉnh màu GPU + bytecode DXBC nhúng |
| `windows/fb_worker_live.cpp` | Attach direct-comp cho video, fallback layered, vòng lặp chờ theo PTS (MsgWait), shift clock khi pause, diag |
| `pkg/desktop/c/desktop_win.c` | `WS_EX_NOREDIRECTIONBITMAP` cho mọi embed mode khi `direct_comp=true` |
| `windows/build-windows.ps1` | Bỏ `dcomp.lib` (không còn DirectComposition) |
| `bench/scripts/bench_video_windows.py`, `bench/results/video-*.json` | Harness + số đo sau khi sửa |

---

## 7. Giới hạn còn lại

- **VRAM**: MF H.264 D3D11VA MFT cấp phát DPB ~155 MB cố định cho 1080p; `frame-rust` (mpv) chỉ ~43 MB. Các cờ `MF_MT_DECODER_MAX_DPB_COUNT` / `MF_MT_OUTPUT_BUFFER_NUM` không có tác dụng với MFT này.
- **HDR10/HLG**: đã map đúng không gian màu nguồn nhưng chưa có file HDR để kiểm chứng tone-map về SDR.
- **Codec ngoài H.264/HEVC do MF cung cấp** (VP9/AV1 trong MP4) phụ thuộc gói codec của Windows; nếu MF không hỗ trợ, worker tự rơi về đường dẫn cũ rồi ambient.
