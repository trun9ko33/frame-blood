// Zero-copy D3D11VA hardware video wallpaper renderer for frame-blood.
// MF SourceReader (D3D11 device manager) -> IMFDXGIBuffer NV12/P010/YUY2 GPU texture
// -> ID3D11VideoProcessor (GPU YUV->RGB + scale + mirror)
// -> flip-discard DXGI swapchain on the embedded desktop HWND.
// Zero CPU color conversion, zero CPU frame memcpy, zero per-frame D2D upload.

#include "fb_video_d3d11.hpp"
#include "fb_ui_shared.hpp"

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <d3d11_4.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <dcomp.h>

#define FB_RELEASE(p)                                             \
    do {                                                          \
        if (p) { (p)->Release(); (p) = nullptr; }                 \
    } while (0)

namespace {

// Local GUID definitions avoid any dependency on uuid.lib GUID symbols.
static const GUID FB_GUID_MF_READWRITE_ENABLE_HW = {
    0xA634A91Cu, 0x822Bu, 0x41B9u, {0xA4u, 0x94u, 0x4Du, 0xE4u, 0x64u, 0x36u, 0x12u, 0xB0u}
};
static const GUID FB_GUID_MF_SOURCE_READER_D3D_MGR = {
    0xEC822DA2u, 0xE1E9u, 0x4B29u, {0xA0u, 0xD8u, 0x56u, 0x3Cu, 0x71u, 0x9Fu, 0x52u, 0x69u}
};
static const GUID FB_GUID_MF_MT_MAJOR_TYPE = {
    0x48EBA18Eu, 0xF8C9u, 0x4687u, {0xBFu, 0x11u, 0x0Au, 0x74u, 0xC9u, 0xF9u, 0x6Au, 0x8Fu}
};
static const GUID FB_GUID_MF_MT_SUBTYPE = {
    0xF7E34C9Au, 0x42E8u, 0x4714u, {0xB7u, 0x4Bu, 0xCBu, 0x29u, 0xD7u, 0x2Cu, 0x35u, 0xE5u}
};
static const GUID FB_GUID_MF_MT_FRAME_SIZE = {
    0x1652C33Du, 0xD6B2u, 0x4012u, {0xB8u, 0x34u, 0x72u, 0x03u, 0x08u, 0x49u, 0xA3u, 0x7Du}
};
static const GUID FB_GUID_MF_MT_FRAME_RATE = {
    0xC459A2E8u, 0x3D2Cu, 0x4CAEu, {0x92u, 0xE2u, 0xFEu, 0xE1u, 0x5Cu, 0x3Fu, 0x71u, 0x36u}
};

static const GUID FB_GUID_MFMediaType_Video = {
    0x73646976u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xAAu, 0x00u, 0x38u, 0x9Bu, 0x71u}
};
static const GUID FB_GUID_MFVideoFormat_NV12 = {
    0x3231564Eu, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xAAu, 0x00u, 0x38u, 0x9Bu, 0x71u}
};
static const GUID FB_GUID_MFVideoFormat_P010 = {
    0x30313050u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xAAu, 0x00u, 0x38u, 0x9Bu, 0x71u}
};
static const GUID FB_GUID_MFVideoFormat_YUY2 = {
    0x32595559u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xAAu, 0x00u, 0x38u, 0x9Bu, 0x71u}
};
static const GUID FB_IID_IMFDXGIBuffer = {
    0xE7174CFAu, 0x1C9Eu, 0x48B1u, {0x88u, 0x66u, 0x62u, 0x62u, 0x26u, 0xBFu, 0xC2u, 0x58u}
};

static DXGI_FORMAT dxgi_from_mf_subtype(const GUID &sub) {
    if (sub == FB_GUID_MFVideoFormat_NV12) return DXGI_FORMAT_NV12;
    if (sub == FB_GUID_MFVideoFormat_P010) return DXGI_FORMAT_P010;
    if (sub == FB_GUID_MFVideoFormat_YUY2) return DXGI_FORMAT_YUY2;
    return DXGI_FORMAT_UNKNOWN;
}

