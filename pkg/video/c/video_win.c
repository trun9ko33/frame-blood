#include "video_win.h"

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include <objbase.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <stdlib.h>
#include <string.h>

/* Local static GUIDs/keys avoid pulling uuid.lib or mfplat static GUID bloat. */
static const IID FB_IID_IDXGIResource1 = {
    0x30961379u, 0x4609u, 0x4A41u, {0x99u, 0x8Eu, 0x54u, 0xFEu, 0x56u, 0x7Eu, 0xE0u, 0xC1u}
};
static const IID FB_IID_IDXGIKeyedMutex = {
    0x9D8E1289u, 0xD7B3u, 0x465Fu, {0x81u, 0x26u, 0x25u, 0x0Eu, 0x34u, 0x9Au, 0xF8u, 0x5Du}
};
static const IID FB_IID_ID3D11Texture2D = {
    0x6F15AAF2u, 0xD208u, 0x4E89u, {0x9Au, 0xB4u, 0x48u, 0x95u, 0x35u, 0xD3u, 0x4Fu, 0x9Cu}
};
static const IID FB_IID_IMFDXGIBuffer = {
    0xE7174CFAu, 0x1C9Eu, 0x48B1u, {0x88u, 0x66u, 0x62u, 0x62u, 0x26u, 0xBFu, 0xC2u, 0x58u}
};
static const IID FB_IID_ID3D12Resource = {
    0x696442BEu, 0xA72Eu, 0x4059u, {0xBCu, 0x79u, 0x5Bu, 0x5Cu, 0x98u, 0x04u, 0x0Fu, 0xADu}
};
static const GUID FB_MF_READWRITE_ENABLE_HW = {
    0xA634A91Cu, 0x822Bu, 0x41B9u, {0xA4u, 0x94u, 0x4Du, 0xE4u, 0x64u, 0x36u, 0x12u, 0xB0u}
};
static const GUID FB_MF_SOURCE_READER_D3D_MGR = {
    0xEC822DA2u, 0xE1E9u, 0x4B29u, {0xA0u, 0xD8u, 0x56u, 0x3Cu, 0x71u, 0x9Fu, 0x52u, 0x69u}
};
static const GUID FB_MF_SOURCE_READER_ADV_VP = {
    0x0F958F9Bu, 0x1D5Au, 0x489Eu, {0x8Fu, 0x6Du, 0x4Du, 0xC5u, 0x4Bu, 0x9Eu, 0x9Au, 0xA4u}
};
static const GUID FB_MF_MT_MAJOR_TYPE = {
    0x48EBA18Eu, 0xF8C9u, 0x4687u, {0xBFu, 0x11u, 0x0Au, 0x74u, 0xC9u, 0xF9u, 0x6Au, 0x8Fu}
};
static const GUID FB_MF_MT_SUBTYPE = {
    0xF7E34C9Au, 0x42E8u, 0x4714u, {0xB7u, 0x4Bu, 0xCBu, 0x29u, 0xD7u, 0x2Cu, 0x35u, 0xE5u}
};
static const GUID FB_MF_MT_FRAME_SIZE = {
    0x1652C33Du, 0xD6B2u, 0x4012u, {0xB8u, 0x34u, 0x72u, 0x03u, 0x08u, 0x49u, 0xA3u, 0x7Du}
};
static const GUID FB_MFMediaType_Video = {
    0x73646976u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xAAu, 0x00u, 0x38u, 0x9Bu, 0x71u}
};
static const GUID FB_MFVideoFormat_RGB32 = {
    0x00000016u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xAAu, 0x00u, 0x38u, 0x9Bu, 0x71u}
};

struct fb_mf_player {
    int mf_started;
    UINT reset_token;
    IMFDXGIDeviceManager* dxgi_mgr;
    IMFSourceReader* reader;
    ID3D11Device* d3d11_dev;
    ID3D11DeviceContext* d3d11_imm_ctx;
    ID3D11Texture2D* shared_d3d11_tex;
    IDXGIKeyedMutex* shared_mutex;
    HANDLE shared_nt_handle;
    ID3D12Resource* shared_d3d12_res;
    uint32_t width;
    uint32_t height;
};

