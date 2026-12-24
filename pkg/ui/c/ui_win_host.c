// Minimal native Windows D3D12 + DirectComposition + DirectWrite + UIA manager shell
// mirroring blood-src/pkg/ui/win/ idioms (ZERO WebView2 / Chromium!).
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

#include "ui_win_host.h"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define FB_SWAPCHAIN_BUFFERS 3u
#define FB_COM_RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)

// Pure-C23 DirectComposition COM vtables (dcomp.h in Windows SDK uses C++ overloads).
typedef struct FbDCompDevice FbDCompDevice;
typedef struct FbDCompTarget FbDCompTarget;
typedef struct FbDCompVisual FbDCompVisual;

typedef struct FbDCompDeviceVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(FbDCompDevice *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(FbDCompDevice *);
    ULONG   (STDMETHODCALLTYPE *Release)(FbDCompDevice *);
    HRESULT (STDMETHODCALLTYPE *Commit)(FbDCompDevice *);
    HRESULT (STDMETHODCALLTYPE *WaitForCommitCompletion)(FbDCompDevice *);
    HRESULT (STDMETHODCALLTYPE *GetFrameStatistics)(FbDCompDevice *, void *);
    HRESULT (STDMETHODCALLTYPE *CreateTargetForHwnd)(FbDCompDevice *, HWND, BOOL, FbDCompTarget **);
    HRESULT (STDMETHODCALLTYPE *CreateVisual)(FbDCompDevice *, FbDCompVisual **);
} FbDCompDeviceVtbl;
struct FbDCompDevice { const FbDCompDeviceVtbl *lpVtbl; };

typedef struct FbDCompTargetVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(FbDCompTarget *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(FbDCompTarget *);
    ULONG   (STDMETHODCALLTYPE *Release)(FbDCompTarget *);
    HRESULT (STDMETHODCALLTYPE *SetRoot)(FbDCompTarget *, FbDCompVisual *);
} FbDCompTargetVtbl;
struct FbDCompTarget { const FbDCompTargetVtbl *lpVtbl; };

typedef struct FbDCompVisualVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(FbDCompVisual *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(FbDCompVisual *);
    ULONG   (STDMETHODCALLTYPE *Release)(FbDCompVisual *);
    void   *slot3_set_offset_x_0;
    void   *slot4_set_offset_x_1;
    void   *slot5_set_offset_y_0;
    void   *slot6_set_offset_y_1;
    void   *slot7_set_transform_0;
    void   *slot8_set_transform_1;
    void   *slot9_set_transform_parent;
    void   *slot10_set_effect;
    void   *slot11_set_interp_mode;
    void   *slot12_set_border_mode;
    void   *slot13_set_clip_0;
    void   *slot14_set_clip_1;
    HRESULT (STDMETHODCALLTYPE *SetContent)(FbDCompVisual *, IUnknown *);
} FbDCompVisualVtbl;
struct FbDCompVisual { const FbDCompVisualVtbl *lpVtbl; };

_Static_assert(offsetof(FbDCompDeviceVtbl, Commit) == 3u * sizeof(void *), "Commit slot");
_Static_assert(offsetof(FbDCompDeviceVtbl, CreateTargetForHwnd) == 6u * sizeof(void *), "CreateTargetForHwnd slot");
_Static_assert(offsetof(FbDCompDeviceVtbl, CreateVisual) == 7u * sizeof(void *), "CreateVisual slot");
_Static_assert(offsetof(FbDCompTargetVtbl, SetRoot) == 3u * sizeof(void *), "SetRoot slot");
_Static_assert(offsetof(FbDCompVisualVtbl, SetContent) == 15u * sizeof(void *), "SetContent slot");

static const GUID kIidIDCompositionDevice = {
    0xC37EA93Au, 0xE7AAu, 0x450Du, { 0xB1u, 0x6Fu, 0x97u, 0x46u, 0xCBu, 0x04u, 0x07u, 0xF3u }
};
typedef HRESULT (WINAPI *FbDCompCreateDeviceFn)(IUnknown *dxgi_dev, REFIID iid, void **out_dev);

// Dynamic UIA loader matching blood-src/pkg/ui/win/uia_win.c (zero hard import on uiautomationcore.dll).
typedef LRESULT (WINAPI *FbUiaReturnRawFn)(HWND hwnd, WPARAM wparam, LPARAM lparam, void *el);
// Minimal COM signature for DWriteCreateFactory (resolved dynamically from dwrite.dll).
typedef HRESULT (WINAPI *FbDWriteCreateFactoryFn)(int factory_type, const GUID *iid, IUnknown **factory);

