// frame-blood v0.2.0 live Windows desktop wallpaper worker.
// Embeds behind Windows 10/11 (incl. 24H2) desktop icons via fb_desktop_probe_embed /
// fb_desktop_attach_window and renders Image/GIF (WIC), Video (Media Foundation),
// Scene/Live2D (sibling frame-blood-tools render + ambient GPU particles), or ambient backdrop
// via hardware-accelerated Direct2D (-std=c++20 -fno-exceptions -fno-rtti, zero external DLLs).

#include "fb_ui_shared.hpp"
#include "fb_video_d3d11.hpp"
#include "desktop_win.h"
#include "d3d12_renderer.h"


#include <d2d1.h>
#include <wincodec.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <shellapi.h>
#include <math.h>
#include <timeapi.h>
#include <stdio.h>

namespace {

template <typename T>
inline void safe_release(T *&p) {
    if (p) { p->Release(); p = nullptr; }
}

struct AmbientParticle {
    float x, y, vx, vy, r, alpha, phase;
};

struct GifFrame {
    uint8_t *bgra = nullptr;
    uint32_t w = 0, h = 0;
    uint32_t delay_ms = 80;
};

struct WorkerCtx {
    HWND                    hwnd = nullptr;
    HINSTANCE               hinst = nullptr;
    wchar_t                 target_path[MAX_PATH * 2] = {};
    wchar_t                 state_file[MAX_PATH * 2] = {};
    wchar_t                 ready_event_name[256] = {};
    wchar_t                 temp_render_png[MAX_PATH * 2] = {};
    wchar_t                 bench_gpu_out[MAX_PATH * 2] = {};
    wchar_t                 video_diag_out[MAX_PATH * 2] = {};
    RECT                    mon_rect = { 0, 0, 1920, 1080 };
    bool                    explicit_rect = false;
    bool                    no_pause = false;
    bool                    legacy_video = false;
    bool                    span_mode = false;
    bool                    bench_gpu = false;
    int                     bench_gpu_frames = 120;
    double                  max_seconds = 0.0;
    bool                    stop_requested = false;
    bool                    embedded_ok = false;
    bool                    dirty_frame = true;
    bool                    d2d_ready = false;

    fb::ActiveState         state;
    fb::WallpaperAdjust     applied_adj;
    bool                    has_applied_adj = false;
    FILETIME                last_state_mtime = {};

    // Direct2D & WIC
    ID2D1Factory           *d2d_factory = nullptr;
    ID2D1HwndRenderTarget  *rt = nullptr;
    ID2D1SolidColorBrush   *brush = nullptr;
    ID2D1Bitmap            *bmp = nullptr;
    bool                    bmp_opaque = false;
    IWICImagingFactory     *wic = nullptr;

    // Source image / GIF frames
    bool                    is_image = false;
    bool                    is_video = false;
    bool                    is_scene_or_ambient = false;
    uint32_t                src_w = 0, src_h = 0;
    uint8_t                *src_bgra = nullptr;
    uint8_t                *adj_bgra = nullptr;
    size_t                  adj_cap = 0;
    GifFrame               *gif_frames = nullptr;
    uint32_t                gif_count = 0;
    uint32_t                gif_cap = 0;
    uint32_t                gif_idx = 0;
    double                  gif_accum_ms = 0.0;

    // Media Foundation video decoder
    bool                    mf_started = false;
    IMFSourceReader        *mf_reader = nullptr;
    UINT32                  vid_w = 0, vid_h = 0;
    LONG                    vid_stride = 0;
    double                  vid_fps = 30.0;
    double                  vid_accum_ms = 0.0;
    uint8_t                *vid_bgra = nullptr;

    // Ambient live particles for Scene / Live2D / empty fallback
    AmbientParticle         particles[48] = {};
    double                  time_s = 0.0;

    // Zero-copy D3D11VA hardware video path (preferred over MF RGB32 + D2D)
    fb::D3d11Video          d3d_video;
};

bool is_shell_class(const wchar_t *cls) {
    if (!cls) return false;
    static const wchar_t *kShells[] = {
        L"Progman", L"WorkerW", L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd",
        L"DV2ControlHost", L"Windows.UI.Core.CoreWindow",
        L"NotifyIconOverflowWindow", L"TopLevelWindowForOverflowXamlIsland",
        L"TaskListThumbnailWnd", L"ForegroundStaging", L"MultitaskingViewFrame",
        L"ApplicationFrameWindow"
    };
    for (size_t i = 0; i < sizeof(kShells) / sizeof(kShells[0]); ++i) {
        if (_wcsicmp(cls, kShells[i]) == 0) return true;
    }
    return false;
}

bool should_auto_pause(const WorkerCtx &w) {
    if (w.no_pause) return false;
    if (w.state.paused) return true;
    if (w.state.pause_battery) {
        SYSTEM_POWER_STATUS sps = {};
        if (GetSystemPowerStatus(&sps) && sps.SystemStatusFlag == 1) {
            return true;
        }
    }
    HWND fg = GetForegroundWindow();
    if (!fg || fg == w.hwnd) return false;
    if (!IsWindowVisible(fg) || IsIconic(fg)) return false;

    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid == GetCurrentProcessId()) return false;

    wchar_t cls[128] = {};
    GetClassNameW(fg, cls, 128);
    if (is_shell_class(cls)) return false;

    LONG_PTR ex = GetWindowLongPtrW(fg, GWL_EXSTYLE);
    if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return false;

    RECT wr = {};
    if (!GetWindowRect(fg, &wr)) return false;
    RECT inter = {};
    if (!IntersectRect(&inter, &wr, &w.mon_rect)) return false;
    int mw = w.mon_rect.right - w.mon_rect.left;
    int mh = w.mon_rect.bottom - w.mon_rect.top;
    if (w.state.pause_fullscreen &&
        wr.left <= w.mon_rect.left + 2 && wr.top <= w.mon_rect.top + 2 &&
        wr.right >= w.mon_rect.right - 2 && wr.bottom >= w.mon_rect.bottom - 2) {
        return true;
    }
    if (w.state.pause_maximized && IsZoomed(fg)) {
        int iw = inter.right - inter.left;
        int ih = inter.bottom - inter.top;
        if (iw >= mw * 8 / 10 && ih >= mh * 8 / 10) return true;
    }
    return false;
}