static fb_video_status_t fb_mf_create_shared_interop(
    fb_mf_player_t* p, ID3D12Device* d3d12_dev) {
    if (!p->d3d11_dev || p->width == 0u || p->height == 0u) {
        return FB_VIDEO_OK;
    }
    D3D11_TEXTURE2D_DESC desc;
    memset(&desc, 0, sizeof(desc));
    desc.Width = p->width;
    desc.Height = p->height;
    desc.MipLevels = 1u;
    desc.ArraySize = 1u;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1u;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;

    HRESULT hr = ID3D11Device_CreateTexture2D(p->d3d11_dev, &desc, NULL, &p->shared_d3d11_tex);
    if (FAILED(hr) || !p->shared_d3d11_tex) return FB_VIDEO_E_D3D;

    IDXGIResource1* res1 = NULL;
    hr = ID3D11Texture2D_QueryInterface(p->shared_d3d11_tex, &FB_IID_IDXGIResource1, (void**)&res1);
    if (FAILED(hr) || !res1) return FB_VIDEO_E_D3D;

    hr = IDXGIResource1_CreateSharedHandle(res1, NULL, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, NULL, &p->shared_nt_handle);
    IDXGIResource1_Release(res1);
    if (FAILED(hr) || !p->shared_nt_handle) return FB_VIDEO_E_D3D;

    (void)ID3D11Texture2D_QueryInterface(p->shared_d3d11_tex, &FB_IID_IDXGIKeyedMutex, (void**)&p->shared_mutex);

    if (d3d12_dev) {
        hr = ID3D12Device_OpenSharedHandle(
            d3d12_dev, p->shared_nt_handle, &FB_IID_ID3D12Resource, (void**)&p->shared_d3d12_res);
        if (FAILED(hr)) return FB_VIDEO_E_D3D;
    }
    return FB_VIDEO_OK;
}

fb_video_status_t fb_mf_player_open(
    fb_mf_player_t** out_player,
    const wchar_t* url_or_path,
    void* d3d11_device_ptr,
    void* d3d12_device_ptr) {
    if (!out_player || !url_or_path) return FB_VIDEO_E_INVALID_ARG;
    *out_player = NULL;

    fb_mf_player_t* p = (fb_mf_player_t*)calloc(1, sizeof(fb_mf_player_t));
    if (!p) return FB_VIDEO_E_OUT_OF_MEMORY;

    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    if (FAILED(hr)) {
        free(p);
        return FB_VIDEO_E_MF_INIT;
    }
    p->mf_started = 1;

    IMFAttributes* attrs = NULL;
    hr = MFCreateAttributes(&attrs, 3u);
    if (FAILED(hr) || !attrs) {
        fb_mf_player_close(p);
        return FB_VIDEO_E_MF_INIT;
    }
    (void)IMFAttributes_SetUINT32(attrs, &FB_MF_READWRITE_ENABLE_HW, 1u);
    (void)IMFAttributes_SetUINT32(attrs, &FB_MF_SOURCE_READER_ADV_VP, 1u);

    if (d3d11_device_ptr) {
        p->d3d11_dev = (ID3D11Device*)d3d11_device_ptr;
        ID3D11Device_AddRef(p->d3d11_dev);
        ID3D11Device_GetImmediateContext(p->d3d11_dev, &p->d3d11_imm_ctx);
        hr = MFCreateDXGIDeviceManager(&p->reset_token, &p->dxgi_mgr);
        if (SUCCEEDED(hr) && p->dxgi_mgr) {
            hr = IMFDXGIDeviceManager_ResetDevice(p->dxgi_mgr, (IUnknown*)p->d3d11_dev, p->reset_token);
            if (SUCCEEDED(hr)) {
                (void)IMFAttributes_SetUnknown(attrs, &FB_MF_SOURCE_READER_D3D_MGR, (IUnknown*)p->dxgi_mgr);
            }
        }
    }

    hr = MFCreateSourceReaderFromURL(url_or_path, attrs, &p->reader);
    IMFAttributes_Release(attrs);
    if (FAILED(hr) || !p->reader) {
        fb_mf_player_close(p);
        return FB_VIDEO_E_OPEN;
    }

    IMFMediaType* out_type = NULL;
    hr = MFCreateMediaType(&out_type);
    if (SUCCEEDED(hr) && out_type) {
        (void)IMFMediaType_SetGUID(out_type, &FB_MF_MT_MAJOR_TYPE, &FB_MFMediaType_Video);
        (void)IMFMediaType_SetGUID(out_type, &FB_MF_MT_SUBTYPE, &FB_MFVideoFormat_RGB32);
        (void)IMFSourceReader_SetCurrentMediaType(
            p->reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, out_type);
        IMFMediaType_Release(out_type);
    }

    IMFMediaType* cur_type = NULL;
    if (SUCCEEDED(IMFSourceReader_GetCurrentMediaType(
            p->reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur_type)) && cur_type) {
        UINT64 frame_size = 0u;
        if (SUCCEEDED(IMFMediaType_GetUINT64(cur_type, &FB_MF_MT_FRAME_SIZE, &frame_size))) {
            p->width = (uint32_t)(frame_size >> 32);
            p->height = (uint32_t)(frame_size & 0xFFFFFFFFu);
        }
        IMFMediaType_Release(cur_type);
    }

    if (p->d3d11_dev) {
        const fb_video_status_t ist = fb_mf_create_shared_interop(p, (ID3D12Device*)d3d12_device_ptr);
        if (ist != FB_VIDEO_OK) {
            fb_mf_player_close(p);
            return ist;
        }
    }

    *out_player = p;
    return FB_VIDEO_OK;
}

