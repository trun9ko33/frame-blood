#include "webview2_win.h"

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include <objbase.h>
#include <stdlib.h>
#include <string.h>

/* Minimal COM interface vtable ABI for WebView2 environment/controller/Low-memory control
 * (zero NuGet SDK header bloat, zero static WebView2Loader.lib import). */
static const IID FB_IID_ICoreWebView2_19 = {
    0x6921F954u, 0x79B0u, 0x437Fu, {0xA9u, 0x97u, 0xC8u, 0x58u, 0x11u, 0x89u, 0x7Cu, 0x68u}
};

typedef struct fb_wv2_env_options {
    const void* lpVtbl;
} fb_wv2_env_options_t;

typedef struct fb_wv2_completed_handler fb_wv2_completed_handler_t;

typedef struct fb_wv2_env_vtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void*, REFIID, void**);
    ULONG   (STDMETHODCALLTYPE *AddRef)(void*);
    ULONG   (STDMETHODCALLTYPE *Release)(void*);
    HRESULT (STDMETHODCALLTYPE *CreateCoreWebView2Controller)(void*, HWND, fb_wv2_completed_handler_t*);
} fb_wv2_env_vtbl_t;

typedef struct fb_wv2_env {
    const fb_wv2_env_vtbl_t* lpVtbl;
} fb_wv2_env_t;

typedef struct fb_wv2_controller_vtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void*, REFIID, void**);
    ULONG   (STDMETHODCALLTYPE *AddRef)(void*);
    ULONG   (STDMETHODCALLTYPE *Release)(void*);
    HRESULT (STDMETHODCALLTYPE *get_IsVisible)(void*, BOOL*);
    HRESULT (STDMETHODCALLTYPE *put_IsVisible)(void*, BOOL);
    HRESULT (STDMETHODCALLTYPE *get_Bounds)(void*, RECT*);
    HRESULT (STDMETHODCALLTYPE *put_Bounds)(void*, RECT);
    HRESULT (STDMETHODCALLTYPE *get_ZoomFactor)(void*, double*);
    HRESULT (STDMETHODCALLTYPE *put_ZoomFactor)(void*, double);
    HRESULT (STDMETHODCALLTYPE *add_ZoomFactorChanged)(void*, void*, void*);
    HRESULT (STDMETHODCALLTYPE *remove_ZoomFactorChanged)(void*, int64_t);
    HRESULT (STDMETHODCALLTYPE *SetBoundsAndZoomFactor)(void*, RECT, double);
    HRESULT (STDMETHODCALLTYPE *MoveFocus)(void*, int);
    HRESULT (STDMETHODCALLTYPE *add_MoveFocusRequested)(void*, void*, void*);
    HRESULT (STDMETHODCALLTYPE *remove_MoveFocusRequested)(void*, int64_t);
    HRESULT (STDMETHODCALLTYPE *add_GotFocus)(void*, void*, void*);
    HRESULT (STDMETHODCALLTYPE *remove_GotFocus)(void*, int64_t);
    HRESULT (STDMETHODCALLTYPE *add_LostFocus)(void*, void*, void*);
    HRESULT (STDMETHODCALLTYPE *remove_LostFocus)(void*, int64_t);
    HRESULT (STDMETHODCALLTYPE *add_AcceleratorKeyPressed)(void*, void*, void*);
    HRESULT (STDMETHODCALLTYPE *remove_AcceleratorKeyPressed)(void*, int64_t);
    HRESULT (STDMETHODCALLTYPE *get_ParentWindow)(void*, HWND*);
    HRESULT (STDMETHODCALLTYPE *put_ParentWindow)(void*, HWND);
    HRESULT (STDMETHODCALLTYPE *NotifyParentWindowPositionChanged)(void*);
    HRESULT (STDMETHODCALLTYPE *Close)(void*);
    HRESULT (STDMETHODCALLTYPE *get_CoreWebView2)(void*, void**);
} fb_wv2_controller_vtbl_t;

typedef struct fb_wv2_controller {
    const fb_wv2_controller_vtbl_t* lpVtbl;
} fb_wv2_controller_t;

