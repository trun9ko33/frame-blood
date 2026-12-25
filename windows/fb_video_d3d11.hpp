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
#include <dcomp.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdint.h>

namespace fb {

struct WallpaperAdjust;

// Zero-copy D3D11VA hardware video wallpaper renderer.
// MF SourceReader -> IMFDXGIBuffer (NV12/P010/YUY2 GPU texture) ->
// ID3D11VideoProcessor (GPU YUV->RGB + scale + mirror) ->
// flip-discard DXGI swapchain on the embedded desktop HWND.
// No CPU color conversion, no CPU frame memcpy, no per-frame D2D bitmap upload.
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
    bool active() const { return active_; }
    bool hardware() const { return hardware_; }
    const char *last_error() const { return last_error_; }

    // Pace to the decoded frame cadence while keeping the message queue responsive.
    bool wait_for_next_frame(double target_fps, bool &stop_requested);

    uint64_t frames() const { return frames_; }
    double decode_ms_total() const { return decode_ms_; }
    double process_ms_total() const { return process_ms_; }
    double wait_ms_total() const { return wait_ms_; }
    uint64_t out_view_creates() const { return out_view_creates_; }
    uint64_t out_view_hits() const { return out_view_hits_; }
    uint64_t in_view_creates() const { return in_view_creates_; }
    double setup_ms_total() const { return setup_ms_; }
    double blt_ms_total() const { return blt_ms_; }
    double present_ms_total() const { return present_ms_; }

private:
    struct InputView {
        ID3D11Texture2D *tex = nullptr;
        UINT subres = 0;
        ID3D11VideoProcessorInputView *view = nullptr;
    };

    HWND hwnd_ = nullptr;
    uint32_t w_ = 0, h_ = 0;
    uint32_t src_w_ = 0, src_h_ = 0;
    double src_fps_ = 30.0;
    bool active_ = false;
    bool hardware_ = false;
    bool mf_started_ = false;
    bool has_mirror_ = false;
    char last_error_[160] = {};
    GUID subtype_ = {};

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
    IDCompositionDevice *dcomp_dev_ = nullptr;
    IDCompositionTarget *dcomp_target_ = nullptr;
    IDCompositionVisual *dcomp_visual_ = nullptr;
    IDCompositionSurface *dcomp_surface_ = nullptr;
    bool use_dcomp_ = false;
    ID3D11VideoProcessor *vp_ = nullptr;
    ID3D11VideoProcessorEnumerator *vp_enum_ = nullptr;
    struct OutView {
        ID3D11Texture2D *tex = nullptr;
        ID3D11VideoProcessorOutputView *view = nullptr;
    };
    OutView out_views_[8];
    int out_view_count_ = 0;
    IMFSample *pending_sample_ = nullptr;

    InputView input_views_[16];
    int input_view_count_ = 0;

    int64_t first_ts_ = 0;
    int64_t base_ts_ = -1;
    int64_t last_ts_ = -1;
    double base_perf_ms_ = 0.0;
    double next_due_ms_ = 0.0;

    uint64_t frames_ = 0;
    double decode_ms_ = 0.0;
    double process_ms_ = 0.0;
    double wait_ms_ = 0.0;
    double setup_ms_ = 0.0;
    double blt_ms_ = 0.0;
    double present_ms_ = 0.0;
    uint64_t out_view_creates_ = 0;
    uint64_t out_view_hits_ = 0;
    uint64_t in_view_creates_ = 0;

    bool init_d3d_and_swapchain();
    bool create_swapchain();
    bool init_dcomp();
    bool create_dcomp_surface();
    ID3D11VideoProcessorOutputView *get_surface_output_view(ID3D11Texture2D *surface_tex);
    bool init_reader(const wchar_t *path);
    bool init_video_processor(DXGI_FORMAT in_format);
    bool init_output_view();
    ID3D11VideoProcessorInputView *get_input_view(ID3D11Texture2D *tex, UINT subres);
    ID3D11VideoProcessorOutputView *get_output_view();
    void release_views();
    void release_all();
};

} // namespace fb
