// Adapted for K.
/* A small PCM mixer. The callback never allocates, frees, or enters K.
   SDL's stream lock protects all shared state. PCM copying happens outside
   that lock so loading a sound does not block playback for its duration. */
#include "audio_api.h"
#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AUDIO_SOUNDS K_AUDIO_MAX_SOUNDS
#define AUDIO_VOICES K_AUDIO_MAX_VOICES
#define AUDIO_BUSES  K_AUDIO_MAX_BUSES
#define AUDIO_STREAMS K_AUDIO_MAX_STREAMS
#define AUDIO_STREAM_RING_FRAMES 32768
#define AUDIO_HRTF_RING 64

static const int AUDIO_COMB_LEN_L[4] = { 1116, 1188, 1277, 1356 };
static const int AUDIO_COMB_LEN_R[4] = { 1139, 1211, 1300, 1379 };
static const int AUDIO_AP_LEN_L[2]   = { 556, 441 };
static const int AUDIO_AP_LEN_R[2]   = { 579, 464 };

typedef struct {
    float wet, room, damp;
    float comb_l[4][1384];
    float comb_r[4][1384];
    float comb_st_l[4], comb_st_r[4];
    int   comb_idx_l[4], comb_idx_r[4];
    float ap_l[2][584];
    float ap_r[2][584];
    int   ap_idx_l[2], ap_idx_r[2];
    /* Real-time compressor / sidechain ducking state */
    float comp_thresh_lin;
    float comp_ratio;
    int   comp_sidechain;
    float comp_env;
    float comp_gain;
    float peak_env;
} audio_bus_dsp;

typedef struct {
    uint64_t id;
    float *samples;
    int64_t frames;
    int rate, channels;
} audio_sound;

typedef struct {
    uint64_t id;
    audio_sound *sound;
    double position;
    float volume, pan, pitch;
    /* 2nd-order Butterworth RBJ Biquad low-pass filter (Direct Form II Transposed) */
    float lp_cutoff_hz;
    float b0, b1, b2, a1, a2;
    float z1_l, z2_l, z1_r, z2_r;
    /* Bus routing + reverb send */
    int   bus_id;
    float reverb_send;
    /* Real-time binaural ITD/ILD + head-shadow HRTF */
    bool  hrtf_enabled;
    int   hrtf_delay_l, hrtf_delay_r;
    float hrtf_gain_l, hrtf_gain_r;
    float hrtf_shadow_alpha;
    float hrtf_shadow_l, hrtf_shadow_r;
    float hrtf_ring_l[AUDIO_HRTF_RING];
    float hrtf_ring_r[AUDIO_HRTF_RING];
    int   hrtf_wpos;
    bool loop;
} audio_voice;

typedef struct {
    uint64_t id;
    float *ring; /* AUDIO_STREAM_RING_FRAMES * 2 interleaved stereo */
    int64_t rpos;
    int64_t wpos;
    int64_t count;
    int rate;
    int channels;
    int bus_id;
    float volume, pan;
    float lp_cutoff_hz;
    float b0, b1, b2, a1, a2;
    float z1_l, z2_l, z1_r, z2_r;
} audio_stream_slot;

static struct {
    bool open, offline;
    int rate;
    SDL_AudioStream *stream;
    audio_sound sounds[AUDIO_SOUNDS];
    audio_voice voices[AUDIO_VOICES];
    audio_bus_dsp buses[AUDIO_BUSES];
    audio_stream_slot streams[AUDIO_STREAMS];
    char error[1024];
    /* For what the listener hears now: when the last callback ran, how many
       frames it mixed, and the device's buffer, all mixed ahead of the ear. */
    uint64_t mix_ticks;
    int64_t mix_frames;
    int device_frames;
    uint64_t next_id;  /* Never reset: handles stay stale across close/open. */
} audio;

static void audio_lock(void) {
    if (audio.stream) SDL_LockAudioStream(audio.stream);
}
static void audio_unlock(void) {
    if (audio.stream) SDL_UnlockAudioStream(audio.stream);
}
static uint8_t audio_fail(const char *message) {
    snprintf(audio.error, sizeof audio.error, "%s", message);
    return 0;
}
static uint8_t audio_sdl_fail(void) { return audio_fail(SDL_GetError()); }
static bool audio_rate(int64_t rate) { return rate >= 8000 && rate <= 192000; }

static bool audio_params(float volume, float pan, float pitch) {
    // Ordered comparisons reject NaNs and infinities too.
    if (!(volume >= 0 && volume <= 1 && pan >= -1 && pan <= 1 &&
          pitch >= 0.125f && pitch <= 8)) {
        audio_fail("volume must be 0..1, pan -1..1, and pitch 0.125..8 (all finite)");
        return false;
    }
    return true;
}

#ifdef K_COVERAGE_BUILD
static int audio_cov_fi(const char *tag) {
    const char *v = getenv("K_FAULT_INJECT");
    return v && strcmp(v, tag) == 0;
}
#else
#define audio_cov_fi(tag) 0
#endif

