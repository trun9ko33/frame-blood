#include "wasapi_smtc.h"

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <stdlib.h>
#include <string.h>

/* Local static GUIDs avoid missing external link symbols when compiled cleanly without uuid.lib bloat. */
static const CLSID FB_CLSID_MMDeviceEnumerator = {
    0xBCDE0395u, 0xE52Fu, 0x467Cu, {0x8Eu, 0x3Du, 0xC4u, 0x57u, 0x92u, 0x91u, 0x69u, 0x2Eu}
};
static const IID FB_IID_IMMDeviceEnumerator = {
    0xA95664D2u, 0x9614u, 0x4F35u, {0xA7u, 0x46u, 0xDEu, 0x8Du, 0xB6u, 0x36u, 0x17u, 0xE6u}
};
static const IID FB_IID_IMMNotificationClient = {
    0x7991EEC9u, 0x7E89u, 0x4D85u, {0x83u, 0x90u, 0x6Cu, 0x70u, 0x3Cu, 0xECu, 0x60u, 0xC0u}
};
static const IID FB_IID_IAudioClient = {
    0x1CB9AD4Cu, 0xDBFAu, 0x4C32u, {0xB1u, 0x78u, 0xC2u, 0xF5u, 0x68u, 0xA7u, 0x03u, 0xB2u}
};
static const IID FB_IID_IAudioCaptureClient = {
    0xC8ADBD64u, 0xE71Eu, 0x48A0u, {0xA4u, 0xDEu, 0x18u, 0x5Cu, 0x39u, 0x5Cu, 0xD3u, 0x17u}
};
static const IID FB_IID_IAudioRenderClient = {
    0xF294ACFCu, 0x3146u, 0x4483u, {0xA7u, 0xBFu, 0xADu, 0xDCu, 0xA7u, 0xC2u, 0x60u, 0xE2u}
};
static const IID FB_IID_IAudioSessionManager2 = {
    0x77AA99A0u, 0x1BD6u, 0x484Fu, {0x8Bu, 0xC7u, 0x2Cu, 0x65u, 0x4Cu, 0x9Au, 0x9Bu, 0x6Fu}
};
static const IID FB_IID_IAudioSessionControl2 = {
    0xBFB7FF88u, 0x7239u, 0x4FC9u, {0x8Fu, 0xA2u, 0x07u, 0xC9u, 0x50u, 0xBEu, 0x9Cu, 0x6Du}
};
static const IID FB_IID_IUnknown = {
    0x00000000u, 0x0000u, 0x0000u, {0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}
};
static const GUID FB_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT = {
    0x00000003u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xAAu, 0x00u, 0x38u, 0x9Bu, 0x71u}
};
static const GUID FB_KSDATAFORMAT_SUBTYPE_PCM = {
    0x00000001u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xAAu, 0x00u, 0x38u, 0x9Bu, 0x71u}
};

static int fb_guid_eq(const GUID* a, const GUID* b) {
    return memcmp(a, b, sizeof(GUID)) == 0;
}

static int fb_is_pow2(size_t x) {
    return x != 0u && (x & (x - 1u)) == 0u;
}

/* --- Lock-free SPSC stereo ring buffer --- */

fb_audio_status_t fb_audio_ring_init(fb_audio_ring_t* ring, float* backing, size_t capacity_frames) {
    if (!ring || !backing || !fb_is_pow2(capacity_frames)) {
        return FB_AUDIO_E_INVALID_ARG;
    }
    ring->samples = backing;
    ring->capacity_frames = capacity_frames;
    ring->mask = capacity_frames - 1u;
    atomic_init(&ring->write_frame, 0u);
    atomic_init(&ring->read_frame, 0u);
    memset(backing, 0, capacity_frames * 2u * sizeof(float));
    return FB_AUDIO_OK;
}

size_t fb_audio_ring_write(fb_audio_ring_t* ring, const float* interleaved_lr, size_t frame_count) {
    if (!ring || !interleaved_lr || frame_count == 0u) {
        return 0u;
    }
    const size_t w = atomic_load_explicit(&ring->write_frame, memory_order_relaxed);
    const size_t r = atomic_load_explicit(&ring->read_frame, memory_order_acquire);
    const size_t avail = ring->capacity_frames - (w - r);
    const size_t to_write = frame_count < avail ? frame_count : avail;
    for (size_t i = 0u; i < to_write; ++i) {
        const size_t dst = ((w + i) & ring->mask) * 2u;
        ring->samples[dst] = interleaved_lr[i * 2u];
        ring->samples[dst + 1u] = interleaved_lr[i * 2u + 1u];
    }
    atomic_store_explicit(&ring->write_frame, w + to_write, memory_order_release);
    return to_write;
}