void init_particles(WorkerCtx &w) {
    uint32_t seed = 0x5F3759DFu;
    auto rnd = [&]() -> float {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return (float)(seed & 0xFFFFu) / 65535.0f;
    };
    for (int i = 0; i < 48; ++i) {
        w.particles[i].x = rnd();
        w.particles[i].y = rnd();
        w.particles[i].vx = (rnd() - 0.5f) * 0.025f;
        w.particles[i].vy = -0.008f - rnd() * 0.022f;
        w.particles[i].r = 1.6f + rnd() * 4.2f;
        w.particles[i].alpha = 0.14f + rnd() * 0.34f;
        w.particles[i].phase = rnd() * 6.28318f;
    }
}

void free_gif_frames(WorkerCtx &w) {
    for (uint32_t i = 0; i < w.gif_count; ++i) free(w.gif_frames[i].bgra);
    free(w.gif_frames);
    w.gif_frames = nullptr;
    w.gif_count = 0;
    w.gif_cap = 0;
}

bool upload_bgra_bitmap(WorkerCtx &w, const uint8_t *bgra, uint32_t bw, uint32_t bh,
                        uint32_t stride_bytes = 0, bool opaque = false) {
    if (!w.rt || !bgra || bw == 0 || bh == 0) return false;
    UINT32 pitch = (stride_bytes > 0) ? stride_bytes : (bw * 4u);
    if (w.bmp) {
        D2D1_SIZE_U sz = w.bmp->GetPixelSize();
        if (sz.width == bw && sz.height == bh && w.bmp_opaque == opaque) {
            D2D1_RECT_U r = D2D1::RectU(0, 0, bw, bh);
            return SUCCEEDED(w.bmp->CopyFromMemory(&r, bgra, pitch));
        }
        safe_release(w.bmp);
    }
    D2D1_ALPHA_MODE alpha_mode = opaque ? D2D1_ALPHA_MODE_IGNORE : D2D1_ALPHA_MODE_PREMULTIPLIED;
    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, alpha_mode));
    if (SUCCEEDED(w.rt->CreateBitmap(D2D1::SizeU(bw, bh), bgra, pitch, &props, &w.bmp))) {
        w.bmp_opaque = opaque;
        return true;
    }
    return false;
}

bool ensure_adj_buffer(WorkerCtx &w, size_t bytes) {
    if (w.adj_bgra && w.adj_cap >= bytes) return true;
    uint8_t *next = (uint8_t *)realloc(w.adj_bgra, bytes);
    if (!next) return false;
    w.adj_bgra = next;
    w.adj_cap = bytes;
    return true;
}

bool ensure_d2d(WorkerCtx &w) {
    if (w.d2d_ready) return true;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &w.d2d_factory))) return false;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                     IID_PPV_ARGS(&w.wic));
    RECT rc = {};
    GetClientRect(w.hwnd, &rc);
    UINT cw = rc.right > rc.left ? (UINT)(rc.right - rc.left) : 1920u;
    UINT ch = rc.bottom > rc.top ? (UINT)(rc.bottom - rc.top) : 1080u;
    D2D1_RENDER_TARGET_PROPERTIES rtp = D2D1::RenderTargetProperties();
    D2D1_HWND_RENDER_TARGET_PROPERTIES hp = D2D1::HwndRenderTargetProperties(
        w.hwnd, D2D1::SizeU(cw, ch), D2D1_PRESENT_OPTIONS_IMMEDIATELY);
    if (FAILED(w.d2d_factory->CreateHwndRenderTarget(rtp, hp, &w.rt))) return false;
    w.rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &w.brush);
    w.d2d_ready = true;
    return true;
}

bool decode_image_or_gif(WorkerCtx &w, const wchar_t *path) {
    if (!ensure_d2d(w) || !w.wic || !fb::file_exists(path)) return false;
    IWICBitmapDecoder *dec = nullptr;
    if (FAILED(w.wic->CreateDecoderFromFilename(path, nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnLoad, &dec))) {
        return false;
    }
    UINT frame_count = 0;
    dec->GetFrameCount(&frame_count);
    if (frame_count == 0) { safe_release(dec); return false; }

    bool is_gif = fb::w_ends_with_ci(path, L".gif") && frame_count > 1;
    UINT max_frames = is_gif ? (frame_count > 90 ? 90 : frame_count) : 1;

    if (is_gif) {
        w.gif_frames = (GifFrame *)calloc(max_frames, sizeof(GifFrame));
        w.gif_cap = max_frames;
    }

    for (UINT fi = 0; fi < max_frames; ++fi) {
        IWICBitmapFrameDecode *frame = nullptr;
        if (FAILED(dec->GetFrame(fi, &frame))) break;

        UINT fw = 0, fh = 0;
        frame->GetSize(&fw, &fh);
        if (fw == 0 || fh == 0) { safe_release(frame); break; }

        // Cap extreme textures to 2560px wide to keep RAM ultra-low.
        UINT tw = fw, th = fh;
        if (tw > 2560) { th = (UINT)((uint64_t)fh * 2560 / fw); tw = 2560; }
        if (th > 1440) { tw = (UINT)((uint64_t)tw * 1440 / th); th = 1440; }
        if (tw == 0) tw = 1;
        if (th == 0) th = 1;

        IWICBitmapSource *src = frame;
        IWICBitmapScaler *scaler = nullptr;
        if (tw != fw || th != fh) {
            if (SUCCEEDED(w.wic->CreateBitmapScaler(&scaler)) &&
                SUCCEEDED(scaler->Initialize(frame, tw, th, WICBitmapInterpolationModeHighQualityCubic))) {
                src = scaler;
            }
        }
        IWICFormatConverter *conv = nullptr;
        if (SUCCEEDED(w.wic->CreateFormatConverter(&conv)) &&
            SUCCEEDED(conv->Initialize(src, GUID_WICPixelFormat32bppPBGRA,
                                       WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeMedianCut))) {
            size_t bytes = (size_t)tw * (size_t)th * 4u;
            uint8_t *buf = (uint8_t *)malloc(bytes);
            if (buf && SUCCEEDED(conv->CopyPixels(nullptr, tw * 4u, (UINT)bytes, buf))) {
                if (is_gif) {
                    UINT delay_ms = 80;
                    IWICMetadataQueryReader *mq = nullptr;
                    if (SUCCEEDED(frame->GetMetadataQueryReader(&mq)) && mq) {
                        PROPVARIANT pv;
                        PropVariantInit(&pv);
                        if (SUCCEEDED(mq->GetMetadataByName(L"/grctlext/Delay", &pv))) {
                            if (pv.vt == VT_UI2 && pv.uiVal > 0) delay_ms = pv.uiVal * 10u;
                        }
                        PropVariantClear(&pv);
                        safe_release(mq);
                    }
                    if (delay_ms < 20) delay_ms = 80;
                    w.gif_frames[w.gif_count].bgra = buf;
                    w.gif_frames[w.gif_count].w = tw;
                    w.gif_frames[w.gif_count].h = th;
                    w.gif_frames[w.gif_count].delay_ms = delay_ms;
                    w.gif_count++;
                } else {
                    free(w.src_bgra);
                    w.src_bgra = buf;
                    w.src_w = tw;
                    w.src_h = th;
                }
            } else {
                free(buf);
            }
        }
        safe_release(conv);
        safe_release(scaler);
        safe_release(frame);
    }
    safe_release(dec);

    if (is_gif && w.gif_count > 0) {
        w.src_w = w.gif_frames[0].w;
        w.src_h = w.gif_frames[0].h;
        w.is_image = true;
        w.dirty_frame = true;
        return true;
    }
    if (w.src_bgra) {
        w.is_image = true;
        w.dirty_frame = true;
        return true;
    }
    return false;
}