static double qpc_ms() {
    static LARGE_INTEGER freq = {};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER t = {};
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)freq.QuadPart;
}

static UINT s_reset_token = 0u;

} // namespace

namespace fb {

bool D3d11Video::create_swapchain() {
    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = w_;
    sd.Height = h_;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.Scaling = DXGI_SCALING_STRETCH;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    return SUCCEEDED(factory_->CreateSwapChainForHwnd(
        d3d_dev_, hwnd_, &sd, nullptr, nullptr, &swapchain_)) && swapchain_ != nullptr;
}

bool D3d11Video::init_dcomp() {
    IDXGIDevice *dxgi_dev = nullptr;
    HRESULT hr = d3d_dev_->QueryInterface(IID_PPV_ARGS(&dxgi_dev));
    if (FAILED(hr) || !dxgi_dev) return false;
    hr = DCompositionCreateDevice(dxgi_dev, IID_PPV_ARGS(&dcomp_dev_));
    dxgi_dev->Release();
    if (FAILED(hr) || !dcomp_dev_) {
        return false;
    }
    if (FAILED(dcomp_dev_->CreateTargetForHwnd(hwnd_, TRUE, &dcomp_target_)) || !dcomp_target_) {
        return false;
    }
    if (FAILED(dcomp_dev_->CreateVisual(&dcomp_visual_)) || !dcomp_visual_) {
        return false;
    }
    (void)dcomp_target_->SetRoot(dcomp_visual_);
    if (!create_dcomp_surface()) return false;
    (void)dcomp_visual_->SetContent(dcomp_surface_);
    (void)dcomp_dev_->Commit();
    use_dcomp_ = true;
    return true;
}

bool D3d11Video::create_dcomp_surface() {
    FB_RELEASE(dcomp_surface_);
    return SUCCEEDED(dcomp_dev_->CreateSurface(
        w_, h_, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_IGNORE, &dcomp_surface_)) &&
        dcomp_surface_ != nullptr;
}

bool D3d11Video::init_d3d_and_swapchain() {
    UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                   &level, 1, D3D11_SDK_VERSION,
                                   &d3d_dev_, nullptr, &d3d_ctx_);
    if (FAILED(hr) || !d3d_dev_ || !d3d_ctx_) {
        snprintf(last_error_, sizeof(last_error_), "D3D11CreateDevice hr=0x%08lx", (unsigned long)hr);
        return false;
    }

    // MF D3D11VA MFT may call into the device from its own thread.
    if (SUCCEEDED(d3d_dev_->QueryInterface(IID_PPV_ARGS(&mt_))) && mt_) {
        mt_->SetMultithreadProtected(TRUE);
    }
    (void)d3d_dev_->QueryInterface(IID_PPV_ARGS(&video_dev_));
    (void)d3d_ctx_->QueryInterface(IID_PPV_ARGS(&video_ctx_));
    (void)d3d_ctx_->QueryInterface(IID_PPV_ARGS(&video_ctx1_));
    if (!video_dev_ || !video_ctx_) {
        snprintf(last_error_, sizeof(last_error_), "video device/context missing");
        return false;
    }

    IDXGIDevice *dxgi_dev = nullptr;
    if (FAILED(d3d_dev_->QueryInterface(IID_PPV_ARGS(&dxgi_dev))) || !dxgi_dev) return false;
    IDXGIAdapter *adapter = nullptr;
    hr = dxgi_dev->GetAdapter(&adapter);
    dxgi_dev->Release();
    if (FAILED(hr) || !adapter) return false;
    hr = adapter->GetParent(IID_PPV_ARGS(&factory_));
    adapter->Release();
    if (FAILED(hr) || !factory_) {
        snprintf(last_error_, sizeof(last_error_), "IDXGIFactory2 hr=0x%08lx", (unsigned long)hr);
        return false;
    }

