// Zero-copy D3D11VA hardware video wallpaper renderer for frame-blood.
//
//   MF SourceReader (D3D11 device manager) -> IMFDXGIBuffer NV12/P010/YUY2 GPU texture
//   -> ID3D11VideoProcessor (YUV->RGB + colour space + scale + rotation + mirror)
//   -> flip-model DXGI swapchain on the desktop-host child window (WS_EX_NOREDIRECTIONBITMAP)
//
// No CPU colour conversion, no CPU frame memcpy, no per-frame D2D upload.
// Optional GPU colour-adjust pass (brightness / contrast / saturation / hue / gamma)
// via the precompiled full-screen triangle shader in fb_color.hlsl.

#include "fb_video_d3d11.hpp"
#include "fb_ui_shared.hpp"

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <d3d11_4.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <stdio.h>
#include <string.h>

#include "fb_color_vs.h"
#include "fb_color_ps.h"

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
    0xC459A2E8u, 0x3D2Cu, 0x4E44u, {0xB1u, 0x32u, 0xFEu, 0xE5u, 0x15u, 0x6Cu, 0x7Bu, 0xB0u}
};
static const GUID FB_GUID_MF_MT_YUV_MATRIX = {
    0x3E23D450u, 0x2C75u, 0x4D25u, {0xA0u, 0x0Eu, 0xB9u, 0x16u, 0x70u, 0xD1u, 0x23u, 0x27u}
};
static const GUID FB_GUID_MF_MT_NOMINAL_RANGE = {
    0xC21B8EE5u, 0xB956u, 0x4071u, {0x8Du, 0xAFu, 0x32u, 0x5Eu, 0xDFu, 0x5Cu, 0xABu, 0x11u}
};
static const GUID FB_GUID_MF_MT_TRANSFER_FUNCTION = {
    0x5FB0FCE9u, 0xBE5Cu, 0x4935u, {0xA8u, 0x11u, 0xECu, 0x83u, 0x8Fu, 0x8Eu, 0xEDu, 0x93u}
};
static const GUID FB_GUID_MF_MT_VIDEO_PRIMARIES = {
    0xDBFBE4D7u, 0x0740u, 0x4EE0u, {0x81u, 0x92u, 0x85u, 0x0Au, 0xB0u, 0xE2u, 0x19u, 0x35u}
};
static const GUID FB_GUID_MF_MT_VIDEO_ROTATION = {
    0xC380465Du, 0x2271u, 0x428Cu, {0x9Bu, 0x83u, 0xECu, 0xEAu, 0x3Bu, 0x4Au, 0x85u, 0xC1u}
};
static const GUID FB_GUID_MF_MT_PIXEL_ASPECT_RATIO = {
    0xC6376A1Eu, 0x8D0Au, 0x4027u, {0xBEu, 0x45u, 0x6Du, 0x9Au, 0x0Au, 0xD3u, 0x9Bu, 0xB6u}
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

static const float kBackgroundRGBA[4] = {
    0x0bu / 255.0f, 0x0eu / 255.0f, 0x17u / 255.0f, 1.0f
};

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
    HRESULT hr = factory_->CreateSwapChainForHwnd(
        d3d_dev_, hwnd_, &sd, nullptr, nullptr, &swapchain_);
    if (FAILED(hr) || !swapchain_) {
        snprintf(last_error_, sizeof(last_error_), "CreateSwapChainForHwnd hr=0x%08lx",
                 (unsigned long)hr);
        return false;
    }
    return true;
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
    return create_swapchain();
}

