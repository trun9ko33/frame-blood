// Minimal native Windows D3D12 + DirectComposition + DirectWrite + UIA manager shell header.
// Mirrors Blood's pkg/ui/win/ idioms with ZERO WebView2 / Chromium overhead.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FbUiCmdKind {
    FB_UI_CMD_ROUNDED_CARD = 0,
    FB_UI_CMD_TEXT         = 1,
    FB_UI_CMD_IMAGE        = 2,
    FB_UI_CMD_ACCENT_BAR   = 3,
    FB_UI_CMD_PROGRESS_BAR = 4,
    FB_UI_CMD_SWITCH       = 5
} FbUiCmdKind;

typedef struct FbUiDrawCmd {
    uint32_t kind;
    float    x;
    float    y;
    float    w;
    float    h;
    uint32_t color_rgba;
    uint32_t border_rgba;
    float    corner_radius;
    float    stroke_width;
    float    progress;
    uint32_t text_offset;
    uint32_t text_len;
    uint32_t image_slot;
    uint32_t flags;
} FbUiDrawCmd;

typedef struct FbUiWinHost FbUiWinHost;

FbUiWinHost *fb_ui_host_create(const wchar_t *title, uint32_t width_px, uint32_t height_px,
                               bool prefer_warp);
void         fb_ui_host_destroy(FbUiWinHost *host);
bool         fb_ui_host_resize(FbUiWinHost *host, uint32_t width_px, uint32_t height_px);
// Note: currently clears the swapchain back buffer and records `cmd_count`;
// Wave 3 binds the retained `DrawCmd` PSO and DirectWrite glyph shaping path.
bool         fb_ui_host_submit_frame(FbUiWinHost *host, const FbUiDrawCmd *cmds, uint32_t cmd_count,
                                     const uint8_t *text_utf8, uint32_t text_len,
                                     uint32_t clear_rgba);
// Note: conservative metric estimate until Wave 3 binds full IDWriteTextLayout shaping.
bool         fb_ui_host_measure_text(FbUiWinHost *host, const wchar_t *text, float size_pt,
                                     float *out_w, float *out_h);
void        *fb_ui_host_hwnd(const FbUiWinHost *host);
bool         fb_ui_host_pump(FbUiWinHost *host, bool *out_close_requested);
bool         fb_ui_host_trim_working_set(void);

#ifdef __cplusplus
}
#endif