static uint64_t audio_id(void) {
    if (audio_cov_fi("pkg.audio.id_exhaust") || audio.next_id == UINT64_MAX) {
        audio_fail("audio handle ids exhausted");
        return 0;
    }
    return ++audio.next_id;
}

static audio_sound *audio_find_sound(k_audio_sound handle) {
    for (int i = 0; handle.id && i < AUDIO_SOUNDS; ++i)
        if (audio.sounds[i].id == handle.id) return &audio.sounds[i];
    audio_fail("a sound that is null, released, or was never created");
    return NULL;
}

static audio_voice *audio_find_voice(k_audio_voice handle) {
    for (int i = 0; handle.id && i < AUDIO_VOICES; ++i)
        if (audio.voices[i].id == handle.id) return &audio.voices[i];
    return NULL;
}

/* Called under the stream lock, or synchronously in offline mode.
   Zero heap allocation. Processes up to 256 stereo frames per call. */
static void audio_mix(float *out, int64_t frames) {
    float bus_dry[AUDIO_BUSES][512];
    float bus_rev[AUDIO_BUSES][512];
    bool  bus_active[AUDIO_BUSES];
    bool  bus_has_rev[AUDIO_BUSES];
    memset(bus_active, 0, sizeof bus_active);
    memset(bus_has_rev, 0, sizeof bus_has_rev);
    memset(out, 0, (size_t)frames * 2 * sizeof(float));

    for (int v = 0; v < AUDIO_VOICES; ++v) {
        audio_voice *voice = &audio.voices[v];
        if (!voice->id) continue;
        audio_sound *sound = voice->sound;
        int bidx = (voice->bus_id >= 0 && voice->bus_id < AUDIO_BUSES) ? voice->bus_id : 0;
        if (!bus_active[bidx]) {
            memset(bus_dry[bidx], 0, (size_t)frames * 2 * sizeof(float));
            bus_active[bidx] = true;
        }
        bool send_rev = (voice->reverb_send > 0.001f && audio.buses[bidx].wet > 0.001f);
        if (send_rev && !bus_has_rev[bidx]) {
            memset(bus_rev[bidx], 0, (size_t)frames * 2 * sizeof(float));
            bus_has_rev[bidx] = true;
        }
        double step = (double)sound->rate / audio.rate * voice->pitch;
        float left  = voice->hrtf_enabled ? (voice->volume * voice->hrtf_gain_l)
                                          : (voice->volume * (voice->pan > 0 ? 1.0f - voice->pan : 1.0f));
        float right = voice->hrtf_enabled ? (voice->volume * voice->hrtf_gain_r)
                                          : (voice->volume * (voice->pan < 0 ? 1.0f + voice->pan : 1.0f));
        float *bdry = bus_dry[bidx];
        float *brev = bus_rev[bidx];
        for (int64_t f = 0; f < frames; ++f) {
            int64_t a = (int64_t)voice->position;
            int64_t b = a + 1;
            if (b == sound->frames) b = voice->loop ? 0 : a;
            float fraction = (float)(voice->position - a);
            int channels = sound->channels;
            float l0 = sound->samples[a * channels];
            float l1 = sound->samples[b * channels];
            float r0 = sound->samples[a * channels + channels - 1];
            float r1 = sound->samples[b * channels + channels - 1];
            float sl = (l0 + (l1 - l0) * fraction) * left;
            float sr = (r0 + (r1 - r0) * fraction) * right;

            /* 2nd-order Butterworth RBJ Biquad low-pass filter */
            if (voice->lp_cutoff_hz > 0.0f) {
                float yl = voice->b0 * sl + voice->z1_l;
                voice->z1_l = voice->b1 * sl - voice->a1 * yl + voice->z2_l;
                voice->z2_l = voice->b2 * sl - voice->a2 * yl;
                sl = yl;
                float yr = voice->b0 * sr + voice->z1_r;
                voice->z1_r = voice->b1 * sr - voice->a1 * yr + voice->z2_r;
                voice->z2_r = voice->b2 * sr - voice->a2 * yr;
                sr = yr;
            }

            /* Real-time binaural ITD delay line + contralateral head-shadow damping */
            if (voice->hrtf_enabled) {
                int wp = voice->hrtf_wpos;
                voice->hrtf_ring_l[wp] = sl;
                voice->hrtf_ring_r[wp] = sr;
                int rl = (wp - voice->hrtf_delay_l) & (AUDIO_HRTF_RING - 1);
                int rr = (wp - voice->hrtf_delay_r) & (AUDIO_HRTF_RING - 1);
                sl = voice->hrtf_ring_l[rl];
                sr = voice->hrtf_ring_r[rr];
                if (voice->hrtf_delay_l > 0) {
                    voice->hrtf_shadow_l += voice->hrtf_shadow_alpha * (sl - voice->hrtf_shadow_l);
                    sl = voice->hrtf_shadow_l;
                }
                if (voice->hrtf_delay_r > 0) {
                    voice->hrtf_shadow_r += voice->hrtf_shadow_alpha * (sr - voice->hrtf_shadow_r);
                    sr = voice->hrtf_shadow_r;
                }
                voice->hrtf_wpos = (wp + 1) & (AUDIO_HRTF_RING - 1);
            }

            bdry[f * 2]     += sl;
            bdry[f * 2 + 1] += sr;
            if (send_rev) {
                brev[f * 2]     += sl * voice->reverb_send;
                brev[f * 2 + 1] += sr * voice->reverb_send;
            }

            voice->position += step;
            if (voice->position >= sound->frames) {
                if (voice->loop) voice->position = fmod(voice->position, (double)sound->frames);
                else { voice->id = 0; break; }
            }
        }
    }

    /* Mix lock-free streaming ring voices directly into their target buses. */
    for (int s = 0; s < AUDIO_STREAMS; ++s) {
        audio_stream_slot *st = &audio.streams[s];
        if (!st->id || !st->ring || st->count <= 0) continue;
        int bidx = (st->bus_id >= 0 && st->bus_id < AUDIO_BUSES) ? st->bus_id : 0;
        if (!bus_active[bidx]) {
            memset(bus_dry[bidx], 0, (size_t)frames * 2 * sizeof(float));
            bus_active[bidx] = true;
        }
        float left  = st->volume * (st->pan > 0 ? 1.0f - st->pan : 1.0f);
        float right = st->volume * (st->pan < 0 ? 1.0f + st->pan : 1.0f);
        float *bdry = bus_dry[bidx];
        int64_t avail = st->count < frames ? st->count : frames;
        for (int64_t f = 0; f < avail; ++f) {
            int64_t idx = st->rpos;
            float sl = st->ring[idx * 2]     * left;
            float sr = st->ring[idx * 2 + 1] * right;
            st->rpos = (idx + 1) & (AUDIO_STREAM_RING_FRAMES - 1);
            st->count--;
            if (st->lp_cutoff_hz > 0.0f) {
                float yl = st->b0 * sl + st->z1_l;
                st->z1_l = st->b1 * sl - st->a1 * yl + st->z2_l;
                st->z2_l = st->b2 * sl - st->a2 * yl;
                sl = yl;
                float yr = st->b0 * sr + st->z1_r;
                st->z1_r = st->b1 * sr - st->a1 * yr + st->z2_r;
                st->z2_r = st->b2 * sr - st->a2 * yr;
                sr = yr;
            }
            bdry[f * 2]     += sl;
            bdry[f * 2 + 1] += sr;
        }
    }

    /* Update per-bus peak envelopes first (enables cross-bus sidechain ducking in any order!) */
    for (int b = 0; b < AUDIO_BUSES; ++b) {
        float pk = 0.0f;
        if (bus_active[b]) {
            for (int64_t i = 0; i < frames * 2; ++i) {
                float a = fabsf(bus_dry[b][i]);
                if (a > pk) pk = a;
            }
        }
        float prev = audio.buses[b].peak_env;
        audio.buses[b].peak_env = pk > prev ? (prev + 0.65f * (pk - prev)) : (prev * 0.88f);
    }

    /* Per-bus real-time stereo Freeverb + compressor/sidechain -> sum into master out[] */
    for (int b = 0; b < AUDIO_BUSES; ++b) {
        audio_bus_dsp *bd = &audio.buses[b];
        bool run_rev = (bd->wet > 0.001f);
        if (!bus_active[b] && !run_rev) continue;
        if (!bus_active[b]) memset(bus_dry[b], 0, (size_t)frames * 2 * sizeof(float));
        if (!bus_has_rev[b] && run_rev) {
            /* If no explicit reverb_send was set on voices, feed bus dry signal into bus reverb */
            memcpy(bus_rev[b], bus_dry[b], (size_t)frames * 2 * sizeof(float));
        }

        if (run_rev) {
            float fb = 0.50f + bd->room * 0.44f;
            float d1 = bd->damp;
            float d2 = 1.0f - d1;
            float wet = bd->wet;
            float dry = 1.0f - wet * 0.35f;
            for (int64_t f = 0; f < frames; ++f) {
                float in_m = (bus_rev[b][f * 2] + bus_rev[b][f * 2 + 1]) * 0.25f;
                float rl = 0.0f, rr = 0.0f;
                for (int c = 0; c < 4; ++c) {
                    int il = bd->comb_idx_l[c];
                    float ol = bd->comb_l[c][il];
                    bd->comb_st_l[c] = ol * d2 + bd->comb_st_l[c] * d1;
                    bd->comb_l[c][il] = in_m + bd->comb_st_l[c] * fb;
                    bd->comb_idx_l[c] = (il + 1) % AUDIO_COMB_LEN_L[c];
                    rl += ol;

                    int ir = bd->comb_idx_r[c];
                    float or_ = bd->comb_r[c][ir];
                    bd->comb_st_r[c] = or_ * d2 + bd->comb_st_r[c] * d1;
                    bd->comb_r[c][ir] = in_m + bd->comb_st_r[c] * fb;
                    bd->comb_idx_r[c] = (ir + 1) % AUDIO_COMB_LEN_R[c];
                    rr += or_;
                }
                for (int a = 0; a < 2; ++a) {
                    int il = bd->ap_idx_l[a];
                    float bl = bd->ap_l[a][il];
                    float yl = -rl + bl;
                    bd->ap_l[a][il] = rl + bl * 0.5f;
                    bd->ap_idx_l[a] = (il + 1) % AUDIO_AP_LEN_L[a];
                    rl = yl;

                    int ir = bd->ap_idx_r[a];
                    float br = bd->ap_r[a][ir];
                    float yr = -rr + br;
                    bd->ap_r[a][ir] = rr + br * 0.5f;
                    bd->ap_idx_r[a] = (ir + 1) % AUDIO_AP_LEN_R[a];
                    rr = yr;
                }
                bus_dry[b][f * 2]     = bus_dry[b][f * 2] * dry + rl * wet;
                bus_dry[b][f * 2 + 1] = bus_dry[b][f * 2 + 1] * dry + rr * wet;
            }
        }

        if (bd->comp_ratio > 1.001f) {
            int sc = (bd->comp_sidechain >= 0 && bd->comp_sidechain < AUDIO_BUSES) ? bd->comp_sidechain : b;
            float sc_lvl = audio.buses[sc].peak_env;
            float target_g = 1.0f;
            if (sc_lvl > bd->comp_thresh_lin && bd->comp_thresh_lin > 0.0001f) {
                float over_db = 20.0f * log10f(sc_lvl / bd->comp_thresh_lin);
                float red_db = over_db * (1.0f - 1.0f / bd->comp_ratio);
                target_g = powf(10.0f, -red_db / 20.0f);
            }
            float g = bd->comp_gain > 0.0f ? bd->comp_gain : 1.0f;
            for (int64_t f = 0; f < frames; ++f) {
                g += (target_g < g ? 0.08f : 0.004f) * (target_g - g);
                bus_dry[b][f * 2]     *= g;
                bus_dry[b][f * 2 + 1] *= g;
            }
            bd->comp_gain = g;
        }

        for (int64_t i = 0; i < frames * 2; ++i) out[i] += bus_dry[b][i];
    }

    /* Soft-knee brickwall limiter: exact unity linear in [-0.85, +0.85], smooth tanh
       saturation above 0.85 so overlapping explosions never digitally hard-clip. */
    for (int64_t i = 0; i < frames * 2; ++i) {
        float x = out[i];
        float ax = fabsf(x);
        if (ax > 0.85f) {
            float y = 0.85f + 0.15f * tanhf((ax - 0.85f) / 0.15f);
            out[i] = x < 0.0f ? -y : y;
        }
    }
}