ID3D11VideoProcessorOutputView *D3d11Video::get_surface_output_view(ID3D11Texture2D *tex) {
    if (!tex || !video_dev_ || !vp_enum_) return nullptr;
    for (int i = 0; i < out_view_count_; ++i) {
        if (out_views_[i].tex == tex) return out_views_[i].view;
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
    HRESULT hr = video_dev_->CreateVideoProcessorInputView(tex, vp_enum_, &ivd, &view);
    if (FAILED(hr)) {
        snprintf(last_error_, sizeof(last_error_),
                 "CreateVideoProcessorInputView hr=0x%08lx", (unsigned long)hr);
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

bool D3d11Video::apply_colorspace() {
    // MF reports the container/bitstream colour description when present (VUI for H.264 etc.).
    // Untagged content follows the usual player heuristic: BT.709 for HD, BT.601 for SD.
    const bool p2020 = (mf_primaries_ == 9u /* BT2020 */) || (mf_matrix_ == 4u) || (mf_matrix_ == 5u);
    const bool hdr_pq = (mf_transfer_ == 15u /* SMPTE 2084 */);
    const bool hdr_hlg = (mf_transfer_ == 16u /* HLG */);
    const bool full_range = (mf_range_ == 2u /* MFNominalRange_Wide = 0..255 */);
    const bool bt601 = !p2020 &&
        ((mf_matrix_ == 2u /* BT601 */) ||
         (mf_matrix_ == 0xFFFFFFFFu && src_h_ < 720u));

    if (hdr_pq) {
        stream_cs_ = DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020;
    } else if (hdr_hlg) {
        stream_cs_ = DXGI_COLOR_SPACE_YCBCR_STUDIO_GHLG_TOPLEFT_P2020;
    } else if (p2020) {
        stream_cs_ = full_range ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020
                                : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020;
    } else if (bt601) {
        stream_cs_ = full_range ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601
                                : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601;
    } else {
        stream_cs_ = full_range ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709
                                : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
    }
    // The desktop swapchain is always SDR full-range sRGB.
    output_cs_ = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;

    if (video_ctx1_) {
        video_ctx1_->VideoProcessorSetStreamColorSpace1(vp_, 0u, stream_cs_);
        video_ctx1_->VideoProcessorSetOutputColorSpace1(vp_, output_cs_);
        return true;
    }

    // Windows 8.x fallback without ID3D11VideoContext1.
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE in_cs = {};
    in_cs.Usage = 0u;                                   // playback
    in_cs.RGB_Range = 0u;                               // full (unused for YCbCr input)
    in_cs.YCbCr_Matrix = bt601 ? 0u : 1u;               // 0 = BT.601, 1 = BT.709
    in_cs.YCbCr_xvYCC = 0u;
    in_cs.Nominal_Range = full_range ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                                     : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    video_ctx_->VideoProcessorSetStreamColorSpace(vp_, 0u, &in_cs);

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE out_cs = {};
    out_cs.RGB_Range = 0u;                              // full-range RGB output
    out_cs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
    video_ctx_->VideoProcessorSetOutputColorSpace(vp_, &out_cs);
    return true;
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
        has_rotation_ = (caps.FeatureCaps & D3D11_VIDEO_PROCESSOR_FEATURE_CAPS_ROTATION) != 0;
    }

    // Container rotation (degrees the content must be turned clockwise for display).
    rotation_deg_ = 0;
    if (has_rotation_ &&
        (mf_rotation_deg_ == 90u || mf_rotation_deg_ == 180u || mf_rotation_deg_ == 270u)) {
        rotation_deg_ = mf_rotation_deg_;
        D3D11_VIDEO_PROCESSOR_ROTATION rot =
            (rotation_deg_ == 90u) ? D3D11_VIDEO_PROCESSOR_ROTATION_90 :
            (rotation_deg_ == 180u) ? D3D11_VIDEO_PROCESSOR_ROTATION_180 :
                                      D3D11_VIDEO_PROCESSOR_ROTATION_270;
        video_ctx_->VideoProcessorSetStreamRotation(vp_, 0u, TRUE, rot);
    }

    // Display aspect used for Fill / Fit / Center alignment (rotation + pixel aspect ratio).
    float disp_w = (float)src_w_;
    float disp_h = (float)src_h_;
    if (par_num_ > 0u && par_den_ > 0u && par_num_ != par_den_) {
        disp_w *= (float)par_num_ / (float)par_den_;
    }
    const bool swap_dims = (rotation_deg_ == 90u || rotation_deg_ == 270u);
    aspect_w_ = swap_dims ? disp_h : disp_w;
    aspect_h_ = swap_dims ? disp_w : disp_h;

    // Explicit progressive input and no driver auto-processing (denoise / sharpen).
    video_ctx_->VideoProcessorSetStreamFrameFormat(vp_, 0u, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    video_ctx_->VideoProcessorSetStreamAutoProcessingMode(vp_, 0u, FALSE);

    // Letterbox / pillarbox background matches the D2D host clear colour (0x0b0e17).
    D3D11_VIDEO_COLOR bg = {};
    bg.RGBA.R = kBackgroundRGBA[0];
    bg.RGBA.G = kBackgroundRGBA[1];
    bg.RGBA.B = kBackgroundRGBA[2];
    bg.RGBA.A = 1.0f;
    video_ctx_->VideoProcessorSetOutputBackgroundColor(vp_, FALSE, &bg);
    return apply_colorspace();
}

bool D3d11Video::init_reader(const wchar_t *path) {
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET))) {
        snprintf(last_error_, sizeof(last_error_), "MFStartup failed");
        return false;
    }
    mf_started_ = true;

    mf_matrix_ = 0xFFFFFFFFu;
    mf_range_ = 0xFFFFFFFFu;
    mf_transfer_ = 0xFFFFFFFFu;
    mf_primaries_ = 0xFFFFFFFFu;
    mf_rotation_deg_ = 0u;
    par_num_ = 1u;
    par_den_ = 1u;

    IMFAttributes *attrs = nullptr;
    if (FAILED(MFCreateAttributes(&attrs, 4u))) return false;
    (void)attrs->SetUINT32(FB_GUID_MF_READWRITE_ENABLE_HW, TRUE);

    if (SUCCEEDED(MFCreateDXGIDeviceManager(&s_reset_token, &dxgi_mgr_)) && dxgi_mgr_) {
        if (SUCCEEDED(dxgi_mgr_->ResetDevice(d3d_dev_, s_reset_token))) {
            (void)attrs->SetUnknown(FB_GUID_MF_SOURCE_READER_D3D_MGR, dxgi_mgr_);
        } else {
            FB_RELEASE(dxgi_mgr_);
        }
    }

    HRESULT hr = MFCreateSourceReaderFromURL(path, attrs, &reader_);
    attrs->Release();
    if (FAILED(hr) || !reader_) {
        snprintf(last_error_, sizeof(last_error_), "MFCreateSourceReaderFromURL hr=0x%08lx",
                 (unsigned long)hr);
        return false;
    }

    (void)reader_->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    (void)reader_->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);

    // Force uncompressed hardware-decoder output (the native H.264 subtype is compressed).
    // D3D11VA hands back NV12 directly as an IMFDXGIBuffer GPU texture and the VideoProcessor
    // performs the YUV->RGB conversion on the GPU.
    static const GUID *kCandidates[] = {
        &FB_GUID_MFVideoFormat_NV12, &FB_GUID_MFVideoFormat_P010,
        &FB_GUID_MFVideoFormat_YUY2
    };
    IMFMediaType *want = nullptr;
    if (SUCCEEDED(MFCreateMediaType(&want)) && want) {
        (void)want->SetGUID(FB_GUID_MF_MT_MAJOR_TYPE, FB_GUID_MFMediaType_Video);
        (void)want->SetGUID(FB_GUID_MF_MT_SUBTYPE, FB_GUID_MFVideoFormat_NV12);
        hr = reader_->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, want);
        want->Release();
    }
    if (FAILED(hr)) {
        for (size_t i = 1; i < sizeof(kCandidates) / sizeof(kCandidates[0]); ++i) {
            IMFMediaType *alt = nullptr;
            if (SUCCEEDED(MFCreateMediaType(&alt)) && alt) {
                (void)alt->SetGUID(FB_GUID_MF_MT_MAJOR_TYPE, FB_GUID_MFMediaType_Video);
                (void)alt->SetGUID(FB_GUID_MF_MT_SUBTYPE, *kCandidates[i]);
                hr = reader_->SetCurrentMediaType(
                    (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, alt);
                alt->Release();
                if (SUCCEEDED(hr)) break;
            }
        }
    }
    if (FAILED(hr)) {
        snprintf(last_error_, sizeof(last_error_), "SetCurrentMediaType(NV12) hr=0x%08lx",
                 (unsigned long)hr);
        return false;
    }

    IMFMediaType *actual = nullptr;
    if (FAILED(reader_->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                                            &actual)) || !actual) {
        snprintf(last_error_, sizeof(last_error_), "GetCurrentMediaType failed");
        return false;
    }
    GUID sub = {};
    (void)actual->GetGUID(FB_GUID_MF_MT_SUBTYPE, &sub);
    MFGetAttributeSize(actual, FB_GUID_MF_MT_FRAME_SIZE, &src_w_, &src_h_);
    UINT32 num = 30, den = 1;
    if (SUCCEEDED(MFGetAttributeRatio(actual, FB_GUID_MF_MT_FRAME_RATE, &num, &den)) &&
        num > 0 && den > 0) {
        src_fps_ = (double)num / (double)den;
        if (src_fps_ < 1.0 || src_fps_ > 240.0) src_fps_ = 30.0;
    }
    UINT32 v = 0;
    if (SUCCEEDED(actual->GetUINT32(FB_GUID_MF_MT_YUV_MATRIX, &v))) mf_matrix_ = v;
    if (SUCCEEDED(actual->GetUINT32(FB_GUID_MF_MT_NOMINAL_RANGE, &v))) mf_range_ = v;
    if (SUCCEEDED(actual->GetUINT32(FB_GUID_MF_MT_TRANSFER_FUNCTION, &v))) mf_transfer_ = v;
    if (SUCCEEDED(actual->GetUINT32(FB_GUID_MF_MT_VIDEO_PRIMARIES, &v))) mf_primaries_ = v;
    if (SUCCEEDED(actual->GetUINT32(FB_GUID_MF_MT_VIDEO_ROTATION, &v))) mf_rotation_deg_ = v;
    UINT64 par = 0;
    if (SUCCEEDED(actual->GetUINT64(FB_GUID_MF_MT_PIXEL_ASPECT_RATIO, &par))) {
        const UINT32 pn = (UINT32)(par >> 32);
        const UINT32 pd = (UINT32)(par & 0xFFFFFFFFu);
        if (pn > 0u && pd > 0u) { par_num_ = pn; par_den_ = pd; }
    }
    subtype_ = sub;
    actual->Release();

    if (src_w_ == 0u || src_h_ == 0u) {
        snprintf(last_error_, sizeof(last_error_), "no frame size");
        return false;
    }
    return init_video_processor(dxgi_from_mf_subtype(sub));
}