bool open_video_mf(WorkerCtx &w, const wchar_t *path) {
    if (!fb::file_exists(path)) return false;
    if (!w.mf_started) {
        if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) return false;
        w.mf_started = true;
    }
    IMFAttributes *attrs = nullptr;
    if (SUCCEEDED(MFCreateAttributes(&attrs, 2))) {
        attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    }
    HRESULT hr = MFCreateSourceReaderFromURL(path, attrs, &w.mf_reader);
    safe_release(attrs);
    if (FAILED(hr) || !w.mf_reader) return false;

    w.mf_reader->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    w.mf_reader->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);

    IMFMediaType *out_type = nullptr;
    if (FAILED(MFCreateMediaType(&out_type))) { safe_release(w.mf_reader); return false; }
    out_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    hr = w.mf_reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, out_type);
    safe_release(out_type);
    if (FAILED(hr)) { safe_release(w.mf_reader); return false; }

    IMFMediaType *cur = nullptr;
    if (SUCCEEDED(w.mf_reader->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur)) && cur) {
        MFGetAttributeSize(cur, MF_MT_FRAME_SIZE, &w.vid_w, &w.vid_h);
        UINT32 num = 30, den = 1;
        if (SUCCEEDED(MFGetAttributeRatio(cur, MF_MT_FRAME_RATE, &num, &den)) && num > 0 && den > 0) {
            w.vid_fps = (double)num / (double)den;
            if (w.vid_fps < 1.0 || w.vid_fps > 120.0) w.vid_fps = 30.0;
        }
        UINT32 st = 0;
        if (SUCCEEDED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &st))) w.vid_stride = (LONG)st;
        else w.vid_stride = (LONG)(w.vid_w * 4u);
        safe_release(cur);
    }
    if (w.vid_w == 0 || w.vid_h == 0) { safe_release(w.mf_reader); return false; }
    w.src_w = w.vid_w;
    w.src_h = w.vid_h;
    size_t bytes = (size_t)w.vid_w * (size_t)w.vid_h * 4u;
    free(w.vid_bgra);
    w.vid_bgra = (uint8_t *)malloc(bytes);
    w.is_video = (w.vid_bgra != nullptr);
    w.dirty_frame = true;
    return w.is_video;
}

bool read_video_frame_mf(WorkerCtx &w, bool *out_uploaded_direct) {
    if (out_uploaded_direct) *out_uploaded_direct = false;
    if (!w.mf_reader || !w.vid_bgra) return false;
    for (int tries = 0; tries < 4; ++tries) {
        DWORD stream_idx = 0, flags = 0;
        LONGLONG ts = 0;
        IMFSample *sample = nullptr;
        HRESULT hr = w.mf_reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                             &stream_idx, &flags, &ts, &sample);
        if (FAILED(hr)) { safe_release(sample); return false; }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            safe_release(sample);
            PROPVARIANT pos;
            PropVariantInit(&pos);
            pos.vt = VT_I8;
            pos.hVal.QuadPart = 0;
            w.mf_reader->SetCurrentPosition(GUID_NULL, pos);
            PropVariantClear(&pos);
            continue;
        }
        if (!sample) continue;
        IMFMediaBuffer *mbuf = nullptr;
        if (SUCCEEDED(sample->ConvertToContiguousBuffer(&mbuf)) && mbuf) {
            BYTE *data = nullptr;
            DWORD cur_len = 0;
            if (SUCCEEDED(mbuf->Lock(&data, nullptr, &cur_len)) && data) {
                LONG stride = w.vid_stride;
                bool bottom_up = (stride < 0);
                UINT32 abs_stride = (UINT32)(bottom_up ? -stride : stride);
                UINT32 row_bytes = w.vid_w * 4u;
                if (abs_stride < row_bytes) abs_stride = row_bytes;
                bool identity = fb::is_adjust_identity(w.state.adj);
                if (!bottom_up && identity && (size_t)w.vid_h * abs_stride <= cur_len) {
                    // Direct zero-copy GPU upload with D2D1_ALPHA_MODE_IGNORE (skips CPU memcpy & alpha loop).
                    bool ok = upload_bgra_bitmap(w, data, w.vid_w, w.vid_h, abs_stride, true);
                    mbuf->Unlock();
                    safe_release(mbuf);
                    safe_release(sample);
                    if (out_uploaded_direct) *out_uploaded_direct = ok;
                    w.applied_adj = w.state.adj;
                    w.has_applied_adj = true;
                    return ok;
                }
                for (UINT32 y = 0; y < w.vid_h; ++y) {
                    UINT32 sy = bottom_up ? (w.vid_h - 1u - y) : y;
                    if ((size_t)(sy + 1u) * abs_stride <= cur_len) {
                        uint8_t *dst_row = w.vid_bgra + (size_t)y * row_bytes;
                        const uint8_t *src_row = data + (size_t)sy * abs_stride;
                        memcpy(dst_row, src_row, row_bytes);
                        if (!identity) {
                            for (UINT32 x = 3; x < row_bytes; x += 4) dst_row[x] = 255u;
                        }
                    }
                }
                mbuf->Unlock();
                safe_release(mbuf);
                safe_release(sample);
                return true;
            }
            safe_release(mbuf);
        }
        safe_release(sample);
    }
    return false;
}