    if (!create_swapchain()) {
        snprintf(last_error_, sizeof(last_error_), "CreateSwapChainForHwnd failed");
        return false;
    }
    (void)init_dcomp(); // preferred zero-Present DWM composition; swapchain is fallback
    return true;
}

ID3D11VideoProcessorOutputView *D3d11Video::get_surface_output_view(ID3D11Texture2D *tex) {
    if (!tex || !video_dev_ || !vp_enum_) return nullptr;
    for (int i = 0; i < out_view_count_; ++i) {
        if (out_views_[i].tex == tex) { ++out_view_hits_; return out_views_[i].view; }
    }
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd = {};
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ID3D11VideoProcessorOutputView *view = nullptr;
    HRESULT hr = video_dev_->CreateVideoProcessorOutputView(tex, vp_enum_, &ovd, &view);
    if (FAILED(hr)) {
        snprintf(last_error_, sizeof(last_error_),
                 "CreateVideoProcessorOutputView hr=0x%08lx", (unsigned long)hr);
        return nullptr;
    }
    if (out_view_count_ >= (int)(sizeof(out_views_) / sizeof(out_views_[0]))) {
        FB_RELEASE(out_views_[0].view);
        FB_RELEASE(out_views_[0].tex);
        for (int i = 1; i < out_view_count_; ++i) out_views_[i - 1] = out_views_[i];
        --out_view_count_;
    }
    tex->AddRef();
    OutView &slot = out_views_[out_view_count_++];
    slot.tex = tex;
    slot.view = view;
    ++out_view_creates_;
    return view;
}

ID3D11VideoProcessorOutputView *D3d11Video::get_output_view() {
    ID3D11Texture2D *back = nullptr;
    if (FAILED(swapchain_->GetBuffer(0u, IID_PPV_ARGS(&back))) || !back) return nullptr;
    ID3D11VideoProcessorOutputView *v = get_surface_output_view(back);
    back->Release();
    return v;
}

bool D3d11Video::init_output_view() {
    return get_output_view() != nullptr;
}

bool D3d11Video::init_video_processor(DXGI_FORMAT in_format) {
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc = {};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputWidth = src_w_;
    desc.InputHeight = src_h_;
    desc.OutputWidth = w_;
    desc.OutputHeight = h_;
    desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

    if (FAILED(video_dev_->CreateVideoProcessorEnumerator(&desc, &vp_enum_)) || !vp_enum_) {
        snprintf(last_error_, sizeof(last_error_), "CreateVideoProcessorEnumerator failed");
        return false;
    }
    UINT flags = 0;
    if (FAILED(vp_enum_->CheckVideoProcessorFormat(in_format, &flags)) ||
        !(flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT)) {
        snprintf(last_error_, sizeof(last_error_), "VPP input fmt=%u unsupported flags=%u",
                 (unsigned)in_format, flags);
        return false;
    }
    if (FAILED(vp_enum_->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &flags)) ||
        !(flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)) {
        snprintf(last_error_, sizeof(last_error_), "VPP RGB32 output unsupported flags=%u", flags);
        return false;
    }
    if (FAILED(video_dev_->CreateVideoProcessor(vp_enum_, 0u, &vp_)) || !vp_) {
        snprintf(last_error_, sizeof(last_error_), "CreateVideoProcessor failed");
        return false;
    }

    D3D11_VIDEO_PROCESSOR_CAPS caps = {};
    if (SUCCEEDED(vp_enum_->GetVideoProcessorCaps(&caps))) {
        has_mirror_ = (caps.FeatureCaps & D3D11_VIDEO_PROCESSOR_FEATURE_CAPS_MIRROR) != 0;
    }
    return true;
}