static const GUID kIidIDWriteFactory = {
    0xb859ee5au, 0xd838u, 0x4b5bu, { 0xa2u, 0xe8u, 0x1au, 0xdcu, 0x7du, 0x93u, 0xdbu, 0x48u }
};

struct FbUiWinHost {
    HWND                       hwnd;
    HINSTANCE                  hinst;
    wchar_t                    class_name[64];
    uint32_t                   width_px;
    uint32_t                   height_px;
    bool                       close_requested;
    bool                       is_warp;

    // D3D12 core (minimum-power adapter selection avoids waking dGPU).
    IDXGIFactory6             *factory;
    ID3D12Device              *device;
    ID3D12CommandQueue        *queue;
    ID3D12CommandAllocator    *alloc;
    ID3D12GraphicsCommandList *cmd_list;
    ID3D12DescriptorHeap      *rtv_heap;
    ID3D12Resource            *back_buffers[FB_SWAPCHAIN_BUFFERS];
    ID3D12Fence               *fence;
    HANDLE                     fence_event;
    uint64_t                   fence_value;
    UINT                       rtv_inc;

    // DirectComposition visual tree hosting premultiplied SwapChainForComposition.
    IDXGISwapChain3           *swapchain;
    HMODULE                    dcomp_mod;
    FbDCompDevice             *dcomp_dev;
    FbDCompTarget             *dcomp_target;
    FbDCompVisual             *dcomp_visual;

    // Dynamic DirectWrite & UI Automation entrypoints.
    HMODULE                    dwrite_mod;
    IUnknown                  *dwrite_factory;
    HMODULE                    uia_mod;
    FbUiaReturnRawFn           uia_return_raw;
    uint32_t                   last_cmd_count;
};

static volatile LONG g_ui_seq = 1;

static void fb_ui_wait_gpu(FbUiWinHost *h) {
    if (!h || !h->queue || !h->fence || !h->fence_event) return;
    h->fence_value++;
    if (SUCCEEDED(ID3D12CommandQueue_Signal(h->queue, h->fence, h->fence_value))) {
        if (ID3D12Fence_GetCompletedValue(h->fence) < h->fence_value) {
            ID3D12Fence_SetEventOnCompletion(h->fence, h->fence_value, h->fence_event);
            WaitForSingleObject(h->fence_event, 5000u);
        }
    }
}

static void fb_ui_release_targets(FbUiWinHost *h) {
    for (UINT i = 0u; i < FB_SWAPCHAIN_BUFFERS; i++) {
        FB_COM_RELEASE(h->back_buffers[i]);
    }
}

static bool fb_ui_bind_rtvs(FbUiWinHost *h) {
    if (!h->swapchain || !h->rtv_heap || !h->device) return false;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = { 0 };
    ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(h->rtv_heap, &cpu);
    for (UINT i = 0u; i < FB_SWAPCHAIN_BUFFERS; i++) {
        HRESULT hr = IDXGISwapChain3_GetBuffer(h->swapchain, i, &IID_ID3D12Resource,
                                               (void **)&h->back_buffers[i]);
        if (FAILED(hr) || !h->back_buffers[i]) return false;
        ID3D12Device_CreateRenderTargetView(h->device, h->back_buffers[i], NULL, cpu);
        cpu.ptr += h->rtv_inc;
    }
    return true;
}