bool try_render_scene_via_tools(WorkerCtx &w, const wchar_t *path) {
    wchar_t exe_dir[MAX_PATH * 2];
    if (!fb::get_exe_dir(exe_dir, MAX_PATH * 2)) return false;
    wchar_t tools_exe[MAX_PATH * 2];
    swprintf(tools_exe, MAX_PATH * 2, L"%s\\frame-blood-tools.exe", exe_dir);
    if (!fb::file_exists(tools_exe)) return false;

    wchar_t tmp_dir[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp_dir);
    swprintf(w.temp_render_png, MAX_PATH * 2, L"%sfb-worker-scene-%lu.png", tmp_dir, (unsigned long)GetCurrentProcessId());

    bool is_moc3 = fb::w_ends_with_ci(path, L".moc3");
    wchar_t cmd[MAX_PATH * 6];
    swprintf(cmd, MAX_PATH * 6, L"\"%s\" %s \"%s\" --out \"%s\" --size 1280x720 --time 0.5",
             tools_exe, is_moc3 ? L"render-live2d" : L"render-scene", path, w.temp_render_png);

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    WaitForSingleObject(pi.hProcess, 8000);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (exit_code == 0 && fb::file_exists(w.temp_render_png)) {
        return decode_image_or_gif(w, w.temp_render_png);
    }
    return false;
}

bool try_load_scene_preview(WorkerCtx &w, const wchar_t *dir) {
    static const wchar_t *kNames[] = {
        L"preview.gif", L"preview.png", L"preview.jpg", L"preview.jpeg", L"preview.webp"
    };
    wchar_t cand[MAX_PATH * 2];
    for (size_t i = 0; i < sizeof(kNames) / sizeof(kNames[0]); ++i) {
        swprintf(cand, MAX_PATH * 2, L"%s\\%s", dir, kNames[i]);
        if (fb::file_exists(cand) && decode_image_or_gif(w, cand)) {
            return true;
        }
    }
    // Check project.json "file" if it points directly to a video or image.
    swprintf(cand, MAX_PATH * 2, L"%s\\project.json", dir);
    size_t len = 0;
    uint8_t *raw = fb::read_file_all(cand, &len, 262144);
    if (raw) {
        char f_u8[MAX_PATH * 2];
        if (fb::json_get_string((const char *)raw, "file", f_u8, sizeof(f_u8))) {
            wchar_t f_w[MAX_PATH * 2];
            fb::utf8_to_w(f_u8, f_w, MAX_PATH * 2);
            wchar_t full[MAX_PATH * 2];
            swprintf(full, MAX_PATH * 2, L"%s\\%s", dir, f_w);
            fb::MediaType mt = fb::detect_media_type(full);
            if (mt == fb::MediaType::Video && open_video_mf(w, full)) { free(raw); return true; }
            if (mt == fb::MediaType::Image && decode_image_or_gif(w, full)) { free(raw); return true; }
        }
        char p_u8[MAX_PATH * 2];
        if (fb::json_get_string((const char *)raw, "preview", p_u8, sizeof(p_u8))) {
            wchar_t p_w[MAX_PATH * 2];
            fb::utf8_to_w(p_u8, p_w, MAX_PATH * 2);
            wchar_t full[MAX_PATH * 2];
            swprintf(full, MAX_PATH * 2, L"%s\\%s", dir, p_w);
            if (decode_image_or_gif(w, full)) { free(raw); return true; }
        }
        free(raw);
    }
    return false;
}

void reload_media_adjust_if_needed(WorkerCtx &w, const uint8_t *raw_src, bool opaque = false) {
    if (!raw_src || w.src_w == 0 || w.src_h == 0) return;
    size_t bytes = (size_t)w.src_w * (size_t)w.src_h * 4u;
    if (fb::is_adjust_identity(w.state.adj)) {
        upload_bgra_bitmap(w, raw_src, w.src_w, w.src_h, 0, opaque);
    } else if (ensure_adj_buffer(w, bytes)) {
        memcpy(w.adj_bgra, raw_src, bytes);
        fb::apply_color_adjust_bgra(w.adj_bgra, w.src_w, w.src_h, w.state.adj);
        upload_bgra_bitmap(w, w.adj_bgra, w.src_w, w.src_h, 0, opaque);
    }
    w.applied_adj = w.state.adj;
    w.has_applied_adj = true;
    w.dirty_frame = true;
}