bool D3d11Video::ensure_adjust_pipeline() {
    if (adjust_ready_) return true;
    if (FAILED(d3d_dev_->CreateVertexShader(kFbColorVS, sizeof(kFbColorVS), nullptr, &vs_)) ||
        !vs_) return false;
    if (FAILED(d3d_dev_->CreatePixelShader(kFbColorPS, sizeof(kFbColorPS), nullptr, &ps_)) ||
        !ps_) return false;

    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = (UINT)sizeof(CbParams);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(d3d_dev_->CreateBuffer(&bd, nullptr, &cbuf_)) || !cbuf_) return false;

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(d3d_dev_->CreateSamplerState(&sd, &smp_)) || !smp_) return false;

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    if (FAILED(d3d_dev_->CreateRasterizerState(&rd, &rs_)) || !rs_) return false;

    adjust_ready_ = true;
    return true;
}

bool D3d11Video::ensure_stage_target() {
    if (stage_tex_ && stage_srv_ && stage_w_ == w_ && stage_h_ == h_) return true;
    FB_RELEASE(stage_srv_);
    FB_RELEASE(stage_tex_);
    stage_w_ = 0u;
    stage_h_ = 0u;

    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w_;
    td.Height = h_;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(d3d_dev_->CreateTexture2D(&td, nullptr, &stage_tex_)) || !stage_tex_) return false;
    if (FAILED(d3d_dev_->CreateShaderResourceView(stage_tex_, nullptr, &stage_srv_)) ||
        !stage_srv_) return false;
    stage_w_ = w_;
    stage_h_ = h_;
    return true;
}