static LRESULT CALLBACK fb_ui_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    FbUiWinHost *h = (FbUiWinHost *)(uintptr_t)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CLOSE:
            if (h) h->close_requested = true;
            return 0;
        case WM_GETOBJECT:
            // UiaRootObjectId == -25; delegate dynamically when uiautomationcore.dll is present.
            if (h && (LONG)lparam == -25 && h->uia_return_raw != NULL) {
                return h->uia_return_raw(hwnd, wparam, lparam, NULL);
            }
            break;
        case WM_SIZE:
            if (h && wparam != SIZE_MINIMIZED) {
                UINT nw = (UINT)LOWORD(lparam);
                UINT nh = (UINT)HIWORD(lparam);
                if (nw > 0u && nh > 0u && (nw != h->width_px || nh != h->height_px)) {
                    fb_ui_host_resize(h, nw, nh);
                }
            }
            break;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static bool fb_ui_init_d3d12(FbUiWinHost *h, bool prefer_warp) {
    HRESULT hr = CreateDXGIFactory2(0u, &IID_IDXGIFactory6, (void **)&h->factory);
    if (FAILED(hr) || !h->factory) return false;

    IDXGIAdapter1 *adapter = NULL;
    if (!prefer_warp) {
        hr = IDXGIFactory6_EnumAdapterByGpuPreference(
            h->factory, 0u, DXGI_GPU_PREFERENCE_MINIMUM_POWER,
            &IID_IDXGIAdapter1, (void **)&adapter);
        if (SUCCEEDED(hr) && adapter) {
            DXGI_ADAPTER_DESC1 desc;
            memset(&desc, 0, sizeof(desc));
            IDXGIAdapter1_GetDesc1(adapter, &desc);
            h->is_warp = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0u;
        }
    }
    if (!adapter) {
        hr = IDXGIFactory6_EnumWarpAdapter(h->factory, &IID_IDXGIAdapter1, (void **)&adapter);
        if (FAILED(hr) || !adapter) return false;
        h->is_warp = true;
    }

    hr = D3D12CreateDevice((IUnknown *)adapter, D3D_FEATURE_LEVEL_11_0,
                           &IID_ID3D12Device, (void **)&h->device);
    FB_COM_RELEASE(adapter);
    if (FAILED(hr) || !h->device) return false;

    D3D12_COMMAND_QUEUE_DESC qd;
    memset(&qd, 0, sizeof(qd));
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(ID3D12Device_CreateCommandQueue(h->device, &qd, &IID_ID3D12CommandQueue, (void **)&h->queue))) {
        return false;
    }
    if (FAILED(ID3D12Device_CreateCommandAllocator(h->device, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                   &IID_ID3D12CommandAllocator, (void **)&h->alloc))) {
        return false;
    }
    if (FAILED(ID3D12Device_CreateCommandList(h->device, 0u, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                              h->alloc, NULL, &IID_ID3D12GraphicsCommandList,
                                              (void **)&h->cmd_list))) {
        return false;
    }
    ID3D12GraphicsCommandList_Close(h->cmd_list);

    D3D12_DESCRIPTOR_HEAP_DESC hd;
    memset(&hd, 0, sizeof(hd));
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hd.NumDescriptors = FB_SWAPCHAIN_BUFFERS;
    if (FAILED(ID3D12Device_CreateDescriptorHeap(h->device, &hd, &IID_ID3D12DescriptorHeap, (void **)&h->rtv_heap))) {
        return false;
    }
    h->rtv_inc = ID3D12Device_GetDescriptorHandleIncrementSize(h->device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    if (FAILED(ID3D12Device_CreateFence(h->device, 0uLL, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&h->fence))) {
        return false;
    }
    h->fence_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!h->fence_event) return false;

    DXGI_SWAP_CHAIN_DESC1 sd;
    memset(&sd, 0, sizeof(sd));
    sd.Width = h->width_px > 0u ? h->width_px : 1u;
    sd.Height = h->height_px > 0u ? h->height_px : 1u;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1u;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = FB_SWAPCHAIN_BUFFERS;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    IDXGISwapChain1 *sc1 = NULL;
    hr = IDXGIFactory6_CreateSwapChainForComposition(h->factory, (IUnknown *)h->queue, &sd, NULL, &sc1);
    if (FAILED(hr) || !sc1) return false;
    hr = IUnknown_QueryInterface((IUnknown *)sc1, &IID_IDXGISwapChain3, (void **)&h->swapchain);
    FB_COM_RELEASE(sc1);
    if (FAILED(hr) || !h->swapchain) return false;

    if (!fb_ui_bind_rtvs(h)) return false;

    h->dcomp_mod = LoadLibraryW(L"dcomp.dll");
    if (h->dcomp_mod) {
        FARPROC proc = GetProcAddress(h->dcomp_mod, "DCompositionCreateDevice");
        if (proc) {
            FbDCompCreateDeviceFn fn = NULL;
            memcpy(&fn, &proc, sizeof(fn));
            hr = fn(NULL, &kIidIDCompositionDevice, (void **)&h->dcomp_dev);
            if (SUCCEEDED(hr) && h->dcomp_dev) {
                if (SUCCEEDED(h->dcomp_dev->lpVtbl->CreateTargetForHwnd(
                        h->dcomp_dev, h->hwnd, TRUE, &h->dcomp_target)) &&
                    SUCCEEDED(h->dcomp_dev->lpVtbl->CreateVisual(
                        h->dcomp_dev, &h->dcomp_visual))) {
                    h->dcomp_visual->lpVtbl->SetContent(h->dcomp_visual, (IUnknown *)h->swapchain);
                    h->dcomp_target->lpVtbl->SetRoot(h->dcomp_target, h->dcomp_visual);
                    h->dcomp_dev->lpVtbl->Commit(h->dcomp_dev);
                }
            }
        }
    }
    return true;
}