bool D3d11Video::init_reader(const wchar_t *path) {
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET))) {
        snprintf(last_error_, sizeof(last_error_), "MFStartup failed");
        return false;
    }
    mf_started_ = true;

    IMFAttributes *attrs = nullptr;
    if (FAILED(MFCreateAttributes(&attrs, 4u))) return false;
    (void)attrs->SetUINT32(FB_GUID_MF_READWRITE_ENABLE_HW, TRUE);

    HRESULT dhr = MFCreateDXGIDeviceManager(&s_reset_token, &dxgi_mgr_);
    if (SUCCEEDED(dhr) && dxgi_mgr_) {
        dhr = dxgi_mgr_->ResetDevice(d3d_dev_, s_reset_token);
        if (SUCCEEDED(dhr)) {
            dhr = attrs->SetUnknown(FB_GUID_MF_SOURCE_READER_D3D_MGR, dxgi_mgr_);
        } else {
            FB_RELEASE(dxgi_mgr_);
        }
    }


    HRESULT hr = MFCreateSourceReaderFromURL(path, attrs, &reader_);
    attrs->Release();
    if (FAILED(hr) || !reader_) {
        snprintf(last_error_, sizeof(last_error_), "MFCreateSourceReaderFromURL hr=0x%08lx", (unsigned long)hr);
        return false;
    }

    (void)reader_->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    (void)reader_->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);

    // Prefer the native hardware-decoded YUV surface (no software color converter).
    IMFMediaType *cur = nullptr;
    if (FAILED(reader_->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur)) ||
        !cur) {
        snprintf(last_error_, sizeof(last_error_), "GetCurrentMediaType(0) failed");
        return false;
    }
    GUID sub = {};
    (void)cur->GetGUID(FB_GUID_MF_MT_SUBTYPE, &sub);
    cur->Release();

    // Force uncompressed hardware-decoder output (native H.264 subtype is compressed).
    // D3D11VA outputs NV12 directly as an IMFDXGIBuffer GPU texture.
    static const GUID *kCandidates[] = {
        &FB_GUID_MFVideoFormat_NV12, &FB_GUID_MFVideoFormat_P010,
        &FB_GUID_MFVideoFormat_YUY2
    };
    HRESULT set_hr = E_FAIL;
    for (size_t i = 0; i < sizeof(kCandidates) / sizeof(kCandidates[0]); ++i) {
        IMFMediaType *want = nullptr;
        if (SUCCEEDED(MFCreateMediaType(&want)) && want) {
            (void)want->SetGUID(FB_GUID_MF_MT_MAJOR_TYPE, FB_GUID_MFMediaType_Video);
            (void)want->SetGUID(FB_GUID_MF_MT_SUBTYPE, *kCandidates[i]);
            set_hr = reader_->SetCurrentMediaType(
                (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, want);
            want->Release();
            if (SUCCEEDED(set_hr)) break;
        }
    }

    IMFMediaType *actual = nullptr;
    if (FAILED(reader_->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                                            &actual)) || !actual) {
        snprintf(last_error_, sizeof(last_error_), "GetCurrentMediaType(1) failed");
        return false;
    }
    (void)actual->GetGUID(FB_GUID_MF_MT_SUBTYPE, &sub);
    MFGetAttributeSize(actual, FB_GUID_MF_MT_FRAME_SIZE, &src_w_, &src_h_);
    UINT32 num = 30, den = 1;
    if (SUCCEEDED(MFGetAttributeRatio(actual, FB_GUID_MF_MT_FRAME_RATE, &num, &den)) &&
        num > 0 && den > 0) {
        src_fps_ = (double)num / (double)den;
        if (src_fps_ < 1.0 || src_fps_ > 120.0) src_fps_ = 30.0;
    }
    subtype_ = sub;
    actual->Release();

    if (src_w_ == 0 || src_h_ == 0) {
        snprintf(last_error_, sizeof(last_error_), "no frame size");
        return false;
    }
    return init_video_processor(dxgi_from_mf_subtype(sub));
}