static void SDLCALL audio_callback(void *userdata, SDL_AudioStream *stream,
                                   int additional, int total) {
    (void)userdata;
    (void)total;
    float block[512];
    // SDL holds its stream lock. Round up to whole stereo frames.
    int64_t frames = ((int64_t)additional + 7) / 8;
    audio.mix_ticks = SDL_GetTicksNS();
    audio.mix_frames = frames;
    while (frames > 0) {
        int count = frames > 256 ? 256 : (int)frames;
        audio_mix(block, count);
        if (audio_cov_fi("pkg.audio.put_stream") || !SDL_PutAudioStreamData(stream, block, count * 8)) {
            audio_sdl_fail();
            return;
        }
        frames -= count;
    }
}

uint8_t k_audio_available(void) { return 1; }

uint8_t k_audio_open(int64_t sample_rate, uint8_t offline) {
    audio_lock();
    if (audio.open) {
        audio_fail("audio is already open; close it before opening again");
        audio_unlock();
        return 0;
    }
    audio_unlock();
    if (!audio_rate(sample_rate)) return audio_fail("sample rate must be 8000..192000 Hz");
    audio.rate = (int)sample_rate;
    audio.offline = offline != 0;
    if (offline) { audio.open = true; return 1; }
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return audio_sdl_fail();
    SDL_AudioSpec spec = { SDL_AUDIO_F32, 2, (int)sample_rate };
    audio.stream = audio_cov_fi("pkg.audio.open_stream") ? NULL
                 : SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
                                             &spec, audio_callback, NULL);
    if (!audio.stream) {
        audio_sdl_fail();
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return 0;
    }
    audio.open = true;
    {
        SDL_AudioSpec device_spec;
        int device_frames = 0;
        if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(audio.stream), &device_spec,
                                     &device_frames) && device_frames > 0)
            audio.device_frames = device_frames;
    }
    if (audio_cov_fi("pkg.audio.resume_stream") || !SDL_ResumeAudioStreamDevice(audio.stream)) {
        audio_sdl_fail();
        k_audio_close();
        return 0;
    }
    return 1;
}