static void fb_ui_init_optional_dwrite_uia(FbUiWinHost *h) {
    h->dwrite_mod = LoadLibraryW(L"dwrite.dll");
    if (h->dwrite_mod) {
        FARPROC proc = GetProcAddress(h->dwrite_mod, "DWriteCreateFactory");
        if (proc) {
            FbDWriteCreateFactoryFn fn = NULL;
            memcpy(&fn, &proc, sizeof(fn));
            // 0 == DWRITE_FACTORY_TYPE_SHARED
            fn(0, &kIidIDWriteFactory, &h->dwrite_factory);
        }
    }
    h->uia_mod = LoadLibraryW(L"uiautomationcore.dll");
    if (h->uia_mod) {
        FARPROC proc = GetProcAddress(h->uia_mod, "UiaReturnRawElementProvider");
        if (proc) {
            memcpy(&h->uia_return_raw, &proc, sizeof(h->uia_return_raw));
        }
    }
}

FbUiWinHost *fb_ui_host_create(const wchar_t *title, uint32_t width_px, uint32_t height_px,
                               bool prefer_warp) {
    FbUiWinHost *h = (FbUiWinHost *)calloc(1u, sizeof(FbUiWinHost));
    if (!h) return NULL;
    h->hinst = GetModuleHandleW(NULL);
    h->width_px = width_px > 0u ? width_px : 1280u;
    h->height_px = height_px > 0u ? height_px : 720u;

    LONG seq = InterlockedIncrement(&g_ui_seq);
    swprintf(h->class_name, 64u, L"FrameBloodUiHost_%ld", seq);

    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = fb_ui_wnd_proc;
    wc.hInstance = h->hinst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = h->class_name;
    if (!RegisterClassW(&wc)) {
        free(h);
        return NULL;
    }

    h->hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, h->class_name,
                              title ? title : L"frame-blood",
                              WS_OVERLAPPEDWINDOW,
                              CW_USEDEFAULT, CW_USEDEFAULT,
                              (int)h->width_px, (int)h->height_px,
                              NULL, NULL, h->hinst, NULL);
    if (!h->hwnd) {
        UnregisterClassW(h->class_name, h->hinst);
        free(h);
        return NULL;
    }
    SetWindowLongPtrW(h->hwnd, GWLP_USERDATA, (LONG_PTR)(uintptr_t)h);

    if (!fb_ui_init_d3d12(h, prefer_warp)) {
        fb_ui_host_destroy(h);
        return NULL;
    }
    fb_ui_init_optional_dwrite_uia(h);
    return h;
}

void fb_ui_host_destroy(FbUiWinHost *h) {
    if (!h) return;
    fb_ui_wait_gpu(h);
    fb_ui_release_targets(h);
    FB_COM_RELEASE(h->dcomp_visual);
    FB_COM_RELEASE(h->dcomp_target);
    FB_COM_RELEASE(h->dcomp_dev);
    if (h->dcomp_mod) FreeLibrary(h->dcomp_mod);
    FB_COM_RELEASE(h->swapchain);
    if (h->fence_event) CloseHandle(h->fence_event);
    FB_COM_RELEASE(h->fence);
    FB_COM_RELEASE(h->rtv_heap);
    FB_COM_RELEASE(h->cmd_list);
    FB_COM_RELEASE(h->alloc);
    FB_COM_RELEASE(h->queue);
    FB_COM_RELEASE(h->device);
    FB_COM_RELEASE(h->factory);
    FB_COM_RELEASE(h->dwrite_factory);
    if (h->dwrite_mod) FreeLibrary(h->dwrite_mod);
    if (h->uia_mod) FreeLibrary(h->uia_mod);
    if (h->hwnd) {
        SetWindowLongPtrW(h->hwnd, GWLP_USERDATA, 0);
        DestroyWindow(h->hwnd);
    }
    UnregisterClassW(h->class_name, h->hinst);
    free(h);
}