bool D3d11Video::ensure_back_rtv() {
    ID3D11Texture2D *back = nullptr;
    if (FAILED(swapchain_->GetBuffer(0u, IID_PPV_ARGS(&back))) || !back) return false;
    if (back != back_rtv_tex_ || !back_rtv_) {
        FB_RELEASE(back_rtv_);
        FB_RELEASE(back_rtv_tex_);
        HRESULT hr = d3d_dev_->CreateRenderTargetView(back, nullptr, &back_rtv_);
        if (FAILED(hr) || !back_rtv_) {
            back->Release();
            return false;
        }
        back_rtv_tex_ = back; // keeps a reference
    } else {
        back->Release();
    }
    return true;
}

bool D3d11Video::draw_color_adjust(const WallpaperAdjust &adj, const Placement &pl) {
    if (!adjust_ready_ || !stage_srv_ || !back_rtv_) return false;

    const float x0 = (float)pl.dst.left;
    const float y0 = (float)pl.dst.top;
    const float dw = (float)(pl.dst.right - pl.dst.left);
    const float dh = (float)(pl.dst.bottom - pl.dst.top);
    if (dw < 1.0f || dh < 1.0f) return false;

    CbParams p = {};
    p.p0[0] = adj.brightness;
    p.p0[1] = adj.contrast;
    p.p0[2] = adj.saturation;
    p.p0[3] = 1.0f / fb::clampf(adj.gamma, 0.3f, 3.0f);
    p.p1[0] = cosf(adj.hue_deg * 3.14159265f / 180.0f);
    p.p1[1] = sinf(adj.hue_deg * 3.14159265f / 180.0f);
    p.p1[2] = fabsf(adj.hue_deg) >= 1.0f ? 1.0f : 0.0f;
    p.p1[3] = 0.0f;
    // Only the video destination region is colour-adjusted; letterbox bars keep the clear colour.
    p.p2[0] = x0 / (float)w_;
    p.p2[1] = y0 / (float)h_;
    p.p2[2] = dw / (float)w_;
    p.p2[3] = dh / (float)h_;
    d3d_ctx_->UpdateSubresource(cbuf_, 0u, nullptr, &p, 0u, 0u);

    ID3D11RenderTargetView *rtv = back_rtv_;
    d3d_ctx_->OMSetRenderTargets(1u, &rtv, nullptr);
    D3D11_VIEWPORT vp = { x0, y0, dw, dh, 0.0f, 1.0f };
    d3d_ctx_->RSSetViewports(1u, &vp);
    d3d_ctx_->RSSetState(rs_);
    d3d_ctx_->IASetInputLayout(nullptr);
    d3d_ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    d3d_ctx_->VSSetShader(vs_, nullptr, 0u);

    ID3D11Buffer *cb = cbuf_;
    ID3D11ShaderResourceView *srv = stage_srv_;
    ID3D11SamplerState *smp = smp_;
    d3d_ctx_->PSSetConstantBuffers(0u, 1u, &cb);
    d3d_ctx_->PSSetShaderResources(0u, 1u, &srv);
    d3d_ctx_->PSSetSamplers(0u, 1u, &smp);
    d3d_ctx_->PSSetShader(ps_, nullptr, 0u);
    d3d_ctx_->Draw(3u, 0u);

    // Unbind so the VideoProcessor can write stage_tex_ again next frame.
    ID3D11ShaderResourceView *null_srv = nullptr;
    d3d_ctx_->PSSetShaderResources(0u, 1u, &null_srv);
    d3d_ctx_->OMSetRenderTargets(0u, nullptr, nullptr);
    return true;
}