static void fb_mf_copy_sample_to_shared(fb_mf_player_t* player, IMFSample* sample) {
    if (!player || !sample || !player->shared_d3d11_tex || !player->d3d11_imm_ctx) {
        return;
    }
    IMFMediaBuffer* buf = NULL;
    if (FAILED(IMFSample_GetBufferByIndex(sample, 0u, &buf)) || !buf) {
        return;
    }

    int locked_mutex = 0;
    if (player->shared_mutex) {
        if (SUCCEEDED(IDXGIKeyedMutex_AcquireSync(player->shared_mutex, 0u, 16u))) {
            locked_mutex = 1;
        } else {
            IMFMediaBuffer_Release(buf);
            return;
        }
    }

    /* Prefer zero-readback GPU->GPU copy when MFT outputs a DXGI surface buffer. */
    IMFDXGIBuffer* dxgi_buf = NULL;
    if (SUCCEEDED(IMFMediaBuffer_QueryInterface(buf, &FB_IID_IMFDXGIBuffer, (void**)&dxgi_buf)) && dxgi_buf) {
        ID3D11Texture2D* src_tex = NULL;
        UINT subres = 0u;
        if (SUCCEEDED(IMFDXGIBuffer_GetResource(dxgi_buf, &FB_IID_ID3D11Texture2D, (void**)&src_tex)) && src_tex) {
            (void)IMFDXGIBuffer_GetSubresourceIndex(dxgi_buf, &subres);
            D3D11_TEXTURE2D_DESC src_desc;
            ID3D11Texture2D_GetDesc(src_tex, &src_desc);
            if (src_desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM) {
                const UINT copy_w = src_desc.Width < player->width ? src_desc.Width : player->width;
                const UINT copy_h = src_desc.Height < player->height ? src_desc.Height : player->height;
                D3D11_BOX src_box = {0u, 0u, 0u, copy_w, copy_h, 1u};
                ID3D11DeviceContext_CopySubresourceRegion(
                    player->d3d11_imm_ctx,
                    (ID3D11Resource*)player->shared_d3d11_tex,
                    0u, 0u, 0u, 0u,
                    (ID3D11Resource*)src_tex,
                    subres,
                    &src_box);
            }
            ID3D11Texture2D_Release(src_tex);
        }
        IMFDXGIBuffer_Release(dxgi_buf);
    } else {
        /* Fallback for software-decoded CPU-backed RGB32 samples. */
        BYTE* raw = NULL;
        DWORD max_len = 0u;
        DWORD cur_len = 0u;
        if (SUCCEEDED(IMFMediaBuffer_Lock(buf, &raw, &max_len, &cur_len)) && raw) {
            const UINT row_pitch = player->width * 4u;
            const size_t needed = (size_t)row_pitch * (size_t)player->height;
            if ((size_t)cur_len >= needed) {
                ID3D11DeviceContext_UpdateSubresource(
                    player->d3d11_imm_ctx,
                    (ID3D11Resource*)player->shared_d3d11_tex,
                    0u, NULL, raw, row_pitch, 0u);
            }
            (void)IMFMediaBuffer_Unlock(buf);
        }
    }

    if (locked_mutex && player->shared_mutex) {
        (void)IDXGIKeyedMutex_ReleaseSync(player->shared_mutex, 0u);
    }
    IMFMediaBuffer_Release(buf);
}

