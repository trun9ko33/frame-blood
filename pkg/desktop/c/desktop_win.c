// Pure C23 Windows desktop-host FFI shim (pkg/desktop/c/desktop_win.c).
// Zero external dependencies; targets Windows 10 / Windows 11 24H2+ x64 MSVC ABI.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef COBJMACROS
#define COBJMACROS
#endif

#include "desktop_win.h"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static void fb_wcopy(wchar_t *dst, size_t cap, const wchar_t *src) {
    if (!dst || cap == 0u) return;
    if (!src) { dst[0] = L'\0'; return; }
    size_t i = 0u;
    while (i + 1u < cap && src[i] != L'\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = L'\0';
}

#define FB_WM_SPAWN_WORKER   0x052Cu
#define FB_WM_TRAY_CALLBACK  (WM_APP + 42u)
#define FB_TRAY_UID          1u

#define FB_MENU_OPEN         1000u
#define FB_MENU_PAUSE        1001u
#define FB_MENU_MUTE         1002u
#define FB_MENU_NEXT_WP      1003u
#define FB_MENU_NEXT_PL      1004u
#define FB_MENU_RELOAD       1005u
#define FB_MENU_EXIT         1006u

#define FB_HK_ID_PAUSE       1
#define FB_HK_ID_MUTE        2
#define FB_HK_ID_NEXT        3
#define FB_VK_M              0x4Du
#define FB_VK_N              0x4Eu
#define FB_VK_P              0x50u

static const wchar_t *kRunSubkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t *kStartupApprovedSubkey =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
static const wchar_t *kCoopPauseProp = L"FrameBlood.CooperativePause.v1";
static const wchar_t *kPauseStateProp = L"FrameBlood.PauseState.v1";

// -----------------------------------------------------------------------------
// Progman / WorkerW 24H2 probing & embedding (#80)
// -----------------------------------------------------------------------------
typedef struct FbWorkerSearch {
    HWND defview_owner;
    HWND sibling_workerw;
} FbWorkerSearch;

static BOOL CALLBACK fb_enum_defview_proc(HWND hwnd, LPARAM lparam) {
    FbWorkerSearch *st = (FbWorkerSearch *)(uintptr_t)lparam;
    HWND defview = FindWindowExW(hwnd, NULL, L"SHELLDLL_DefView", NULL);
    if (defview != NULL) {
        st->defview_owner = hwnd;
        HWND sibling = FindWindowExW(NULL, hwnd, L"WorkerW", NULL);
        if (sibling != NULL) {
            st->sibling_workerw = sibling;
        }
        return FALSE;
    }
    return TRUE;
}

static bool fb_inspect_hierarchy(HWND progman, FbEmbedTarget *out) {
    LONG_PTR ex = GetWindowLongPtrW(progman, GWL_EXSTYLE);
    bool no_redir = (((uint32_t)ex) & WS_EX_NOREDIRECTIONBITMAP) != 0u;
    HWND child_defview = FindWindowExW(progman, NULL, L"SHELLDLL_DefView", NULL);
    HWND child_workerw = FindWindowExW(progman, NULL, L"WorkerW", NULL);

    FbWorkerSearch ws = { NULL, NULL };
    EnumWindows(fb_enum_defview_proc, (LPARAM)(uintptr_t)&ws);

    out->progman_ex_style = (uint32_t)ex;
    out->has_no_redirection_bitmap = no_redir;
    out->parent_hwnd = NULL;
    out->insert_after_hwnd = NULL;
    out->mode = FB_EMBED_NONE;

    // 1. Windows 11 24H2+ Raised Desktop: Progman hosts SHELLDLL_DefView + WS_EX_NOREDIRECTIONBITMAP.
    if (child_defview != NULL && (no_redir || child_workerw != NULL)) {
        out->mode = FB_EMBED_RAISED_24H2_PROGMAN_CHILD;
        out->parent_hwnd = (void *)progman;
        out->insert_after_hwnd = (void *)child_defview;
        return true;
    }
    // 2. Classic Windows 10 / <=23H2 sibling WorkerW behind SHELLDLL_DefView owner.
    if (ws.sibling_workerw != NULL) {
        out->mode = FB_EMBED_CLASSIC_WORKERW_SIBLING;
        out->parent_hwnd = (void *)ws.sibling_workerw;
        out->insert_after_hwnd = NULL;
        return true;
    }
    // 3. Child WorkerW under Progman when icons are hidden on 24H2.
    if (child_workerw != NULL) {
        out->mode = FB_EMBED_PROGMAN_CHILD_WORKERW;
        out->parent_hwnd = (void *)child_workerw;
        out->insert_after_hwnd = NULL;
        return true;
    }
    // 4. Direct Progman behind SHELLDLL_DefView fallback (animations off / ExplorerPatcher, #80).
    if (child_defview != NULL) {
        out->mode = FB_EMBED_DIRECT_PROGMAN_FALLBACK;
        out->parent_hwnd = (void *)progman;
        out->insert_after_hwnd = (void *)child_defview;
        return true;
    }
    // 5. Last resort: direct Progman parent.
    out->mode = FB_EMBED_DIRECT_PROGMAN_FALLBACK;
    out->parent_hwnd = (void *)progman;
    out->insert_after_hwnd = NULL;
    return false;
}