void render_frame(WorkerCtx &w, double dt_s) {
    if (w.d3d_video.active()) {
        (void)dt_s;
        w.d3d_video.render_frame(w.state.adj);
        return;
    }
    if (!w.rt || !w.brush) return;
    w.time_s += dt_s * (double)fb::clampf(w.state.adj.speed, 0.1f, 4.0f);

    if (w.is_video && w.mf_reader) {
        w.vid_accum_ms += dt_s * 1000.0 * (double)fb::clampf(w.state.adj.speed, 0.1f, 4.0f);
        double frame_ms = 1000.0 / w.vid_fps;
        if (w.vid_accum_ms >= frame_ms || !w.bmp) {
            if (w.vid_accum_ms >= frame_ms) w.vid_accum_ms = fmod(w.vid_accum_ms, frame_ms);
            bool uploaded_direct = false;
            if (read_video_frame_mf(w, &uploaded_direct)) {
                if (uploaded_direct) {
                    w.dirty_frame = true;
                } else {
                    reload_media_adjust_if_needed(w, w.vid_bgra, true);
                }
            }
        }
    } else if (w.is_image && w.gif_count > 1) {
        w.gif_accum_ms += dt_s * 1000.0 * (double)fb::clampf(w.state.adj.speed, 0.1f, 4.0f);
        uint32_t d = w.gif_frames[w.gif_idx].delay_ms;
        if (w.gif_accum_ms >= (double)d || !w.bmp) {
            if (w.gif_accum_ms >= (double)d) {
                w.gif_accum_ms = 0.0;
                w.gif_idx = (w.gif_idx + 1u) % w.gif_count;
            }
            GifFrame &gf = w.gif_frames[w.gif_idx];
            w.src_w = gf.w;
            w.src_h = gf.h;
            reload_media_adjust_if_needed(w, gf.bgra, false);
        } else if (!w.has_applied_adj ||
                   memcmp(&w.applied_adj, &w.state.adj, sizeof(w.applied_adj)) != 0) {
            reload_media_adjust_if_needed(w, w.gif_frames[w.gif_idx].bgra, false);
        }
    } else if (w.is_image && w.src_bgra) {
        if (!w.bmp || !w.has_applied_adj ||
            memcmp(&w.applied_adj, &w.state.adj, sizeof(w.applied_adj)) != 0) {
            reload_media_adjust_if_needed(w, w.src_bgra, false);
        }
    }

    if (!w.is_scene_or_ambient && !w.dirty_frame) {
        return;
    }
    w.dirty_frame = false;

    D2D1_SIZE_F sz = w.rt->GetSize();
    w.rt->BeginDraw();
    w.rt->SetTransform(D2D1::Matrix3x2F::Identity());
    w.rt->Clear(D2D1::ColorF(0x0b0e17));

    if (w.bmp) {
        float ox, oy, ow, oh;
        fb::compute_aligned_rect((float)w.src_w, (float)w.src_h, sz.width, sz.height,
                                 (fb::AlignMode)w.state.adj.align, &ox, &oy, &ow, &oh);
        if (w.state.adj.flip_h || w.state.adj.flip_v) {
            float sx = w.state.adj.flip_h ? -1.0f : 1.0f;
            float sy = w.state.adj.flip_v ? -1.0f : 1.0f;
            D2D1::Matrix3x2F m = D2D1::Matrix3x2F::Scale(
                sx, sy, D2D1::Point2F(sz.width * 0.5f, sz.height * 0.5f));
            w.rt->SetTransform(m);
        }
        w.rt->DrawBitmap(w.bmp, D2D1::RectF(ox, oy, ox + ow, oy + oh), 1.0f,
                         D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        w.rt->SetTransform(D2D1::Matrix3x2F::Identity());
    }

    // Subtle live ambient particles for Scene / Live2D / fallback wallpapers.
    if (w.is_scene_or_ambient) {
        if (!w.bmp) {
            // Soft aurora radial blobs
            float t = (float)w.time_s;
            float cx1 = sz.width * (0.28f + 0.12f * sinf(t * 0.35f));
            float cy1 = sz.height * (0.42f + 0.10f * cosf(t * 0.27f));
            w.brush->SetColor(D2D1::ColorF(0.22f, 0.42f, 0.96f, 0.18f));
            w.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx1, cy1), sz.width * 0.32f, sz.height * 0.40f), w.brush);

            float cx2 = sz.width * (0.72f + 0.10f * cosf(t * 0.29f));
            float cy2 = sz.height * (0.58f + 0.12f * sinf(t * 0.41f));
            w.brush->SetColor(D2D1::ColorF(0.45f, 0.22f, 0.88f, 0.16f));
            w.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx2, cy2), sz.width * 0.30f, sz.height * 0.38f), w.brush);
        }
        float step = (float)(dt_s * (double)fb::clampf(w.state.adj.speed, 0.1f, 4.0f));
        for (int i = 0; i < 48; ++i) {
            AmbientParticle &pt = w.particles[i];
            pt.x += pt.vx * step;
            pt.y += pt.vy * step;
            if (pt.y < -0.04f) { pt.y = 1.04f; }
            if (pt.x < -0.04f) pt.x = 1.04f;
            if (pt.x > 1.04f) pt.x = -0.04f;
            float a = pt.alpha * (0.65f + 0.35f * sinf((float)w.time_s * 1.8f + pt.phase));
            w.brush->SetColor(D2D1::ColorF(0.75f, 0.86f, 1.0f, a));
            w.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pt.x * sz.width, pt.y * sz.height), pt.r, pt.r), w.brush);
        }
    }

    HRESULT hr = w.rt->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        safe_release(w.bmp);
        safe_release(w.brush);
        safe_release(w.rt);
        RECT rc = {};
        GetClientRect(w.hwnd, &rc);
        D2D1_RENDER_TARGET_PROPERTIES rtp = D2D1::RenderTargetProperties();
        D2D1_HWND_RENDER_TARGET_PROPERTIES hp = D2D1::HwndRenderTargetProperties(
            w.hwnd, D2D1::SizeU((UINT)(rc.right - rc.left), (UINT)(rc.bottom - rc.top)),
            D2D1_PRESENT_OPTIONS_IMMEDIATELY);
        if (SUCCEEDED(w.d2d_factory->CreateHwndRenderTarget(rtp, hp, &w.rt))) {
            w.rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &w.brush);
            w.dirty_frame = true;
        }
    }
}

void poll_state_file(WorkerCtx &w) {
    if (w.state_file[0] == L'\0') return;
    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (!GetFileAttributesExW(w.state_file, GetFileExInfoStandard, &fad)) return;
    if (CompareFileTime(&fad.ftLastWriteTime, &w.last_state_mtime) != 0) {
        w.last_state_mtime = fad.ftLastWriteTime;
        fb::read_active_state(w.state_file, &w.state);
        w.dirty_frame = true;
    }
}

LRESULT CALLBACK worker_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    WorkerCtx *w = (WorkerCtx *)(uintptr_t)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case fb::WM_FB_STOP:
        case WM_CLOSE:
        case WM_DESTROY:
            if (w) w->stop_requested = true;
            return 0;
        case WM_SIZE:
            if (w) {
                UINT nw = LOWORD(lp), nh = HIWORD(lp);
                if (nw > 0 && nh > 0) {
                    if (w->rt) w->rt->Resize(D2D1::SizeU(nw, nh));
                    if (w->d3d_video.active()) w->d3d_video.resize(nw, nh);
                    w->dirty_frame = true;
                }
            }
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void parse_worker_args(WorkerCtx &w, int argc, wchar_t **argv) {
    for (int i = 1; i < argc; ++i) {
        const wchar_t *a = argv[i];
        if (wcscmp(a, L"--fps") == 0 && i + 1 < argc) {
            w.state.fps = _wtoi(argv[++i]);
            if (w.state.fps < 5) w.state.fps = 30;
            if (w.state.fps > 240) w.state.fps = 120;
        } else if (wcscmp(a, L"--no-pause") == 0) {
            w.no_pause = true;
        } else if (wcscmp(a, L"--legacy-video") == 0) {
            w.legacy_video = true; // MF RGB32 + D2D path (pre-optimization baseline)
        } else if (wcscmp(a, L"--no-tray") == 0) {
            // Accepted for parity.
        } else if (wcscmp(a, L"--span") == 0) {
            w.span_mode = true;
        } else if (wcscmp(a, L"--seconds") == 0 && i + 1 < argc) {
            w.max_seconds = _wtof(argv[++i]);
        } else if (wcscmp(a, L"--presentation") == 0 && i + 1 < argc) {
            ++i;
        } else if (wcscmp(a, L"--ready-event") == 0 && i + 1 < argc) {
            fb::wcopy(w.ready_event_name, 256, argv[++i]);
        } else if (wcscmp(a, L"--state-file") == 0 && i + 1 < argc) {
            fb::wcopy(w.state_file, MAX_PATH * 2, argv[++i]);
        } else if (wcscmp(a, L"--monitor") == 0 && i + 1 < argc) {
            long x = 0, y = 0, mw = 0, mh = 0;
            if (swscanf_s(argv[++i], L"%ld,%ld,%ld,%ld", &x, &y, &mw, &mh) == 4 && mw > 0 && mh > 0) {
                w.mon_rect.left = x;
                w.mon_rect.top = y;
                w.mon_rect.right = x + mw;
                w.mon_rect.bottom = y + mh;
                w.explicit_rect = true;
            }
        } else if (wcscmp(a, L"--align") == 0 && i + 1 < argc) {
            w.state.adj.align = _wtoi(argv[++i]);
        } else if (wcscmp(a, L"--flip-h") == 0) {
            w.state.adj.flip_h = 1;
        } else if (wcscmp(a, L"--flip-v") == 0) {
            w.state.adj.flip_v = 1;
        } else if (wcscmp(a, L"--mute") == 0) {
            w.state.adj.muted = 1;
        } else if (wcscmp(a, L"--speed") == 0 && i + 1 < argc) {
            w.state.adj.speed = (float)_wtof(argv[++i]);
        } else if (wcscmp(a, L"--bench-gpu") == 0) {
            w.bench_gpu = true;
            if (i + 1 < argc && argv[i + 1][0] >= L'0' && argv[i + 1][0] <= L'9') {
                int n = _wtoi(argv[++i]);
                if (n >= 10 && n <= 10000) w.bench_gpu_frames = n;
            }
        } else if (wcscmp(a, L"--bench-gpu-out") == 0 && i + 1 < argc) {
            fb::wcopy(w.bench_gpu_out, MAX_PATH * 2, argv[++i]);
        } else if (wcscmp(a, L"--video-diag") == 0 && i + 1 < argc) {
            fb::wcopy(w.video_diag_out, MAX_PATH * 2, argv[++i]);
        } else if (a[0] != L'-') {
            fb::wcopy(w.target_path, MAX_PATH * 2, a);
        }
    }
}

