#ifndef FRAME_AUDIO_WASAPI_SMTC_H
#define FRAME_AUDIO_WASAPI_SMTC_H

#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum fb_audio_status {
    FB_AUDIO_OK = 0,
    FB_AUDIO_E_INVALID_ARG = -1,
    FB_AUDIO_E_COM_INIT = -2,
    FB_AUDIO_E_NO_DEVICE = -3,
    FB_AUDIO_E_DEVICE_INVALIDATED = -4,
    FB_AUDIO_E_FORMAT = -5,
    FB_AUDIO_E_INIT = -6,
    FB_AUDIO_E_UNSUPPORTED = -7,
    FB_AUDIO_E_OUT_OF_MEMORY = -8
} fb_audio_status_t;

typedef enum fb_smtc_playback_state {
    FB_SMTC_STOPPED = 0,
    FB_SMTC_PLAYING = 1,
    FB_SMTC_PAUSED = 2
} fb_smtc_playback_state_t;

typedef enum fb_smtc_command {
    FB_SMTC_CMD_PREVIOUS = 0,
    FB_SMTC_CMD_PLAY_PAUSE = 1,
    FB_SMTC_CMD_NEXT = 2
} fb_smtc_command_t;

/* Lock-free SPSC stereo float32 ring buffer (power-of-two capacity in frames). */
typedef struct fb_audio_ring {
    float* samples;          /* length = capacity_frames * 2 (interleaved L, R) */
    size_t capacity_frames;  /* power of two */
    size_t mask;             /* capacity_frames - 1 */
    _Atomic size_t write_frame;
    _Atomic size_t read_frame;
} fb_audio_ring_t;

/* Initializes ring buffer over caller-owned or heap-allocated buffer; capacity must be power of two. */
fb_audio_status_t fb_audio_ring_init(fb_audio_ring_t* ring, float* backing, size_t capacity_frames);
/* Writes interleaved stereo frames (producer thread only). Returns frames actually written. */
size_t fb_audio_ring_write(fb_audio_ring_t* ring, const float* interleaved_lr, size_t frame_count);
/* Reads interleaved stereo frames (consumer thread only). Returns frames actually read. */
size_t fb_audio_ring_read(fb_audio_ring_t* ring, float* out_interleaved_lr, size_t max_frames);

/* Opaque WASAPI loopback capture context with live IMMNotificationClient switching. */
typedef struct fb_wasapi_capture fb_wasapi_capture_t;

fb_audio_status_t fb_wasapi_capture_open(fb_wasapi_capture_t** out_ctx, size_t ring_capacity_frames);
uint32_t fb_wasapi_capture_sample_rate(const fb_wasapi_capture_t* ctx);
/* Polls loopback packets into the internal lock-free SPSC ring; handles AUDCLNT_E_DEVICE_INVALIDATED. */
fb_audio_status_t fb_wasapi_capture_poll(fb_wasapi_capture_t* ctx, int* out_switched_device);
/* Reads stereo float32 samples out of the capture ring (lock-free consumer). */
size_t fb_wasapi_capture_read_stereo(fb_wasapi_capture_t* ctx, float* out_lr, size_t max_frames);
/* Returns 1 if another active WASAPI render session exists (for pause/mute_on_other_audio). */
int fb_wasapi_has_other_active_audio(fb_wasapi_capture_t* ctx);
void fb_wasapi_capture_close(fb_wasapi_capture_t* ctx);

/* Shared-mode WASAPI PCM mixer output for scene sound layers. */
#define FB_MIXER_MAX_VOICES 16

typedef struct fb_mixer_voice {
    const float* pcm_lr;
    size_t frame_count;
    size_t cursor_frame;
    float gain;
    float target_gain;
    float gain_step_per_frame;
    int loop;
    int active;
    int paused;
} fb_mixer_voice_t;

typedef struct fb_wasapi_mixer fb_wasapi_mixer_t;

fb_audio_status_t fb_wasapi_mixer_open(fb_wasapi_mixer_t** out_mixer);
uint32_t fb_wasapi_mixer_sample_rate(const fb_wasapi_mixer_t* mixer);
int fb_wasapi_mixer_start_voice(
    fb_wasapi_mixer_t* mixer,
    const float* pcm_lr,
    size_t frame_count,
    float gain,
    int loop);
void fb_wasapi_mixer_set_voice_gain(fb_wasapi_mixer_t* mixer, int voice_id, float target_gain, float fade_sec);
void fb_wasapi_mixer_set_voice_paused(fb_wasapi_mixer_t* mixer, int voice_id, int paused);
void fb_wasapi_mixer_stop_voice(fb_wasapi_mixer_t* mixer, int voice_id);
void fb_wasapi_mixer_set_master(fb_wasapi_mixer_t* mixer, float master_gain, int muted, int paused);
fb_audio_status_t fb_wasapi_mixer_pump(fb_wasapi_mixer_t* mixer);
void fb_wasapi_mixer_close(fb_wasapi_mixer_t* mixer);

/* Windows SMTC session polling hook (dynamic combase.dll/RoGetActivationFactory, graceful fallback). */
typedef struct fb_smtc_snapshot {
    char title[256];
    char artist[256];
    char album_title[256];
    char source_app_id[256];
    uint32_t state; /* fb_smtc_playback_state_t */
    double position_sec;
    double duration_sec;
    uint32_t available;
} fb_smtc_snapshot_t;

fb_audio_status_t fb_smtc_poll(fb_smtc_snapshot_t* out_snapshot);
fb_audio_status_t fb_smtc_send_command(fb_smtc_command_t cmd);

#ifdef __cplusplus
}
#endif

#endif /* FRAME_AUDIO_WASAPI_SMTC_H */