bool fb_desktop_probe_embed(FbEmbedTarget *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    HWND progman = FindWindowW(L"Progman", NULL);
    if (!progman) return false;

    DWORD_PTR res = 0;
    SendMessageTimeoutW(progman, FB_WM_SPAWN_WORKER, 0xDu, 0x1,
                        SMTO_NORMAL | SMTO_ABORTIFHUNG, 1000u, &res);

    if (fb_inspect_hierarchy(progman, out) &&
        out->mode != FB_EMBED_DIRECT_PROGMAN_FALLBACK) {
        return true;
    }

    // Fallback (0, 0) trigger + Explorer settle retry loop (#80).
    SendMessageTimeoutW(progman, FB_WM_SPAWN_WORKER, 0u, 0,
                        SMTO_NORMAL | SMTO_ABORTIFHUNG, 1000u, &res);
    for (int attempt = 0; attempt < 4; attempt++) {
        Sleep(40u);
        if (fb_inspect_hierarchy(progman, out) &&
            out->mode != FB_EMBED_DIRECT_PROGMAN_FALLBACK) {
            return true;
        }
    }
    return out->parent_hwnd != NULL;
}

bool fb_desktop_attach_window(void *child_ptr, const FbEmbedTarget *target,
                              int32_t x, int32_t y, int32_t w, int32_t h,
                              bool direct_comp, bool visible) {
    if (!child_ptr || !target || !target->parent_hwnd) return false;
    HWND child = (HWND)child_ptr;
    HWND parent = (HWND)target->parent_hwnd;

    LONG_PTR style = GetWindowLongPtrW(child, GWL_STYLE);
    LONG_PTR next_style = (style & ~((LONG_PTR)(WS_POPUP | WS_CAPTION | WS_THICKFRAME))) |
                          (LONG_PTR)WS_CHILD;
    SetWindowLongPtrW(child, GWL_STYLE, next_style);

    LONG_PTR ex = GetWindowLongPtrW(child, GWL_EXSTYLE);
    LONG_PTR next_ex = ex | (LONG_PTR)(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
    if (direct_comp) {
        /* Flip-model DXGI presentation (video worker) needs a child window without a GDI
           redirection bitmap; WS_EX_LAYERED would hide all D3D/DXGI output. */
        next_ex = (next_ex & ~(LONG_PTR)WS_EX_LAYERED) | (LONG_PTR)WS_EX_NOREDIRECTIONBITMAP;
    } else if (target->mode == FB_EMBED_RAISED_24H2_PROGMAN_CHILD ||
               target->mode == FB_EMBED_DIRECT_PROGMAN_FALLBACK) {
        next_ex = (next_ex & ~(LONG_PTR)WS_EX_NOREDIRECTIONBITMAP) | (LONG_PTR)WS_EX_LAYERED;
    }
    SetWindowLongPtrW(child, GWL_EXSTYLE, next_ex);

    if ((next_ex & (LONG_PTR)WS_EX_LAYERED) != 0) {
        SetLayeredWindowAttributes(child, 0, 255u, LWA_ALPHA);
    }

    SetParent(child, parent);
    POINT pts[2] = { { x, y }, { x + w, y + h } };
    MapWindowPoints(NULL, parent, pts, 2u);
    int32_t lw = pts[1].x - pts[0].x;
    int32_t lh = pts[1].y - pts[0].y;
    if (lw < 1) lw = 1;
    if (lh < 1) lh = 1;

    UINT flags = SWP_NOACTIVATE | SWP_FRAMECHANGED | (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW);
    HWND after = target->insert_after_hwnd ? (HWND)target->insert_after_hwnd : HWND_BOTTOM;
    return SetWindowPos(child, after, pts[0].x, pts[0].y, lw, lh, flags) != FALSE;
}

// -----------------------------------------------------------------------------
// Static wallpaper sync (IDesktopWallpaper) & lock screen backup/restore (#57)
// -----------------------------------------------------------------------------
bool fb_desktop_set_monitor_wallpaper(int32_t left, int32_t top, int32_t right, int32_t bottom,
                                      const wchar_t *image_path, bool span_mode) {
    if (!image_path || image_path[0] == L'\0') return false;
    HRESULT hr_init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    bool did_init = SUCCEEDED(hr_init);

    bool ok = false;
    IDesktopWallpaper *wp = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_DesktopWallpaper, NULL, CLSCTX_ALL,
                                  &IID_IDesktopWallpaper, (void **)&wp);
    if (SUCCEEDED(hr) && wp != NULL) {
        IDesktopWallpaper_SetPosition(wp, span_mode ? DWPOS_SPAN : DWPOS_FILL);
        UINT count = 0u;
        if (span_mode) {
            ok = SUCCEEDED(IDesktopWallpaper_SetWallpaper(wp, NULL, image_path));
        } else if (SUCCEEDED(IDesktopWallpaper_GetMonitorDevicePathCount(wp, &count))) {
            for (UINT i = 0u; i < count; i++) {
                LPWSTR id = NULL;
                if (FAILED(IDesktopWallpaper_GetMonitorDevicePathAt(wp, i, &id)) || !id) {
                    continue;
                }
                RECT rc = { 0 };
                if (SUCCEEDED(IDesktopWallpaper_GetMonitorRECT(wp, id, &rc))) {
                    if (rc.left == left && rc.top == top && rc.right == right && rc.bottom == bottom) {
                        ok = SUCCEEDED(IDesktopWallpaper_SetWallpaper(wp, id, image_path));
                        CoTaskMemFree(id);
                        break;
                    }
                }
                CoTaskMemFree(id);
            }
        }
        IDesktopWallpaper_Release(wp);
    }

    if (!ok) {
        ok = SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0u, (PVOID)(uintptr_t)image_path,
                                   SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) != FALSE;
    }
    if (did_init) CoUninitialize();
    return ok;
}

