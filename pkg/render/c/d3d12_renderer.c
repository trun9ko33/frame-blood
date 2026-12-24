// Clean-room native Windows D3D12 + DirectComposition renderer C23 implementation for frame-blood.
//
// Follows blood-src/pkg/ui/win/{d3d12_win.c,shell_win.c} idioms:
// - Prefers DXGI_GPU_PREFERENCE_MINIMUM_POWER (iGPU on hybrid laptops), skips Microsoft Basic
//   Render Driver (0x1414:0x008c) and software adapters, supports opt-in dGPU override & WARP.
// - Pure C23 DirectComposition COM vtables with _Static_assert slot verification.
// - Flip model (DXGI_SWAP_EFFECT_FLIP_DISCARD) via DirectComposition or HWND, plus --presentation blt.
// - Built-in shader manifest table + lazy d3dcompiler_47.dll (SM 5.1) + optional dxcompiler.dll (SM 6.x)
//   + ID3D12PipelineLibrary PSO disk cache.
// - D3D11->D3D12 NT shared video texture interop (OpenSharedHandle).
// - Triple-buffered persistently mapped UPLOAD ring (0 heap alloc/frame).
// - On-demand 4-light shadow atlas RTs (1024 / 2048) and half-res SCENESSAO depth/AO RTs.
// - Pause fence drain + intermediate RT release + VRAM Trim + clean resume rebuild.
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

#include "d3d12_renderer.h"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FB_RING_COUNT          3u
#define FB_SWAPCHAIN_BUFFERS   3u
#define FB_MAX_EXTERNALS       64u
#define FB_MAX_RT_DIM          16384u
#define FB_SHADOW_TILE_DIM     1024u
#define FB_DEFAULT_RING_BYTES  (2u * 1024u * 1024u)
#define FB_SRV_HEAP_CAP        (FB_RING_COUNT * 4u + 16u + FB_MAX_EXTERNALS)
#define FB_SRV_SLOT_EXTERNALS  (FB_RING_COUNT * 4u + 16u)
#define FB_RTV_HEAP_CAP        16u
#define FB_RTV_SLOT_HEADLESS   3u
#define FB_RTV_SLOT_SCENE      4u
#define FB_RTV_SLOT_SHADOW     5u
#define FB_RTV_SLOT_SSAO_DEPTH 6u
#define FB_RTV_SLOT_SSAO_AO    7u

#define FB_COM_RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)

static size_t fb_align_up(size_t v, size_t a) {
    if (a == 0u) return v;
    return (v + a - 1u) & ~(a - 1u);
}

// -----------------------------------------------------------------------------
// Pure C23 DirectComposition COM vtables (matching blood-src/pkg/ui/win/shell_win.c)
// -----------------------------------------------------------------------------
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

struct FbDCompDevice {
    const FbDCompDeviceVtbl *lpVtbl;
};

typedef struct FbDCompTargetVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(FbDCompTarget *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(FbDCompTarget *);
    ULONG   (STDMETHODCALLTYPE *Release)(FbDCompTarget *);
    HRESULT (STDMETHODCALLTYPE *SetRoot)(FbDCompTarget *, FbDCompVisual *);
} FbDCompTargetVtbl;

struct FbDCompTarget {
    const FbDCompTargetVtbl *lpVtbl;
};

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

struct FbDCompVisual {
    const FbDCompVisualVtbl *lpVtbl;
};

_Static_assert(offsetof(FbDCompDeviceVtbl, Commit) == 3u * sizeof(void *), "IDCompositionDevice::Commit slot");
_Static_assert(offsetof(FbDCompDeviceVtbl, CreateTargetForHwnd) == 6u * sizeof(void *), "IDCompositionDevice::CreateTargetForHwnd slot");
_Static_assert(offsetof(FbDCompDeviceVtbl, CreateVisual) == 7u * sizeof(void *), "IDCompositionDevice::CreateVisual slot");
_Static_assert(offsetof(FbDCompTargetVtbl, SetRoot) == 3u * sizeof(void *), "IDCompositionTarget::SetRoot slot");
_Static_assert(offsetof(FbDCompVisualVtbl, SetContent) == 15u * sizeof(void *), "IDCompositionVisual::SetContent slot");

static const GUID FB_IID_IDCompositionDevice =
    { 0xC37EA93Au, 0xE7AAu, 0x450Du, { 0xB1u, 0x6Fu, 0x97u, 0x46u, 0xCBu, 0x04u, 0x07u, 0xF3u } };

typedef HRESULT (WINAPI *PFN_DCompositionCreateDevice)(IUnknown *dxgiDevice, REFIID iid, void **dcompDevice);

// Lazy D3DCompile / DXC function pointers (zero mandatory link dependency).
typedef HRESULT (WINAPI *PFN_D3DCompile)(
    LPCVOID src_data, SIZE_T src_size, LPCSTR src_name,
    const void *defines, void *include_handler,
    LPCSTR entry_point, LPCSTR target,
    UINT flags1, UINT flags2,
    ID3DBlob **code, ID3DBlob **error_msgs
);

typedef HRESULT (WINAPI *PFN_DxcCreateInstance)(REFCLSID rclsid, REFIID riid, LPVOID *ppv);

// -----------------------------------------------------------------------------
// Built-in Shader Bytecode Manifest Table (matches pkg/shader built-in set)
// -----------------------------------------------------------------------------
static const FbShaderManifestEntry g_shader_manifest[] = {
    { "quad",              0u, 51u, 2u, NULL, 0u },
    { "sprite",            1u, 51u, 3u, NULL, 0u },
    { "particle",          0u, 51u, 3u, NULL, 0u },
    { "puppet",            0u, 51u, 4u, NULL, 0u },
    { "puppet_channelmap", 1u, 51u, 2u, NULL, 0u },
    { "shadow_depth",      1u, 51u, 1u, NULL, 0u },
    { "ssao_depth",        1u, 51u, 1u, NULL, 0u },
    { "ssao_compute",      1u, 51u, 2u, NULL, 0u },
    { "now_playing",       1u, 51u, 3u, NULL, 0u },
    { "tone_color_flip",   1u, 51u, 2u, NULL, 0u },
};

