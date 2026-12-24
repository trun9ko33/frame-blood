// Clean-room native Windows D3D12 + DirectComposition renderer C23 ABI for frame-blood.
// Zero mandatory external DLLs (d3dcompiler_47.dll and dxcompiler.dll are loaded lazily on demand).
#ifndef FRAME_BLOOD_D3D12_RENDERER_H
#define FRAME_BLOOD_D3D12_RENDERER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FbPresentationMode {
    FB_PRESENT_FLIP_DISCARD = 0, // DirectComposition / flip model (default)
    FB_PRESENT_BLT_DISCARD  = 1, // Legacy --presentation blt (DXGI_SWAP_EFFECT_DISCARD)
} FbPresentationMode;

typedef struct FbD3D12Config {
    void               *hwnd;              // Target HWND (NULL for headless offscreen mode)
    uint32_t            width;             // Initial pixel width
    uint32_t            height;            // Initial pixel height
    FbPresentationMode  presentation;      // FLIP_DISCARD (default) or BLT_DISCARD
    bool                use_dcomp;         // True for IDCompositionDevice visual tree
    bool                prefer_high_perf;  // False = MINIMUM_POWER (iGPU default), True = dGPU override
    bool                prefer_warp;       // Force WARP software adapter (headless CI)
    bool                enable_debug;      // Enable D3D12 debug layer (only before first device)
    uint32_t            ring_slot_bytes;   // Per-frame upload ring bytes (0 = default 2 MiB)
    const uint8_t      *pso_cache_data;    // Optional persisted ID3D12PipelineLibrary bytes
    size_t              pso_cache_size;    // Size of pso_cache_data
} FbD3D12Config;

typedef struct FbShaderManifestEntry {
    const char *name;
    uint32_t    stage;          // 0 = VS, 1 = PS, 2 = CS
    uint32_t    shader_model;   // 51 = SM 5.1, 60 = SM 6.0
    uint32_t    slot_count;     // Expected SRV/CBV bindings
    const uint8_t *bytecode;    // Optional precompiled DXBC/DXIL blob (NULL = compile lazily)
    size_t      bytecode_len;
} FbShaderManifestEntry;

typedef struct FbD3D12Stats {
    uint64_t generation;
    uint64_t frame_index;
    uint64_t last_fence_completed;
    uint64_t upload_ring_bytes;
    uint32_t adapter_vendor_id;
    uint32_t adapter_device_id;
    uint32_t shadow_atlas_dim;
    uint32_t ssao_width;
    uint32_t ssao_height;
    uint32_t active_external_textures;
    bool     is_warp;
    bool     is_paused;
    bool     has_dcomp;
    bool     has_dxc;
    bool     has_d3dcompiler;
    bool     has_pso_library;
    bool     device_lost;
} FbD3D12Stats;

typedef struct FbD3D12Renderer FbD3D12Renderer;

// Returns pointer to the built-in shader manifest table and writes count to *out_count.
const FbShaderManifestEntry *fb_d3d12_shader_manifest(size_t *out_count);

// Creates a D3D12 + optional DirectComposition renderer instance.
FbD3D12Renderer *fb_d3d12_create(const FbD3D12Config *cfg);

// Waits for GPU idle, releases all COM objects, and frees the renderer.
void fb_d3d12_destroy(FbD3D12Renderer *r);

// Resizes swapchain or headless render target; rebuilds RTVs safely after fence drain.
bool fb_d3d12_resize(FbD3D12Renderer *r, uint32_t width, uint32_t height);

// On-demand 4-light shadow atlas planner & RT allocation (0 = release, 1 = 1024, 2..4 = 2048).
bool fb_d3d12_configure_shadow_atlas(FbD3D12Renderer *r, uint32_t shadow_light_count);

// On-demand half-resolution SCENESSAO depth + AO RT allocation (false = release).
bool fb_d3d12_configure_ssao(FbD3D12Renderer *r, bool enabled);

// Compiles HLSL via lazy d3dcompiler_47.dll (SM 5.0/5.1). dxcompiler.dll is probed lazily for SM 6.x
// availability (reported via stats.has_dxc); SM 6.x targets return false until Wave 3 wires IDxcCompiler3.
// Caller frees *out_blob with fb_d3d12_free_blob().
bool fb_d3d12_compile_hlsl(
    FbD3D12Renderer *r,
    const char      *source,
    size_t           source_len,
    const char      *entry_point,
    const char      *target_profile,
    uint8_t        **out_blob,
    size_t          *out_blob_len
);
void fb_d3d12_free_blob(uint8_t *blob);

// Serializes the active ID3D12PipelineLibrary cache into caller-owned buffer.
// Returns required byte size (if dst is NULL or dst_cap too small, writes nothing and returns size).
size_t fb_d3d12_serialize_pso_cache(FbD3D12Renderer *r, uint8_t *dst, size_t dst_cap);

// Imports a D3D11->D3D12 NT shared video texture handle into slot [0..63] via OpenSharedHandle.
bool fb_d3d12_open_shared_video_texture(
    FbD3D12Renderer *r,
    uint32_t         slot,
    void            *nt_handle
);
void fb_d3d12_release_shared_video_texture(FbD3D12Renderer *r, uint32_t slot);

// Reserves 256-byte aligned slice from the triple-buffered persistently mapped upload ring (0 alloc/frame).
// Returns CPU mapped pointer (NULL on invalid state) and writes GPU virtual address to *out_gpu_va.
uint8_t *fb_d3d12_ring_alloc(
    FbD3D12Renderer *r,
    size_t           bytes,
    size_t           alignment,
    uint64_t        *out_gpu_va
);

// Records clear, transitions backbuffer, submits command list, presents, and advances ring fence.
bool fb_d3d12_begin_clear_present(
    FbD3D12Renderer *r,
    float            clear_r,
    float            clear_g,
    float            clear_b,
    float            clear_a
);

// Drains GPU via fence, releases intermediate RTs (shadow, SSAO, scene, readback), and trims VRAM.
void fb_d3d12_pause_and_trim(FbD3D12Renderer *r);

// Rebuilds intermediate RTs / swapchain lazily on resume after pause_and_trim.
bool fb_d3d12_resume_rebuild(FbD3D12Renderer *r);

// Drains GPU work on the direct queue synchronously.
void fb_d3d12_wait_idle(FbD3D12Renderer *r);

// Queries current renderer telemetry and resource state.
void fb_d3d12_get_stats(const FbD3D12Renderer *r, FbD3D12Stats *out_stats);

// Queries current local DXGI video memory usage in bytes (0 if unavailable).
uint64_t fb_d3d12_query_vram_bytes(const FbD3D12Renderer *r);

#ifdef __cplusplus
}
#endif

#endif // FRAME_BLOOD_D3D12_RENDERER_H
