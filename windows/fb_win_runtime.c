// Role-scoped Windows x64 C23 runtime glue for frame-blood.
//
// Keeps all 7 clean-room Windows C23 shim modules linked and reachable under
// /OPT:REF /OPT:SAFEICF without bloating frame-blood-tools.exe with GUI/media DLLs:
//   - FB_ROLE_TOOLS  : 0 Win32/GUI/media shims (pure console CLI)
//   - FB_ROLE_WORKER : 5 shims (d3d12_renderer, wasapi_smtc, video_win, webview2_win, desktop_win)
//   - FB_ROLE_UI     : 3 shims (desktop_win, winhttp_win, ui_win_host)
//
// Together, frame-blood-worker.exe and frame-blood-ui.exe bundle all 7/7 C23 shims
// and all 117 fb_* entry points with zero hard imports of libmpv-2.dll or WebView2Loader.dll.

#include <stddef.h>
#include <stdint.h>

#if defined(FB_ROLE_WORKER)
#include "d3d12_renderer.h"
#include "wasapi_smtc.h"
#include "video_win.h"
#include "webview2_win.h"
#include "desktop_win.h"
#elif defined(FB_ROLE_UI)
#include "desktop_win.h"
#include "winhttp_win.h"
#include "ui_win_host.h"
#elif !defined(FB_ROLE_TOOLS)
#define FB_ROLE_TOOLS 1
#endif

typedef struct FbWinShimEntry {
    const char *name;
    const void *fn;
} FbWinShimEntry;

typedef struct FbWinRuntimeInfo {
    const char *role;
    uint32_t    abi_version;
    uint32_t    shim_modules;
    uint32_t    shim_symbols;
    uint32_t    win_sdk_build;
} FbWinRuntimeInfo;

#define FB_SHIM_ENTRY(sym) { #sym, (const void *)(uintptr_t)&(sym) }