void sort_doubles(double *arr, int n) {
    for (int i = 1; i < n; ++i) {
        double v = arr[i];
        int j = i - 1;
        while (j >= 0 && arr[j] > v) {
            arr[j + 1] = arr[j];
            --j;
        }
        arr[j + 1] = v;
    }
}

double percentile_sorted(const double *arr, int n, double p) {
    if (n <= 0) return 0.0;
    int idx = (int)((p / 100.0) * (double)n + 0.999999) - 1;
    if (idx < 0) idx = 0;
    if (idx >= n) idx = n - 1;
    return arr[idx];
}

int run_gpu_benchmark(const WorkerCtx &w) {
    FbD3D12Config cfg = {};
    cfg.hwnd = nullptr;
    cfg.width = 1920u;
    cfg.height = 1080u;
    cfg.presentation = FB_PRESENT_FLIP_DISCARD;
    cfg.use_dcomp = false;
    cfg.prefer_high_perf = false;
    cfg.prefer_warp = false;
    cfg.enable_debug = false;
    cfg.ring_slot_bytes = 0u;

    FbD3D12Renderer *r = fb_d3d12_create(&cfg);
    if (!r) {
        cfg.prefer_warp = true;
        r = fb_d3d12_create(&cfg);
    }
    if (!r) {
        return 2;
    }

    (void)fb_d3d12_configure_shadow_atlas(r, 4u);
    (void)fb_d3d12_configure_ssao(r, true);

    const int warmup = 10;
    for (int i = 0; i < warmup; ++i) {
        uint64_t gpu_va = 0uLL;
        (void)fb_d3d12_ring_alloc(r, 65536u, 256u, &gpu_va);
        (void)fb_d3d12_begin_clear_present(r, 0.04f, 0.06f, 0.12f, 1.0f);
    }
    fb_d3d12_wait_idle(r);

    int frames = w.bench_gpu_frames;
    double *samples = (double *)malloc((size_t)frames * sizeof(double));
    if (!samples) {
        fb_d3d12_destroy(r);
        return 3;
    }

    LARGE_INTEGER freq = {}, t0 = {}, t1 = {};
    QueryPerformanceFrequency(&freq);
    double sum_ms = 0.0;
    int completed = 0;
    for (int i = 0; i < frames; ++i) {
        QueryPerformanceCounter(&t0);
        uint64_t gpu_va = 0uLL;
        uint8_t *ptr = fb_d3d12_ring_alloc(r, 65536u, 256u, &gpu_va);
        if (ptr) {
            ptr[0] = (uint8_t)(i & 0xFF);
        }
        bool ok = fb_d3d12_begin_clear_present(r, 0.04f, 0.06f, 0.12f, 1.0f);
        QueryPerformanceCounter(&t1);
        if (!ok) break;
        double ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
        samples[completed++] = ms;
        sum_ms += ms;
    }
    fb_d3d12_wait_idle(r);

    FbD3D12Stats active_stats = {};
    fb_d3d12_get_stats(r, &active_stats);
    uint64_t active_vram = fb_d3d12_query_vram_bytes(r);

    fb_d3d12_pause_and_trim(r);
    uint64_t paused_vram = fb_d3d12_query_vram_bytes(r);

    sort_doubles(samples, completed);
    double mean_ms = (completed > 0) ? (sum_ms / (double)completed) : 0.0;
    double p50_ms = percentile_sorted(samples, completed, 50.0);
    double p95_ms = percentile_sorted(samples, completed, 95.0);
    double p99_ms = percentile_sorted(samples, completed, 99.0);
    double fps = (mean_ms > 0.0) ? (1000.0 / mean_ms) : 0.0;

    char json_buf[1024];
    int n = snprintf(
        json_buf, sizeof(json_buf),
        "{\n"
        "  \"width\": %u,\n"
        "  \"height\": %u,\n"
        "  \"frames\": %d,\n"
        "  \"warmup\": %d,\n"
        "  \"is_warp\": %s,\n"
        "  \"adapter_vendor_id\": \"0x%04x\",\n"
        "  \"adapter_device_id\": \"0x%04x\",\n"
        "  \"frame_mean_ms\": %.4f,\n"
        "  \"frame_p50_ms\": %.4f,\n"
        "  \"frame_p95_ms\": %.4f,\n"
        "  \"frame_p99_ms\": %.4f,\n"
        "  \"fps\": %.2f,\n"
        "  \"active_vram_bytes\": %llu,\n"
        "  \"paused_vram_bytes\": %llu,\n"
        "  \"active_vram_mb\": %.3f,\n"
        "  \"paused_vram_mb\": %.3f,\n"
        "  \"upload_ring_bytes\": %llu,\n"
        "  \"shadow_atlas_dim\": %u,\n"
        "  \"ssao_width\": %u,\n"
        "  \"ssao_height\": %u,\n"
        "  \"has_dxc\": %s,\n"
        "  \"has_d3dcompiler\": %s,\n"
        "  \"has_pso_library\": %s,\n"
        "  \"device_lost\": %s\n"
        "}\n",
        cfg.width, cfg.height, completed, warmup,
        active_stats.is_warp ? "true" : "false",
        active_stats.adapter_vendor_id, active_stats.adapter_device_id,
        mean_ms, p50_ms, p95_ms, p99_ms, fps,
        (unsigned long long)active_vram, (unsigned long long)paused_vram,
        (double)active_vram / (1024.0 * 1024.0), (double)paused_vram / (1024.0 * 1024.0),
        (unsigned long long)active_stats.upload_ring_bytes,
        active_stats.shadow_atlas_dim, active_stats.ssao_width, active_stats.ssao_height,
        active_stats.has_dxc ? "true" : "false",
        active_stats.has_d3dcompiler ? "true" : "false",
        active_stats.has_pso_library ? "true" : "false",
        active_stats.device_lost ? "true" : "false");

    if (n > 0) {
        if (w.bench_gpu_out[0]) {
            FILE *fp = nullptr;
            if (_wfopen_s(&fp, w.bench_gpu_out, L"wb") == 0 && fp) {
                fwrite(json_buf, 1, (size_t)n, fp);
                fclose(fp);
            }
        } else {
            fwrite(json_buf, 1, (size_t)n, stdout);
            fflush(stdout);
        }
    }

    free(samples);
    fb_d3d12_destroy(r);
    return 0;
}