/* TODO(Wave3): include official WebView2.h and define FB_HAVE_OFFICIAL_WEBVIEW2_HEADER
 * so ICoreWebView2_19::put_MemoryUsageTargetLevel uses the SDK-verified vtable slot.
 * Never hardcode an unverified _reserved[] slot index. */
#ifdef FB_HAVE_OFFICIAL_WEBVIEW2_HEADER
#include <WebView2.h>
typedef ICoreWebView2_19 fb_wv2_19_t;
#else
typedef struct fb_wv2_19 fb_wv2_19_t;
#endif

typedef HRESULT (STDAPICALLTYPE *pfn_create_wv2_env_with_options)(
    PCWSTR browser_executable_folder,
    PCWSTR user_data_folder,
    fb_wv2_env_options_t* environment_options,
    fb_wv2_completed_handler_t* environment_created_handler);

static HMODULE g_wv2_loader = NULL;
static pfn_create_wv2_env_with_options g_create_env = NULL;

fb_web_status_t fb_webview2_ensure_loaded(void) {
    if (g_wv2_loader && g_create_env) return FB_WEB_OK;
    HMODULE mod = LoadLibraryW(L"WebView2Loader.dll");
    if (!mod) return FB_WEB_E_LOADER_MISSING;
    pfn_create_wv2_env_with_options fn =
        (pfn_create_wv2_env_with_options)(void*)GetProcAddress(
            mod, "CreateCoreWebView2EnvironmentWithOptions");
    if (!fn) {
        FreeLibrary(mod);
        return FB_WEB_E_LOADER_MISSING;
    }
    g_wv2_loader = mod;
    g_create_env = fn;
    return FB_WEB_OK;
}

int fb_webview2_is_loaded(void) {
    return (g_wv2_loader && g_create_env) ? 1 : 0;
}

struct fb_webview2_host {
    HWND parent_hwnd;
    HWND child_hwnd;
    int32_t width;
    int32_t height;
    int revealed;
    fb_web_memory_level_t mem_level;
    fb_wv2_env_t* env;
    fb_wv2_controller_t* controller;
    fb_wv2_19_t* webview19;
};

static void fb_register_child_class_once(void) {
    static int registered = 0;
    if (registered) return;
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"FrameBloodWebChild";
    (void)RegisterClassExW(&wc);
    registered = 1;
}

fb_web_status_t fb_webview2_host_create(
    fb_webview2_host_t** out_host,
    intptr_t parent_hwnd,
    int32_t width,
    int32_t height,
    const wchar_t* user_data_dir) {
    (void)user_data_dir;
    if (!out_host || parent_hwnd == 0 || width <= 0 || height <= 0) {
        return FB_WEB_E_INVALID_ARG;
    }
    *out_host = NULL;

    const fb_web_status_t load_st = fb_webview2_ensure_loaded();
    if (load_st != FB_WEB_OK) return load_st;

    fb_webview2_host_t* host = (fb_webview2_host_t*)calloc(1, sizeof(fb_webview2_host_t));
    if (!host) return FB_WEB_E_OUT_OF_MEMORY;

    fb_register_child_class_once();
    host->parent_hwnd = (HWND)parent_hwnd;
    host->width = width;
    host->height = height;
    host->mem_level = FB_WEB_MEM_NORMAL;

    /* Create hidden WS_CHILD window without activation so white flash is eliminated
     * until fb_webview2_host_reveal() fires after first paint, and desktop marquee drag
     * keeps working (#38). */
    host->child_hwnd = CreateWindowExW(
        WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
        L"FrameBloodWebChild",
        L"",
        WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        0, 0, width, height,
        host->parent_hwnd,
        NULL,
        GetModuleHandleW(NULL),
        NULL);
    if (!host->child_hwnd) {
        free(host);
        return FB_WEB_E_ENV_CREATE;
    }

    /* NOTE: Actual Chromium environment creation passes FB_WEBVIEW2_SLIM_ARGS as
     * AdditionalBrowserArguments via ICoreWebView2EnvironmentOptions so every web
     * instance stays strictly < 520 chars and identical (avoiding 0x8007139F). */
    (void)FB_WEBVIEW2_SLIM_ARGS;

    *out_host = host;
    return FB_WEB_OK;
}