bool D3d11Video::seek_zero() {
    PROPVARIANT pos = {};
    pos.vt = VT_I8;
    pos.hVal.QuadPart = 0;
    HRESULT hr = reader_->SetCurrentPosition(GUID_NULL, pos);
    PropVariantClear(&pos);
    if (FAILED(hr)) return false;
    base_ts_ = -1;
    last_ts_ = -1;
    return true;
}

void D3d11Video::schedule_retry(const char *why) {
    snprintf(last_error_, sizeof(last_error_), "%s", why ? why : "decode error");
    ++fail_streak_;
    if (fail_streak_ > 0u && (fail_streak_ % 20u) == 0u) (void)seek_zero();
    next_due_ms_ = qpc_ms() + (fail_streak_ > 40u ? 250.0 : 50.0);
}

void D3d11Video::compute_due() {
    if (!have_pending_) return;
    const double now = qpc_ms();
    const double speed = (double)fb::clampf(speed_, 0.1f, 4.0f);
    bool rebase = (base_ts_ < 0) || (pending_ts_ < last_ts_) || (fabs(speed - last_speed_) > 1e-6);
    if (rebase) {
        base_ts_ = pending_ts_;
        base_perf_ms_ = now;
        last_speed_ = speed;
    }
    last_ts_ = pending_ts_;
    double due = base_perf_ms_ + (double)(pending_ts_ - base_ts_) / 10000.0 / speed;
    if (due < now - 200.0 || due > now + 5000.0) {
        // Paused / suspended / timestamp discontinuity: resynchronise the media clock.
        base_ts_ = pending_ts_;
        base_perf_ms_ = now;
        due = now;
    }
    next_due_ms_ = due;
}

bool D3d11Video::read_next_sample() {
    for (int attempt = 0; attempt < 2; ++attempt) {
        DWORD stream_idx = 0, flags = 0;
        LONGLONG ts = 0;
        IMFSample *s = nullptr;
        const double t0 = qpc_ms();
        HRESULT hr = reader_->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                         &stream_idx, &flags, &ts, &s);
        decode_ms_ += qpc_ms() - t0;
        if (FAILED(hr)) {
            schedule_retry("ReadSample failed");
            return false;
        }
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0u) {
            FB_RELEASE(s);
            if (attempt == 0 && seek_zero()) continue; // loop playback
            schedule_retry("EOF loop failed");
            return false;
        }
        if (!s) {
            schedule_retry("no sample (stream gap)");
            return false;
        }
        pending_sample_ = s;
        pending_ts_ = (int64_t)ts;
        have_pending_ = true;
        fail_streak_ = 0u;
        compute_due();
        return true;
    }
    return false;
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