void cleanup_worker(WorkerCtx &w) {
    if (w.video_diag_out[0]) {
        FILE *fp = nullptr;
        if (_wfopen_s(&fp, w.video_diag_out, L"wb") == 0 && fp) {
            fprintf(fp,
                    "{\"d3d11_active\":%s,\"d3d11_hw\":%s,\"d3d11_error\":\"%s\","
                    "\"frames\":%llu,\"decode_ms\":%.2f,\"process_ms\":%.2f,"
                    "\"setup_ms\":%.2f,\"blt_ms\":%.2f,\"present_ms\":%.2f,"
                    "\"out_view_creates\":%llu,\"in_view_creates\":%llu,"
                    "\"swapchain_frames\":%llu,\"adjust_frames\":%llu,"
                    "\"rotation_deg\":%u,\"stream_cs\":%u,\"output_cs\":%u}\n",
                    w.d3d_video.active() ? "true" : "false",
                    w.d3d_video.hardware() ? "true" : "false",
                    w.d3d_video.last_error(),
                    (unsigned long long)w.d3d_video.frames(),
                    w.d3d_video.decode_ms_total(), w.d3d_video.process_ms_total(),
                    w.d3d_video.setup_ms_total(), w.d3d_video.blt_ms_total(),
                    w.d3d_video.present_ms_total(),
                    (unsigned long long)w.d3d_video.out_view_creates(),
                    (unsigned long long)w.d3d_video.in_view_creates(),
                    (unsigned long long)w.d3d_video.swapchain_frames(),
                    (unsigned long long)w.d3d_video.adjust_frames(),
                    (unsigned)w.d3d_video.rotation_deg(),
                    (unsigned)w.d3d_video.stream_colorspace(),
                    (unsigned)w.d3d_video.output_colorspace());
            fclose(fp);
        }
    }
    w.d3d_video.close();
    timeEndPeriod(1u);
    if (w.mf_reader) safe_release(w.mf_reader);
    if (w.mf_started) { MFShutdown(); w.mf_started = false; }
    safe_release(w.bmp);
    safe_release(w.brush);
    safe_release(w.rt);
    safe_release(w.d2d_factory);
    safe_release(w.wic);
    free(w.src_bgra);
    free(w.adj_bgra);
    free(w.vid_bgra);
    free_gif_frames(w);
    if (w.temp_render_png[0]) DeleteFileW(w.temp_render_png);
    if (w.hwnd) {
        SetWindowLongPtrW(w.hwnd, GWLP_USERDATA, 0);
        DestroyWindow(w.hwnd);
        w.hwnd = nullptr;
    }
    CoUninitialize();
}

} // namespace