const FbShaderManifestEntry *fb_d3d12_shader_manifest(size_t *out_count) {
    if (out_count) *out_count = sizeof(g_shader_manifest) / sizeof(g_shader_manifest[0]);
    return g_shader_manifest;
}

// -----------------------------------------------------------------------------
// Renderer state
// -----------------------------------------------------------------------------
typedef struct FbExtTexSlot {
    ID3D12Resource *tex;
    bool            active;
} FbExtTexSlot;

struct FbD3D12Renderer {
    FbD3D12Config                cfg;
    uint64_t                     generation;
    uint64_t                     frame_index;
    uint32_t                     adapter_vendor_id;
    uint32_t                     adapter_device_id;
    bool                         is_warp;
    bool                         is_paused;
    bool                         device_lost;

    IDXGIFactory6               *factory;
    IDXGIAdapter1               *adapter;
    ID3D12Device                *device;
    ID3D12CommandQueue          *queue;
    ID3D12PipelineLibrary       *pso_library;

    ID3D12DescriptorHeap        *srv_heap;
    ID3D12DescriptorHeap        *rtv_heap;
    uint32_t                     srv_inc;
    uint32_t                     rtv_inc;

    ID3D12CommandAllocator      *allocs[FB_RING_COUNT];
    ID3D12GraphicsCommandList   *cmd;
    ID3D12Fence                 *fence;
    HANDLE                       fence_ev;
    uint64_t                     fence_next;
    uint64_t                     ring_fence[FB_RING_COUNT];
    uint32_t                     ring_ix;

    // Triple-buffered persistently mapped UPLOAD ring (0 heap alloc per frame).
    ID3D12Resource              *ring_buf;
    uint8_t                     *ring_ptr;
    D3D12_GPU_VIRTUAL_ADDRESS    ring_gpu;
    size_t                       ring_slot_bytes;
    size_t                       ring_cursor;

    // Swapchain & optional DirectComposition visual tree.
    IDXGISwapChain3             *swapchain;
    ID3D12Resource              *sc_bufs[FB_SWAPCHAIN_BUFFERS];
    uint32_t                     sc_buf_count;
    HMODULE                      dcomp_mod;
    FbDCompDevice               *dcomp_dev;
    FbDCompTarget               *dcomp_target;
    FbDCompVisual               *dcomp_visual;

    // Headless / intermediate render targets (released on pause_and_trim).
    ID3D12Resource              *headless_rt;
    D3D12_RESOURCE_STATES        headless_state;
    ID3D12Resource              *scene_rt;
    ID3D12Resource              *shadow_atlas_rt;
    uint32_t                     shadow_light_count;
    uint32_t                     shadow_atlas_dim;
    ID3D12Resource              *ssao_depth_rt;
    ID3D12Resource              *ssao_ao_rt;
    bool                         ssao_enabled;
    uint32_t                     ssao_w;
    uint32_t                     ssao_h;

    // External D3D11->D3D12 shared video texture slots.
    FbExtTexSlot                 externals[FB_MAX_EXTERNALS];

    // Lazily loaded shader compiler DLLs.
    HMODULE                      d3dcompiler_mod;
    PFN_D3DCompile               fn_d3dcompile;
    HMODULE                      dxc_mod;
    PFN_DxcCreateInstance        fn_dxc_create;
};

static uint64_t g_fb_generation = 1uLL;
static bool     g_fb_debug_init = false;
static bool     g_fb_debug_on = false;

static D3D12_CPU_DESCRIPTOR_HANDLE fb_srv_cpu(const FbD3D12Renderer *r, uint32_t slot) {
    D3D12_CPU_DESCRIPTOR_HANDLE h;
    ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(r->srv_heap, &h);
    h.ptr += (SIZE_T)slot * (SIZE_T)r->srv_inc;
    return h;
}

static D3D12_CPU_DESCRIPTOR_HANDLE fb_rtv_cpu(const FbD3D12Renderer *r, uint32_t slot) {
    D3D12_CPU_DESCRIPTOR_HANDLE h;
    ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(r->rtv_heap, &h);
    h.ptr += (SIZE_T)slot * (SIZE_T)r->rtv_inc;
    return h;
}

static void fb_wait_fence(FbD3D12Renderer *r, uint64_t val) {
    if (!r || !r->fence || val == 0uLL) return;
    uint64_t cur = ID3D12Fence_GetCompletedValue(r->fence);
    if (cur == UINT64_MAX || cur >= val) return;
    if (r->fence_ev && SUCCEEDED(ID3D12Fence_SetEventOnCompletion(r->fence, val, r->fence_ev))) {
        (void)WaitForSingleObject(r->fence_ev, INFINITE);
        return;
    }
    while (ID3D12Fence_GetCompletedValue(r->fence) < val) {
        SwitchToThread();
    }
}

void fb_d3d12_wait_idle(FbD3D12Renderer *r) {
    if (!r || !r->device || !r->queue || !r->fence || r->device_lost) return;
    if (ID3D12Device_GetDeviceRemovedReason(r->device) != S_OK) {
        r->device_lost = true;
        return;
    }
    uint64_t sig = ++r->fence_next;
    if (SUCCEEDED(ID3D12CommandQueue_Signal(r->queue, r->fence, sig))) {
        fb_wait_fence(r, sig);
    }
}