void D3d11Video::release_adjust() {
    FB_RELEASE(stage_srv_);
    FB_RELEASE(stage_tex_);
    FB_RELEASE(back_rtv_);
    FB_RELEASE(back_rtv_tex_);
    FB_RELEASE(vs_);
    FB_RELEASE(ps_);
    FB_RELEASE(cbuf_);
    FB_RELEASE(smp_);
    FB_RELEASE(rs_);
    stage_w_ = 0u;
    stage_h_ = 0u;
    adjust_ready_ = false;
}

void D3d11Video::release_all() {
    release_views();
    release_adjust();
    FB_RELEASE(pending_sample_);
    have_pending_ = false;
    FB_RELEASE(vp_);
    FB_RELEASE(vp_enum_);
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
    fail_streak_ = 0u;
    active_ = false;
    hardware_ = false;
}

void D3d11Video::close() {
    if (dxgi_mgr_) (void)dxgi_mgr_->ResetDevice(nullptr, 0u);
    release_all();
    if (mf_started_) { MFShutdown(); mf_started_ = false; }
}

bool D3d11Video::open(HWND hwnd, const wchar_t *path, uint32_t width, uint32_t height,
                      double fps_hint, const WallpaperAdjust & /*adj*/) {
    hwnd_ = hwnd;
    w_ = width > 0 ? width : 1u;
    h_ = height > 0 ? height : 1u;
    speed_ = 1.0f;
    src_fps_ = fps_hint > 0.0 ? fps_hint : 30.0;

    if (!init_d3d_and_swapchain()) { close(); return false; }
    if (!init_reader(path)) { close(); return false; }

    // Probe the first decoded sample: require a real DXGI GPU surface (D3D11VA path).
    // If MF fell back to CPU RGB32, fail cleanly so the worker uses its legacy decoder.
    DWORD stream_idx = 0, flags = 0;
    LONGLONG ts = 0;
    IMFSample *sample = nullptr;
    HRESULT hr = reader_->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                     &stream_idx, &flags, &ts, &sample);
    if (FAILED(hr) || !sample) {
        snprintf(last_error_, sizeof(last_error_), "first ReadSample failed hr=0x%08lx",
                 (unsigned long)hr);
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
            if (SUCCEEDED(dxgi_buf->GetResource(IID_PPV_ARGS(&tex))) && tex) {
                gpu = true;
                tex->Release();
            }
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
    pending_ts_ = (int64_t)ts;
    have_pending_ = true;
    base_ts_ = -1;
    last_ts_ = -1;
    last_speed_ = 1.0;
    compute_due(); // first frame is due immediately
    hardware_ = true;
    active_ = true;
    return true;
}

void D3d11Video::resize(uint32_t width, uint32_t height) {
    if (!active_ || (width == w_ && height == h_)) return;
    if (width == 0u) width = 1u;
    if (height == 0u) height = 1u;
    w_ = width;
    h_ = height;

    release_views();
    FB_RELEASE(back_rtv_);
    FB_RELEASE(back_rtv_tex_);
    FB_RELEASE(swapchain_);
    if (!create_swapchain()) { active_ = false; return; }

    FB_RELEASE(vp_);
    FB_RELEASE(vp_enum_);
    if (!init_video_processor(dxgi_from_mf_subtype(subtype_))) active_ = false;
}

void D3d11Video::shift_clock(double delta_ms) {
    if (delta_ms <= 0.0) return;
    base_perf_ms_ += delta_ms;
    next_due_ms_ += delta_ms;
}

bool D3d11Video::due_reached() const {
    return qpc_ms() >= next_due_ms_;
}

DWORD D3d11Video::ms_until_due() const {
    const double d = next_due_ms_ - qpc_ms();
    if (d <= 0.0) return 0u;
    if (d > 250.0) return 250u; // wake periodically for state-file polling / shutdown
    return (DWORD)(d + 0.999);
}