#if defined(FB_ROLE_WORKER)
static const FbWinShimEntry k_fb_win_shims[] = {
    /* pkg/render/c/d3d12_renderer.c (18 symbols) */
    FB_SHIM_ENTRY(fb_d3d12_shader_manifest),
    FB_SHIM_ENTRY(fb_d3d12_create),
    FB_SHIM_ENTRY(fb_d3d12_destroy),
    FB_SHIM_ENTRY(fb_d3d12_resize),
    FB_SHIM_ENTRY(fb_d3d12_configure_shadow_atlas),
    FB_SHIM_ENTRY(fb_d3d12_configure_ssao),
    FB_SHIM_ENTRY(fb_d3d12_compile_hlsl),
    FB_SHIM_ENTRY(fb_d3d12_free_blob),
    FB_SHIM_ENTRY(fb_d3d12_serialize_pso_cache),
    FB_SHIM_ENTRY(fb_d3d12_open_shared_video_texture),
    FB_SHIM_ENTRY(fb_d3d12_release_shared_video_texture),
    FB_SHIM_ENTRY(fb_d3d12_ring_alloc),
    FB_SHIM_ENTRY(fb_d3d12_begin_clear_present),
    FB_SHIM_ENTRY(fb_d3d12_pause_and_trim),
    FB_SHIM_ENTRY(fb_d3d12_resume_rebuild),
    FB_SHIM_ENTRY(fb_d3d12_wait_idle),
    FB_SHIM_ENTRY(fb_d3d12_get_stats),
    FB_SHIM_ENTRY(fb_d3d12_query_vram_bytes),

    /* pkg/audio/c/wasapi_smtc.c (20 symbols) */
    FB_SHIM_ENTRY(fb_audio_ring_init),
    FB_SHIM_ENTRY(fb_audio_ring_write),
    FB_SHIM_ENTRY(fb_audio_ring_read),
    FB_SHIM_ENTRY(fb_wasapi_capture_open),
    FB_SHIM_ENTRY(fb_wasapi_capture_sample_rate),
    FB_SHIM_ENTRY(fb_wasapi_capture_poll),
    FB_SHIM_ENTRY(fb_wasapi_capture_read_stereo),
    FB_SHIM_ENTRY(fb_wasapi_has_other_active_audio),
    FB_SHIM_ENTRY(fb_wasapi_capture_close),
    FB_SHIM_ENTRY(fb_wasapi_mixer_open),
    FB_SHIM_ENTRY(fb_wasapi_mixer_sample_rate),
    FB_SHIM_ENTRY(fb_wasapi_mixer_start_voice),
    FB_SHIM_ENTRY(fb_wasapi_mixer_set_voice_gain),
    FB_SHIM_ENTRY(fb_wasapi_mixer_set_voice_paused),
    FB_SHIM_ENTRY(fb_wasapi_mixer_stop_voice),
    FB_SHIM_ENTRY(fb_wasapi_mixer_set_master),
    FB_SHIM_ENTRY(fb_wasapi_mixer_pump),
    FB_SHIM_ENTRY(fb_wasapi_mixer_close),
    FB_SHIM_ENTRY(fb_smtc_poll),
    FB_SHIM_ENTRY(fb_smtc_send_command),

    /* pkg/video/c/video_win.c (15 symbols) */
    FB_SHIM_ENTRY(fb_mf_player_open),
    FB_SHIM_ENTRY(fb_mf_player_read_frame),
    FB_SHIM_ENTRY(fb_mf_player_shared_nt_handle),
    FB_SHIM_ENTRY(fb_mf_player_d3d12_resource),
    FB_SHIM_ENTRY(fb_mf_player_seek_zero),
    FB_SHIM_ENTRY(fb_mf_player_get_size),
    FB_SHIM_ENTRY(fb_mf_player_close),
    FB_SHIM_ENTRY(fb_mpv_is_available),
    FB_SHIM_ENTRY(fb_mpv_player_open),
    FB_SHIM_ENTRY(fb_mpv_player_load),
    FB_SHIM_ENTRY(fb_mpv_player_set_paused),
    FB_SHIM_ENTRY(fb_mpv_player_set_muted),
    FB_SHIM_ENTRY(fb_mpv_player_is_vo_configured),
    FB_SHIM_ENTRY(fb_mpv_player_get_time_pos),
    FB_SHIM_ENTRY(fb_mpv_player_close),

    /* pkg/web/c/webview2_win.c (9 symbols) */
    FB_SHIM_ENTRY(fb_webview2_ensure_loaded),
    FB_SHIM_ENTRY(fb_webview2_is_loaded),
    FB_SHIM_ENTRY(fb_webview2_host_create),
    FB_SHIM_ENTRY(fb_webview2_host_resize),
    FB_SHIM_ENTRY(fb_webview2_host_reveal),
    FB_SHIM_ENTRY(fb_webview2_host_hide),
    FB_SHIM_ENTRY(fb_webview2_host_set_memory_level),
    FB_SHIM_ENTRY(fb_webview2_host_post_mouse),
    FB_SHIM_ENTRY(fb_webview2_host_destroy),

    /* pkg/desktop/c/desktop_win.c (39 symbols) */
    FB_SHIM_ENTRY(fb_desktop_probe_embed),
    FB_SHIM_ENTRY(fb_desktop_attach_window),
    FB_SHIM_ENTRY(fb_desktop_set_monitor_wallpaper),
    FB_SHIM_ENTRY(fb_desktop_get_global_wallpaper),
    FB_SHIM_ENTRY(fb_desktop_restore_global_wallpaper),
    FB_SHIM_ENTRY(fb_desktop_backup_lockscreen_file),
    FB_SHIM_ENTRY(fb_desktop_restore_lockscreen_file),
    FB_SHIM_ENTRY(fb_tray_create),
    FB_SHIM_ENTRY(fb_tray_destroy),
    FB_SHIM_ENTRY(fb_tray_set_state),
    FB_SHIM_ENTRY(fb_tray_update_tooltip),
    FB_SHIM_ENTRY(fb_tray_poll),
    FB_SHIM_ENTRY(fb_hotkeys_create),
    FB_SHIM_ENTRY(fb_hotkeys_destroy),
    FB_SHIM_ENTRY(fb_hotkeys_poll),
    FB_SHIM_ENTRY(fb_job_create_kill_on_close),
    FB_SHIM_ENTRY(fb_job_destroy),
    FB_SHIM_ENTRY(fb_job_assign_process),
    FB_SHIM_ENTRY(fb_job_trim_working_sets),
    FB_SHIM_ENTRY(fb_ready_event_create),
    FB_SHIM_ENTRY(fb_ready_event_open),
    FB_SHIM_ENTRY(fb_ready_event_signal),
    FB_SHIM_ENTRY(fb_ready_event_wait),
    FB_SHIM_ENTRY(fb_ready_event_close),
    FB_SHIM_ENTRY(fb_process_set_load_priority),
    FB_SHIM_ENTRY(fb_process_set_steady_priority),
    FB_SHIM_ENTRY(fb_process_trim_working_set),
    FB_SHIM_ENTRY(fb_desktop_icons_visible),
    FB_SHIM_ENTRY(fb_desktop_icons_set_visible),
    FB_SHIM_ENTRY(fb_desktop_input_idle_ms),
    FB_SHIM_ENTRY(fb_app_embed_launch),
    FB_SHIM_ENTRY(fb_app_embed_set_paused),
    FB_SHIM_ENTRY(fb_app_embed_resize),
    FB_SHIM_ENTRY(fb_app_embed_is_alive),
    FB_SHIM_ENTRY(fb_app_embed_destroy),
    FB_SHIM_ENTRY(fb_autostart_format_command),
    FB_SHIM_ENTRY(fb_autostart_is_task_manager_disabled),
    FB_SHIM_ENTRY(fb_autostart_set_enabled),
    FB_SHIM_ENTRY(fb_autostart_is_enabled),
};
static const char k_fb_role_name[] = "worker";
#elif defined(FB_ROLE_UI)
static const FbWinShimEntry k_fb_win_shims[] = {
    /* pkg/desktop/c/desktop_win.c (39 symbols) */
    FB_SHIM_ENTRY(fb_desktop_probe_embed),
    FB_SHIM_ENTRY(fb_desktop_attach_window),
    FB_SHIM_ENTRY(fb_desktop_set_monitor_wallpaper),
    FB_SHIM_ENTRY(fb_desktop_get_global_wallpaper),
    FB_SHIM_ENTRY(fb_desktop_restore_global_wallpaper),
    FB_SHIM_ENTRY(fb_desktop_backup_lockscreen_file),
    FB_SHIM_ENTRY(fb_desktop_restore_lockscreen_file),
    FB_SHIM_ENTRY(fb_tray_create),
    FB_SHIM_ENTRY(fb_tray_destroy),
    FB_SHIM_ENTRY(fb_tray_set_state),
    FB_SHIM_ENTRY(fb_tray_update_tooltip),
    FB_SHIM_ENTRY(fb_tray_poll),
    FB_SHIM_ENTRY(fb_hotkeys_create),
    FB_SHIM_ENTRY(fb_hotkeys_destroy),
    FB_SHIM_ENTRY(fb_hotkeys_poll),
    FB_SHIM_ENTRY(fb_job_create_kill_on_close),
    FB_SHIM_ENTRY(fb_job_destroy),
    FB_SHIM_ENTRY(fb_job_assign_process),
    FB_SHIM_ENTRY(fb_job_trim_working_sets),
    FB_SHIM_ENTRY(fb_ready_event_create),
    FB_SHIM_ENTRY(fb_ready_event_open),
    FB_SHIM_ENTRY(fb_ready_event_signal),
    FB_SHIM_ENTRY(fb_ready_event_wait),
    FB_SHIM_ENTRY(fb_ready_event_close),
    FB_SHIM_ENTRY(fb_process_set_load_priority),
    FB_SHIM_ENTRY(fb_process_set_steady_priority),
    FB_SHIM_ENTRY(fb_process_trim_working_set),
    FB_SHIM_ENTRY(fb_desktop_icons_visible),
    FB_SHIM_ENTRY(fb_desktop_icons_set_visible),
    FB_SHIM_ENTRY(fb_desktop_input_idle_ms),
    FB_SHIM_ENTRY(fb_app_embed_launch),
    FB_SHIM_ENTRY(fb_app_embed_set_paused),
    FB_SHIM_ENTRY(fb_app_embed_resize),
    FB_SHIM_ENTRY(fb_app_embed_is_alive),
    FB_SHIM_ENTRY(fb_app_embed_destroy),
    FB_SHIM_ENTRY(fb_autostart_format_command),
    FB_SHIM_ENTRY(fb_autostart_is_task_manager_disabled),
    FB_SHIM_ENTRY(fb_autostart_set_enabled),
    FB_SHIM_ENTRY(fb_autostart_is_enabled),

    /* pkg/ui/c/winhttp_win.c (9 symbols) */
    FB_SHIM_ENTRY(fb_http_is_allowed_host),
    FB_SHIM_ENTRY(fb_http_validate_https_url),
    FB_SHIM_ENTRY(fb_http_trim_header_w),
    FB_SHIM_ENTRY(fb_sha256_bytes),
    FB_SHIM_ENTRY(fb_sha256_hex),
    FB_SHIM_ENTRY(fb_sha256_hex_eq_ct),
    FB_SHIM_ENTRY(fb_sha256sums_find),
    FB_SHIM_ENTRY(fb_http_get_https),
    FB_SHIM_ENTRY(fb_http_response_free),

    /* pkg/ui/c/ui_win_host.c (8 symbols) */
    FB_SHIM_ENTRY(fb_ui_host_create),
    FB_SHIM_ENTRY(fb_ui_host_destroy),
    FB_SHIM_ENTRY(fb_ui_host_resize),
    FB_SHIM_ENTRY(fb_ui_host_submit_frame),
    FB_SHIM_ENTRY(fb_ui_host_measure_text),
    FB_SHIM_ENTRY(fb_ui_host_hwnd),
    FB_SHIM_ENTRY(fb_ui_host_pump),
    FB_SHIM_ENTRY(fb_ui_host_trim_working_set),
};
static const char k_fb_role_name[] = "ui";
#else
static const char k_fb_role_name[] = "tools";
#endif