static ID3D12Resource *fb_create_buffer(
    ID3D12Device *dev, D3D12_HEAP_TYPE heap_type, UINT64 bytes, D3D12_RESOURCE_STATES state
) {
    D3D12_HEAP_PROPERTIES hp = {
        .Type = heap_type,
        .CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
        .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN,
        .CreationNodeMask = 1u,
        .VisibleNodeMask = 1u,
    };
    D3D12_RESOURCE_DESC rd = {
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Alignment = 0uLL,
        .Width = bytes,
        .Height = 1u,
        .DepthOrArraySize = 1u,
        .MipLevels = 1u,
        .Format = DXGI_FORMAT_UNKNOWN,
        .SampleDesc = { 1u, 0u },
        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
        .Flags = D3D12_RESOURCE_FLAG_NONE,
    };
    ID3D12Resource *res = NULL;
    HRESULT hr = ID3D12Device_CreateCommittedResource(
        dev, &hp, D3D12_HEAP_FLAG_NONE, &rd, state, NULL, &IID_ID3D12Resource, (void **)&res
    );
    return SUCCEEDED(hr) ? res : NULL;
}

static ID3D12Resource *fb_create_rt(
    ID3D12Device *dev, uint32_t w, uint32_t h, DXGI_FORMAT fmt, D3D12_RESOURCE_STATES init_state
) {
    D3D12_HEAP_PROPERTIES hp = {
        .Type = D3D12_HEAP_TYPE_DEFAULT,
        .CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
        .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN,
        .CreationNodeMask = 1u,
        .VisibleNodeMask = 1u,
    };
    D3D12_RESOURCE_DESC rd = {
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Alignment = 0uLL,
        .Width = w,
        .Height = h,
        .DepthOrArraySize = 1u,
        .MipLevels = 1u,
        .Format = fmt,
        .SampleDesc = { 1u, 0u },
        .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
        .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
    };
    ID3D12Resource *res = NULL;
    HRESULT hr = ID3D12Device_CreateCommittedResource(
        dev, &hp, D3D12_HEAP_FLAG_NONE, &rd, init_state, NULL, &IID_ID3D12Resource, (void **)&res
    );
    return SUCCEEDED(hr) ? res : NULL;
}

static void fb_barrier(
    ID3D12GraphicsCommandList *cmd, ID3D12Resource *res,
    D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after
) {
    if (before == after) return;
    D3D12_RESOURCE_BARRIER b;
    memset(&b, 0, sizeof(b));
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    ID3D12GraphicsCommandList_ResourceBarrier(cmd, 1u, &b);
}

static void fb_release_intermediate_rts(FbD3D12Renderer *r) {
    FB_COM_RELEASE(r->scene_rt);
    FB_COM_RELEASE(r->shadow_atlas_rt);
    r->shadow_atlas_dim = 0u;
    FB_COM_RELEASE(r->ssao_depth_rt);
    FB_COM_RELEASE(r->ssao_ao_rt);
    r->ssao_w = 0u;
    r->ssao_h = 0u;
}

static void fb_release_targets(FbD3D12Renderer *r) {
    for (uint32_t i = 0u; i < FB_SWAPCHAIN_BUFFERS; i++) {
        FB_COM_RELEASE(r->sc_bufs[i]);
    }
    FB_COM_RELEASE(r->headless_rt);
    r->headless_state = D3D12_RESOURCE_STATE_COMMON;
}

static bool fb_configure_targets(FbD3D12Renderer *r, uint32_t w, uint32_t h) {
    if (!r || !r->device) return false;
    if (w == 0u) w = 1u;
    if (h == 0u) h = 1u;
    if (w > FB_MAX_RT_DIM) w = FB_MAX_RT_DIM;
    if (h > FB_MAX_RT_DIM) h = FB_MAX_RT_DIM;

    fb_wait_fence(r, r->fence_next);
    fb_release_targets(r);
    r->cfg.width = w;
    r->cfg.height = h;

    if (!r->cfg.hwnd) {
        r->headless_rt = fb_create_rt(
            r->device, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, D3D12_RESOURCE_STATE_RENDER_TARGET
        );
        if (!r->headless_rt) return false;
        r->headless_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        ID3D12Device_CreateRenderTargetView(
            r->device, r->headless_rt, NULL, fb_rtv_cpu(r, FB_RTV_SLOT_HEADLESS)
        );
        return true;
    }

    bool use_blt = (r->cfg.presentation == FB_PRESENT_BLT_DISCARD);
    uint32_t buf_count = use_blt ? 2u : FB_SWAPCHAIN_BUFFERS;
    r->sc_buf_count = buf_count;

    if (!r->swapchain) {
        DXGI_SWAP_CHAIN_DESC1 scd;
        memset(&scd, 0, sizeof(scd));
        scd.Width = w;
        scd.Height = h;
        scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scd.SampleDesc.Count = 1u;
        scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scd.BufferCount = buf_count;
        scd.Scaling = DXGI_SCALING_STRETCH;
        scd.SwapEffect = use_blt ? DXGI_SWAP_EFFECT_DISCARD : DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scd.AlphaMode = (!use_blt && r->cfg.use_dcomp)
            ? DXGI_ALPHA_MODE_PREMULTIPLIED
            : DXGI_ALPHA_MODE_IGNORE;

        IDXGISwapChain1 *sc1 = NULL;
        HRESULT hr = E_FAIL;
        if (!use_blt && r->cfg.use_dcomp && r->dcomp_dev) {
            hr = IDXGIFactory6_CreateSwapChainForComposition(
                r->factory, (IUnknown *)r->queue, &scd, NULL, &sc1
            );
            if (SUCCEEDED(hr) && sc1 && r->dcomp_visual) {
                (void)r->dcomp_visual->lpVtbl->SetContent(r->dcomp_visual, (IUnknown *)sc1);
                if (r->dcomp_target) {
                    (void)r->dcomp_target->lpVtbl->SetRoot(r->dcomp_target, r->dcomp_visual);
                }
                (void)r->dcomp_dev->lpVtbl->Commit(r->dcomp_dev);
            }
        } else {
            hr = IDXGIFactory6_CreateSwapChainForHwnd(
                r->factory, (IUnknown *)r->queue, (HWND)r->cfg.hwnd, &scd, NULL, NULL, &sc1
            );
        }
        if (FAILED(hr) || !sc1) return false;
        hr = IDXGISwapChain1_QueryInterface(sc1, &IID_IDXGISwapChain3, (void **)&r->swapchain);
        FB_COM_RELEASE(sc1);
        if (FAILED(hr) || !r->swapchain) return false;
    } else {
        HRESULT hr = IDXGISwapChain3_ResizeBuffers(
            r->swapchain, buf_count, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, 0u
        );
        if (FAILED(hr)) return false;
    }

    for (uint32_t i = 0u; i < buf_count; i++) {
        HRESULT hr = IDXGISwapChain3_GetBuffer(
            r->swapchain, i, &IID_ID3D12Resource, (void **)&r->sc_bufs[i]
        );
        if (FAILED(hr) || !r->sc_bufs[i]) return false;
        ID3D12Device_CreateRenderTargetView(r->device, r->sc_bufs[i], NULL, fb_rtv_cpu(r, i));
    }
    return true;
}