ID3D11VideoProcessorInputView *D3d11Video::get_input_view(ID3D11Texture2D *tex, UINT subres) {
    for (int i = 0; i < input_view_count_; ++i) {
        if (input_views_[i].tex == tex && input_views_[i].subres == subres) {
            return input_views_[i].view;
        }
    }
    if (input_view_count_ >= (int)(sizeof(input_views_) / sizeof(input_views_[0]))) {
        FB_RELEASE(input_views_[0].view);
        FB_RELEASE(input_views_[0].tex);
        for (int i = 1; i < input_view_count_; ++i) input_views_[i - 1] = input_views_[i];
        --input_view_count_;
    }
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd = {};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ivd.Texture2D.ArraySlice = subres;
    ID3D11VideoProcessorInputView *view = nullptr;
    if (FAILED(video_dev_->CreateVideoProcessorInputView(tex, vp_enum_, &ivd, &view))) {
        return nullptr;
    }
    tex->AddRef();
    ++in_view_creates_;
    InputView &slot = input_views_[input_view_count_++];
    slot.tex = tex;
    slot.subres = subres;
    slot.view = view;
    return view;
}

void D3d11Video::release_views() {
    for (int i = 0; i < input_view_count_; ++i) {
        FB_RELEASE(input_views_[i].view);
        FB_RELEASE(input_views_[i].tex);
    }
    input_view_count_ = 0;
    for (int i = 0; i < out_view_count_; ++i) {
        FB_RELEASE(out_views_[i].view);
        FB_RELEASE(out_views_[i].tex);
    }
    out_view_count_ = 0;
}

void D3d11Video::release_all() {
    release_views();
    FB_RELEASE(pending_sample_);
    FB_RELEASE(vp_);
    FB_RELEASE(vp_enum_);
    FB_RELEASE(dcomp_surface_);
    FB_RELEASE(dcomp_visual_);
    FB_RELEASE(dcomp_target_);
    FB_RELEASE(dcomp_dev_);
    use_dcomp_ = false;
    FB_RELEASE(swapchain_);
    FB_RELEASE(factory_);
    FB_RELEASE(reader_);
    FB_RELEASE(dxgi_mgr_);
    FB_RELEASE(video_ctx1_);
    FB_RELEASE(video_ctx_);
    FB_RELEASE(video_dev_);
    FB_RELEASE(mt_);
    FB_RELEASE(d3d_ctx_);
    FB_RELEASE(d3d_dev_);
    base_ts_ = -1;
    last_ts_ = -1;
    active_ = false;
    hardware_ = false;
}

void D3d11Video::close() {
    if (dxgi_mgr_) (void)dxgi_mgr_->ResetDevice(nullptr, 0u);
    release_all();
    if (mf_started_) { MFShutdown(); mf_started_ = false; }
}

bool D3d11Video::open(HWND hwnd, const wchar_t *path, uint32_t width, uint32_t height,
                      double /*fps_hint*/, const WallpaperAdjust & /*adj*/) {
    hwnd_ = hwnd;
    w_ = width > 0 ? width : 1u;
    h_ = height > 0 ? height : 1u;
    if (!init_d3d_and_swapchain()) { close(); return false; }
    if (!init_reader(path)) { close(); return false; }

    // Probe the first decoded sample: require a real DXGI GPU surface (D3D11VA path).
    // If MF fell back to CPU RGB32, fail cleanly so the worker uses its legacy decoder.
    DWORD stream_idx = 0, flags = 0;
    LONGLONG ts = 0;
    IMFSample *sample = nullptr;
    if (FAILED(reader_->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                   &stream_idx, &flags, &ts, &sample)) || !sample) {
        snprintf(last_error_, sizeof(last_error_), "first ReadSample failed");
        close();
        return false;
    }
    IMFMediaBuffer *buf = nullptr;
    ID3D11Texture2D *tex = nullptr;
    bool gpu = false;
    if (SUCCEEDED(sample->GetBufferByIndex(0u, &buf)) && buf) {
        IMFDXGIBuffer *dxgi_buf = nullptr;
        if (SUCCEEDED(buf->QueryInterface(FB_IID_IMFDXGIBuffer,
                                          reinterpret_cast<void **>(&dxgi_buf))) && dxgi_buf) {
            UINT subres = 0;
            if (SUCCEEDED(dxgi_buf->GetResource(IID_PPV_ARGS(&tex))) && tex) {
                gpu = true;
                tex->Release();
            }
            (void)dxgi_buf->GetSubresourceIndex(&subres);
            dxgi_buf->Release();
        }
        buf->Release();
    }
    if (!gpu) {
        snprintf(last_error_, sizeof(last_error_), "no DXGI GPU surface (software decode)");
        sample->Release();
        close();
        return false;
    }
    pending_sample_ = sample;
    first_ts_ = ts;
    base_ts_ = ts;
    last_ts_ = ts;
    base_perf_ms_ = qpc_ms();
    next_due_ms_ = base_perf_ms_;
    hardware_ = true;
    active_ = true;
    return true;
}