bool fb_desktop_get_global_wallpaper(wchar_t *out_path, size_t cap_chars) {
    if (!out_path || cap_chars == 0u) return false;
    out_path[0] = L'\0';
    return SystemParametersInfoW(SPI_GETDESKWALLPAPER, (UINT)cap_chars, out_path, 0u) != FALSE;
}

bool fb_desktop_restore_global_wallpaper(const wchar_t *image_path) {
    if (!image_path) return false;
    return SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0u, (PVOID)(uintptr_t)image_path,
                                 SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) != FALSE;
}

static bool fb_copy_file_atomic(const wchar_t *src_path, const wchar_t *dst_path) {
    if (!src_path || !dst_path || src_path[0] == L'\0' || dst_path[0] == L'\0') return false;
    size_t len = wcslen(dst_path);
    wchar_t *tmp = (wchar_t *)malloc((len + 8u) * sizeof(wchar_t));
    if (!tmp) return false;
    memcpy(tmp, dst_path, len * sizeof(wchar_t));
    fb_wcopy(tmp + len, 8u, L".tmp");
    bool ok = CopyFileW(src_path, tmp, FALSE) != FALSE;
    if (ok) {
        ok = MoveFileExW(tmp, dst_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    }
    if (!ok) {
        DeleteFileW(tmp);
    }
    free(tmp);
    return ok;
}

bool fb_desktop_backup_lockscreen_file(const wchar_t *src_path, const wchar_t *backup_path) {
    return fb_copy_file_atomic(src_path, backup_path);
}

bool fb_desktop_restore_lockscreen_file(const wchar_t *backup_path, const wchar_t *dst_path) {
    return fb_copy_file_atomic(backup_path, dst_path);
}

// -----------------------------------------------------------------------------
// System tray + TaskbarCreated recovery (#46, #93)
// -----------------------------------------------------------------------------
struct FbTrayHost {
    HWND      hwnd;
    HINSTANCE hinst;
    wchar_t   class_name[64];
    UINT      taskbar_created_msg;
    bool      has_ui;
    bool      paused;
    bool      muted;
    bool      has_playlists;
    bool      icon_added;
    wchar_t   tooltip[128];
    FbTrayCmd queue[16];
    uint32_t  head;
    uint32_t  count;
};

static volatile LONG g_tray_seq = 1;

static void fb_tray_push_cmd(FbTrayHost *tray, FbTrayCmd cmd) {
    if (cmd == FB_TRAY_CMD_NONE || tray->count >= 16u) return;
    uint32_t tail = (tray->head + tray->count) & 15u;
    tray->queue[tail] = cmd;
    tray->count++;
}

static bool fb_tray_notify_add(FbTrayHost *tray) {
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = (DWORD)sizeof(nid);
    nid.hWnd = tray->hwnd;
    nid.uID = FB_TRAY_UID;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = FB_WM_TRAY_CALLBACK;
    nid.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    fb_wcopy(nid.szTip, 128u, tray->tooltip);
    bool ok = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    tray->icon_added = ok;
    return ok;
}

static void fb_tray_show_menu(FbTrayHost *tray) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    if (tray->has_ui) {
        AppendMenuW(menu, MF_STRING, FB_MENU_OPEN, L"Open frame-blood");
        AppendMenuW(menu, MF_SEPARATOR, 0u, NULL);
    }
    AppendMenuW(menu, MF_STRING | (tray->paused ? MF_CHECKED : 0u),
                FB_MENU_PAUSE, tray->paused ? L"Resume" : L"Pause");
    AppendMenuW(menu, MF_STRING | (tray->muted ? MF_CHECKED : 0u),
                FB_MENU_MUTE, tray->muted ? L"Unmute" : L"Mute");
    AppendMenuW(menu, MF_STRING, FB_MENU_NEXT_WP, L"Next Wallpaper");
    if (tray->has_playlists) {
        AppendMenuW(menu, MF_STRING, FB_MENU_NEXT_PL, L"Next Playlist");
    }
    AppendMenuW(menu, MF_STRING, FB_MENU_RELOAD, L"Reload");
    AppendMenuW(menu, MF_SEPARATOR, 0u, NULL);
    AppendMenuW(menu, MF_STRING, FB_MENU_EXIT, L"Exit");

    POINT pt = { 0, 0 };
    GetCursorPos(&pt);
    SetForegroundWindow(tray->hwnd);
    UINT cmd = (UINT)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                    pt.x, pt.y, 0, tray->hwnd, NULL);
    PostMessageW(tray->hwnd, WM_NULL, 0u, 0);
    DestroyMenu(menu);

    switch (cmd) {
        case FB_MENU_OPEN:    fb_tray_push_cmd(tray, FB_TRAY_CMD_OPEN_UI); break;
        case FB_MENU_PAUSE:   fb_tray_push_cmd(tray, FB_TRAY_CMD_TOGGLE_PAUSE); break;
        case FB_MENU_MUTE:    fb_tray_push_cmd(tray, FB_TRAY_CMD_TOGGLE_MUTE); break;
        case FB_MENU_NEXT_WP: fb_tray_push_cmd(tray, FB_TRAY_CMD_NEXT_WALLPAPER); break;
        case FB_MENU_NEXT_PL: fb_tray_push_cmd(tray, FB_TRAY_CMD_NEXT_PLAYLIST); break;
        case FB_MENU_RELOAD:  fb_tray_push_cmd(tray, FB_TRAY_CMD_RELOAD); break;
        case FB_MENU_EXIT:    fb_tray_push_cmd(tray, FB_TRAY_CMD_EXIT); break;
        default: break;
    }
}

