#ifndef FRAME_VIDEO_WIN_H
#define FRAME_VIDEO_WIN_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum fb_video_status {
    FB_VIDEO_OK = 0,
    FB_VIDEO_E_INVALID_ARG = -1,
    FB_VIDEO_E_MF_INIT = -2,
    FB_VIDEO_E_D3D = -3,
    FB_VIDEO_E_OPEN = -4,
    FB_VIDEO_E_FORMAT = -5,
    FB_VIDEO_E_MPV_MISSING = -6,
    FB_VIDEO_E_MPV_INIT = -7,
    FB_VIDEO_E_OUT_OF_MEMORY = -8
} fb_video_status_t;

typedef struct fb_video_tone_cfg {
    float brightness;   /* 0.0..2.0 (1.0 default) */
    float contrast;     /* 0.0..2.0 (1.0 default) */
    float saturation;   /* 0.0..2.0 (1.0 default) */
    float hue_deg;      /* -180..180 (0.0 default) */
    float gamma;        /* 0.25..2.5 (1.0 default) */
    int flip_x;
    int flip_y;
    int high_quality;   /* 0 = bilinear + dither-depth=no (#82), 1 = spline36/mitchell */
    int muted;
    float volume;       /* 0..100 */
    float speed;        /* 0.25..2.0 */
} fb_video_tone_cfg_t;

/* --- Primary Windows Media Foundation + DXVA/D3D11 -> D3D12 NT shared texture backend --- */
typedef struct fb_mf_player fb_mf_player_t;

/* Creates a Media Foundation source reader bound to caller's D3D11 device + optional D3D12 interop device.
 * Strictly stop-screensaver=no safe (never calls SetThreadExecutionState). */
fb_video_status_t fb_mf_player_open(
    fb_mf_player_t** out_player,
    const wchar_t* url_or_path,
    void* d3d11_device_ptr,
    void* d3d12_device_ptr);

/* Decodes the next video frame into the D3D11 shared texture (zero CPU readback).
 * Sets *out_eof=1 on end-of-stream so caller can seek to 0 for seamless looping. */
fb_video_status_t fb_mf_player_read_frame(
    fb_mf_player_t* player,
    int64_t* out_timestamp_100ns,
    int* out_eof);

/* Returns the NT shared HANDLE created from the D3D11 texture (for D3D12 OpenSharedHandle interop). */
void* fb_mf_player_shared_nt_handle(const fb_mf_player_t* player);
/* Returns the opened ID3D12Resource* (when a D3D12 device was supplied). */
void* fb_mf_player_d3d12_resource(const fb_mf_player_t* player);
fb_video_status_t fb_mf_player_seek_zero(fb_mf_player_t* player);
void fb_mf_player_get_size(const fb_mf_player_t* player, uint32_t* out_w, uint32_t* out_h);
void fb_mf_player_close(fb_mf_player_t* player);

/* --- Optional dynamic LoadLibraryW(L"libmpv-2.dll") fallback (zero hard PE import!) --- */
typedef struct fb_mpv_player fb_mpv_player_t;

int fb_mpv_is_available(void);
fb_video_status_t fb_mpv_player_open(
    fb_mpv_player_t** out_player,
    intptr_t hwnd,
    const fb_video_tone_cfg_t* cfg,
    uint32_t compose_w,
    uint32_t compose_h);
fb_video_status_t fb_mpv_player_load(fb_mpv_player_t* player, const char* utf8_path_or_url);
fb_video_status_t fb_mpv_player_set_paused(fb_mpv_player_t* player, int paused);
fb_video_status_t fb_mpv_player_set_muted(fb_mpv_player_t* player, int muted);
/* Queries `vo-configured` property to confirm video output readiness. */
int fb_mpv_player_is_vo_configured(fb_mpv_player_t* player);
int fb_mpv_player_get_time_pos(fb_mpv_player_t* player, double* out_pos_sec);
void fb_mpv_player_close(fb_mpv_player_t* player);

#ifdef __cplusplus
}
#endif

#endif /* FRAME_VIDEO_WIN_H */