void D3d11Video::resize(uint32_t width, uint32_t height) {
    if (!active_ || (width == w_ && height == h_)) return;
    w_ = width;
    h_ = height;
    release_views();
    FB_RELEASE(swapchain_);
    FB_RELEASE(dcomp_surface_);
    if (!create_swapchain()) { active_ = false; return; }
    if (dcomp_dev_) {
        if (create_dcomp_surface() && dcomp_visual_) {
            (void)dcomp_visual_->SetContent(dcomp_surface_);
            (void)dcomp_dev_->Commit();
        } else {
            use_dcomp_ = false;
        }
    }
    FB_RELEASE(vp_);
    FB_RELEASE(vp_enum_);
    IMFMediaType *cur = nullptr;
    if (SUCCEEDED(reader_->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                                               &cur)) && cur) {
        GUID sub = {};
        (void)cur->GetGUID(FB_GUID_MF_MT_SUBTYPE, &sub);
        cur->Release();
        if (!init_video_processor(dxgi_from_mf_subtype(sub))) active_ = false;
    } else {
        active_ = false;
    }
}

bool D3d11Video::wait_for_next_frame(double target_fps, bool &stop_requested) {
    (void)target_fps;
    (void)stop_requested;
    if (!active_) return false;
    double wait_ms = next_due_ms_ - qpc_ms();
    if (wait_ms > 0.6) {
        DWORD sl = (DWORD)(wait_ms > 250.0 ? 250u : (wait_ms + 0.5));
        if (sl > 0) Sleep(sl);
        wait_ms_ += wait_ms;
    }
    return true;
}

