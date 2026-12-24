#ifndef FRAME_WEBVIEW2_WIN_H
#define FRAME_WEBVIEW2_WIN_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum fb_web_status {
    FB_WEB_OK = 0,
    FB_WEB_E_INVALID_ARG = -1,
    FB_WEB_E_LOADER_MISSING = -2,
    FB_WEB_E_ENV_CREATE = -3,
    FB_WEB_E_NOT_READY = -4,
    FB_WEB_E_OUT_OF_MEMORY = -5
} fb_web_status_t;

typedef enum fb_web_memory_level {
    FB_WEB_MEM_NORMAL = 0,
    FB_WEB_MEM_LOW = 1
} fb_web_memory_level_t;

/* Slim Chromium flags kept constant across all WebView2 instances (< 520 chars!). */
#define FB_WEBVIEW2_SLIM_ARGS \
    L"--disable-background-networking " \
    L"--disable-sync " \
    L"--disable-extensions " \
    L"--disable-speech-api " \
    L"--js-flags=--max-old-space-size=64,--optimize-for-size " \
    L"--autoplay-policy=no-user-gesture-required " \
    L"--renderer-process-limit=1 " \
    L"--num-raster-threads=2 " \
    L"--force-gpu-mem-available-mb=96 " \
    L"--disk-cache-size=8388608 " \
    L"--disable-features=msWebOOUI,BackForwardCache,Prerender2,PaintHolding,SpareRendererForSitePerProcess,msEdgeSidebarV2"

typedef struct fb_webview2_host fb_webview2_host_t;

/* Lazily loads `WebView2Loader.dll` strictly when a Web wallpaper launches
 * (zero Chromium overhead for Scene/Video/Live2D/Manager!). */
fb_web_status_t fb_webview2_ensure_loaded(void);
int fb_webview2_is_loaded(void);

/* Creates a child container HWND (initially hidden until first-paint reveal!) and starts WebView2. */
fb_web_status_t fb_webview2_host_create(
    fb_webview2_host_t** out_host,
    intptr_t parent_hwnd,
    int32_t width,
    int32_t height,
    const wchar_t* user_data_dir);

/* Resizes the embedded child host HWND. */
void fb_webview2_host_resize(fb_webview2_host_t* host, int32_t width, int32_t height);

/* Reveals the hidden child host HWND strictly after first paint to eliminate white flash. */
void fb_webview2_host_reveal(fb_webview2_host_t* host);
void fb_webview2_host_hide(fb_webview2_host_t* host);

/* Sets WebView2 MemoryUsageTargetLevel (Low when paused/minimized, Normal when visible). */
fb_web_status_t fb_webview2_host_set_memory_level(fb_webview2_host_t* host, fb_web_memory_level_t level);

/* Cross-origin iframe (OOPIF) PostMessageW fallback preserving Explorer multi-select drag (#38). */
void fb_webview2_host_post_mouse(
    fb_webview2_host_t* host,
    uint32_t msg,
    int32_t x,
    int32_t y,
    uintptr_t wparam);

void fb_webview2_host_destroy(fb_webview2_host_t* host);

#ifdef __cplusplus
}
#endif

#endif /* FRAME_WEBVIEW2_WIN_H */