fb_video_status_t fb_mf_player_read_frame(
    fb_mf_player_t* player,
    int64_t* out_timestamp_100ns,
    int* out_eof) {
    if (!player || !player->reader) return FB_VIDEO_E_INVALID_ARG;
    if (out_eof) *out_eof = 0;

    DWORD stream_flags = 0u;
    LONGLONG ts = 0;
    IMFSample* sample = NULL;
    const HRESULT hr = IMFSourceReader_ReadSample(
        player->reader,
        (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM,
        0u,
        NULL,
        &stream_flags,
        &ts,
        &sample);
    if (FAILED(hr)) return FB_VIDEO_E_FORMAT;
    if (out_timestamp_100ns) *out_timestamp_100ns = (int64_t)ts;
    if ((stream_flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0u) {
        if (out_eof) *out_eof = 1;
    }
    if (sample) {
        fb_mf_copy_sample_to_shared(player, sample);
        IMFSample_Release(sample);
    }
    return FB_VIDEO_OK;
}

void* fb_mf_player_shared_nt_handle(const fb_mf_player_t* player) {
    return player ? (void*)player->shared_nt_handle : NULL;
}

void* fb_mf_player_d3d12_resource(const fb_mf_player_t* player) {
    return player ? (void*)player->shared_d3d12_res : NULL;
}

fb_video_status_t fb_mf_player_seek_zero(fb_mf_player_t* player) {
    if (!player || !player->reader) return FB_VIDEO_E_INVALID_ARG;
    PROPVARIANT var;
    memset(&var, 0, sizeof(var));
    var.vt = VT_I8;
    var.hVal.QuadPart = 0;
    const HRESULT hr = IMFSourceReader_SetCurrentPosition(player->reader, &GUID_NULL, &var);
    return SUCCEEDED(hr) ? FB_VIDEO_OK : FB_VIDEO_E_FORMAT;
}

void fb_mf_player_get_size(const fb_mf_player_t* player, uint32_t* out_w, uint32_t* out_h) {
    if (out_w) *out_w = player ? player->width : 0u;
    if (out_h) *out_h = player ? player->height : 0u;
}

void fb_mf_player_close(fb_mf_player_t* player) {
    if (!player) return;
    if (player->shared_d3d12_res) ID3D12Resource_Release(player->shared_d3d12_res);
    if (player->shared_nt_handle) CloseHandle(player->shared_nt_handle);
    if (player->shared_mutex) IDXGIKeyedMutex_Release(player->shared_mutex);
    if (player->shared_d3d11_tex) ID3D11Texture2D_Release(player->shared_d3d11_tex);
    if (player->reader) IMFSourceReader_Release(player->reader);
    if (player->dxgi_mgr) IMFDXGIDeviceManager_Release(player->dxgi_mgr);
    if (player->d3d11_imm_ctx) ID3D11DeviceContext_Release(player->d3d11_imm_ctx);
    if (player->d3d11_dev) ID3D11Device_Release(player->d3d11_dev);
    if (player->mf_started) (void)MFShutdown();
    free(player);
}

/* --- Optional dynamic LoadLibraryW(L"libmpv-2.dll") fallback (zero hard PE import) --- */

enum {
    FB_MPV_FORMAT_FLAG = 3,
    FB_MPV_FORMAT_DOUBLE = 5
};

typedef void* (*pfn_mpv_create)(void);
typedef int (*pfn_mpv_initialize)(void* ctx);
typedef int (*pfn_mpv_set_option_string)(void* ctx, const char* name, const char* data);
typedef int (*pfn_mpv_set_property_string)(void* ctx, const char* name, const char* data);
typedef int (*pfn_mpv_get_property)(void* ctx, const char* name, int format, void* data);
typedef int (*pfn_mpv_command)(void* ctx, const char** args);
typedef void (*pfn_mpv_terminate_destroy)(void* ctx);

typedef struct fb_mpv_api {
    HMODULE dll;
    pfn_mpv_create create;
    pfn_mpv_initialize initialize;
    pfn_mpv_set_option_string set_option_string;
    pfn_mpv_set_property_string set_property_string;
    pfn_mpv_get_property get_property;
    pfn_mpv_command command;
    pfn_mpv_terminate_destroy terminate_destroy;
} fb_mpv_api_t;

static fb_mpv_api_t g_mpv = {0};

static int fb_mpv_load_api(void) {
    if (g_mpv.dll) return 1;
    HMODULE dll = LoadLibraryW(L"libmpv-2.dll");
    if (!dll) return 0;

    g_mpv.create = (pfn_mpv_create)(void*)GetProcAddress(dll, "mpv_create");
    g_mpv.initialize = (pfn_mpv_initialize)(void*)GetProcAddress(dll, "mpv_initialize");
    g_mpv.set_option_string = (pfn_mpv_set_option_string)(void*)GetProcAddress(dll, "mpv_set_option_string");
    g_mpv.set_property_string = (pfn_mpv_set_property_string)(void*)GetProcAddress(dll, "mpv_set_property_string");
    g_mpv.get_property = (pfn_mpv_get_property)(void*)GetProcAddress(dll, "mpv_get_property");
    g_mpv.command = (pfn_mpv_command)(void*)GetProcAddress(dll, "mpv_command");
    g_mpv.terminate_destroy = (pfn_mpv_terminate_destroy)(void*)GetProcAddress(dll, "mpv_terminate_destroy");

    if (!g_mpv.create || !g_mpv.initialize || !g_mpv.set_option_string ||
        !g_mpv.set_property_string || !g_mpv.get_property || !g_mpv.command ||
        !g_mpv.terminate_destroy) {
        FreeLibrary(dll);
        memset(&g_mpv, 0, sizeof(g_mpv));
        return 0;
    }
    g_mpv.dll = dll;
    return 1;
}

struct fb_mpv_player {
    void* handle;
};

int fb_mpv_is_available(void) {
    return fb_mpv_load_api();
}

fb_video_status_t fb_mpv_player_open(
    fb_mpv_player_t** out_player,
    intptr_t hwnd,
    const fb_video_tone_cfg_t* cfg,
    uint32_t compose_w,
    uint32_t compose_h) {
    if (!out_player || !cfg) return FB_VIDEO_E_INVALID_ARG;
    *out_player = NULL;
    if (!fb_mpv_load_api()) return FB_VIDEO_E_MPV_MISSING;

    void* h = g_mpv.create();
    if (!h) return FB_VIDEO_E_MPV_INIT;

    const int wants_flip = (cfg->flip_x || cfg->flip_y) ? 1 : 0;
    (void)g_mpv.set_option_string(h, "config", "no");
    (void)g_mpv.set_option_string(h, "ytdl", "no");
    (void)g_mpv.set_option_string(h, "loop-file", "inf");
    (void)g_mpv.set_option_string(h, "stop-screensaver", "no");
    (void)g_mpv.set_option_string(h, "vo", "gpu-next");
    (void)g_mpv.set_option_string(h, "gpu-api", "d3d11");
    (void)g_mpv.set_option_string(h, "d3d11-flip", "yes");
    (void)g_mpv.set_option_string(h, "hwdec", wants_flip ? "d3d11va-copy" : "d3d11va");
    (void)g_mpv.set_option_string(h, "d3d11va-zero-copy", wants_flip ? "no" : "yes");
    (void)g_mpv.set_option_string(h, "hwdec-codecs", "all");

    if (cfg->high_quality) {
        (void)g_mpv.set_option_string(h, "scale", "spline36");
        (void)g_mpv.set_option_string(h, "cscale", "spline36");
        (void)g_mpv.set_option_string(h, "dscale", "mitchell");
        (void)g_mpv.set_option_string(h, "dither-depth", "auto");
    } else {
        /* Default low-power scaling (#82). */
        (void)g_mpv.set_option_string(h, "scale", "bilinear");
        (void)g_mpv.set_option_string(h, "cscale", "bilinear");
        (void)g_mpv.set_option_string(h, "dscale", "bilinear");
        (void)g_mpv.set_option_string(h, "dither-depth", "no");
    }

    if (cfg->flip_x && cfg->flip_y) {
        (void)g_mpv.set_option_string(h, "vf", "hflip,vflip");
    } else if (cfg->flip_x) {
        (void)g_mpv.set_option_string(h, "vf", "hflip");
    } else if (cfg->flip_y) {
        (void)g_mpv.set_option_string(h, "vf", "vflip");
    }

    if (compose_w > 0u && compose_h > 0u) {
        (void)g_mpv.set_option_string(h, "d3d11-output-mode", "composition");
        char size_buf[32];
        size_t pos = 0u;
        uint32_t w = compose_w;
        char wtmp[16];
        size_t wn = 0u;
        do { wtmp[wn++] = (char)('0' + (w % 10u)); w /= 10u; } while (w != 0u && wn < sizeof(wtmp));
        while (wn > 0u) size_buf[pos++] = wtmp[--wn];
        size_buf[pos++] = 'x';
        uint32_t hh = compose_h;
        char htmp[16];
        size_t hn = 0u;
        do { htmp[hn++] = (char)('0' + (hh % 10u)); hh /= 10u; } while (hh != 0u && hn < sizeof(htmp));
        while (hn > 0u) size_buf[pos++] = htmp[--hn];
        size_buf[pos] = '\0';
        (void)g_mpv.set_option_string(h, "d3d11-composition-size", size_buf);
    } else if (hwnd != 0) {
        char wid_buf[32];
        /* Format signed/unsigned decimal without CRT locale issues. */
        uintptr_t v = (uintptr_t)hwnd;
        size_t pos = sizeof(wid_buf) - 1u;
        wid_buf[pos] = '\0';
        do {
            wid_buf[--pos] = (char)('0' + (v % 10u));
            v /= 10u;
        } while (v != 0u && pos > 0u);
        (void)g_mpv.set_option_string(h, "wid", &wid_buf[pos]);
    }

    if (cfg->muted) {
        (void)g_mpv.set_option_string(h, "mute", "yes");
    }

    /* Apply volume, playback speed, and video-eq tone mapping matching VideoToneUniform.to_mpv_eq. */
    {
        char num_buf[32];
        float vol = cfg->volume < 0.0f ? 0.0f : (cfg->volume > 100.0f ? 100.0f : cfg->volume);
        int vol_i = (int)(vol + 0.5f);
        size_t pos = sizeof(num_buf) - 1u;
        num_buf[pos] = '\0';
        do { num_buf[--pos] = (char)('0' + (vol_i % 10)); vol_i /= 10; } while (vol_i != 0 && pos > 0u);
        (void)g_mpv.set_option_string(h, "volume", &num_buf[pos]);

        float spd = cfg->speed < 0.25f ? 0.25f : (cfg->speed > 2.0f ? 2.0f : cfg->speed);
        int spd_milli = (int)(spd * 1000.0f + 0.5f);
        char spd_buf[24];
        spd_buf[0] = (char)('0' + (spd_milli / 1000));
        spd_buf[1] = '.';
        spd_buf[2] = (char)('0' + ((spd_milli / 100) % 10));
        spd_buf[3] = (char)('0' + ((spd_milli / 10) % 10));
        spd_buf[4] = (char)('0' + (spd_milli % 10));
        spd_buf[5] = '\0';
        (void)g_mpv.set_option_string(h, "speed", spd_buf);

        const float b_eq = (cfg->brightness - 1.0f) * 100.0f;
        const float c_eq = (cfg->contrast - 1.0f) * 100.0f;
        const float s_eq = (cfg->saturation - 1.0f) * 100.0f;
        const float h_eq = cfg->hue_deg / 1.8f;
        const float g_eq = (cfg->gamma >= 1.0f)
            ? ((cfg->gamma - 1.0f) / 1.5f * 100.0f)
            : ((cfg->gamma - 1.0f) / 0.75f * 100.0f);
        const struct { const char* name; float val; } eq_items[5] = {
            {"brightness", b_eq},
            {"contrast", c_eq},
            {"saturation", s_eq},
            {"hue", h_eq},
            {"gamma", g_eq},
        };
        for (size_t i = 0u; i < 5u; ++i) {
            float ev = eq_items[i].val;
            if (ev < -100.0f) ev = -100.0f;
            if (ev > 100.0f) ev = 100.0f;
            int iv = ev >= 0.0f ? (int)(ev + 0.5f) : (int)(ev - 0.5f);
            int neg = iv < 0;
            unsigned uv = neg ? (unsigned)(-iv) : (unsigned)iv;
            pos = sizeof(num_buf) - 1u;
            num_buf[pos] = '\0';
            do { num_buf[--pos] = (char)('0' + (uv % 10u)); uv /= 10u; } while (uv != 0u && pos > 0u);
            if (neg && pos > 0u) num_buf[--pos] = '-';
            (void)g_mpv.set_option_string(h, eq_items[i].name, &num_buf[pos]);
        }
    }

    if (g_mpv.initialize(h) < 0) {
        g_mpv.terminate_destroy(h);
        return FB_VIDEO_E_MPV_INIT;
    }

    fb_mpv_player_t* p = (fb_mpv_player_t*)calloc(1, sizeof(fb_mpv_player_t));
    if (!p) {
        g_mpv.terminate_destroy(h);
        return FB_VIDEO_E_OUT_OF_MEMORY;
    }
    p->handle = h;
    *out_player = p;
    return FB_VIDEO_OK;
}

fb_video_status_t fb_mpv_player_load(fb_mpv_player_t* player, const char* utf8_path_or_url) {
    if (!player || !player->handle || !utf8_path_or_url || !g_mpv.command) {
        return FB_VIDEO_E_INVALID_ARG;
    }
    const char* args[3] = {"loadfile", utf8_path_or_url, NULL};
    return g_mpv.command(player->handle, args) >= 0 ? FB_VIDEO_OK : FB_VIDEO_E_OPEN;
}

fb_video_status_t fb_mpv_player_set_paused(fb_mpv_player_t* player, int paused) {
    if (!player || !player->handle || !g_mpv.set_property_string) return FB_VIDEO_E_INVALID_ARG;
    return g_mpv.set_property_string(player->handle, "pause", paused ? "yes" : "no") >= 0
        ? FB_VIDEO_OK
        : FB_VIDEO_E_MPV_INIT;
}

fb_video_status_t fb_mpv_player_set_muted(fb_mpv_player_t* player, int muted) {
    if (!player || !player->handle || !g_mpv.set_property_string) return FB_VIDEO_E_INVALID_ARG;
    return g_mpv.set_property_string(player->handle, "mute", muted ? "yes" : "no") >= 0
        ? FB_VIDEO_OK
        : FB_VIDEO_E_MPV_INIT;
}

int fb_mpv_player_is_vo_configured(fb_mpv_player_t* player) {
    if (!player || !player->handle || !g_mpv.get_property) return 0;
    int flag = 0;
    if (g_mpv.get_property(player->handle, "vo-configured", FB_MPV_FORMAT_FLAG, &flag) < 0) {
        return 0;
    }
    return flag ? 1 : 0;
}

int fb_mpv_player_get_time_pos(fb_mpv_player_t* player, double* out_pos_sec) {
    if (!player || !player->handle || !out_pos_sec || !g_mpv.get_property) return 0;
    double pos = 0.0;
    if (g_mpv.get_property(player->handle, "time-pos", FB_MPV_FORMAT_DOUBLE, &pos) < 0) {
        return 0;
    }
    *out_pos_sec = pos;
    return 1;
}

void fb_mpv_player_close(fb_mpv_player_t* player) {
    if (!player) return;
    if (player->handle && g_mpv.terminate_destroy) {
        g_mpv.terminate_destroy(player->handle);
    }
    free(player);
}