static void fb_init_dcomp(FbD3D12Renderer *r) {
    if (!r->cfg.use_dcomp || !r->cfg.hwnd || r->cfg.presentation == FB_PRESENT_BLT_DISCARD) return;
    r->dcomp_mod = LoadLibraryW(L"dcomp.dll");
    if (!r->dcomp_mod) return;
    PFN_DCompositionCreateDevice fn =
        (PFN_DCompositionCreateDevice)(void *)GetProcAddress(r->dcomp_mod, "DCompositionCreateDevice");
    if (!fn) return;
    if (FAILED(fn(NULL, &FB_IID_IDCompositionDevice, (void **)&r->dcomp_dev)) || !r->dcomp_dev) return;
    if (FAILED(r->dcomp_dev->lpVtbl->CreateTargetForHwnd(r->dcomp_dev, (HWND)r->cfg.hwnd, TRUE, &r->dcomp_target))) {
        return;
    }
    (void)r->dcomp_dev->lpVtbl->CreateVisual(r->dcomp_dev, &r->dcomp_visual);
}

static void fb_try_load_pipeline_library(FbD3D12Renderer *r) {
    ID3D12Device1 *dev1 = NULL;
    if (FAILED(ID3D12Device_QueryInterface(r->device, &IID_ID3D12Device1, (void **)&dev1)) || !dev1) {
        return;
    }
    const void *blob = r->cfg.pso_cache_data;
    SIZE_T size = r->cfg.pso_cache_size;
    HRESULT hr = ID3D12Device1_CreatePipelineLibrary(
        dev1, blob, size, &IID_ID3D12PipelineLibrary, (void **)&r->pso_library
    );
    if (FAILED(hr) && blob && size > 0u) {
        // Stale/corrupt cache bytes: fall back cleanly to an empty pipeline library.
        (void)ID3D12Device1_CreatePipelineLibrary(
            dev1, NULL, 0u, &IID_ID3D12PipelineLibrary, (void **)&r->pso_library
        );
    }
    FB_COM_RELEASE(dev1);
}