bool D3d11Video::render_frame(const WallpaperAdjust &adj) {
    if (!active_ || !reader_ || !swapchain_) return false;

    IMFSample *sample = pending_sample_;
    pending_sample_ = nullptr;
    LONGLONG ts = first_ts_;
    if (!sample) {
        DWORD stream_idx = 0, flags = 0;
        double t0 = qpc_ms();
        HRESULT hr = reader_->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                         &stream_idx, &flags, &ts, &sample);
        decode_ms_ += qpc_ms() - t0;
        if (FAILED(hr)) return false;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            PROPVARIANT pos = {};
            pos.vt = VT_I8;
            pos.hVal.QuadPart = 0;
            (void)reader_->SetCurrentPosition(GUID_NULL, pos);
            PropVariantClear(&pos);
            FB_RELEASE(sample);
            return false;
        }
    }
    if (!sample) return false;

    // Pace to the next frame's target timestamp (100 ns ticks -> ms = /10000).
    double speed = (double)clampf(adj.speed, 0.1f, 4.0f);
    double frame_ms = 1000.0 / (src_fps_ * speed);
    if (last_ts_ >= 0 && ts > last_ts_) {
        double pts_delta = (double)(ts - last_ts_) / 10000.0 / speed;
        if (pts_delta > 1.0 && pts_delta < 1000.0) frame_ms = pts_delta;
    }
    next_due_ms_ = qpc_ms() + frame_ms;
    last_ts_ = ts;

    IMFMediaBuffer *buf = nullptr;
    ID3D11Texture2D *tex = nullptr;
    UINT subres = 0;
    bool ok = false;
    if (SUCCEEDED(sample->GetBufferByIndex(0u, &buf)) && buf) {
        IMFDXGIBuffer *dxgi_buf = nullptr;
        ID3D11VideoProcessorInputView *in_view = nullptr;
        if (SUCCEEDED(buf->QueryInterface(FB_IID_IMFDXGIBuffer,
                                          reinterpret_cast<void **>(&dxgi_buf))) && dxgi_buf) {
            if (SUCCEEDED(dxgi_buf->GetResource(IID_PPV_ARGS(&tex))) && tex) {
                (void)dxgi_buf->GetSubresourceIndex(&subres);
                in_view = get_input_view(tex, subres);
            }
            dxgi_buf->Release();
        } else if (SUCCEEDED(buf->QueryInterface(IID_PPV_ARGS(&tex))) && tex) {
            in_view = get_input_view(tex, 0u);
        }
        bool dcomp_ok = false;
        ID3D11Texture2D *surf_tex = nullptr;
        POINT surf_offset = {};
        ID3D11VideoProcessorOutputView *out_view = nullptr;
        if (use_dcomp_ && dcomp_surface_) {
            HRESULT dh = dcomp_surface_->BeginDraw(nullptr, IID_PPV_ARGS(&surf_tex), &surf_offset);
            if (SUCCEEDED(dh) && surf_tex) {
                out_view = get_surface_output_view(surf_tex);
            } else if (dh == (HRESULT)0x88990015u /* DCOMPOSITION_ERROR_SURFACE_BEING_REUSED */) {
                out_view = nullptr; // DWM still presenting previous surface; skip this frame
            } else {
                use_dcomp_ = false; // fallback to swapchain
            }
        }
        if (!use_dcomp_) out_view = get_output_view();
        if (in_view && out_view && vp_) {
            double t_setup0 = qpc_ms();
            D3D11_VIDEO_PROCESSOR_STREAM stream = {};
            stream.Enable = TRUE;
            stream.pInputSurface = in_view;

            float ox = 0.0f, oy = 0.0f, ow = (float)w_, oh = (float)h_;
            fb::compute_aligned_rect((float)src_w_, (float)src_h_, (float)w_, (float)h_,
                                     (fb::AlignMode)adj.align, &ox, &oy, &ow, &oh);
            D3D11_RECT dr = { (LONG)ox, (LONG)oy, (LONG)(ox + ow), (LONG)(oy + oh) };
            video_ctx_->VideoProcessorSetStreamDestRect(vp_, 0u, TRUE, &dr);
            if (has_mirror_ && video_ctx1_ && (adj.flip_h || adj.flip_v)) {
                video_ctx1_->VideoProcessorSetStreamMirror(vp_, 0u, TRUE,
                                                           adj.flip_h != 0, adj.flip_v != 0);
            }
            double t0 = qpc_ms();
            setup_ms_ += t0 - t_setup0;
            HRESULT hr = video_ctx_->VideoProcessorBlt(vp_, out_view, 0u, 1u, &stream);
            double t1 = qpc_ms();
            blt_ms_ += t1 - t0;
            if (SUCCEEDED(hr)) {
                if (use_dcomp_ && dcomp_surface_ && surf_tex) {
                    hr = dcomp_surface_->EndDraw();
                    dcomp_ok = SUCCEEDED(hr);
                } else {
                    hr = swapchain_->Present(1u, 0u);
                    dcomp_ok = SUCCEEDED(hr);
                }
                present_ms_ += qpc_ms() - t1;
                if (dcomp_ok) { ok = true; ++frames_; }
            }
            if (!dcomp_ok && use_dcomp_) use_dcomp_ = false;
            process_ms_ += qpc_ms() - t_setup0;
        }
        FB_RELEASE(tex);
        buf->Release();
    }
    sample->Release();
    return ok;
}

} // namespace fb