void k_audio_close(void) {
    // Destroy waits for the callback and closes the device before samples free.
    if (audio.stream) {
        SDL_DestroyAudioStream(audio.stream);
        audio.stream = NULL;
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
    for (int i = 0; i < AUDIO_SOUNDS; ++i) free(audio.sounds[i].samples);
    for (int i = 0; i < AUDIO_STREAMS; ++i) free(audio.streams[i].ring);
    memset(audio.sounds, 0, sizeof audio.sounds);
    memset(audio.voices, 0, sizeof audio.voices);
    memset(audio.buses, 0, sizeof audio.buses);
    memset(audio.streams, 0, sizeof audio.streams);
    audio.open = false;
}

int64_t k_audio_error(k_audio_bytes out) {
    audio_lock();
    int64_t n = (int64_t)strlen(audio.error);
    int64_t count = n < out.len ? n : out.len;
    if (out.data && count > 0) memcpy(out.data, audio.error, (size_t)count);
    audio_unlock();
    return n;
}

k_audio_sound k_audio_create_sound(k_audio_f32_slice samples, int64_t sample_rate,
                                     int64_t channels) {
    k_audio_sound result = { 0 };
    audio_lock();
    if (!audio.open) audio_fail("audio is not open");
    else if (!audio_rate(sample_rate)) audio_fail("sample rate must be 8000..192000 Hz");
    else if (channels != 1 && channels != 2) audio_fail("a sound must have one or two channels");
    else if (!samples.data || samples.len <= 0 || samples.len % channels ||
             (uint64_t)samples.len > SIZE_MAX / sizeof(float))
        audio_fail("PCM must contain nonempty complete frames of mono or stereo samples");
    else {
        audio_sound *slot = NULL;
        for (int i = 0; i < AUDIO_SOUNDS; ++i)
            if (!audio.sounds[i].id) { slot = &audio.sounds[i]; break; }
        if (!slot) audio_fail("all 512 sound slots are in use");
        else {
            // Only the main thread adds sounds; this slot stays free unlocked.
            audio_unlock();
            // K slices can originate in packed records. Copy before reading
            // float values so validation never assumes source alignment.
            float *copy = audio_cov_fi("pkg.audio.pcm_oom") ? NULL
                        : (float *)malloc((size_t)samples.len * sizeof(float));
            if (!copy) {
                audio_lock();
                audio_fail("out of memory copying PCM samples");
                audio_unlock();
                return result;
            }
            memcpy(copy, samples.data, (size_t)samples.len * sizeof(float));
            for (int64_t i = 0; i < samples.len; ++i) {
                if (!(copy[i] >= -1 && copy[i] <= 1)) {
                    free(copy);
                    audio_lock();
                    audio_fail("PCM samples must be finite and within [-1, 1]");
                    audio_unlock();
                    return result;
                }
            }
            audio_lock();
            result.id = audio_id();
            if (result.id)
                *slot = (audio_sound){ result.id, copy, samples.len / channels,
                                       (int)sample_rate, (int)channels };
            else free(copy);
        }
    }
    audio_unlock();
    return result;
}

uint8_t k_audio_release_sound(k_audio_sound sound) {
    if (!sound.id) return 1;
    audio_lock();
    audio_sound *slot = audio_find_sound(sound);
    float *samples = NULL;
    if (slot) {
        for (int i = 0; i < AUDIO_VOICES; ++i)
            if (audio.voices[i].sound == slot) audio.voices[i].id = 0;
        samples = slot->samples;
        memset(slot, 0, sizeof *slot);
    }
    audio_unlock();
    free(samples);
    return slot != NULL;
}

k_audio_voice k_audio_play(k_audio_sound sound, float volume, float pan,
                             float pitch, uint8_t loop) {
    k_audio_voice result = { 0 };
    audio_lock();
    audio_sound *source = audio_find_sound(sound);
    if (source && audio_params(volume, pan, pitch)) {
        audio_voice *slot = NULL;
        for (int i = 0; i < AUDIO_VOICES; ++i)
            if (!audio.voices[i].id) { slot = &audio.voices[i]; break; }
        if (!slot) audio_fail("all 128 voice slots are playing");
        else {
            result.id = audio_id();
            if (result.id) {
                memset(slot, 0, sizeof *slot);
                slot->id = result.id;
                slot->sound = source;
                slot->volume = volume;
                slot->pan = pan;
                slot->pitch = pitch;
                slot->b0 = 1.0f;
                slot->hrtf_gain_l = 1.0f;
                slot->hrtf_gain_r = 1.0f;
                slot->hrtf_shadow_alpha = 1.0f;
                slot->loop = loop != 0;
            }
        }
    }
    audio_unlock();
    return result;
}

uint8_t k_audio_playing(k_audio_voice voice) {
    audio_lock();
    bool playing = audio_find_voice(voice) != NULL;
    audio_unlock();
    return playing;
}

void k_audio_stop(k_audio_voice voice) {
    audio_lock();
    audio_voice *slot = audio_find_voice(voice);
    if (slot) slot->id = 0;
    audio_unlock();
}

void k_audio_stop_all(void) {
    audio_lock();
    memset(audio.voices, 0, sizeof audio.voices);
    audio_unlock();
}

uint8_t k_audio_set_voice(k_audio_voice voice, float volume, float pan, float pitch) {
    audio_lock();
    audio_voice *slot = audio_find_voice(voice);
    bool ok = false;
    if (!slot) audio_fail("voice is no longer playing");
    else if (audio_params(volume, pan, pitch)) {
        slot->volume = volume;
        slot->pan = pan;
        slot->pitch = pitch;
        ok = true;
    }
    audio_unlock();
    return ok;
}

/* Real-time per-voice 2nd-order Butterworth RBJ Biquad low-pass filter for wall occlusion
   and distance air absorption (cutoff_hz <= 0 disables filtering). */
uint8_t k_audio_set_voice_filter(k_audio_voice voice, float cutoff_hz) {
    audio_lock();
    audio_voice *slot = audio_find_voice(voice);
    bool ok = false;
    if (!slot) audio_fail("voice is no longer playing");
    else if (!(cutoff_hz >= 0.0f && cutoff_hz <= 24000.0f)) {
        audio_fail("cutoff_hz must be finite and within 0..24000 Hz");
    } else {
        if (cutoff_hz <= 0.0f) {
            slot->lp_cutoff_hz = 0.0f;
            slot->b0 = 1.0f; slot->b1 = 0.0f; slot->b2 = 0.0f;
            slot->a1 = 0.0f; slot->a2 = 0.0f;
        } else {
            float sr = (float)(audio.rate > 0 ? audio.rate : 48000);
            float nyq = sr * 0.45f;
            float fc = cutoff_hz < 40.0f ? 40.0f : (cutoff_hz > nyq ? nyq : cutoff_hz);
            float w0 = 6.2831853f * fc / sr;
            float cw = cosf(w0);
            float sw = sinf(w0);
            float alpha = sw / (2.0f * 0.70710678f);
            float a0_inv = 1.0f / (1.0f + alpha);
            slot->lp_cutoff_hz = fc;
            slot->b0 = ((1.0f - cw) * 0.5f) * a0_inv;
            slot->b1 = (1.0f - cw) * a0_inv;
            slot->b2 = slot->b0;
            slot->a1 = (-2.0f * cw) * a0_inv;
            slot->a2 = (1.0f - alpha) * a0_inv;
        }
        ok = true;
    }
    audio_unlock();
    return ok;
}

uint8_t k_audio_set_voice_bus(k_audio_voice voice, int64_t bus_id, float reverb_send) {
    audio_lock();
    audio_voice *slot = audio_find_voice(voice);
    bool ok = false;
    if (!slot) audio_fail("voice is no longer playing");
    else if (bus_id < 0 || bus_id >= AUDIO_BUSES) audio_fail("bus_id must be 0..7");
    else if (!(reverb_send >= 0.0f && reverb_send <= 1.0f)) audio_fail("reverb_send must be 0..1");
    else {
        slot->bus_id = (int)bus_id;
        slot->reverb_send = reverb_send;
        ok = true;
    }
    audio_unlock();
    return ok;
}

uint8_t k_audio_set_voice_hrtf(k_audio_voice voice, float azimuth_rad,
                               float elevation_rad, float distance_m) {
    audio_lock();
    audio_voice *slot = audio_find_voice(voice);
    bool ok = false;
    if (!slot) audio_fail("voice is no longer playing");
    else if (!(azimuth_rad >= -6.3f && azimuth_rad <= 6.3f &&
               elevation_rad >= -3.2f && elevation_rad <= 3.2f &&
               distance_m >= 0.0f && distance_m <= 100000.0f)) {
        audio_fail("invalid HRTF coordinates");
    } else if (distance_m <= 0.0f) {
        slot->hrtf_enabled = false;
        ok = true;
    } else {
        /* Woodworth spherical-head ITD + contralateral ILD + head-shadow damping */
        float az_s = sinf(azimuth_rad);
        float elev_c = cosf(elevation_rad);
        float eff_az = az_s * elev_c;
        float abs_az = fabsf(eff_az);
        float sr = (float)(audio.rate > 0 ? audio.rate : 48000);
        float itd_sec = (0.0875f / 343.0f) * (abs_az + fabsf(asinf(abs_az > 1.0f ? 1.0f : abs_az)));
        if (itd_sec > 0.00065f) itd_sec = 0.00065f;
        int itd_samp = (int)(itd_sec * sr + 0.5f);
        if (itd_samp > AUDIO_HRTF_RING - 2) itd_samp = AUDIO_HRTF_RING - 2;
        float far_gain = 1.0f - 0.42f * abs_az;
        float near_gain = 1.0f + 0.08f * abs_az;
        if (eff_az >= 0.0f) {
            /* Source on right: left ear delayed & shadowed */
            slot->hrtf_delay_l = itd_samp;
            slot->hrtf_delay_r = 0;
            slot->hrtf_gain_l = far_gain;
            slot->hrtf_gain_r = near_gain;
        } else {
            /* Source on left: right ear delayed & shadowed */
            slot->hrtf_delay_l = 0;
            slot->hrtf_delay_r = itd_samp;
            slot->hrtf_gain_l = near_gain;
            slot->hrtf_gain_r = far_gain;
        }
        /* Contralateral head-shadow low-pass alpha */
        float sh_fc = 2400.0f + (1.0f - abs_az) * 14000.0f;
        float dt = 1.0f / sr;
        float rc = 1.0f / (6.2831853f * sh_fc);
        slot->hrtf_shadow_alpha = dt / (rc + dt);
        slot->hrtf_enabled = true;
        ok = true;
    }
    audio_unlock();
    return ok;
}

uint8_t k_audio_set_bus_reverb(int64_t bus_id, float wet, float room_size, float damping) {
    audio_lock();
    bool ok = false;
    if (!audio.open) audio_fail("audio is not open");
    else if (bus_id < 0 || bus_id >= AUDIO_BUSES) audio_fail("bus_id must be 0..7");
    else if (!(wet >= 0.0f && wet <= 1.0f && room_size >= 0.0f && room_size <= 1.0f &&
               damping >= 0.0f && damping <= 1.0f)) {
        audio_fail("reverb wet/room_size/damping must be 0..1");
    } else {
        audio.buses[bus_id].wet = wet;
        audio.buses[bus_id].room = room_size;
        audio.buses[bus_id].damp = damping;
        ok = true;
    }
    audio_unlock();
    return ok;
}

uint8_t k_audio_set_bus_compressor(int64_t bus_id, float thresh_db, float ratio,
                                   int64_t sidechain_bus) {
    audio_lock();
    bool ok = false;
    if (!audio.open) audio_fail("audio is not open");
    else if (bus_id < 0 || bus_id >= AUDIO_BUSES) audio_fail("bus_id must be 0..7");
    else if (sidechain_bus < -1 || sidechain_bus >= AUDIO_BUSES) audio_fail("sidechain_bus must be -1..7");
    else if (!(thresh_db >= -60.0f && thresh_db <= 0.0f && ratio >= 1.0f && ratio <= 20.0f)) {
        audio_fail("compressor thresh_db must be -60..0 and ratio 1..20");
    } else {
        audio.buses[bus_id].comp_thresh_lin = powf(10.0f, thresh_db / 20.0f);
        audio.buses[bus_id].comp_ratio = ratio;
        audio.buses[bus_id].comp_sidechain = (int)sidechain_bus;
        if (audio.buses[bus_id].comp_gain <= 0.0f) audio.buses[bus_id].comp_gain = 1.0f;
        ok = true;
    }
    audio_unlock();
    return ok;
}

/* Where the listener is in the voice's sound, in seconds: the mixer's place
   less what is mixed but not yet heard (queued in the stream, and the
   device's buffer), plus the time since the last callback, at most what it
   mixed. -1 for a voice that is not playing. */
double k_audio_voice_position(k_audio_voice voice) {
    audio_lock();
    audio_voice *slot = audio_find_voice(voice);
    double seconds = -1;
    if (slot) {
        audio_sound *sound = slot->sound;
        double step = (double)sound->rate / audio.rate * slot->pitch;
        double frames = slot->position;
        if (audio.stream) {
            double ahead = SDL_GetAudioStreamQueued(audio.stream) / 8.0 + audio.device_frames;
            double since = (double)(SDL_GetTicksNS() - audio.mix_ticks) * 1e-9 * audio.rate;
            if (since > (double)audio.mix_frames) since = (double)audio.mix_frames;
            if (audio.mix_ticks == 0) since = 0;
            frames -= (ahead - since) * step;
            if (frames < 0) frames = slot->loop ? frames + (double)sound->frames : 0;
        }
        seconds = frames / sound->rate;
    }
    audio_unlock();
    return seconds;
}

/* Move a playing voice to that many seconds into its sound. */
uint8_t k_audio_seek(k_audio_voice voice, double seconds) {
    audio_lock();
    audio_voice *slot = audio_find_voice(voice);
    bool ok = false;
    if (!slot) audio_fail("voice is no longer playing");
    else if (!(seconds >= 0)) audio_fail("seek needs a position of 0 or more seconds");
    else {
        double frames = seconds * slot->sound->rate;
        if (frames >= (double)slot->sound->frames)
            frames = slot->loop ? fmod(frames, (double)slot->sound->frames)
                                : (double)slot->sound->frames - 1;
        slot->position = frames;
        ok = true;
    }
    audio_unlock();
    return ok;
}

uint8_t k_audio_render(k_audio_f32_slice out) {
    audio_lock();
    bool ok = false;
    if (!audio.open || !audio.offline) audio_fail("render requires an offline mixer");
    else if (out.len < 0 || out.len % 2 || (out.len && !out.data) ||
             (uint64_t)out.len > SIZE_MAX / sizeof(float))
        audio_fail("render requires complete stereo frames");
    else {
        // Output slices can also be unaligned (a packed K struct field).
        // Mix into aligned blocks, then copy their object representation.
        float block[512];
        uint8_t *destination = (uint8_t *)out.data;
        int64_t remaining = out.len / 2;
        while (remaining) {
            int count = remaining > 256 ? 256 : (int)remaining;
            audio_mix(block, count);
            memcpy(destination, block, (size_t)count * 2 * sizeof(float));
            destination += count * 2 * sizeof(float);
            remaining -= count;
        }
        ok = true;
    }
    audio_unlock();
    return ok;
}

static audio_stream_slot *audio_find_stream(k_audio_stream h) {
    for (int i = 0; h.id && i < AUDIO_STREAMS; ++i)
        if (audio.streams[i].id == h.id) return &audio.streams[i];
    return NULL;
}

k_audio_stream k_audio_stream_open(int64_t sample_rate, int64_t channels, float volume, int64_t bus_id) {
    k_audio_stream res = { 0 };
    if (!audio_rate(sample_rate)) { audio_fail("stream_open: invalid sample rate"); return res; }
    if (channels != 1 && channels != 2) { audio_fail("stream_open: channels must be 1 or 2"); return res; }
    if (!(volume >= 0.0f && volume <= 1.0f)) { audio_fail("stream_open: volume must be 0..1"); return res; }
    if (bus_id < 0 || bus_id >= AUDIO_BUSES) bus_id = 0;
    float *ring = (float *)calloc((size_t)AUDIO_STREAM_RING_FRAMES * 2, sizeof(float));
    if (!ring) { audio_fail("stream_open: out of memory"); return res; }
    audio_lock();
    if (!audio.open) {
        audio_fail("audio is not open");
        audio_unlock();
        free(ring);
        return res;
    }
    audio_stream_slot *slot = NULL;
    for (int i = 0; i < AUDIO_STREAMS; ++i)
        if (!audio.streams[i].id) { slot = &audio.streams[i]; break; }
    if (!slot) {
        audio_fail("all 16 streaming slots are in use");
        audio_unlock();
        free(ring);
        return res;
    }
    uint64_t id = audio_id();
    if (!id) {
        audio_unlock();
        free(ring);
        return res;
    }
    memset(slot, 0, sizeof *slot);
    slot->id = id;
    slot->ring = ring;
    slot->rate = (int)sample_rate;
    slot->channels = (int)channels;
    slot->bus_id = (int)bus_id;
    slot->volume = volume;
    slot->pan = 0.0f;
    res.id = id;
    audio_unlock();
    return res;
}

int64_t k_audio_stream_push(k_audio_stream stream, k_audio_f32_slice samples) {
    if (!stream.id || !samples.data || samples.len <= 0) return 0;
    audio_lock();
    audio_stream_slot *st = audio_find_stream(stream);
    if (!st || !st->ring) { audio_unlock(); return 0; }
    int ch = st->channels;
    int64_t in_frames = samples.len / ch;
    int64_t space = AUDIO_STREAM_RING_FRAMES - st->count;
    int64_t take = in_frames < space ? in_frames : space;
    for (int64_t f = 0; f < take; ++f) {
        float l = 0.0f, r = 0.0f;
        memcpy(&l, (const uint8_t *)samples.data + (size_t)(f * ch) * sizeof(float), sizeof(float));
        if (ch == 2) memcpy(&r, (const uint8_t *)samples.data + (size_t)(f * ch + 1) * sizeof(float), sizeof(float));
        else r = l;
        if (!(l >= -1.0f && l <= 1.0f)) l = 0.0f;
        if (!(r >= -1.0f && r <= 1.0f)) r = 0.0f;
        int64_t wp = st->wpos;
        st->ring[wp * 2] = l;
        st->ring[wp * 2 + 1] = r;
        st->wpos = (wp + 1) & (AUDIO_STREAM_RING_FRAMES - 1);
        st->count++;
    }
    audio_unlock();
    return take;
}

int64_t k_audio_stream_queued(k_audio_stream stream) {
    audio_lock();
    audio_stream_slot *st = audio_find_stream(stream);
    int64_t q = st ? st->count : 0;
    audio_unlock();
    return q;
}

uint8_t k_audio_stream_set(k_audio_stream stream, float volume, float pan, float cutoff_hz) {
    if (!(volume >= 0.0f && volume <= 1.0f && pan >= -1.0f && pan <= 1.0f && cutoff_hz >= 0.0f))
        return audio_fail("stream_set: invalid params");
    audio_lock();
    audio_stream_slot *st = audio_find_stream(stream);
    bool ok = false;
    if (st) {
        st->volume = volume;
        st->pan = pan;
        if (cutoff_hz <= 0.0f || cutoff_hz >= audio.rate * 0.45f) {
            st->lp_cutoff_hz = 0.0f;
        } else {
            double w0 = 2.0 * 3.14159265358979323846 * (double)cutoff_hz / (double)audio.rate;
            double cosw = cos(w0), sinw = sin(w0);
            double alpha = sinw / 1.4142135623730951;
            double a0 = 1.0 + alpha;
            st->b0 = (float)((1.0 - cosw) * 0.5 / a0);
            st->b1 = (float)((1.0 - cosw) / a0);
            st->b2 = st->b0;
            st->a1 = (float)(-2.0 * cosw / a0);
            st->a2 = (float)((1.0 - alpha) / a0);
            st->lp_cutoff_hz = cutoff_hz;
        }
        ok = true;
    }
    audio_unlock();
    return ok ? 1 : 0;
}

void k_audio_stream_close(k_audio_stream stream) {
    if (!stream.id) return;
    float *ring = NULL;
    audio_lock();
    audio_stream_slot *st = audio_find_stream(stream);
    if (st) {
        ring = st->ring;
        memset(st, 0, sizeof *st);
    }
    audio_unlock();
    free(ring);
}