static LRESULT CALLBACK fb_tray_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    FbTrayHost *tray = (FbTrayHost *)(uintptr_t)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (tray != NULL) {
        if (msg == tray->taskbar_created_msg && msg != 0u) {
            fb_tray_notify_add(tray);
            return 0;
        }
        if (msg == FB_WM_TRAY_CALLBACK) {
            UINT ev = (UINT)(lparam & 0xFFFFu);
            if (ev == WM_LBUTTONUP || ev == WM_LBUTTONDBLCLK) {
                fb_tray_push_cmd(tray, tray->has_ui ? FB_TRAY_CMD_OPEN_UI : FB_TRAY_CMD_TOGGLE_PAUSE);
            } else if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
                fb_tray_show_menu(tray);
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

FbTrayHost *fb_tray_create(const wchar_t *tooltip, bool has_ui) {
    FbTrayHost *tray = (FbTrayHost *)calloc(1u, sizeof(FbTrayHost));
    if (!tray) return NULL;
    tray->hinst = GetModuleHandleW(NULL);
    tray->has_ui = has_ui;
    tray->taskbar_created_msg = RegisterWindowMessageW(L"TaskbarCreated");
    if (tooltip) {
        fb_wcopy(tray->tooltip, 128u, tooltip);
    } else {
        fb_wcopy(tray->tooltip, 128u, L"frame-blood");
    }

    LONG seq = InterlockedIncrement(&g_tray_seq);
    swprintf(tray->class_name, 64u, L"FrameBloodTray_%ld", seq);

    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = fb_tray_wnd_proc;
    wc.hInstance = tray->hinst;
    wc.lpszClassName = tray->class_name;
    if (!RegisterClassW(&wc)) {
        free(tray);
        return NULL;
    }

    // Top-level hidden WS_OVERLAPPED window (never shown): unlike HWND_MESSAGE,
    // top-level windows receive HWND_BROADCAST messages such as TaskbarCreated (#46).
    tray->hwnd = CreateWindowExW(0u, tray->class_name, L"", WS_OVERLAPPED, 0, 0, 0, 0,
                                 NULL, NULL, tray->hinst, NULL);
    if (!tray->hwnd) {
        UnregisterClassW(tray->class_name, tray->hinst);
        free(tray);
        return NULL;
    }
    SetWindowLongPtrW(tray->hwnd, GWLP_USERDATA, (LONG_PTR)(uintptr_t)tray);
    fb_tray_notify_add(tray);
    return tray;
}

void fb_tray_destroy(FbTrayHost *tray) {
    if (!tray) return;
    if (tray->icon_added && tray->hwnd) {
        NOTIFYICONDATAW nid;
        memset(&nid, 0, sizeof(nid));
        nid.cbSize = (DWORD)sizeof(nid);
        nid.hWnd = tray->hwnd;
        nid.uID = FB_TRAY_UID;
        Shell_NotifyIconW(NIM_DELETE, &nid);
    }
    if (tray->hwnd) {
        SetWindowLongPtrW(tray->hwnd, GWLP_USERDATA, 0);
        DestroyWindow(tray->hwnd);
    }
    UnregisterClassW(tray->class_name, tray->hinst);
    free(tray);
}

void fb_tray_set_state(FbTrayHost *tray, bool paused, bool muted, bool has_playlists) {
    if (!tray) return;
    tray->paused = paused;
    tray->muted = muted;
    tray->has_playlists = has_playlists;
}

bool fb_tray_update_tooltip(FbTrayHost *tray, const wchar_t *tooltip) {
    if (!tray || !tooltip) return false;
    fb_wcopy(tray->tooltip, 128u, tooltip);
    if (!tray->icon_added) return fb_tray_notify_add(tray);
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = (DWORD)sizeof(nid);
    nid.hWnd = tray->hwnd;
    nid.uID = FB_TRAY_UID;
    nid.uFlags = NIF_TIP;
    fb_wcopy(nid.szTip, 128u, tray->tooltip);
    return Shell_NotifyIconW(NIM_MODIFY, &nid) != FALSE;
}

FbTrayCmd fb_tray_poll(FbTrayHost *tray) {
    if (!tray || !tray->hwnd) return FB_TRAY_CMD_NONE;
    MSG msg;
    while (PeekMessageW(&msg, tray->hwnd, 0u, 0u, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (tray->count == 0u) return FB_TRAY_CMD_NONE;
    FbTrayCmd cmd = tray->queue[tray->head & 15u];
    tray->head = (tray->head + 1u) & 15u;
    tray->count--;
    return cmd;
}

// -----------------------------------------------------------------------------
// Global hotkeys (Ctrl+Alt+P / M / N with MOD_NOREPEAT)
// -----------------------------------------------------------------------------
struct FbHotkeyHost {
    HWND      hwnd;
    HINSTANCE hinst;
    wchar_t   class_name[64];
    int32_t   ids[3];
    uint32_t  id_count;
    int32_t   queue[16];
    uint32_t  head;
    uint32_t  count;
};

static volatile LONG g_hk_seq = 1;

static LRESULT CALLBACK fb_hotkey_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_HOTKEY) {
        FbHotkeyHost *hk = (FbHotkeyHost *)(uintptr_t)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (hk && hk->count < 16u) {
            uint32_t tail = (hk->head + hk->count) & 15u;
            hk->queue[tail] = (int32_t)wparam;
            hk->count++;
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

FbHotkeyHost *fb_hotkeys_create(void) {
    FbHotkeyHost *hk = (FbHotkeyHost *)calloc(1u, sizeof(FbHotkeyHost));
    if (!hk) return NULL;
    hk->hinst = GetModuleHandleW(NULL);
    LONG seq = InterlockedIncrement(&g_hk_seq);
    swprintf(hk->class_name, 64u, L"FrameBloodHotkey_%ld", seq);

    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = fb_hotkey_wnd_proc;
    wc.hInstance = hk->hinst;
    wc.lpszClassName = hk->class_name;
    if (!RegisterClassW(&wc)) {
        free(hk);
        return NULL;
    }
    hk->hwnd = CreateWindowExW(0u, hk->class_name, L"", 0u, 0, 0, 0, 0,
                               HWND_MESSAGE, NULL, hk->hinst, NULL);
    if (!hk->hwnd) {
        UnregisterClassW(hk->class_name, hk->hinst);
        free(hk);
        return NULL;
    }
    SetWindowLongPtrW(hk->hwnd, GWLP_USERDATA, (LONG_PTR)(uintptr_t)hk);

    UINT mods = MOD_CONTROL | MOD_ALT | MOD_NOREPEAT;
    const struct { int32_t id; UINT vk; } binds[3] = {
        { FB_HK_ID_PAUSE, FB_VK_P },
        { FB_HK_ID_MUTE,  FB_VK_M },
        { FB_HK_ID_NEXT,  FB_VK_N },
    };
    for (int i = 0; i < 3; i++) {
        if (RegisterHotKey(hk->hwnd, binds[i].id, mods, binds[i].vk)) {
            hk->ids[hk->id_count++] = binds[i].id;
        }
    }
    return hk;
}

void fb_hotkeys_destroy(FbHotkeyHost *hk) {
    if (!hk) return;
    if (hk->hwnd) {
        for (uint32_t i = 0u; i < hk->id_count; i++) {
            UnregisterHotKey(hk->hwnd, hk->ids[i]);
        }
        SetWindowLongPtrW(hk->hwnd, GWLP_USERDATA, 0);
        DestroyWindow(hk->hwnd);
    }
    UnregisterClassW(hk->class_name, hk->hinst);
    free(hk);
}

int32_t fb_hotkeys_poll(FbHotkeyHost *hk) {
    if (!hk || !hk->hwnd) return 0;
    MSG msg;
    while (PeekMessageW(&msg, hk->hwnd, 0u, 0u, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (hk->count == 0u) return 0;
    int32_t id = hk->queue[hk->head & 15u];
    hk->head = (hk->head + 1u) & 15u;
    hk->count--;
    return id;
}

// -----------------------------------------------------------------------------
// Win32 Job Object (JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE) + direct PID list trim
// -----------------------------------------------------------------------------
struct FbJobObject {
    HANDLE handle;
};

FbJobObject *fb_job_create_kill_on_close(void) {
    HANDLE h = CreateJobObjectW(NULL, NULL);
    if (!h) return NULL;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
    memset(&info, 0, sizeof(info));
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(h, JobObjectExtendedLimitInformation, &info, (DWORD)sizeof(info))) {
        CloseHandle(h);
        return NULL;
    }
    FbJobObject *job = (FbJobObject *)malloc(sizeof(FbJobObject));
    if (!job) {
        CloseHandle(h);
        return NULL;
    }
    job->handle = h;
    return job;
}

void fb_job_destroy(FbJobObject *job) {
    if (!job) return;
    if (job->handle) CloseHandle(job->handle);
    free(job);
}

bool fb_job_assign_process(FbJobObject *job, void *process_handle) {
    if (!job || !job->handle || !process_handle) return false;
    return AssignProcessToJobObject(job->handle, (HANDLE)process_handle) != FALSE;
}

uint32_t fb_job_trim_working_sets(FbJobObject *job) {
    if (!job || !job->handle) return 0u;
    uint8_t buf[sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) + 64u * sizeof(ULONG_PTR)];
    DWORD ret_len = 0u;
    if (!QueryInformationJobObject(job->handle, JobObjectBasicProcessIdList,
                                   buf, (DWORD)sizeof(buf), &ret_len)) {
        return 0u;
    }
    const JOBOBJECT_BASIC_PROCESS_ID_LIST *list = (const JOBOBJECT_BASIC_PROCESS_ID_LIST *)buf;
    uint32_t trimmed = 0u;
    for (DWORD i = 0u; i < list->NumberOfProcessIdsInList; i++) {
        DWORD pid = (DWORD)list->ProcessIdList[i];
        HANDLE ph = OpenProcess(PROCESS_SET_QUOTA | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (ph) {
            if (SetProcessWorkingSetSizeEx(ph, (SIZE_T)-1, (SIZE_T)-1, 0u)) {
                trimmed++;
            }
            CloseHandle(ph);
        }
    }
    return trimmed;
}

// -----------------------------------------------------------------------------
// Named --ready-event overlap handoff (#86)
// -----------------------------------------------------------------------------
void *fb_ready_event_create(const wchar_t *name) {
    if (!name || name[0] == L'\0') return NULL;
    return (void *)CreateEventW(NULL, TRUE, FALSE, name);
}

void *fb_ready_event_open(const wchar_t *name) {
    if (!name || name[0] == L'\0') return NULL;
    return (void *)OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, name);
}

bool fb_ready_event_signal(void *event_handle) {
    if (!event_handle) return false;
    return SetEvent((HANDLE)event_handle) != FALSE;
}

bool fb_ready_event_wait(void *event_handle, uint32_t timeout_ms) {
    if (!event_handle) return false;
    return WaitForSingleObject((HANDLE)event_handle, timeout_ms) == WAIT_OBJECT_0;
}

void fb_ready_event_close(void *event_handle) {
    if (event_handle) CloseHandle((HANDLE)event_handle);
}

// -----------------------------------------------------------------------------
// Priority & working set trim
// -----------------------------------------------------------------------------
bool fb_process_set_load_priority(void) {
    return SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS) != FALSE;
}

bool fb_process_set_steady_priority(void) {
    return SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS) != FALSE;
}

bool fb_process_trim_working_set(void) {
    return SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1, 0u) != FALSE;
}

// -----------------------------------------------------------------------------
// Desktop icons auto-hide & input idle (#113)
// -----------------------------------------------------------------------------
static HWND fb_find_desktop_icon_list(void) {
    HWND progman = FindWindowW(L"Progman", NULL);
    if (progman) {
        HWND dv = FindWindowExW(progman, NULL, L"SHELLDLL_DefView", NULL);
        if (dv) {
            HWND lv = FindWindowExW(dv, NULL, L"SysListView32", NULL);
            if (lv) return lv;
        }
    }
    HWND worker = NULL;
    while ((worker = FindWindowExW(NULL, worker, L"WorkerW", NULL)) != NULL) {
        HWND dv = FindWindowExW(worker, NULL, L"SHELLDLL_DefView", NULL);
        if (dv) {
            HWND lv = FindWindowExW(dv, NULL, L"SysListView32", NULL);
            if (lv) return lv;
        }
    }
    return NULL;
}

int32_t fb_desktop_icons_visible(void) {
    HWND lv = fb_find_desktop_icon_list();
    if (!lv) return -1;
    return IsWindowVisible(lv) ? 1 : 0;
}

bool fb_desktop_icons_set_visible(bool visible) {
    HWND lv = fb_find_desktop_icon_list();
    if (!lv) return false;
    return ShowWindowAsync(lv, visible ? SW_SHOWNA : SW_HIDE) != FALSE;
}

uint32_t fb_desktop_input_idle_ms(void) {
    LASTINPUTINFO li;
    li.cbSize = (UINT)sizeof(li);
    li.dwTime = 0u;
    if (!GetLastInputInfo(&li)) return 0u;
    return (uint32_t)(GetTickCount() - li.dwTime);
}

// -----------------------------------------------------------------------------
// Application .exe embedding & cooperative pause (#71)
// -----------------------------------------------------------------------------
struct FbAppEmbed {
    HANDLE process;
    DWORD  pid;
    HWND   child_hwnd;
    bool   paused;
    bool   cooperative;
};

typedef struct FbAppSearch {
    DWORD   pid;
    HWND    best_hwnd;
    int64_t best_area;
} FbAppSearch;

static BOOL CALLBACK fb_enum_app_win(HWND hwnd, LPARAM lparam) {
    FbAppSearch *st = (FbAppSearch *)(uintptr_t)lparam;
    DWORD pid = 0u;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != st->pid || !IsWindowVisible(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != NULL) return TRUE;
    RECT rc = { 0 };
    if (!GetWindowRect(hwnd, &rc)) return TRUE;
    int64_t w = (int64_t)(rc.right - rc.left);
    int64_t h = (int64_t)(rc.bottom - rc.top);
    int64_t area = (w > 0 && h > 0) ? (w * h) : 0;
    if (area > st->best_area) {
        st->best_area = area;
        st->best_hwnd = hwnd;
    }
    return TRUE;
}

static bool fb_try_coop_pause(HWND hwnd, bool paused) {
    HANDLE cap = GetPropW(hwnd, kCoopPauseProp);
    if ((uintptr_t)cap != 1u) return false;
    uintptr_t state = paused ? 2u : 1u;
    return SetPropW(hwnd, kPauseStateProp, (HANDLE)state) != FALSE;
}

FbAppEmbed *fb_app_embed_launch(FbJobObject *job, void *host_ptr,
                                const wchar_t *exe_path, const wchar_t *work_dir,
                                int32_t width, int32_t height, uint32_t timeout_ms) {
    if (!host_ptr || !exe_path || exe_path[0] == L'\0') return NULL;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = (DWORD)sizeof(si);

    size_t exe_len = wcslen(exe_path);
    wchar_t *cmd = (wchar_t *)malloc((exe_len + 4u) * sizeof(wchar_t));
    if (!cmd) return NULL;
    swprintf(cmd, exe_len + 4u, L"\"%ls\"", exe_path);

    BOOL ok = CreateProcessW(exe_path, cmd, NULL, NULL, FALSE, 0u, NULL,
                             (work_dir && work_dir[0] != L'\0') ? work_dir : NULL, &si, &pi);
    free(cmd);
    if (!ok) return NULL;
    CloseHandle(pi.hThread);
    if (job) fb_job_assign_process(job, (void *)pi.hProcess);

    ULONGLONG start = GetTickCount64();
    HWND found = NULL;
    while (GetTickCount64() - start <= timeout_ms) {
        if (WaitForSingleObject(pi.hProcess, 0u) == WAIT_OBJECT_0) break;
        FbAppSearch s = { pi.dwProcessId, NULL, 0 };
        EnumWindows(fb_enum_app_win, (LPARAM)(uintptr_t)&s);
        if (s.best_hwnd != NULL) {
            found = s.best_hwnd;
            break;
        }
        Sleep(30u);
    }
    if (!found) {
        TerminateProcess(pi.hProcess, 1u);
        CloseHandle(pi.hProcess);
        return NULL;
    }

    HWND host = (HWND)host_ptr;
    LONG_PTR strip = (LONG_PTR)(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX |
                                WS_SYSMENU | WS_BORDER | WS_DLGFRAME | WS_POPUP);
    LONG_PTR style = GetWindowLongPtrW(found, GWL_STYLE);
    SetWindowLongPtrW(found, GWL_STYLE, (style & ~strip) | (LONG_PTR)WS_CHILD);

    LONG_PTR ex = GetWindowLongPtrW(found, GWL_EXSTYLE);
    SetWindowLongPtrW(found, GWL_EXSTYLE,
                      (ex & ~(LONG_PTR)WS_EX_APPWINDOW) | (LONG_PTR)(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW));

    SetParent(found, host);
    SetWindowPos(found, NULL, 0, 0, width > 0 ? width : 1, height > 0 ? height : 1,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    ShowWindow(found, SW_SHOWNOACTIVATE);

    FbAppEmbed *app = (FbAppEmbed *)calloc(1u, sizeof(FbAppEmbed));
    if (!app) {
        TerminateProcess(pi.hProcess, 1u);
        CloseHandle(pi.hProcess);
        return NULL;
    }
    app->process = pi.hProcess;
    app->pid = pi.dwProcessId;
    app->child_hwnd = found;
    app->paused = false;
    app->cooperative = fb_try_coop_pause(found, false);
    return app;
}

void fb_app_embed_set_paused(FbAppEmbed *app, bool paused) {
    if (!app || app->paused == paused) return;
    app->paused = paused;
    if (app->cooperative) {
        if (fb_try_coop_pause(app->child_hwnd, paused)) return;
        app->cooperative = false;
        RemovePropW(app->child_hwnd, kPauseStateProp);
    }
    ShowWindow(app->child_hwnd, paused ? SW_HIDE : SW_SHOWNOACTIVATE);
}

void fb_app_embed_resize(FbAppEmbed *app, int32_t width, int32_t height) {
    if (!app || !app->child_hwnd) return;
    SetWindowPos(app->child_hwnd, NULL, 0, 0, width > 0 ? width : 1, height > 0 ? height : 1,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

bool fb_app_embed_is_alive(FbAppEmbed *app) {
    if (!app || !app->process) return false;
    if (WaitForSingleObject(app->process, 0u) == WAIT_OBJECT_0) return false;
    return IsWindow(app->child_hwnd) != FALSE;
}

void fb_app_embed_destroy(FbAppEmbed *app) {
    if (!app) return;
    if (app->child_hwnd && IsWindow(app->child_hwnd)) {
        PostMessageW(app->child_hwnd, WM_CLOSE, 0u, 0);
    }
    if (app->process) {
        if (WaitForSingleObject(app->process, 500u) != WAIT_OBJECT_0) {
            TerminateProcess(app->process, 0u);
            WaitForSingleObject(app->process, 500u);
        }
        CloseHandle(app->process);
    }
    free(app);
}

// -----------------------------------------------------------------------------
// AV-safe HKCU\Software\Microsoft\Windows\CurrentVersion\Run startup helper
// -----------------------------------------------------------------------------
bool fb_autostart_format_command(const wchar_t *exe_path, wchar_t *out_cmd, size_t cap_chars) {
    if (!exe_path || !out_cmd || cap_chars < 18u) return false;
    const wchar_t *clean = exe_path;
    if (wcsncmp(clean, L"\\\\?\\", 4u) == 0) clean += 4;
    int n = swprintf(out_cmd, cap_chars, L"\"%ls\" --minimized", clean);
    return n > 0 && (size_t)n < cap_chars;
}

bool fb_autostart_is_task_manager_disabled(const wchar_t *value_name) {
    if (!value_name || value_name[0] == L'\0') return false;
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kStartupApprovedSubkey, 0u, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    uint8_t buf[32] = { 0 };
    DWORD len = (DWORD)sizeof(buf);
    LSTATUS st = RegQueryValueExW(key, value_name, NULL, NULL, buf, &len);
    RegCloseKey(key);
    return st == ERROR_SUCCESS && len > 0u && (buf[0] & 1u) == 1u;
}

bool fb_autostart_set_enabled(const wchar_t *value_name, bool enabled, const wchar_t *exe_path) {
    if (!value_name || value_name[0] == L'\0') return false;
    HKEY key = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunSubkey, 0u, NULL, REG_OPTION_NON_VOLATILE,
                        KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS) {
        return false;
    }
    bool ok = false;
    if (enabled) {
        wchar_t cmd[1024];
        if (fb_autostart_format_command(exe_path, cmd, 1024u)) {
            DWORD bytes = (DWORD)((wcslen(cmd) + 1u) * sizeof(wchar_t));
            ok = RegSetValueExW(key, value_name, 0u, REG_SZ, (const BYTE *)cmd, bytes) == ERROR_SUCCESS;
        }
    } else {
        LSTATUS del = RegDeleteValueW(key, value_name);
        ok = (del == ERROR_SUCCESS || del == ERROR_FILE_NOT_FOUND);
    }
    RegCloseKey(key);
    return ok;
}

bool fb_autostart_is_enabled(const wchar_t *value_name) {
    if (!value_name || value_name[0] == L'\0') return false;
    if (fb_autostart_is_task_manager_disabled(value_name)) return false;
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunSubkey, 0u, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD len = 0u;
    LSTATUS st = RegQueryValueExW(key, value_name, NULL, NULL, NULL, &len);
    RegCloseKey(key);
    return st == ERROR_SUCCESS && len > sizeof(wchar_t);
}