bool D3d11Video::crop_source_centered(float fx, float fy, D3D11_RECT &r) const {
    if (fx > 0.999f && fy > 0.999f) return false;
    fx = fb::clampf(fx, 0.0005f, 1.0f);
    fy = fb::clampf(fy, 0.0005f, 1.0f);
    // Fractions are expressed in display space (after rotation); map back to input pixels.
    const bool swap_dims = (rotation_deg_ == 90u || rotation_deg_ == 270u);
    const float cw = (float)src_w_ * (swap_dims ? fy : fx);
    const float ch = (float)src_h_ * (swap_dims ? fx : fy);
    int cw_i = (int)lroundf(cw);
    int ch_i = (int)lroundf(ch);
    // 4:2:0 chroma needs even-aligned crop boxes.
    cw_i &= ~1;
    ch_i &= ~1;
    const int iw = (int)src_w_ & ~1;
    const int ih = (int)src_h_ & ~1;
    if (cw_i < 2) cw_i = 2;
    if (ch_i < 2) ch_i = 2;
    if (cw_i > iw) cw_i = iw;
    if (ch_i > ih) ch_i = ih;
    int left = (iw - cw_i) / 2;
    int top = (ih - ch_i) / 2;
    left &= ~1;
    top &= ~1;
    r.left = left;
    r.top = top;
    r.right = left + cw_i;
    r.bottom = top + ch_i;
    return true;
}

bool D3d11Video::compute_placement(int mode, Placement &out) const {
    out = Placement{};
    out.dst = { 0, 0, (LONG)w_, (LONG)h_ };
    const float dw = (float)w_;
    const float dh = (float)h_;
    const float aw = aspect_w_ > 0.0f ? aspect_w_ : dw;
    const float ah = aspect_h_ > 0.0f ? aspect_h_ : dh;

    if (mode == (int)AlignMode::Stretch) {
        out.fills_output = true;
        return true;
    }

    if (mode == (int)AlignMode::Fill) {
        const float sc = (dw / aw > dh / ah) ? (dw / aw) : (dh / ah);
        const float fx = dw / (aw * sc);
        const float fy = dh / (ah * sc);
        // Crop the source to the destination aspect instead of overhanging the output
        // surface (VideoProcessorBlt rejects destination rects outside the render target).
        out.use_src = crop_source_centered(fx, fy, out.src);
        out.fills_output = true;
        return true;
    }

    if (mode == (int)AlignMode::Center) {
        const float vw = (aw < dw) ? aw : dw;
        const float vh = (ah < dh) ? ah : dh;
        const float fx = vw / aw;
        const float fy = vh / ah;
        out.use_src = crop_source_centered(fx, fy, out.src);
        const LONG x0 = (LONG)lroundf((dw - vw) * 0.5f);
        const LONG y0 = (LONG)lroundf((dh - vh) * 0.5f);
        const LONG x1 = x0 + (LONG)lroundf(vw);
        const LONG y1 = y0 + (LONG)lroundf(vh);
        out.dst = { x0, y0, x1, y1 };
        out.fills_output = (x0 <= 0 && y0 <= 0 && x1 >= (LONG)w_ && y1 >= (LONG)h_);
    } else {
        // Fit: letterbox / pillarbox inside the output.
        const float sc = (dw / aw < dh / ah) ? (dw / aw) : (dh / ah);
        const float ow = aw * sc;
        const float oh = ah * sc;
        LONG x0 = (LONG)lroundf((dw - ow) * 0.5f);
        LONG y0 = (LONG)lroundf((dh - oh) * 0.5f);
        LONG x1 = x0 + (LONG)lroundf(ow);
        LONG y1 = y0 + (LONG)lroundf(oh);
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > (LONG)w_) x1 = (LONG)w_;
        if (y1 > (LONG)h_) y1 = (LONG)h_;
        if (x1 - x0 < 2) x1 = x0 + 2;
        if (y1 - y0 < 2) y1 = y0 + 2;
        if (x1 > (LONG)w_) x1 = (LONG)w_;
        if (y1 > (LONG)h_) y1 = (LONG)h_;
        out.dst = { x0, y0, x1, y1 };
        out.fills_output = (x0 <= 0 && y0 <= 0 && x1 >= (LONG)w_ && y1 >= (LONG)h_);
    }
    return true;
}