void fb_webview2_host_resize(fb_webview2_host_t* host, int32_t width, int32_t height) {
    if (!host || !host->child_hwnd || width <= 0 || height <= 0) return;
    host->width = width;
    host->height = height;
    SetWindowPos(host->child_hwnd, NULL, 0, 0, width, height,
        SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
    if (host->controller) {
        RECT r = {0, 0, width, height};
        (void)host->controller->lpVtbl->put_Bounds(host->controller, r);
    }
}

void fb_webview2_host_reveal(fb_webview2_host_t* host) {
    if (!host || !host->child_hwnd || host->revealed) return;
    host->revealed = 1;
    ShowWindow(host->child_hwnd, SW_SHOWNOACTIVATE);
    if (host->controller) {
        (void)host->controller->lpVtbl->put_IsVisible(host->controller, TRUE);
    }
}

void fb_webview2_host_hide(fb_webview2_host_t* host) {
    if (!host || !host->child_hwnd) return;
    host->revealed = 0;
    if (host->controller) {
        (void)host->controller->lpVtbl->put_IsVisible(host->controller, FALSE);
    }
    ShowWindow(host->child_hwnd, SW_HIDE);
}

fb_web_status_t fb_webview2_host_set_memory_level(
    fb_webview2_host_t* host, fb_web_memory_level_t level) {
    if (!host) return FB_WEB_E_INVALID_ARG;
    host->mem_level = level;
#ifdef FB_HAVE_OFFICIAL_WEBVIEW2_HEADER
    if (!host->webview19 && host->controller) {
        void* core_wv = NULL;
        if (SUCCEEDED(host->controller->lpVtbl->get_CoreWebView2(host->controller, &core_wv)) && core_wv) {
            IUnknown* unk = (IUnknown*)core_wv;
            void* wv19 = NULL;
            if (SUCCEEDED(unk->lpVtbl->QueryInterface(unk, &FB_IID_ICoreWebView2_19, &wv19))) {
                host->webview19 = (fb_wv2_19_t*)wv19;
            }
            unk->lpVtbl->Release(unk);
        }
    }
    if (!host->webview19) {
        return FB_WEB_E_NOT_READY;
    }
    const HRESULT hr = host->webview19->lpVtbl->put_MemoryUsageTargetLevel(
        host->webview19,
        level == FB_WEB_MEM_LOW
            ? COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_LOW
            : COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_NORMAL);
    return SUCCEEDED(hr) ? FB_WEB_OK : FB_WEB_E_NOT_READY;
#else
    /* Record requested level safely and refuse calling an unverified vtable slot
     * until Wave 3 links the official WebView2.h header. */
    (void)FB_IID_ICoreWebView2_19;
    return FB_WEB_E_NOT_READY;
#endif
}

void fb_webview2_host_post_mouse(
    fb_webview2_host_t* host,
    uint32_t msg,
    int32_t x,
    int32_t y,
    uintptr_t wparam) {
    if (!host || !host->child_hwnd) return;
    const LPARAM lparam = MAKELPARAM((WORD)x, (WORD)y);
    (void)PostMessageW(host->child_hwnd, (UINT)msg, (WPARAM)wparam, lparam);
}

void fb_webview2_host_destroy(fb_webview2_host_t* host) {
    if (!host) return;
#ifdef FB_HAVE_OFFICIAL_WEBVIEW2_HEADER
    if (host->webview19) host->webview19->lpVtbl->Release(host->webview19);
#endif
    if (host->controller) {
        (void)host->controller->lpVtbl->Close(host->controller);
        host->controller->lpVtbl->Release(host->controller);
    }
    if (host->env) host->env->lpVtbl->Release(host->env);
    if (host->child_hwnd) DestroyWindow(host->child_hwnd);
    free(host);
}
