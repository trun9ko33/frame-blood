// Pure C23 Windows desktop-host FFI shim interface (pkg/desktop/c/desktop_win.h).
// Covers Progman/WorkerW 24H2 embedding (#80), IDesktopWallpaper sync & lock-screen backup (#57),
// tray + TaskbarCreated recovery (#46, #93), RegisterHotKey, KillOnCloseJob, --ready-event,
// BELOW_NORMAL priority, SetProcessWorkingSetSizeEx trim, icon auto-hide (#113),
// application .exe embedding & cooperative pause (#71), and AV-safe HKCU Run autostart.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FbEmbedMode {
    FB_EMBED_NONE = 0,
    FB_EMBED_RAISED_24H2_PROGMAN_CHILD = 1,
    FB_EMBED_CLASSIC_WORKERW_SIBLING = 2,
    FB_EMBED_PROGMAN_CHILD_WORKERW = 3,
    FB_EMBED_DIRECT_PROGMAN_FALLBACK = 4
} FbEmbedMode;

typedef struct FbEmbedTarget {
    FbEmbedMode mode;
    void       *parent_hwnd;
    void       *insert_after_hwnd;
    uint32_t    progman_ex_style;
    bool        has_no_redirection_bitmap;
} FbEmbedTarget;

typedef enum FbTrayCmd {
    FB_TRAY_CMD_NONE = 0,
    FB_TRAY_CMD_OPEN_UI = 1,
    FB_TRAY_CMD_TOGGLE_PAUSE = 2,
    FB_TRAY_CMD_TOGGLE_MUTE = 3,
    FB_TRAY_CMD_NEXT_WALLPAPER = 4,
    FB_TRAY_CMD_NEXT_PLAYLIST = 5,
    FB_TRAY_CMD_RELOAD = 6,
    FB_TRAY_CMD_EXIT = 7
} FbTrayCmd;

typedef struct FbTrayHost FbTrayHost;
typedef struct FbHotkeyHost FbHotkeyHost;
typedef struct FbJobObject FbJobObject;
typedef struct FbAppEmbed FbAppEmbed;

// --- Progman / WorkerW embedding (#80) ---
bool fb_desktop_probe_embed(FbEmbedTarget *out);
bool fb_desktop_attach_window(void *child_hwnd, const FbEmbedTarget *target,
                              int32_t x, int32_t y, int32_t w, int32_t h,
                              bool direct_comp, bool visible);

// --- Static wallpaper sync & lock-screen backup/restore (#57) ---
bool fb_desktop_set_monitor_wallpaper(int32_t left, int32_t top, int32_t right, int32_t bottom,
                                      const wchar_t *image_path, bool span_mode);
bool fb_desktop_get_global_wallpaper(wchar_t *out_path, size_t cap_chars);
bool fb_desktop_restore_global_wallpaper(const wchar_t *image_path);
bool fb_desktop_backup_lockscreen_file(const wchar_t *src_path, const wchar_t *backup_path);
bool fb_desktop_restore_lockscreen_file(const wchar_t *backup_path, const wchar_t *dst_path);

// --- System tray + TaskbarCreated recovery (#46, #93) ---
FbTrayHost *fb_tray_create(const wchar_t *tooltip, bool has_ui);
void        fb_tray_destroy(FbTrayHost *tray);
void        fb_tray_set_state(FbTrayHost *tray, bool paused, bool muted, bool has_playlists);
bool        fb_tray_update_tooltip(FbTrayHost *tray, const wchar_t *tooltip);
FbTrayCmd   fb_tray_poll(FbTrayHost *tray);

// --- Global hotkeys (Ctrl+Alt+P/M/N, MOD_NOREPEAT) ---
FbHotkeyHost *fb_hotkeys_create(void);
void          fb_hotkeys_destroy(FbHotkeyHost *hk);
int32_t       fb_hotkeys_poll(FbHotkeyHost *hk);

// --- Win32 Job Object (JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE) ---
FbJobObject *fb_job_create_kill_on_close(void);
void         fb_job_destroy(FbJobObject *job);
bool         fb_job_assign_process(FbJobObject *job, void *process_handle);
uint32_t     fb_job_trim_working_sets(FbJobObject *job);

// --- Named --ready-event overlap handoff (#86) ---
void *fb_ready_event_create(const wchar_t *name);
void *fb_ready_event_open(const wchar_t *name);
bool  fb_ready_event_signal(void *event_handle);
bool  fb_ready_event_wait(void *event_handle, uint32_t timeout_ms);
void  fb_ready_event_close(void *event_handle);

// --- Process priority & working set trim ---
bool fb_process_set_load_priority(void);
bool fb_process_set_steady_priority(void);
bool fb_process_trim_working_set(void);

// --- Desktop icon auto-hide & idle time (#113) ---
int32_t  fb_desktop_icons_visible(void);
bool     fb_desktop_icons_set_visible(bool visible);
uint32_t fb_desktop_input_idle_ms(void);

// --- Application .exe embedding & cooperative pause (#71) ---
FbAppEmbed *fb_app_embed_launch(FbJobObject *job, void *host_hwnd,
                                const wchar_t *exe_path, const wchar_t *work_dir,
                                int32_t width, int32_t height, uint32_t timeout_ms);
void        fb_app_embed_set_paused(FbAppEmbed *app, bool paused);
void        fb_app_embed_resize(FbAppEmbed *app, int32_t width, int32_t height);
bool        fb_app_embed_is_alive(FbAppEmbed *app);
void        fb_app_embed_destroy(FbAppEmbed *app);

// --- AV-safe HKCU\...\Run startup helper (never invokes schtasks.exe) ---
bool fb_autostart_format_command(const wchar_t *exe_path, wchar_t *out_cmd, size_t cap_chars);
bool fb_autostart_is_task_manager_disabled(const wchar_t *value_name);
bool fb_autostart_set_enabled(const wchar_t *value_name, bool enabled, const wchar_t *exe_path);
bool fb_autostart_is_enabled(const wchar_t *value_name);

#ifdef __cplusplus
}
#endif