FbD3D12Renderer *fb_d3d12_create(const FbD3D12Config *cfg) {
    if (!cfg) return NULL;
    FbD3D12Renderer *r = (FbD3D12Renderer *)calloc(1u, sizeof(FbD3D12Renderer));
    if (!r) return NULL;
    r->cfg = *cfg;
    r->generation = g_fb_generation++;
    r->ring_slot_bytes = cfg->ring_slot_bytes ? fb_align_up((size_t)cfg->ring_slot_bytes, 256u) : FB_DEFAULT_RING_BYTES;

    if (!g_fb_debug_init) {
        g_fb_debug_init = true;
        if (cfg->enable_debug) {
            ID3D12Debug *dbg = NULL;
            if (SUCCEEDED(D3D12GetDebugInterface(&IID_ID3D12Debug, (void **)&dbg)) && dbg) {
                ID3D12Debug_EnableDebugLayer(dbg);
                FB_COM_RELEASE(dbg);
                g_fb_debug_on = true;
            }
        }
    }

    UINT dxgi_flags = g_fb_debug_on ? DXGI_CREATE_FACTORY_DEBUG : 0u;
    HRESULT hr = CreateDXGIFactory2(dxgi_flags, &IID_IDXGIFactory6, (void **)&r->factory);
    if (FAILED(hr) && dxgi_flags != 0u) {
        hr = CreateDXGIFactory2(0u, &IID_IDXGIFactory6, (void **)&r->factory);
    }
    if (FAILED(hr) || !r->factory) {
        fb_d3d12_destroy(r);
        return NULL;
    }

    if (!cfg->prefer_warp) {
        DXGI_GPU_PREFERENCE pref = cfg->prefer_high_perf
            ? DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE
            : DXGI_GPU_PREFERENCE_MINIMUM_POWER;
        for (UINT idx = 0u;; idx++) {
            IDXGIAdapter1 *ad = NULL;
            hr = IDXGIFactory6_EnumAdapterByGpuPreference(
                r->factory, idx, pref, &IID_IDXGIAdapter1, (void **)&ad
            );
            if (hr == DXGI_ERROR_NOT_FOUND || FAILED(hr) || !ad) break;
            DXGI_ADAPTER_DESC1 desc;
            memset(&desc, 0, sizeof(desc));
            HRESULT hd = IDXGIAdapter1_GetDesc1(ad, &desc);
            bool is_basic_render = (desc.VendorId == 0x1414u && desc.DeviceId == 0x008cu);
            bool skip = FAILED(hd) || ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0u) || is_basic_render;
            if (!skip) {
                hr = D3D12CreateDevice((IUnknown *)ad, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&r->device);
                if (SUCCEEDED(hr) && r->device) {
                    r->adapter = ad;
                    r->adapter_vendor_id = desc.VendorId;
                    r->adapter_device_id = desc.DeviceId;
                    break;
                }
                FB_COM_RELEASE(r->device);
            }
            FB_COM_RELEASE(ad);
        }
    }

    if (!r->device) {
        IDXGIAdapter1 *warp = NULL;
        hr = IDXGIFactory6_EnumWarpAdapter(r->factory, &IID_IDXGIAdapter1, (void **)&warp);
        if (SUCCEEDED(hr) && warp) {
            hr = D3D12CreateDevice((IUnknown *)warp, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&r->device);
            if (SUCCEEDED(hr) && r->device) {
                r->adapter = warp;
                r->is_warp = true;
                r->adapter_vendor_id = 0x1414u;
                r->adapter_device_id = 0x008cu;
            } else {
                FB_COM_RELEASE(warp);
            }
        }
        if (!r->device) {
            fb_d3d12_destroy(r);
            return NULL;
        }
    }

    D3D12_COMMAND_QUEUE_DESC qd = {
        .Type = D3D12_COMMAND_LIST_TYPE_DIRECT,
        .Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL,
        .Flags = D3D12_COMMAND_QUEUE_FLAG_NONE,
        .NodeMask = 0u,
    };
    if (FAILED(ID3D12Device_CreateCommandQueue(r->device, &qd, &IID_ID3D12CommandQueue, (void **)&r->queue))) {
        fb_d3d12_destroy(r);
        return NULL;
    }

    // Tightly bounded descriptor heaps (no sampler heap: static samplers live in root sig).
    D3D12_DESCRIPTOR_HEAP_DESC srv_d = {
        .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
        .NumDescriptors = FB_SRV_HEAP_CAP,
        .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
        .NodeMask = 0u,
    };
    D3D12_DESCRIPTOR_HEAP_DESC rtv_d = {
        .Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
        .NumDescriptors = FB_RTV_HEAP_CAP,
        .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE,
        .NodeMask = 0u,
    };
    if (FAILED(ID3D12Device_CreateDescriptorHeap(r->device, &srv_d, &IID_ID3D12DescriptorHeap, (void **)&r->srv_heap)) ||
        FAILED(ID3D12Device_CreateDescriptorHeap(r->device, &rtv_d, &IID_ID3D12DescriptorHeap, (void **)&r->rtv_heap))) {
        fb_d3d12_destroy(r);
        return NULL;
    }
    r->srv_inc = ID3D12Device_GetDescriptorHandleIncrementSize(r->device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    r->rtv_inc = ID3D12Device_GetDescriptorHandleIncrementSize(r->device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    for (uint32_t i = 0u; i < FB_RING_COUNT; i++) {
        if (FAILED(ID3D12Device_CreateCommandAllocator(
                r->device, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&r->allocs[i]))) {
            fb_d3d12_destroy(r);
            return NULL;
        }
    }
    if (FAILED(ID3D12Device_CreateCommandList(
            r->device, 0u, D3D12_COMMAND_LIST_TYPE_DIRECT, r->allocs[0], NULL,
            &IID_ID3D12GraphicsCommandList, (void **)&r->cmd))) {
        fb_d3d12_destroy(r);
        return NULL;
    }
    (void)ID3D12GraphicsCommandList_Close(r->cmd);

    if (FAILED(ID3D12Device_CreateFence(r->device, 0uLL, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&r->fence))) {
        fb_d3d12_destroy(r);
        return NULL;
    }
    r->fence_ev = CreateEventW(NULL, FALSE, FALSE, NULL);

    // Persistently mapped triple-buffered upload ring (0 alloc/frame).
    UINT64 total_ring = (UINT64)r->ring_slot_bytes * (UINT64)FB_RING_COUNT;
    r->ring_buf = fb_create_buffer(r->device, D3D12_HEAP_TYPE_UPLOAD, total_ring, D3D12_RESOURCE_STATE_GENERIC_READ);
    if (!r->ring_buf) {
        fb_d3d12_destroy(r);
        return NULL;
    }
    D3D12_RANGE zero_range = { 0u, 0u };
    if (FAILED(ID3D12Resource_Map(r->ring_buf, 0u, &zero_range, (void **)&r->ring_ptr)) || !r->ring_ptr) {
        fb_d3d12_destroy(r);
        return NULL;
    }
    r->ring_gpu = ID3D12Resource_GetGPUVirtualAddress(r->ring_buf);

    fb_try_load_pipeline_library(r);
    fb_init_dcomp(r);

    if (!fb_configure_targets(r, cfg->width ? cfg->width : 1u, cfg->height ? cfg->height : 1u)) {
        fb_d3d12_destroy(r);
        return NULL;
    }
    return r;
}

void fb_d3d12_destroy(FbD3D12Renderer *r) {
    if (!r) return;
    fb_d3d12_wait_idle(r);
    for (uint32_t i = 0u; i < FB_MAX_EXTERNALS; i++) {
        FB_COM_RELEASE(r->externals[i].tex);
        r->externals[i].active = false;
    }
    fb_release_intermediate_rts(r);
    fb_release_targets(r);
    FB_COM_RELEASE(r->swapchain);
    if (r->dcomp_visual) { r->dcomp_visual->lpVtbl->Release(r->dcomp_visual); r->dcomp_visual = NULL; }
    if (r->dcomp_target) { r->dcomp_target->lpVtbl->Release(r->dcomp_target); r->dcomp_target = NULL; }
    if (r->dcomp_dev)    { r->dcomp_dev->lpVtbl->Release(r->dcomp_dev); r->dcomp_dev = NULL; }
    if (r->dcomp_mod)    { FreeLibrary(r->dcomp_mod); r->dcomp_mod = NULL; }
    if (r->ring_buf && r->ring_ptr) {
        ID3D12Resource_Unmap(r->ring_buf, 0u, NULL);
        r->ring_ptr = NULL;
    }
    FB_COM_RELEASE(r->ring_buf);
    if (r->fence_ev) { CloseHandle(r->fence_ev); r->fence_ev = NULL; }
    FB_COM_RELEASE(r->fence);
    FB_COM_RELEASE(r->cmd);
    for (uint32_t i = 0u; i < FB_RING_COUNT; i++) FB_COM_RELEASE(r->allocs[i]);
    FB_COM_RELEASE(r->rtv_heap);
    FB_COM_RELEASE(r->srv_heap);
    FB_COM_RELEASE(r->pso_library);
    FB_COM_RELEASE(r->queue);
    FB_COM_RELEASE(r->device);
    FB_COM_RELEASE(r->adapter);
    FB_COM_RELEASE(r->factory);
    if (r->dxc_mod) { FreeLibrary(r->dxc_mod); r->dxc_mod = NULL; }
    if (r->d3dcompiler_mod) { FreeLibrary(r->d3dcompiler_mod); r->d3dcompiler_mod = NULL; }
    free(r);
}

bool fb_d3d12_resize(FbD3D12Renderer *r, uint32_t width, uint32_t height) {
    if (!r) return false;
    bool ok = fb_configure_targets(r, width, height);
    if (ok && r->ssao_enabled) {
        ok = fb_d3d12_configure_ssao(r, true);
    }
    return ok;
}

bool fb_d3d12_configure_shadow_atlas(FbD3D12Renderer *r, uint32_t shadow_light_count) {
    if (!r || !r->device) return false;
    r->shadow_light_count = shadow_light_count;
    if (shadow_light_count == 0u) {
        if (r->shadow_atlas_rt) {
            fb_d3d12_wait_idle(r);
            FB_COM_RELEASE(r->shadow_atlas_rt);
        }
        r->shadow_atlas_dim = 0u;
        return true;
    }
    uint32_t dim = (shadow_light_count == 1u) ? FB_SHADOW_TILE_DIM : (FB_SHADOW_TILE_DIM * 2u);
    if (r->shadow_atlas_rt && r->shadow_atlas_dim == dim) return true;
    fb_d3d12_wait_idle(r);
    FB_COM_RELEASE(r->shadow_atlas_rt);
    r->shadow_atlas_rt = fb_create_rt(
        r->device, dim, dim, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_STATE_RENDER_TARGET
    );
    if (!r->shadow_atlas_rt) return false;
    r->shadow_atlas_dim = dim;
    ID3D12Device_CreateRenderTargetView(
        r->device, r->shadow_atlas_rt, NULL, fb_rtv_cpu(r, FB_RTV_SLOT_SHADOW)
    );
    return true;
}

bool fb_d3d12_configure_ssao(FbD3D12Renderer *r, bool enabled) {
    if (!r || !r->device) return false;
    r->ssao_enabled = enabled;
    if (!enabled) {
        if (r->ssao_depth_rt || r->ssao_ao_rt) {
            fb_d3d12_wait_idle(r);
            FB_COM_RELEASE(r->ssao_depth_rt);
            FB_COM_RELEASE(r->ssao_ao_rt);
        }
        r->ssao_w = 0u;
        r->ssao_h = 0u;
        return true;
    }
    uint32_t hw = (r->cfg.width / 2u) ? (r->cfg.width / 2u) : 1u;
    uint32_t hh = (r->cfg.height / 2u) ? (r->cfg.height / 2u) : 1u;
    if (r->ssao_depth_rt && r->ssao_ao_rt && r->ssao_w == hw && r->ssao_h == hh) return true;
    fb_d3d12_wait_idle(r);
    FB_COM_RELEASE(r->ssao_depth_rt);
    FB_COM_RELEASE(r->ssao_ao_rt);
    r->ssao_depth_rt = fb_create_rt(
        r->device, hw, hh, DXGI_FORMAT_R16_FLOAT, D3D12_RESOURCE_STATE_RENDER_TARGET
    );
    r->ssao_ao_rt = fb_create_rt(
        r->device, hw, hh, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_STATE_RENDER_TARGET
    );
    if (!r->ssao_depth_rt || !r->ssao_ao_rt) {
        FB_COM_RELEASE(r->ssao_depth_rt);
        FB_COM_RELEASE(r->ssao_ao_rt);
        return false;
    }
    r->ssao_w = hw;
    r->ssao_h = hh;
    ID3D12Device_CreateRenderTargetView(
        r->device, r->ssao_depth_rt, NULL, fb_rtv_cpu(r, FB_RTV_SLOT_SSAO_DEPTH)
    );
    ID3D12Device_CreateRenderTargetView(
        r->device, r->ssao_ao_rt, NULL, fb_rtv_cpu(r, FB_RTV_SLOT_SSAO_AO)
    );
    return true;
}

static void fb_ensure_shader_compilers(FbD3D12Renderer *r) {
    if (!r->d3dcompiler_mod) {
        r->d3dcompiler_mod = LoadLibraryW(L"d3dcompiler_47.dll");
        if (r->d3dcompiler_mod) {
            r->fn_d3dcompile = (PFN_D3DCompile)(void *)GetProcAddress(r->d3dcompiler_mod, "D3DCompile");
        }
    }
    if (!r->dxc_mod) {
        r->dxc_mod = LoadLibraryW(L"dxcompiler.dll");
        if (r->dxc_mod) {
            r->fn_dxc_create = (PFN_DxcCreateInstance)(void *)GetProcAddress(r->dxc_mod, "DxcCreateInstance");
        }
    }
}

bool fb_d3d12_compile_hlsl(
    FbD3D12Renderer *r,
    const char      *source,
    size_t           source_len,
    const char      *entry_point,
    const char      *target_profile,
    uint8_t        **out_blob,
    size_t          *out_blob_len
) {
    if (!r || !source || !entry_point || !target_profile || !out_blob || !out_blob_len) return false;
    *out_blob = NULL;
    *out_blob_len = 0u;
    fb_ensure_shader_compilers(r);
    // Reject SM 6.x profiles explicitly until Wave 3 wires IDxcCompiler3 dispatch via dxcompiler.dll.
    if (strstr(target_profile, "_6_") != NULL) return false;
    if (!r->fn_d3dcompile) return false;

    ID3DBlob *code = NULL;
    ID3DBlob *err = NULL;
    HRESULT hr = r->fn_d3dcompile(
        source, source_len, "frame_blood.hlsl", NULL, NULL,
        entry_point, target_profile, (1u << 15) /* D3DCOMPILE_OPTIMIZATION_LEVEL3 */, 0u,
        &code, &err
    );
    FB_COM_RELEASE(err);
    if (FAILED(hr) || !code) {
        FB_COM_RELEASE(code);
        return false;
    }
    size_t sz = ID3D10Blob_GetBufferSize(code);
    uint8_t *copy = (uint8_t *)malloc(sz ? sz : 1u);
    if (!copy) {
        FB_COM_RELEASE(code);
        return false;
    }
    if (sz > 0u) memcpy(copy, ID3D10Blob_GetBufferPointer(code), sz);
    FB_COM_RELEASE(code);
    *out_blob = copy;
    *out_blob_len = sz;
    return true;
}

void fb_d3d12_free_blob(uint8_t *blob) {
    free(blob);
}

size_t fb_d3d12_serialize_pso_cache(FbD3D12Renderer *r, uint8_t *dst, size_t dst_cap) {
    if (!r || !r->pso_library) return 0u;
    SIZE_T needed = ID3D12PipelineLibrary_GetSerializedSize(r->pso_library);
    if (!dst || dst_cap < needed || needed == 0u) return needed;
    if (FAILED(ID3D12PipelineLibrary_Serialize(r->pso_library, dst, needed))) {
        return 0u;
    }
    return needed;
}

bool fb_d3d12_open_shared_video_texture(
    FbD3D12Renderer *r,
    uint32_t         slot,
    void            *nt_handle
) {
    if (!r || !r->device || !nt_handle || slot >= FB_MAX_EXTERNALS) return false;
    fb_d3d12_release_shared_video_texture(r, slot);
    ID3D12Resource *tex = NULL;
    HRESULT hr = ID3D12Device_OpenSharedHandle(
        r->device, (HANDLE)nt_handle, &IID_ID3D12Resource, (void **)&tex
    );
    if (FAILED(hr) || !tex) return false;
    D3D12_RESOURCE_DESC desc;
    ID3D12Resource_GetDesc(tex, &desc);
    D3D12_SHADER_RESOURCE_VIEW_DESC srvd;
    memset(&srvd, 0, sizeof(srvd));
    srvd.Format = desc.Format;
    srvd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvd.Texture2D.MipLevels = 1u;
    ID3D12Device_CreateShaderResourceView(
        r->device, tex, &srvd, fb_srv_cpu(r, FB_SRV_SLOT_EXTERNALS + slot)
    );
    r->externals[slot].tex = tex;
    r->externals[slot].active = true;
    return true;
}

void fb_d3d12_release_shared_video_texture(FbD3D12Renderer *r, uint32_t slot) {
    if (!r || slot >= FB_MAX_EXTERNALS) return;
    if (r->externals[slot].tex) {
        fb_d3d12_wait_idle(r);
        FB_COM_RELEASE(r->externals[slot].tex);
    }
    r->externals[slot].active = false;
}

uint8_t *fb_d3d12_ring_alloc(
    FbD3D12Renderer *r,
    size_t           bytes,
    size_t           alignment,
    uint64_t        *out_gpu_va
) {
    if (!r || !r->ring_ptr || bytes == 0u) return NULL;
    size_t al = alignment ? alignment : 256u;
    size_t aligned = fb_align_up(r->ring_cursor, al);
    if (aligned + bytes > r->ring_slot_bytes) return NULL;
    size_t base = (size_t)r->ring_ix * r->ring_slot_bytes + aligned;
    r->ring_cursor = aligned + bytes;
    if (out_gpu_va) *out_gpu_va = (uint64_t)r->ring_gpu + (uint64_t)base;
    return r->ring_ptr + base;
}

bool fb_d3d12_begin_clear_present(
    FbD3D12Renderer *r,
    float            clear_r,
    float            clear_g,
    float            clear_b,
    float            clear_a
) {
    if (!r || !r->device || !r->queue || r->device_lost || r->is_paused) return false;
    uint32_t ridx = r->ring_ix;
    fb_wait_fence(r, r->ring_fence[ridx]);
    r->ring_cursor = 0u;

    if (FAILED(ID3D12CommandAllocator_Reset(r->allocs[ridx]))) return false;
    if (FAILED(ID3D12GraphicsCommandList_Reset(r->cmd, r->allocs[ridx], NULL))) return false;

    ID3D12Resource *rt = NULL;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv;
    if (!r->cfg.hwnd) {
        rt = r->headless_rt;
        rtv = fb_rtv_cpu(r, FB_RTV_SLOT_HEADLESS);
    } else if (r->swapchain) {
        UINT bb = IDXGISwapChain3_GetCurrentBackBufferIndex(r->swapchain);
        if (bb >= r->sc_buf_count) bb = 0u;
        rt = r->sc_bufs[bb];
        rtv = fb_rtv_cpu(r, bb);
        fb_barrier(r->cmd, rt, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    if (!rt) {
        (void)ID3D12GraphicsCommandList_Close(r->cmd);
        return false;
    }

    float color[4] = { clear_r, clear_g, clear_b, clear_a };
    ID3D12GraphicsCommandList_ClearRenderTargetView(r->cmd, rtv, color, 0u, NULL);
    if (r->cfg.hwnd && r->swapchain) {
        fb_barrier(r->cmd, rt, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    }
    if (FAILED(ID3D12GraphicsCommandList_Close(r->cmd))) return false;

    ID3D12CommandList *lists[1] = { (ID3D12CommandList *)r->cmd };
    ID3D12CommandQueue_ExecuteCommandLists(r->queue, 1u, lists);

    if (r->swapchain) {
        HRESULT phr = IDXGISwapChain3_Present(r->swapchain, 1u, 0u);
        if (phr == DXGI_ERROR_DEVICE_REMOVED || phr == DXGI_ERROR_DEVICE_RESET) {
            r->device_lost = true;
            return false;
        }
    }

    uint64_t sig = ++r->fence_next;
    if (SUCCEEDED(ID3D12CommandQueue_Signal(r->queue, r->fence, sig))) {
        r->ring_fence[ridx] = sig;
    }
    r->ring_ix = (ridx + 1u) % FB_RING_COUNT;
    r->frame_index++;
    return true;
}

void fb_d3d12_pause_and_trim(FbD3D12Renderer *r) {
    if (!r || r->is_paused) return;
    r->is_paused = true;
    fb_d3d12_wait_idle(r);
    fb_release_intermediate_rts(r);

    // Trim DXGI video memory & release residency budget pressure while wallpaper is paused.
    if (r->adapter) {
        IDXGIAdapter3 *ad3 = NULL;
        if (SUCCEEDED(IDXGIAdapter1_QueryInterface(r->adapter, &IID_IDXGIAdapter3, (void **)&ad3)) && ad3) {
            (void)IDXGIAdapter3_SetVideoMemoryReservation(
                ad3, 0u, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, 0uLL
            );
            FB_COM_RELEASE(ad3);
        }
    }
    if (r->device) {
        IDXGIDevice3 *dxgi3 = NULL;
        if (SUCCEEDED(ID3D12Device_QueryInterface(r->device, &IID_IDXGIDevice3, (void **)&dxgi3)) && dxgi3) {
            IDXGIDevice3_Trim(dxgi3);
            FB_COM_RELEASE(dxgi3);
        }
    }
}

bool fb_d3d12_resume_rebuild(FbD3D12Renderer *r) {
    if (!r) return false;
    if (r->device_lost) return false;
    r->is_paused = false;
    if (!fb_configure_targets(r, r->cfg.width, r->cfg.height)) return false;
    if (r->shadow_light_count > 0u) {
        if (!fb_d3d12_configure_shadow_atlas(r, r->shadow_light_count)) return false;
    }
    if (r->ssao_enabled) {
        if (!fb_d3d12_configure_ssao(r, true)) return false;
    }
    return true;
}

void fb_d3d12_get_stats(const FbD3D12Renderer *r, FbD3D12Stats *out_stats) {
    if (!out_stats) return;
    memset(out_stats, 0, sizeof(*out_stats));
    if (!r) return;
    uint32_t active_ext = 0u;
    for (uint32_t i = 0u; i < FB_MAX_EXTERNALS; i++) {
        if (r->externals[i].active) active_ext++;
    }
    out_stats->generation = r->generation;
    out_stats->frame_index = r->frame_index;
    out_stats->last_fence_completed = r->fence ? ID3D12Fence_GetCompletedValue(r->fence) : 0uLL;
    out_stats->upload_ring_bytes = (uint64_t)r->ring_slot_bytes * (uint64_t)FB_RING_COUNT;
    out_stats->adapter_vendor_id = r->adapter_vendor_id;
    out_stats->adapter_device_id = r->adapter_device_id;
    out_stats->shadow_atlas_dim = r->shadow_atlas_dim;
    out_stats->ssao_width = r->ssao_w;
    out_stats->ssao_height = r->ssao_h;
    out_stats->active_external_textures = active_ext;
    out_stats->is_warp = r->is_warp;
    out_stats->is_paused = r->is_paused;
    out_stats->has_dcomp = (r->dcomp_dev != NULL);
    out_stats->has_dxc = (r->fn_dxc_create != NULL);
    out_stats->has_d3dcompiler = (r->fn_d3dcompile != NULL);
    out_stats->has_pso_library = (r->pso_library != NULL);
    out_stats->device_lost = r->device_lost;
}

uint64_t fb_d3d12_query_vram_bytes(const FbD3D12Renderer *r) {
    if (!r || !r->adapter) return 0uLL;
    IDXGIAdapter3 *ad3 = NULL;
    if (FAILED(IDXGIAdapter1_QueryInterface(r->adapter, &IID_IDXGIAdapter3, (void **)&ad3)) || !ad3) {
        return 0uLL;
    }
    DXGI_QUERY_VIDEO_MEMORY_INFO info;
    memset(&info, 0, sizeof(info));
    HRESULT hr = IDXGIAdapter3_QueryVideoMemoryInfo(
        ad3, 0u, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info
    );
    FB_COM_RELEASE(ad3);
    if (FAILED(hr)) return 0uLL;
    return (uint64_t)info.CurrentUsage;
}