bool D3d11Video::render_frame(const WallpaperAdjust &adj) {
    if (!active_ || !reader_ || !swapchain_) return false;
    speed_ = fb::clampf(adj.speed, 0.1f, 4.0f);

    if (!have_pending_ && !read_next_sample()) return false;

    IMFSample *sample = pending_sample_;
    pending_sample_ = nullptr;
    have_pending_ = false;

    double t_proc0 = qpc_ms();
    IMFMediaBuffer *buf = nullptr;
    if (SUCCEEDED(sample->GetBufferByIndex(0u, &buf)) && buf) {
        IMFDXGIBuffer *dxgi_buf = nullptr;
        ID3D11Texture2D *in_tex = nullptr;
        ID3D11VideoProcessorInputView *in_view = nullptr;
        UINT subres = 0;
        if (SUCCEEDED(buf->QueryInterface(FB_IID_IMFDXGIBuffer,
                                          reinterpret_cast<void **>(&dxgi_buf))) && dxgi_buf) {
            if (SUCCEEDED(dxgi_buf->GetResource(IID_PPV_ARGS(&in_tex))) && in_tex) {
                (void)dxgi_buf->GetSubresourceIndex(&subres);
                in_view = get_input_view(in_tex, subres);
            }
            dxgi_buf->Release();
        } else if (SUCCEEDED(buf->QueryInterface(IID_PPV_ARGS(&in_tex))) && in_tex) {
            in_view = get_input_view(in_tex, 0u);
        }

        if (in_view && vp_) {
            Placement pl;
            compute_placement(adj.align, pl);
            const bool fills_output = pl.fills_output;

            const bool want_adjust = !fb::is_adjust_identity(adj);
            bool use_adjust = want_adjust && ensure_adjust_pipeline() &&
                              ensure_stage_target() && ensure_back_rtv();

            ID3D11VideoProcessorOutputView *out_view = nullptr;
            if (use_adjust) {
                if (!fills_output && ensure_back_rtv()) {
                    d3d_ctx_->ClearRenderTargetView(back_rtv_, kBackgroundRGBA);
                }
                out_view = get_surface_output_view(stage_tex_);
            } else {
                if (!fills_output && ensure_back_rtv()) {
                    d3d_ctx_->ClearRenderTargetView(back_rtv_, kBackgroundRGBA);
                }
                ID3D11Texture2D *back = nullptr;
                if (SUCCEEDED(swapchain_->GetBuffer(0u, IID_PPV_ARGS(&back))) && back) {
                    out_view = get_surface_output_view(back);
                    back->Release();
                }
            }

            if (out_view) {
                double t_setup0 = qpc_ms();
                D3D11_VIDEO_PROCESSOR_STREAM stream = {};
                stream.Enable = TRUE;
                stream.pInputSurface = in_view;

                video_ctx_->VideoProcessorSetStreamDestRect(vp_, 0u, TRUE, &pl.dst);
                D3D11_RECT full_src = { 0, 0, (LONG)src_w_, (LONG)src_h_ };
                if (pl.use_src) {
                    video_ctx_->VideoProcessorSetStreamSourceRect(vp_, 0u, TRUE, &pl.src);
                } else {
                    video_ctx_->VideoProcessorSetStreamSourceRect(vp_, 0u, FALSE, &full_src);
                }
                if (has_mirror_ && video_ctx1_) {
                    // Always set (TRUE enables mirror with the given flags; both false disables).
                    video_ctx1_->VideoProcessorSetStreamMirror(vp_, 0u, TRUE,
                                                               adj.flip_h != 0, adj.flip_v != 0);
                }
                double t0 = qpc_ms();
                setup_ms_ += t0 - t_setup0;
                HRESULT hr = video_ctx_->VideoProcessorBlt(vp_, out_view, 0u, 1u, &stream);
                double t1 = qpc_ms();
                blt_ms_ += t1 - t0;
                if (SUCCEEDED(hr)) {
                    bool ok = true;
                    if (use_adjust) {
                        ok = draw_color_adjust(adj, pl);
                        if (ok) ++adjust_frames_;
                        else use_adjust = false;
                    }
                    if (ok) {
                        hr = swapchain_->Present(1u, 0u);
                        present_ms_ += qpc_ms() - t1;
                        if (SUCCEEDED(hr)) {
                            ++swapchain_frames_;
                            ++frames_;
                        } else if (hr == DXGI_STATUS_OCCLUDED) {
                            // Window fully occluded: nothing to present; retry shortly.
                            next_due_ms_ = qpc_ms() + 16.0;
                        } else {
                            schedule_retry("Present failed");
                        }
                    }
                } else {
                    char why[64];
                    snprintf(why, sizeof(why), "VideoProcessorBlt hr=0x%08lx", (unsigned long)hr);
                    schedule_retry(why);
                }
            } else {
                schedule_retry("no VPP output view");
            }
        }
        FB_RELEASE(in_tex);
        buf->Release();
    }
    sample->Release();
    process_ms_ += qpc_ms() - t_proc0;

    // Prefetch the next sample so the next wait sleeps until its presentation timestamp.
    if (fail_streak_ == 0u) (void)read_next_sample();
    return true;
}

} // namespace fb
