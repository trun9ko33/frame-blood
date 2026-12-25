#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdint.h>

namespace fb {

struct WallpaperAdjust;

// Zero-copy D3D11VA hardware video wallpaper renderer.
//
//   MF SourceReader (D3D11 device manager) -> IMFDXGIBuffer NV12/P010/YUY2 GPU texture
//   -> ID3D11VideoProcessor (YUV->RGB + colour space + scale + rotation + mirror)
//   -> flip-model DXGI swapchain on the desktop-host child window
//      (WS_EX_NOREDIRECTIONBITMAP; DirectComposition targets are top-level only and a
//       WS_EX_LAYERED child cannot display DXGI/DComp content at all).
//
// Optional GPU colour-adjust pass (brightness / contrast / saturation / hue / gamma)
// uses the precompiled SV_VertexID full-screen triangle + pixel shader in
// fb_color.hlsl / fb_color_{vs,ps}.h. Identity adjustments skip the pass entirely.
class D3d11Video {
public:
    D3d11Video() = default;
    ~D3d11Video() { close(); }
    D3d11Video(const D3d11Video &) = delete;
    D3d11Video &operator=(const D3d11Video &) = delete;

    bool open(HWND hwnd, const wchar_t *path, uint32_t width, uint32_t height,
              double fps_hint, const WallpaperAdjust &adj);
    bool render_frame(const WallpaperAdjust &adj);
    void resize(uint32_t width, uint32_t height);
    void close();

    // Pause / resume support: shift the media clock forward by the paused duration.
    void shift_clock(double delta_ms);
    bool due_reached() const;
    DWORD ms_until_due() const;

    bool active() const { return active_; }
    bool hardware() const { return hardware_; }
    const char *last_error() const { return last_error_; }

    uint64_t frames() const { return frames_; }
    double decode_ms_total() const { return decode_ms_; }
    double process_ms_total() const { return process_ms_; }
    uint64_t out_view_creates() const { return out_view_creates_; }
    uint64_t in_view_creates() const { return in_view_creates_; }
    double setup_ms_total() const { return setup_ms_; }
    double blt_ms_total() const { return blt_ms_; }
    double present_ms_total() const { return present_ms_; }
    uint64_t swapchain_frames() const { return swapchain_frames_; }
    uint64_t adjust_frames() const { return adjust_frames_; }
    uint32_t rotation_deg() const { return rotation_deg_; }
    uint32_t stream_colorspace() const { return (uint32_t)stream_cs_; }
    uint32_t output_colorspace() const { return (uint32_t)output_cs_; }

private:
    struct InputView {
        ID3D11Texture2D *tex = nullptr;
        UINT subres = 0;
        ID3D11VideoProcessorInputView *view = nullptr;
    };
    struct OutView {
        ID3D11Texture2D *tex = nullptr;
        ID3D11VideoProcessorOutputView *view = nullptr;
    };
    struct CbParams {
        float p0[4];
        float p1[4];
        float p2[4];
    };
    struct Placement {
        D3D11_RECT dst = {};
        D3D11_RECT src = {};
        bool use_src = false;
        bool fills_output = false;
    };

    HWND hwnd_ = nullptr;
    uint32_t w_ = 0, h_ = 0;
    uint32_t src_w_ = 0, src_h_ = 0;
    double src_fps_ = 30.0;
    float aspect_w_ = 0.0f, aspect_h_ = 0.0f; // display aspect (rotation + PAR applied)
    uint32_t rotation_deg_ = 0;
    DXGI_COLOR_SPACE_TYPE stream_cs_ = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    DXGI_COLOR_SPACE_TYPE output_cs_ = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    bool active_ = false;
    bool hardware_ = false;
    bool mf_started_ = false;
    bool has_mirror_ = false;
    bool has_rotation_ = false;
    bool adjust_ready_ = false;
    char last_error_[160] = {};
    GUID subtype_ = {};
    float speed_ = 1.0f;
    uint32_t mf_matrix_ = 0xFFFFFFFFu;
    uint32_t mf_range_ = 0xFFFFFFFFu;
    uint32_t mf_transfer_ = 0xFFFFFFFFu;
    uint32_t mf_primaries_ = 0xFFFFFFFFu;
    uint32_t mf_rotation_deg_ = 0u;
    uint32_t par_num_ = 1u, par_den_ = 1u;

    ID3D11Device *d3d_dev_ = nullptr;
    ID3D11DeviceContext *d3d_ctx_ = nullptr;
    ID3D11VideoDevice *video_dev_ = nullptr;
    ID3D11VideoContext *video_ctx_ = nullptr;
    ID3D11VideoContext1 *video_ctx1_ = nullptr;
    ID3D11Multithread *mt_ = nullptr;
    IMFDXGIDeviceManager *dxgi_mgr_ = nullptr;
    IMFSourceReader *reader_ = nullptr;
    IDXGIFactory2 *factory_ = nullptr;
    IDXGISwapChain1 *swapchain_ = nullptr;
    ID3D11VideoProcessor *vp_ = nullptr;
    ID3D11VideoProcessorEnumerator *vp_enum_ = nullptr;

    OutView out_views_[8];
    int out_view_count_ = 0;
    InputView input_views_[16];
    int input_view_count_ = 0;

    // Colour-adjust pass (lazy).
    ID3D11Texture2D *stage_tex_ = nullptr;
    ID3D11ShaderResourceView *stage_srv_ = nullptr;
    ID3D11RenderTargetView *back_rtv_ = nullptr;
    ID3D11Texture2D *back_rtv_tex_ = nullptr;
    ID3D11VertexShader *vs_ = nullptr;
    ID3D11PixelShader *ps_ = nullptr;
    ID3D11Buffer *cbuf_ = nullptr;
    ID3D11SamplerState *smp_ = nullptr;
    ID3D11RasterizerState *rs_ = nullptr;
    uint32_t stage_w_ = 0, stage_h_ = 0;

    IMFSample *pending_sample_ = nullptr;
    bool have_pending_ = false;
    int64_t pending_ts_ = 0;
    int64_t base_ts_ = -1;
    int64_t last_ts_ = -1;
    double base_perf_ms_ = 0.0;
    double next_due_ms_ = 0.0;
    double last_speed_ = 1.0;
    uint32_t fail_streak_ = 0;

    uint64_t frames_ = 0;
    double decode_ms_ = 0.0;
    double process_ms_ = 0.0;
    double setup_ms_ = 0.0;
    double blt_ms_ = 0.0;
    double present_ms_ = 0.0;
    uint64_t out_view_creates_ = 0;
    uint64_t in_view_creates_ = 0;
    uint64_t swapchain_frames_ = 0;
    uint64_t adjust_frames_ = 0;

    bool init_d3d_and_swapchain();
    bool create_swapchain();
    bool init_reader(const wchar_t *path);
    bool init_video_processor(DXGI_FORMAT in_format);
    bool apply_colorspace();
    bool read_next_sample();
    void compute_due();
    bool seek_zero();
    void schedule_retry(const char *why);
    bool compute_placement(int mode, Placement &out) const;
    bool crop_source_centered(float fx, float fy, D3D11_RECT &r) const;
    bool ensure_adjust_pipeline();
    bool ensure_stage_target();
    bool ensure_back_rtv();
    bool draw_color_adjust(const WallpaperAdjust &adj, const Placement &pl);
    ID3D11VideoProcessorOutputView *get_surface_output_view(ID3D11Texture2D *tex);
    ID3D11VideoProcessorInputView *get_input_view(ID3D11Texture2D *tex, UINT subres);
    void release_views();
    void release_adjust();
    void release_all();
};

} // namespace fb