extern "C" int fb_worker_run_live(HINSTANCE hinst, int argc, wchar_t **argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    timeBeginPeriod(1u);
    fb_process_set_load_priority();

    WorkerCtx w;
    w.hinst = hinst;
    parse_worker_args(w, argc, argv);
    if (w.bench_gpu) {
        int rc = run_gpu_benchmark(w);
        CoUninitialize();
        return rc;
    }
    if (w.state_file[0]) fb::read_active_state(w.state_file, &w.state);
    init_particles(w);

    if (!w.explicit_rect) {
        if (w.span_mode) {
            w.mon_rect.left   = GetSystemMetrics(SM_XVIRTUALSCREEN);
            w.mon_rect.top    = GetSystemMetrics(SM_YVIRTUALSCREEN);
            w.mon_rect.right  = w.mon_rect.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
            w.mon_rect.bottom = w.mon_rect.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
        } else {
            w.mon_rect.left   = 0;
            w.mon_rect.top    = 0;
            w.mon_rect.right  = GetSystemMetrics(SM_CXSCREEN);
            w.mon_rect.bottom = GetSystemMetrics(SM_CYSCREEN);
        }
    }
    if (w.mon_rect.right <= w.mon_rect.left) w.mon_rect.right = w.mon_rect.left + 1280;
    if (w.mon_rect.bottom <= w.mon_rect.top) w.mon_rect.bottom = w.mon_rect.top + 720;

    int width = (int)(w.mon_rect.right - w.mon_rect.left);
    int height = (int)(w.mon_rect.bottom - w.mon_rect.top);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = worker_wnd_proc;
    wc.hInstance = hinst;
    wc.lpszClassName = L"FrameBloodWorkerWnd";
    RegisterClassW(&wc);

    w.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"FrameBloodWorkerWnd",
                             L"frame-blood-worker",
                             WS_POPUP | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                             (int)w.mon_rect.left, (int)w.mon_rect.top, width, height,
                             nullptr, nullptr, hinst, nullptr);
    if (!w.hwnd) {
        cleanup_worker(w);
        return 1;
    }
    SetWindowLongPtrW(w.hwnd, GWLP_USERDATA, (LONG_PTR)(uintptr_t)&w);

    // A video wallpaper takes the zero-copy D3D11VA + DirectComposition path, which
    // needs a WS_EX_NOREDIRECTIONBITMAP child (layered GDI windows cannot host DComp
    // or flip-model presentation). Everything else keeps the GDI/D2D layered host.
    const bool want_d3d_video =
        !w.legacy_video && w.target_path[0] && !fb::dir_exists(w.target_path) &&
        fb::detect_media_type(w.target_path) == fb::MediaType::Video;

    // Attach behind Windows 10/11 (incl. 24H2) desktop icons.
    FbEmbedTarget target = {};
    bool have_target = fb_desktop_probe_embed(&target);
    if (have_target) {
        w.embedded_ok = fb_desktop_attach_window(
            w.hwnd, &target,
            (int32_t)w.mon_rect.left, (int32_t)w.mon_rect.top, width, height,
            want_d3d_video, true);
    }
    if (!w.embedded_ok) {
        // Fallback for non-Explorer sessions / minimal environments.
        SetWindowPos(w.hwnd, HWND_BOTTOM, (int)w.mon_rect.left, (int)w.mon_rect.top,
                     width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    // Load media by type. Prefer zero-copy D3D11VA hardware video (no D2D/WIC needed).
    bool d3d_video_ok = false;
    if (want_d3d_video) {
        d3d_video_ok = w.d3d_video.open(w.hwnd, w.target_path, (uint32_t)width, (uint32_t)height,
                                        (double)w.state.fps, w.state.adj);
        if (!d3d_video_ok && have_target) {
            // Software path needs the layered GDI redirection surface back.
            fb_desktop_attach_window(
                w.hwnd, &target,
                (int32_t)w.mon_rect.left, (int32_t)w.mon_rect.top, width, height,
                false, true);
        }
    }
    if (d3d_video_ok) {
        w.dirty_frame = false;
    } else {
    (void)ensure_d2d(w);
    if (w.target_path[0]) {
        if (fb::dir_exists(w.target_path)) {
            w.is_scene_or_ambient = true;
            if (!try_load_scene_preview(w, w.target_path)) {
                try_render_scene_via_tools(w, w.target_path);
            }
        } else {
            fb::MediaType mt = fb::detect_media_type(w.target_path);
            if (mt == fb::MediaType::Video) {
                if (!open_video_mf(w, w.target_path)) w.is_scene_or_ambient = true;
            } else if (mt == fb::MediaType::Image) {
                if (!decode_image_or_gif(w, w.target_path)) w.is_scene_or_ambient = true;
            } else {
                w.is_scene_or_ambient = true;
                try_render_scene_via_tools(w, w.target_path);
            }
        }
    } else {
        w.is_scene_or_ambient = true;
    }
    } // !d3d_video_ok

    // Present frame 1 immediately and signal --ready-event for zero-gap overlap handoff!
    render_frame(w, 0.016);
    if (w.ready_event_name[0]) {
        void *ev = fb_ready_event_open(w.ready_event_name);
        if (ev) {
            fb_ready_event_signal(ev);
            fb_ready_event_close(ev);
        }
    }
    fb_process_set_steady_priority();
    fb_process_trim_working_set();

    LARGE_INTEGER freq = {}, t0 = {}, tprev = {}, tnow = {};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    tprev = t0;
    DWORD last_poll = GetTickCount();
    bool was_paused = false;
    bool cached_paused = false;

    auto pump_messages = [&w]() -> bool {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { w.stop_requested = true; return false; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return !w.stop_requested;
    };

    while (!w.stop_requested) {
        if (!pump_messages()) break;

        QueryPerformanceCounter(&tnow);
        double elapsed = (double)(tnow.QuadPart - t0.QuadPart) / (double)freq.QuadPart;
        if (w.max_seconds > 0.0 && elapsed >= w.max_seconds) break;

        DWORD now_ms = GetTickCount();
        if (now_ms - last_poll >= 200u) {
            poll_state_file(w);
            cached_paused = should_auto_pause(w);
            last_poll = now_ms;
        }

        if (cached_paused) {
            if (!was_paused) {
                fb_process_trim_working_set();
                was_paused = true;
            }
            LARGE_INTEGER pa = {}, pb = {};
            QueryPerformanceCounter(&pa);
            Sleep(250);
            QueryPerformanceCounter(&pb);
            if (w.d3d_video.active()) {
                w.d3d_video.shift_clock(
                    (double)(pb.QuadPart - pa.QuadPart) * 1000.0 / (double)freq.QuadPart);
            }
            QueryPerformanceCounter(&tprev);
            continue;
        }
        was_paused = false;

        if (w.d3d_video.active()) {
            // Sleep until the next frame's presentation timestamp (media clock), waking
            // immediately for window messages so close/resize/stop stay responsive.
            while (!w.d3d_video.due_reached() && !w.stop_requested) {
                DWORD wait_ms = w.d3d_video.ms_until_due();
                if (wait_ms == 0u) break;
                DWORD wr = MsgWaitForMultipleObjectsEx(0u, nullptr, wait_ms, QS_ALLINPUT,
                                                       MWMO_INPUTAVAILABLE);
                if (wr == WAIT_OBJECT_0 && !pump_messages()) break;
            }
            if (w.stop_requested) break;
            QueryPerformanceCounter(&tnow);
            double el2 = (double)(tnow.QuadPart - t0.QuadPart) / (double)freq.QuadPart;
            if (w.max_seconds > 0.0 && el2 >= w.max_seconds) break;
            w.d3d_video.render_frame(w.state.adj);
            continue;
        }

        double dt = (double)(tnow.QuadPart - tprev.QuadPart) / (double)freq.QuadPart;
        if (dt < 0.0) dt = 0.016;
        if (dt > 0.25) dt = 0.25;
        tprev = tnow;

        render_frame(w, dt);

        double target_ms = 1000.0 / (double)fb::clampf((float)w.state.fps, 5.0f, 120.0f);
        if (!w.is_video && w.gif_count <= 1 && !w.is_scene_or_ambient) {
            // Static image: ultra-low CPU wake rate!
            Sleep(200);
        } else {
            QueryPerformanceCounter(&tnow);
            double frame_ms = (double)(tnow.QuadPart - tprev.QuadPart) * 1000.0 / (double)freq.QuadPart;
            if (frame_ms < target_ms) {
                DWORD sl = (DWORD)(target_ms - frame_ms);
                if (sl > 0) Sleep(sl);
            }
        }
    }

    cleanup_worker(w);
    return 0;
}