#if defined(_WIN32)
#define FB_WIN_API __declspec(dllexport)
#else
#define FB_WIN_API
#endif

FB_WIN_API const FbWinRuntimeInfo *fb_win_runtime_info(void) {
    static const FbWinRuntimeInfo k_info = {
        .role = k_fb_role_name,
        .abi_version = 1u,
        .shim_modules =
#if defined(FB_ROLE_WORKER)
            5u,
#elif defined(FB_ROLE_UI)
            3u,
#else
            0u,
#endif
        .shim_symbols =
#if defined(FB_ROLE_WORKER) || defined(FB_ROLE_UI)
            (uint32_t)(sizeof(k_fb_win_shims) / sizeof(k_fb_win_shims[0])),
#else
            0u,
#endif
        .win_sdk_build = 26100u,
    };
    return &k_info;
}

FB_WIN_API const FbWinShimEntry *fb_win_runtime_get_shims(size_t *out_count) {
#if defined(FB_ROLE_WORKER) || defined(FB_ROLE_UI)
    if (out_count != NULL) {
        *out_count = sizeof(k_fb_win_shims) / sizeof(k_fb_win_shims[0]);
    }
    return k_fb_win_shims;
#else
    if (out_count != NULL) {
        *out_count = 0u;
    }
    return NULL;
#endif
}

FB_WIN_API const void *fb_win_runtime_find_shim(const char *name) {
#if defined(FB_ROLE_WORKER) || defined(FB_ROLE_UI)
    if (name == NULL) {
        return NULL;
    }
    const size_t n = sizeof(k_fb_win_shims) / sizeof(k_fb_win_shims[0]);
    for (size_t i = 0; i < n; ++i) {
        const char *a = k_fb_win_shims[i].name;
        const char *b = name;
        while (*a != '\0' && *a == *b) {
            ++a;
            ++b;
        }
        if (*a == '\0' && *b == '\0') {
            return k_fb_win_shims[i].fn;
        }
    }
#else
    (void)name;
#endif
    return NULL;
}

#if defined(FB_ROLE_WORKER) || defined(FB_ROLE_UI)
extern int main(int argc, char **argv, char **envp);

int fb_win_call_blood_main(int argc, char **argv, char **envp) {
    return main(argc, argv, envp);
}
#endif