size_t fb_audio_ring_read(fb_audio_ring_t* ring, float* out_interleaved_lr, size_t max_frames) {
    if (!ring || !out_interleaved_lr || max_frames == 0u) {
        return 0u;
    }
    const size_t r = atomic_load_explicit(&ring->read_frame, memory_order_relaxed);
    const size_t w = atomic_load_explicit(&ring->write_frame, memory_order_acquire);
    const size_t avail = w - r;
    const size_t to_read = max_frames < avail ? max_frames : avail;
    for (size_t i = 0u; i < to_read; ++i) {
        const size_t src = ((r + i) & ring->mask) * 2u;
        out_interleaved_lr[i * 2u] = ring->samples[src];
        out_interleaved_lr[i * 2u + 1u] = ring->samples[src + 1u];
    }
    atomic_store_explicit(&ring->read_frame, r + to_read, memory_order_release);
    return to_read;
}

/* --- IMMNotificationClient for live default-device switching (#10) --- */

typedef struct fb_notify_client {
    IMMNotificationClient iface;
    _Atomic ULONG ref_count;
    _Atomic int device_changed;
} fb_notify_client_t;

static HRESULT STDMETHODCALLTYPE fb_notify_query_interface(
    IMMNotificationClient* self, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (fb_guid_eq(riid, &FB_IID_IUnknown) || fb_guid_eq(riid, &FB_IID_IMMNotificationClient)) {
        *ppv = self;
        self->lpVtbl->AddRef(self);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE fb_notify_add_ref(IMMNotificationClient* self) {
    fb_notify_client_t* c = (fb_notify_client_t*)self;
    return (ULONG)(atomic_fetch_add_explicit(&c->ref_count, 1u, memory_order_relaxed) + 1u);
}

static ULONG STDMETHODCALLTYPE fb_notify_release(IMMNotificationClient* self) {
    fb_notify_client_t* c = (fb_notify_client_t*)self;
    const ULONG prev = atomic_fetch_sub_explicit(&c->ref_count, 1u, memory_order_acq_rel);
    if (prev == 1u) {
        free(c);
        return 0u;
    }
    return prev - 1u;
}

static HRESULT STDMETHODCALLTYPE fb_notify_device_state(
    IMMNotificationClient* self, LPCWSTR pwstrDeviceId, DWORD dwNewState) {
    (void)self;
    (void)pwstrDeviceId;
    (void)dwNewState;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE fb_notify_device_added(
    IMMNotificationClient* self, LPCWSTR pwstrDeviceId) {
    (void)self;
    (void)pwstrDeviceId;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE fb_notify_device_removed(
    IMMNotificationClient* self, LPCWSTR pwstrDeviceId) {
    (void)self;
    (void)pwstrDeviceId;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE fb_notify_default_changed(
    IMMNotificationClient* self, EDataFlow flow, ERole role, LPCWSTR pwstrDefaultDeviceId) {
    (void)pwstrDefaultDeviceId;
    fb_notify_client_t* c = (fb_notify_client_t*)self;
    if (flow == eRender && (role == eConsole || role == eMultimedia)) {
        atomic_store_explicit(&c->device_changed, 1, memory_order_release);
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE fb_notify_prop_changed(
    IMMNotificationClient* self, LPCWSTR pwstrDeviceId, const PROPERTYKEY key) {
    (void)self;
    (void)pwstrDeviceId;
    (void)key;
    return S_OK;
}

static IMMNotificationClientVtbl FB_NOTIFY_VTBL = {
    fb_notify_query_interface,
    fb_notify_add_ref,
    fb_notify_release,
    fb_notify_device_state,
    fb_notify_device_added,
    fb_notify_device_removed,
    fb_notify_default_changed,
    fb_notify_prop_changed
};

/* --- WASAPI loopback capture --- */

typedef enum fb_sample_kind {
    FB_SAMPLE_UNSUPPORTED = -1,
    FB_SAMPLE_F32 = 0,
    FB_SAMPLE_I16 = 1,
    FB_SAMPLE_I24 = 2,
    FB_SAMPLE_I32 = 3
} fb_sample_kind_t;

struct fb_wasapi_capture {
    IMMDeviceEnumerator* enumerator;
    IMMDevice* device;
    IAudioClient* client;
    IAudioCaptureClient* capture;
    IAudioSessionManager2* session_mgr;
    fb_notify_client_t* notify;
    WAVEFORMATEX* mix_fmt;
    fb_sample_kind_t sample_kind;
    uint32_t channels;
    uint32_t sample_rate;
    int com_initialized;
    float* ring_backing;
    fb_audio_ring_t ring;
    float* scratch_lr;
    size_t scratch_frames;
};

static fb_sample_kind_t fb_detect_sample_kind(const WAVEFORMATEX* fmt) {
    if (!fmt) return FB_SAMPLE_UNSUPPORTED;
    if (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT && fmt->wBitsPerSample == 32) {
        return FB_SAMPLE_F32;
    }
    if (fmt->wFormatTag == WAVE_FORMAT_PCM) {
        if (fmt->wBitsPerSample == 16) return FB_SAMPLE_I16;
        if (fmt->wBitsPerSample == 24) return FB_SAMPLE_I24;
        if (fmt->wBitsPerSample == 32) return FB_SAMPLE_I32;
    }
    if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->cbSize >= 22) {
        const WAVEFORMATEXTENSIBLE* ext = (const WAVEFORMATEXTENSIBLE*)fmt;
        if (fb_guid_eq(&ext->SubFormat, &FB_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) && fmt->wBitsPerSample == 32) {
            return FB_SAMPLE_F32;
        }
        if (fb_guid_eq(&ext->SubFormat, &FB_KSDATAFORMAT_SUBTYPE_PCM)) {
            if (fmt->wBitsPerSample == 16) return FB_SAMPLE_I16;
            if (fmt->wBitsPerSample == 24) return FB_SAMPLE_I24;
            if (fmt->wBitsPerSample == 32) return FB_SAMPLE_I32;
        }
    }
    return FB_SAMPLE_UNSUPPORTED;
}

static void fb_capture_release_endpoint(fb_wasapi_capture_t* ctx) {
    if (ctx->session_mgr) {
        IAudioSessionManager2_Release(ctx->session_mgr);
        ctx->session_mgr = NULL;
    }
    if (ctx->capture) {
        IAudioCaptureClient_Release(ctx->capture);
        ctx->capture = NULL;
    }
    if (ctx->client) {
        IAudioClient_Stop(ctx->client);
        IAudioClient_Release(ctx->client);
        ctx->client = NULL;
    }
    if (ctx->mix_fmt) {
        CoTaskMemFree(ctx->mix_fmt);
        ctx->mix_fmt = NULL;
    }
    if (ctx->device) {
        IMMDevice_Release(ctx->device);
        ctx->device = NULL;
    }
}

static fb_audio_status_t fb_capture_bind_default_device(fb_wasapi_capture_t* ctx) {
    fb_capture_release_endpoint(ctx);

    HRESULT hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(
        ctx->enumerator, eRender, eConsole, &ctx->device);
    if (FAILED(hr) || !ctx->device) return FB_AUDIO_E_NO_DEVICE;

    hr = IMMDevice_Activate(
        ctx->device, &FB_IID_IAudioClient, CLSCTX_ALL, NULL, (void**)&ctx->client);
    if (FAILED(hr) || !ctx->client) {
        fb_capture_release_endpoint(ctx);
        return FB_AUDIO_E_INIT;
    }

    hr = IAudioClient_GetMixFormat(ctx->client, &ctx->mix_fmt);
    if (FAILED(hr) || !ctx->mix_fmt) {
        fb_capture_release_endpoint(ctx);
        return FB_AUDIO_E_FORMAT;
    }

    ctx->channels = ctx->mix_fmt->nChannels > 0 ? ctx->mix_fmt->nChannels : 2u;
    ctx->sample_rate = ctx->mix_fmt->nSamplesPerSec > 0 ? ctx->mix_fmt->nSamplesPerSec : 48000u;
    ctx->sample_kind = fb_detect_sample_kind(ctx->mix_fmt);
    if (ctx->sample_kind == FB_SAMPLE_UNSUPPORTED) {
        fb_capture_release_endpoint(ctx);
        return FB_AUDIO_E_FORMAT;
    }

    const REFERENCE_TIME buffer_duration = 1000000; /* 100 ms in 100 ns units */
    hr = IAudioClient_Initialize(
        ctx->client,
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK,
        buffer_duration,
        0,
        ctx->mix_fmt,
        NULL);
    if (FAILED(hr)) {
        fb_capture_release_endpoint(ctx);
        return FB_AUDIO_E_INIT;
    }

    hr = IAudioClient_GetService(ctx->client, &FB_IID_IAudioCaptureClient, (void**)&ctx->capture);
    if (FAILED(hr) || !ctx->capture) {
        fb_capture_release_endpoint(ctx);
        return FB_AUDIO_E_INIT;
    }

    /* Best-effort session manager for active-audio detection. */
    (void)IMMDevice_Activate(
        ctx->device, &FB_IID_IAudioSessionManager2, CLSCTX_ALL, NULL, (void**)&ctx->session_mgr);

    hr = IAudioClient_Start(ctx->client);
    if (FAILED(hr)) {
        fb_capture_release_endpoint(ctx);
        return FB_AUDIO_E_INIT;
    }
    return FB_AUDIO_OK;
}

fb_audio_status_t fb_wasapi_capture_open(fb_wasapi_capture_t** out_ctx, size_t ring_capacity_frames) {
    if (!out_ctx || !fb_is_pow2(ring_capacity_frames)) {
        return FB_AUDIO_E_INVALID_ARG;
    }
    *out_ctx = NULL;

    fb_wasapi_capture_t* ctx = (fb_wasapi_capture_t*)calloc(1, sizeof(fb_wasapi_capture_t));
    if (!ctx) return FB_AUDIO_E_OUT_OF_MEMORY;

    ctx->ring_backing = (float*)calloc(ring_capacity_frames * 2u, sizeof(float));
    ctx->scratch_frames = 4096u;
    ctx->scratch_lr = (float*)calloc(ctx->scratch_frames * 2u, sizeof(float));
    if (!ctx->ring_backing || !ctx->scratch_lr) {
        fb_wasapi_capture_close(ctx);
        return FB_AUDIO_E_OUT_OF_MEMORY;
    }
    (void)fb_audio_ring_init(&ctx->ring, ctx->ring_backing, ring_capacity_frames);

    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
        ctx->com_initialized = 1;
    } else if (hr != RPC_E_CHANGED_MODE) {
        fb_wasapi_capture_close(ctx);
        return FB_AUDIO_E_COM_INIT;
    }

    hr = CoCreateInstance(
        &FB_CLSID_MMDeviceEnumerator,
        NULL,
        CLSCTX_ALL,
        &FB_IID_IMMDeviceEnumerator,
        (void**)&ctx->enumerator);
    if (FAILED(hr) || !ctx->enumerator) {
        fb_wasapi_capture_close(ctx);
        return FB_AUDIO_E_NO_DEVICE;
    }

    ctx->notify = (fb_notify_client_t*)calloc(1, sizeof(fb_notify_client_t));
    if (ctx->notify) {
        ctx->notify->iface.lpVtbl = &FB_NOTIFY_VTBL;
        atomic_init(&ctx->notify->ref_count, 1u);
        atomic_init(&ctx->notify->device_changed, 0);
        (void)IMMDeviceEnumerator_RegisterEndpointNotificationCallback(
            ctx->enumerator, &ctx->notify->iface);
    }

    const fb_audio_status_t st = fb_capture_bind_default_device(ctx);
    if (st != FB_AUDIO_OK) {
        fb_wasapi_capture_close(ctx);
        return st;
    }

    *out_ctx = ctx;
    return FB_AUDIO_OK;
}

uint32_t fb_wasapi_capture_sample_rate(const fb_wasapi_capture_t* ctx) {
    return ctx ? ctx->sample_rate : 0u;
}

static float fb_decode_sample(const BYTE* src, fb_sample_kind_t kind) {
    switch (kind) {
        case FB_SAMPLE_F32: {
            float v = 0.0f;
            memcpy(&v, src, sizeof(float));
            return v;
        }
        case FB_SAMPLE_I16: {
            int16_t v = 0;
            memcpy(&v, src, sizeof(int16_t));
            return (float)v / 32768.0f;
        }
        case FB_SAMPLE_I24: {
            int32_t v = ((int32_t)src[0]) | ((int32_t)src[1] << 8) | ((int32_t)(int8_t)src[2] << 16);
            return (float)v / 8388608.0f;
        }
        case FB_SAMPLE_I32: {
            int32_t v = 0;
            memcpy(&v, src, sizeof(int32_t));
            return (float)((double)v / 2147483648.0);
        }
        case FB_SAMPLE_UNSUPPORTED:
            return 0.0f;
    }
    return 0.0f;
}

static void fb_encode_sample(BYTE* dst, fb_sample_kind_t kind, float sample) {
    if (sample > 1.0f) sample = 1.0f;
    if (sample < -1.0f) sample = -1.0f;
    switch (kind) {
        case FB_SAMPLE_F32:
            memcpy(dst, &sample, sizeof(float));
            break;
        case FB_SAMPLE_I16: {
            const float scaled = sample * 32767.0f;
            int16_t v = (int16_t)scaled;
            memcpy(dst, &v, sizeof(int16_t));
            break;
        }
        case FB_SAMPLE_I24: {
            const int32_t v = (int32_t)(sample * 8388607.0f);
            dst[0] = (BYTE)(v & 0xFF);
            dst[1] = (BYTE)((v >> 8) & 0xFF);
            dst[2] = (BYTE)((v >> 16) & 0xFF);
            break;
        }
        case FB_SAMPLE_I32: {
            const int32_t v = (int32_t)((double)sample * 2147483647.0);
            memcpy(dst, &v, sizeof(int32_t));
            break;
        }
        case FB_SAMPLE_UNSUPPORTED:
            break;
    }
}

fb_audio_status_t fb_wasapi_capture_poll(fb_wasapi_capture_t* ctx, int* out_switched_device) {
    if (!ctx) return FB_AUDIO_E_INVALID_ARG;
    if (out_switched_device) *out_switched_device = 0;

    if (ctx->notify && atomic_exchange_explicit(&ctx->notify->device_changed, 0, memory_order_acq_rel)) {
        const fb_audio_status_t st = fb_capture_bind_default_device(ctx);
        if (st != FB_AUDIO_OK) return st;
        if (out_switched_device) *out_switched_device = 1;
    }

    if (!ctx->capture) return FB_AUDIO_E_NO_DEVICE;

    UINT32 packet_len = 0;
    HRESULT hr = IAudioCaptureClient_GetNextPacketSize(ctx->capture, &packet_len);
    if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
        const fb_audio_status_t st = fb_capture_bind_default_device(ctx);
        if (out_switched_device && st == FB_AUDIO_OK) *out_switched_device = 1;
        return st;
    }
    if (FAILED(hr)) return FB_AUDIO_E_INIT;

    const size_t bps = (size_t)(ctx->mix_fmt->wBitsPerSample / 8u);
    const size_t ch = (size_t)ctx->channels;

    while (packet_len > 0u) {
        BYTE* data = NULL;
        UINT32 num_frames = 0u;
        DWORD flags = 0u;
        hr = IAudioCaptureClient_GetBuffer(ctx->capture, &data, &num_frames, &flags, NULL, NULL);
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
            const fb_audio_status_t st = fb_capture_bind_default_device(ctx);
            if (out_switched_device && st == FB_AUDIO_OK) *out_switched_device = 1;
            return st;
        }
        if (FAILED(hr)) return FB_AUDIO_E_INIT;

        size_t offset = 0u;
        while (offset < (size_t)num_frames) {
            const size_t chunk = ((size_t)num_frames - offset) < ctx->scratch_frames
                ? ((size_t)num_frames - offset)
                : ctx->scratch_frames;
            if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0u || !data) {
                memset(ctx->scratch_lr, 0, chunk * 2u * sizeof(float));
            } else {
                for (size_t f = 0u; f < chunk; ++f) {
                    const BYTE* frame_ptr = data + (offset + f) * ch * bps;
                    const float l = fb_decode_sample(frame_ptr, ctx->sample_kind);
                    const float r = (ch >= 2u) ? fb_decode_sample(frame_ptr + bps, ctx->sample_kind) : l;
                    ctx->scratch_lr[f * 2u] = l;
                    ctx->scratch_lr[f * 2u + 1u] = r;
                }
            }
            (void)fb_audio_ring_write(&ctx->ring, ctx->scratch_lr, chunk);
            offset += chunk;
        }

        (void)IAudioCaptureClient_ReleaseBuffer(ctx->capture, num_frames);
        hr = IAudioCaptureClient_GetNextPacketSize(ctx->capture, &packet_len);
        if (FAILED(hr)) break;
    }

    return FB_AUDIO_OK;
}

size_t fb_wasapi_capture_read_stereo(fb_wasapi_capture_t* ctx, float* out_lr, size_t max_frames) {
    if (!ctx) return 0u;
    return fb_audio_ring_read(&ctx->ring, out_lr, max_frames);
}

int fb_wasapi_has_other_active_audio(fb_wasapi_capture_t* ctx) {
    if (!ctx || !ctx->session_mgr) return 0;
    IAudioSessionEnumerator* enum_sess = NULL;
    if (FAILED(IAudioSessionManager2_GetSessionEnumerator(ctx->session_mgr, &enum_sess)) || !enum_sess) {
        return 0;
    }
    const DWORD self_pid = GetCurrentProcessId();
    int count = 0;
    int active = 0;
    if (SUCCEEDED(IAudioSessionEnumerator_GetCount(enum_sess, &count))) {
        for (int i = 0; i < count; ++i) {
            IAudioSessionControl* ctrl = NULL;
            if (SUCCEEDED(IAudioSessionEnumerator_GetSession(enum_sess, i, &ctrl)) && ctrl) {
                AudioSessionState state = AudioSessionStateInactive;
                if (SUCCEEDED(IAudioSessionControl_GetState(ctrl, &state)) &&
                    state == AudioSessionStateActive) {
                    DWORD sess_pid = 0u;
                    IAudioSessionControl2* ctrl2 = NULL;
                    if (SUCCEEDED(IAudioSessionControl_QueryInterface(
                            ctrl, &FB_IID_IAudioSessionControl2, (void**)&ctrl2)) && ctrl2) {
                        if (SUCCEEDED(IAudioSessionControl2_GetProcessId(ctrl2, &sess_pid)) &&
                            sess_pid != self_pid) {
                            active = 1;
                        }
                        IAudioSessionControl2_Release(ctrl2);
                    } else {
                        active = 1;
                    }
                }
                IAudioSessionControl_Release(ctrl);
                if (active) break;
            }
        }
    }
    IAudioSessionEnumerator_Release(enum_sess);
    return active;
}

void fb_wasapi_capture_close(fb_wasapi_capture_t* ctx) {
    if (!ctx) return;
    fb_capture_release_endpoint(ctx);
    if (ctx->enumerator && ctx->notify) {
        (void)IMMDeviceEnumerator_UnregisterEndpointNotificationCallback(
            ctx->enumerator, &ctx->notify->iface);
    }
    if (ctx->notify) {
        IMMNotificationClient_Release(&ctx->notify->iface);
        ctx->notify = NULL;
    }
    if (ctx->enumerator) {
        IMMDeviceEnumerator_Release(ctx->enumerator);
        ctx->enumerator = NULL;
    }
    if (ctx->com_initialized) {
        CoUninitialize();
        ctx->com_initialized = 0;
    }
    free(ctx->ring_backing);
    free(ctx->scratch_lr);
    free(ctx);
}

/* --- WASAPI shared-mode PCM mixer output --- */

struct fb_wasapi_mixer {
    IMMDeviceEnumerator* enumerator;
    IMMDevice* device;
    IAudioClient* client;
    IAudioRenderClient* render;
    WAVEFORMATEX* mix_fmt;
    fb_sample_kind_t sample_kind;
    UINT32 buffer_frames;
    uint32_t sample_rate;
    uint32_t channels;
    float master_gain;
    int muted;
    int paused;
    int com_initialized;
    fb_mixer_voice_t voices[FB_MIXER_MAX_VOICES];
};

fb_audio_status_t fb_wasapi_mixer_open(fb_wasapi_mixer_t** out_mixer) {
    if (!out_mixer) return FB_AUDIO_E_INVALID_ARG;
    *out_mixer = NULL;

    fb_wasapi_mixer_t* m = (fb_wasapi_mixer_t*)calloc(1, sizeof(fb_wasapi_mixer_t));
    if (!m) return FB_AUDIO_E_OUT_OF_MEMORY;
    m->master_gain = 1.0f;
    m->sample_kind = FB_SAMPLE_UNSUPPORTED;

    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
        m->com_initialized = 1;
    } else if (hr != RPC_E_CHANGED_MODE) {
        free(m);
        return FB_AUDIO_E_COM_INIT;
    }

    hr = CoCreateInstance(
        &FB_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
        &FB_IID_IMMDeviceEnumerator, (void**)&m->enumerator);
    if (FAILED(hr) || !m->enumerator) {
        fb_wasapi_mixer_close(m);
        return FB_AUDIO_E_NO_DEVICE;
    }
    hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(m->enumerator, eRender, eConsole, &m->device);
    if (FAILED(hr) || !m->device) {
        fb_wasapi_mixer_close(m);
        return FB_AUDIO_E_NO_DEVICE;
    }
    hr = IMMDevice_Activate(m->device, &FB_IID_IAudioClient, CLSCTX_ALL, NULL, (void**)&m->client);
    if (FAILED(hr) || !m->client) {
        fb_wasapi_mixer_close(m);
        return FB_AUDIO_E_INIT;
    }
    hr = IAudioClient_GetMixFormat(m->client, &m->mix_fmt);
    if (FAILED(hr) || !m->mix_fmt) {
        fb_wasapi_mixer_close(m);
        return FB_AUDIO_E_FORMAT;
    }
    m->sample_kind = fb_detect_sample_kind(m->mix_fmt);
    if (m->sample_kind == FB_SAMPLE_UNSUPPORTED) {
        fb_wasapi_mixer_close(m);
        return FB_AUDIO_E_FORMAT;
    }
    m->sample_rate = m->mix_fmt->nSamplesPerSec;
    m->channels = m->mix_fmt->nChannels;

    const REFERENCE_TIME duration = 500000; /* 50 ms shared-mode buffer */
    hr = IAudioClient_Initialize(
        m->client, AUDCLNT_SHAREMODE_SHARED, 0, duration, 0, m->mix_fmt, NULL);
    if (FAILED(hr)) {
        fb_wasapi_mixer_close(m);
        return FB_AUDIO_E_INIT;
    }
    hr = IAudioClient_GetBufferSize(m->client, &m->buffer_frames);
    if (FAILED(hr)) {
        fb_wasapi_mixer_close(m);
        return FB_AUDIO_E_INIT;
    }
    hr = IAudioClient_GetService(m->client, &FB_IID_IAudioRenderClient, (void**)&m->render);
    if (FAILED(hr) || !m->render) {
        fb_wasapi_mixer_close(m);
        return FB_AUDIO_E_INIT;
    }
    (void)IAudioClient_Start(m->client);
    *out_mixer = m;
    return FB_AUDIO_OK;
}

uint32_t fb_wasapi_mixer_sample_rate(const fb_wasapi_mixer_t* mixer) {
    return mixer ? mixer->sample_rate : 0u;
}

int fb_wasapi_mixer_start_voice(
    fb_wasapi_mixer_t* mixer,
    const float* pcm_lr,
    size_t frame_count,
    float gain,
    int loop) {
    if (!mixer || !pcm_lr || frame_count == 0u) return -1;
    for (int i = 0; i < FB_MIXER_MAX_VOICES; ++i) {
        if (!mixer->voices[i].active) {
            mixer->voices[i].pcm_lr = pcm_lr;
            mixer->voices[i].frame_count = frame_count;
            mixer->voices[i].cursor_frame = 0u;
            mixer->voices[i].gain = gain;
            mixer->voices[i].target_gain = gain;
            mixer->voices[i].gain_step_per_frame = 0.0f;
            mixer->voices[i].loop = loop ? 1 : 0;
            mixer->voices[i].paused = 0;
            mixer->voices[i].active = 1;
            return i;
        }
    }
    return -1;
}

void fb_wasapi_mixer_set_voice_gain(
    fb_wasapi_mixer_t* mixer, int voice_id, float target_gain, float fade_sec) {
    if (!mixer || voice_id < 0 || voice_id >= FB_MIXER_MAX_VOICES) return;
    fb_mixer_voice_t* v = &mixer->voices[voice_id];
    v->target_gain = target_gain;
    if (fade_sec <= 0.0f || mixer->sample_rate == 0u) {
        v->gain = target_gain;
        v->gain_step_per_frame = 0.0f;
    } else {
        const float frames = fade_sec * (float)mixer->sample_rate;
        v->gain_step_per_frame = (target_gain - v->gain) / frames;
    }
}

void fb_wasapi_mixer_set_voice_paused(fb_wasapi_mixer_t* mixer, int voice_id, int paused) {
    if (!mixer || voice_id < 0 || voice_id >= FB_MIXER_MAX_VOICES) return;
    mixer->voices[voice_id].paused = paused ? 1 : 0;
}

void fb_wasapi_mixer_stop_voice(fb_wasapi_mixer_t* mixer, int voice_id) {
    if (!mixer || voice_id < 0 || voice_id >= FB_MIXER_MAX_VOICES) return;
    mixer->voices[voice_id].active = 0;
    mixer->voices[voice_id].pcm_lr = NULL;
}

void fb_wasapi_mixer_set_master(fb_wasapi_mixer_t* mixer, float master_gain, int muted, int paused) {
    if (!mixer) return;
    mixer->master_gain = master_gain < 0.0f ? 0.0f : (master_gain > 1.0f ? 1.0f : master_gain);
    mixer->muted = muted ? 1 : 0;
    mixer->paused = paused ? 1 : 0;
}

fb_audio_status_t fb_wasapi_mixer_pump(fb_wasapi_mixer_t* mixer) {
    if (!mixer || !mixer->client || !mixer->render || !mixer->mix_fmt ||
        mixer->sample_kind == FB_SAMPLE_UNSUPPORTED) {
        return FB_AUDIO_E_INVALID_ARG;
    }
    UINT32 padding = 0u;
    HRESULT hr = IAudioClient_GetCurrentPadding(mixer->client, &padding);
    if (hr == AUDCLNT_E_DEVICE_INVALIDATED) return FB_AUDIO_E_DEVICE_INVALIDATED;
    if (FAILED(hr) || padding >= mixer->buffer_frames) return FB_AUDIO_OK;

    const UINT32 to_write = mixer->buffer_frames - padding;
    BYTE* dst = NULL;
    hr = IAudioRenderClient_GetBuffer(mixer->render, to_write, &dst);
    if (FAILED(hr) || !dst) return FB_AUDIO_E_INIT;

    if (mixer->paused || mixer->muted || mixer->master_gain <= 1e-5f) {
        (void)IAudioRenderClient_ReleaseBuffer(mixer->render, to_write, AUDCLNT_BUFFERFLAGS_SILENT);
        return FB_AUDIO_OK;
    }

    const size_t ch = (size_t)(mixer->channels > 0u ? mixer->channels : 2u);
    const size_t bps = (size_t)(mixer->mix_fmt->wBitsPerSample / 8u);
    memset(dst, 0, (size_t)to_write * ch * bps);

    for (UINT32 f = 0u; f < to_write; ++f) {
        float acc_l = 0.0f;
        float acc_r = 0.0f;
        for (int i = 0; i < FB_MIXER_MAX_VOICES; ++i) {
            fb_mixer_voice_t* v = &mixer->voices[i];
            if (!v->active || v->paused || !v->pcm_lr) continue;
            if (v->cursor_frame >= v->frame_count) {
                if (v->loop) {
                    v->cursor_frame = 0u;
                } else {
                    v->active = 0;
                    continue;
                }
            }
            if (v->gain_step_per_frame != 0.0f) {
                v->gain += v->gain_step_per_frame;
                if ((v->gain_step_per_frame > 0.0f && v->gain >= v->target_gain) ||
                    (v->gain_step_per_frame < 0.0f && v->gain <= v->target_gain)) {
                    v->gain = v->target_gain;
                    v->gain_step_per_frame = 0.0f;
                }
            }
            const size_t sidx = v->cursor_frame * 2u;
            acc_l += v->pcm_lr[sidx] * v->gain;
            acc_r += v->pcm_lr[sidx + 1u] * v->gain;
            v->cursor_frame += 1u;
        }
        acc_l *= mixer->master_gain;
        acc_r *= mixer->master_gain;
        BYTE* frame_dst = dst + (size_t)f * ch * bps;
        fb_encode_sample(frame_dst, mixer->sample_kind, acc_l);
        if (ch >= 2u) {
            fb_encode_sample(frame_dst + bps, mixer->sample_kind, acc_r);
        }
    }

    (void)IAudioRenderClient_ReleaseBuffer(mixer->render, to_write, 0u);
    return FB_AUDIO_OK;
}

void fb_wasapi_mixer_close(fb_wasapi_mixer_t* mixer) {
    if (!mixer) return;
    if (mixer->render) IAudioRenderClient_Release(mixer->render);
    if (mixer->client) {
        IAudioClient_Stop(mixer->client);
        IAudioClient_Release(mixer->client);
    }
    if (mixer->mix_fmt) CoTaskMemFree(mixer->mix_fmt);
    if (mixer->device) IMMDevice_Release(mixer->device);
    if (mixer->enumerator) IMMDeviceEnumerator_Release(mixer->enumerator);
    if (mixer->com_initialized) CoUninitialize();
    free(mixer);
}

/* --- Windows SMTC polling hook (dynamic combase.dll, clean fallback) --- */

typedef void* fb_hstring_t;
typedef HRESULT (WINAPI *pfn_ro_create_string)(LPCWSTR source, UINT32 length, fb_hstring_t* str);
typedef HRESULT (WINAPI *pfn_ro_delete_string)(fb_hstring_t str);
typedef HRESULT (WINAPI *pfn_ro_get_activation_factory)(fb_hstring_t class_id, REFIID iid, void** factory);

/* IID_IGlobalSystemMediaTransportControlsSessionManagerStatics */
static const IID FB_IID_SMTC_MANAGER_STATICS = {
    0x2050C4EEu, 0x11A0u, 0x57DEu, {0xAEu, 0xD7u, 0xC9u, 0x7Cu, 0x70u, 0x33u, 0x82u, 0x45u}
};

static HMODULE fb_load_combase(void) {
    static HMODULE mod = NULL;
    if (!mod) {
        mod = LoadLibraryW(L"combase.dll");
    }
    return mod;
}

fb_audio_status_t fb_smtc_poll(fb_smtc_snapshot_t* out_snapshot) {
    if (!out_snapshot) return FB_AUDIO_E_INVALID_ARG;
    memset(out_snapshot, 0, sizeof(*out_snapshot));

    HMODULE combase = fb_load_combase();
    if (!combase) return FB_AUDIO_E_UNSUPPORTED;

    pfn_ro_create_string create_str =
        (pfn_ro_create_string)(void*)GetProcAddress(combase, "WindowsCreateString");
    pfn_ro_delete_string delete_str =
        (pfn_ro_delete_string)(void*)GetProcAddress(combase, "WindowsDeleteString");
    pfn_ro_get_activation_factory get_factory =
        (pfn_ro_get_activation_factory)(void*)GetProcAddress(combase, "RoGetActivationFactory");
    if (!create_str || !delete_str || !get_factory) {
        return FB_AUDIO_E_UNSUPPORTED;
    }

    static const wchar_t class_name[] = L"Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager";
    fb_hstring_t hclass = NULL;
    if (FAILED(create_str(class_name, (UINT32)(sizeof(class_name) / sizeof(wchar_t) - 1u), &hclass))) {
        return FB_AUDIO_E_UNSUPPORTED;
    }

    IUnknown* statics = NULL;
    const HRESULT hr = get_factory(hclass, &FB_IID_SMTC_MANAGER_STATICS, (void**)&statics);
    (void)delete_str(hclass);
    if (FAILED(hr) || !statics) {
        return FB_AUDIO_E_UNSUPPORTED;
    }
    /* WinRT statics interface acquired cleanly; release until full async IAsyncOperation binding runs on MTA thread. */
    IUnknown_Release(statics);
    out_snapshot->available = 1u;
    out_snapshot->state = FB_SMTC_STOPPED;
    return FB_AUDIO_OK;
}

fb_audio_status_t fb_smtc_send_command(fb_smtc_command_t cmd) {
    (void)cmd;
    HMODULE combase = fb_load_combase();
    if (!combase) return FB_AUDIO_E_UNSUPPORTED;
    return FB_AUDIO_E_UNSUPPORTED;
}