bool fb_ui_host_resize(FbUiWinHost *h, uint32_t width_px, uint32_t height_px) {
    if (!h || !h->swapchain || width_px == 0u || height_px == 0u) return false;
    fb_ui_wait_gpu(h);
    fb_ui_release_targets(h);
    HRESULT hr = IDXGISwapChain3_ResizeBuffers(h->swapchain, FB_SWAPCHAIN_BUFFERS,
                                               width_px, height_px, DXGI_FORMAT_B8G8R8A8_UNORM, 0u);
    if (FAILED(hr)) return false;
    h->width_px = width_px;
    h->height_px = height_px;
    return fb_ui_bind_rtvs(h);
}

bool fb_ui_host_submit_frame(FbUiWinHost *h, const FbUiDrawCmd *cmds, uint32_t cmd_count,
                             const uint8_t *text_utf8, uint32_t text_len,
                             uint32_t clear_rgba) {
    (void)cmds;
    (void)text_utf8;
    (void)text_len;
    if (!h || !h->swapchain || !h->device || !h->queue || !h->alloc || !h->cmd_list) return false;

    h->last_cmd_count = cmd_count;
    UINT idx = IDXGISwapChain3_GetCurrentBackBufferIndex(h->swapchain);
    ID3D12Resource *rt = h->back_buffers[idx];
    if (!rt) return false;

    if (FAILED(ID3D12CommandAllocator_Reset(h->alloc))) return false;
    if (FAILED(ID3D12GraphicsCommandList_Reset(h->cmd_list, h->alloc, NULL))) return false;

    D3D12_RESOURCE_BARRIER barrier;
    memset(&barrier, 0, sizeof(barrier));
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = rt;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    ID3D12GraphicsCommandList_ResourceBarrier(h->cmd_list, 1u, &barrier);

    D3D12_CPU_DESCRIPTOR_HANDLE rtv = { 0 };
    ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(h->rtv_heap, &rtv);
    rtv.ptr += (SIZE_T)idx * h->rtv_inc;

    float clear[4] = {
        (float)(clear_rgba & 0xFFu) / 255.0f,
        (float)((clear_rgba >> 8) & 0xFFu) / 255.0f,
        (float)((clear_rgba >> 16) & 0xFFu) / 255.0f,
        (float)((clear_rgba >> 24) & 0xFFu) / 255.0f
    };
    ID3D12GraphicsCommandList_ClearRenderTargetView(h->cmd_list, rtv, clear, 0u, NULL);

    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    ID3D12GraphicsCommandList_ResourceBarrier(h->cmd_list, 1u, &barrier);

    if (FAILED(ID3D12GraphicsCommandList_Close(h->cmd_list))) return false;
    ID3D12CommandList *lists[1] = { (ID3D12CommandList *)h->cmd_list };
    ID3D12CommandQueue_ExecuteCommandLists(h->queue, 1u, lists);
    HRESULT hr = IDXGISwapChain3_Present(h->swapchain, 1u, 0u);
    fb_ui_wait_gpu(h);
    return SUCCEEDED(hr);
}

bool fb_ui_host_measure_text(FbUiWinHost *h, const wchar_t *text, float size_pt,
                             float *out_w, float *out_h) {
    if (!h || !text || !out_w || !out_h) return false;
    size_t n = wcslen(text);
    // Conservative metric estimate until full IDWriteTextLayout shaping path binds in Wave 3.
    *out_w = (float)n * (size_pt * 0.56f);
    *out_h = size_pt * 1.35f;
    return h->dwrite_factory != NULL;
}

void *fb_ui_host_hwnd(const FbUiWinHost *h) {
    return h ? (void *)h->hwnd : NULL;
}

bool fb_ui_host_pump(FbUiWinHost *h, bool *out_close_requested) {
    if (!h || !h->hwnd) return false;
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0u, 0u, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (out_close_requested) *out_close_requested = h->close_requested;
    return !h->close_requested;
}

bool fb_ui_host_trim_working_set(void) {
    return SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1, 0u) != FALSE;
}
