#include "audio.h"
#include "host_stream.h"
#include "sdl_compat.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/* Shared clock-domain bridge: persistent band-limited polyphase resampler + a
 * P-only normalized-fill controller, plus Phase-1 stall concealment (boot
 * pre-roll + pitch-preserving underrun loop). Replaces the old nearest-neighbor
 * ±0.5% servo (which crackled because every correction dropped/duplicated
 * samples) and the >8-frame hard-drop. See recomp_audio_drc.h. This is the only
 * TU that pulls in the implementation. */
#include "recomp_audio_drc.h"

/* Volume divisors from the reference mixer (clownmdemu-frontend-common/mixer.h).
 * FM is fixed; PSG is a RUNTIME knob ([SND-TRACE] tuning, default 8 = original
 * behaviour) so the PSG/FM balance can be dialled in by ear without rebuilds —
 * the clownmdemu ÷8 was tuned for clownmdemu's PSG scale, not our clean-room
 * SN76489's. Set via --psg-vol-div N. Bake the chosen value back into a
 * #define before commit. */
#define FM_VOL_DIV  1
static int s_psg_vol_div = 8;
void audio_set_psg_vol_div(int d) { if (d >= 1 && d <= 64) s_psg_vol_div = d; }

/* Master output volume (launcher / settings.ini). 0..512 fixed-point gain
 * applied to the SPEAKER stream only — the WAV capture tap stays bit-exact. */
static int s_master_vol = 256;
void audio_set_master_volume(int pct)
{
    if (pct < 0) pct = 0; else if (pct > 200) pct = 200;
    s_master_vol = pct * 256 / 100;
}

static SDL_AudioDeviceID s_dev = 0;
/* Device access, one spelling for both SDL backends. SDL3 has no callback
 * device: the callback feeds an audio stream bound to the device, and the
 * stream's lock is held while the callback runs, so it replaces the SDL2
 * device lock. s_dev stays the open-device flag on both backends. */
#if GENESIS_SDL3
static SDL_AudioStream *s_stream = NULL;
#define AUDIO_DEVICE_LOCK()   SDL_LockAudioStream(s_stream)
#define AUDIO_DEVICE_UNLOCK() SDL_UnlockAudioStream(s_stream)
#define AUDIO_DEVICE_PAUSE()  SDL_PauseAudioStreamDevice(s_stream)
#define AUDIO_DEVICE_RESUME() SDL_ResumeAudioStreamDevice(s_stream)
#define AUDIO_DEVICE_CLOSE()  (SDL_DestroyAudioStream(s_stream), s_stream = NULL)
#else
#define AUDIO_DEVICE_LOCK()   SDL_LockAudioDevice(s_dev)
#define AUDIO_DEVICE_UNLOCK() SDL_UnlockAudioDevice(s_dev)
#define AUDIO_DEVICE_PAUSE()  SDL_PauseAudioDevice(s_dev, 1)
#define AUDIO_DEVICE_RESUME() SDL_PauseAudioDevice(s_dev, 0)
#define AUDIO_DEVICE_CLOSE()  SDL_CloseAudioDevice(s_dev)
#endif
static int               s_playback_enabled = 0;
static int s_host_modal;

/* DRC bridge state. Producer (rab_push) runs on the emulation/main thread inside
 * audio_flush under the device lock; consumer (rab_pull) runs on the SDL
 * audio callback thread. The device lock gives us the SPSC guarantee. */
static rab_bridge s_bridge;
static int        s_bridge_ready = 0;
static uint64_t   s_prev_underruns = 0;
static Uint64     s_perf_freq = 0;
static uint32_t   s_callback_peak_us = 0; /* device lock protects callback data */
static AudioHostTiming s_host_timing;   /* written/read on the main thread */
static int s_buffer_trace;
/* GENESIS_AUDIO_POSTDUMP=<path>: raw stereo-S16 dump of exactly what the
 * bridge hands the device (post-resample, post-conceal). Unbuffered so a
 * killed process still leaves a usable tail. Device rate is in the name only
 * because the callback knows got.freq; tag analytically. */
static FILE *s_post_dump = NULL;
static uint64_t s_trace_callbacks,s_trace_callback_peak_us;
static uint64_t s_trace_wait_peak_us,s_trace_conceals,s_trace_repeated;
static uint64_t s_trace_underruns,s_trace_overflows;
static uint64_t s_trace_final_fill_us;

/* SDL pull callback: the device asks for `len` bytes of stereo S16; the bridge
 * resamples from the internal mix rate to the device rate under DRC and emits
 * faded silence (or pitch-preserving conceal) on underrun. No guest code, no
 * locks, no allocation here. */
static void genesis_audio_callback(void *user, Uint8 *stream, int len)
{
    (void)user;
    if (!s_bridge_ready) { memset(stream, 0, (size_t)len); return; }
    int frames = len / (int)(2 * sizeof(int16_t)); /* stereo S16 */
    Uint64 begin = SDL_GetPerformanceCounter();
    rab_pull(&s_bridge, (int16_t *)stream, frames);
    if (s_post_dump) fwrite(stream, 1, (size_t)len, s_post_dump);
    uint32_t elapsed = (uint32_t)((SDL_GetPerformanceCounter() - begin)
                                * 1000000ull / s_perf_freq);
    if (elapsed > s_callback_peak_us) s_callback_peak_us = elapsed;
    if (s_buffer_trace) {
        ++s_trace_callbacks;
        if (elapsed > s_trace_callback_peak_us) s_trace_callback_peak_us = elapsed;
    }
}

#if GENESIS_SDL3
/* SDL3 stream callback: the device asks for `additional_amount` more bytes.
 * Render exactly that through the pull callback above, in chunks no larger
 * than the scratch buffer. With the stream at the device rate, one request is
 * one device buffer: 1024 frames where SDL3 follows the hint, as on SDL2, but
 * the device's own period with WASAPI. Underruns stay counted by the bridge,
 * because every request is answered in full. */
#define STREAM_CHUNK_FRAMES 4096
static int16_t s_stream_chunk[STREAM_CHUNK_FRAMES * 2];
static void SDLCALL genesis_audio_stream_callback(void *user, SDL_AudioStream *stream,
                                                  int additional_amount, int total_amount)
{
    const int frame_bytes = (int)(2 * sizeof(int16_t));
    (void)total_amount;
    int left = (additional_amount + frame_bytes - 1) / frame_bytes * frame_bytes;
    while (left > 0) {
        int len = left < (int)sizeof s_stream_chunk ? left : (int)sizeof s_stream_chunk;
        genesis_audio_callback(user, (Uint8 *)s_stream_chunk, len);
        SDL_PutAudioStreamData(stream, s_stream_chunk, len);
        left -= len;
    }
}
#endif

/* Audio stats */
static AudioStats s_stats = {0};

/* =========================================================================
 * Delivery observability — always-on rings (PRINCIPLES.md #17).
 *
 * Depth ring: synchronized bridge fill before each realtime publication.
 * 4096 entries ≈ 68 s of history at 59.94 fps.
 * Event ring: drops (queue over cap) and underruns (queue found empty).
 * Probes query backward after a heard artifact; nothing is "armed".
 * ========================================================================= */
#define DEPTH_RING_SIZE 4096
static struct {
    uint32_t wall_frame;
    uint32_t queued_bytes;
    uint32_t wall_dt_us;    /* wall-clock time since the previous realtime
                               flush — a stalled main loop shows as dt >>
                               16700 us right where the queue collapses */
} s_depth_ring[DEPTH_RING_SIZE];
static uint32_t s_depth_head = 0;   /* next write slot */
static uint32_t s_depth_count = 0;  /* total entries ever written */
static Uint64   s_last_flush_pc = 0;

#define EVT_RING_SIZE 256
static AudioDeliveryEvent s_evt_ring[EVT_RING_SIZE];
static uint32_t s_evt_head = 0;
static uint32_t s_evt_count = 0;

/* Skip the first few flushes: the queue is trivially empty at startup. */
#define DELIVERY_WARMUP_FLUSHES 30

static void delivery_event(uint32_t wall_frame, uint32_t detail, uint8_t kind)
{
    /* detail: UNDERRUN -> wall-clock us since previous flush (stall length);
     *         DROP     -> queued bytes at the over-cap drop. */
    AudioDeliveryEvent *e = &s_evt_ring[s_evt_head];
    e->wall_frame   = wall_frame;
    e->flush_index  = s_stats.total_flushes;
    e->queued_bytes = detail;
    e->kind         = kind;
    s_evt_head = (s_evt_head + 1) % EVT_RING_SIZE;
    s_evt_count++;
    /* Rare-event print (not hot-path telemetry): first 20 verbatim, then
     * every 100th, so a persistent starvation can't flood the log. */
    if (s_evt_count <= 20 || (s_evt_count % 100) == 0)
        fprintf(stderr, "[AUDIO-DELIVERY] %s frame=%u flush=%u %s=%u (event %u)\n",
                kind == 0 ? "UNDERRUN" : "DROP",
                wall_frame, s_stats.total_flushes,
                kind == 0 ? "dt_us" : "queued", detail, s_evt_count);
}

/* WAV capture state */
static FILE *s_wav_file = NULL;
static GenesisHostStream *s_wav_stream;
static uint32_t s_wav_data_bytes = 0;

/* Scratch output buffer — sized for worst-case PSG frames per video frame.
 * PSG rate ~223721 Hz / 50 Hz (PAL) ≈ 4475 frames.  Double for headroom. */
#define OUT_BUF_FRAMES 16384
static int16_t s_out[OUT_BUF_FRAMES * 2];
/* Producer-owned preparation storage, never shared with the callback. Keeping
 * the S16 frame intact preserves the original overflow fallback and borrowed
 * extra-source/WAV/gain ordering. Cost: 128 KiB of fixed host-only scratch. */
static float s_prepared[OUT_BUF_FRAMES * 2];
static uint64_t s_prepare_ticks,s_publish_ticks,s_publish_max_ticks,s_exclusion_ticks;
static uint64_t s_prepared_blocks,s_legacy_blocks;
static AudioExtraSource s_extra_source;
static double s_mix_rate;
static int s_output_rate = 48000;
void audio_set_extra_source(AudioExtraSource source) { s_extra_source = source; }
void audio_set_output_rate(int hz)
{ s_output_rate = hz >= 8000 && hz <= 192000 ? hz : 48000; }

int audio_init(int psg_sample_rate)
{
    s_mix_rate = (double)psg_sample_rate;
    const char *buffer_trace = getenv("GENESIS_AUDIO_BUFFER_TRACE");
    s_buffer_trace = buffer_trace && *buffer_trace && strcmp(buffer_trace, "0");
    const char *post_dump = getenv("GENESIS_AUDIO_POSTDUMP");
    if (post_dump && *post_dump && strcmp(post_dump, "0")) {
        s_post_dump = fopen(post_dump, "wb");
        if (s_post_dump) setvbuf(s_post_dump, NULL, _IONBF, 0);
        else fprintf(stderr, "audio: cannot open POSTDUMP %s\n", post_dump);
    }
    s_prepare_ticks = s_publish_ticks = s_publish_max_ticks = 0;
    s_exclusion_ticks = 0;
    s_prepared_blocks = s_legacy_blocks = 0;
    s_trace_callbacks = s_trace_callback_peak_us = s_trace_wait_peak_us = 0;
    s_trace_conceals = s_trace_repeated = s_trace_underruns = s_trace_overflows = 0;
    s_trace_final_fill_us = 0;
    /* Open at a normal host rate and let the DRC bridge own the (large)
     * downsample from the internal mix rate. Previously the device was opened
     * at the raw PSG rate (~223721 Hz) and SDL did the resample internally,
     * with our nearest-neighbor servo riding on top — both contributed to the
     * crackle. The bridge does a band-limited polyphase 223721->host downsample
     * with a P-only ratio servo at the selected host-device rate. */
#if GENESIS_SDL3
    /* SDL3 equivalent of the SDL2 open below. Ask for s_output_rate with a
     * 1024-frame device buffer, then follow the rate the device chose (SDL2's
     * ALLOW_FREQUENCY_CHANGE): the stream's input is set to the device rate,
     * so SDL does no resampling and the bridge keys off got.freq as before.
     * Format and channel count stay ours; SDL converts them if it must. The
     * frames hint is set at normal priority, so the SDL_AUDIO_DEVICE_SAMPLE_FRAMES
     * environment variable still overrides it. */
    SDL_AudioSpec want, got, dev_spec;
    SDL_memset(&want, 0, sizeof(want));
    want.freq     = s_output_rate;
    want.format   = SDL_AUDIO_S16;
    want.channels = 2;
    int dev_frames = 0;
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "1024");
    s_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &want,
                                         genesis_audio_stream_callback, NULL);
    if (s_stream == NULL) {
        fprintf(stderr, "audio: SDL_OpenAudioDeviceStream failed: %s\n", SDL_GetError());
        return -1;
    }
    s_dev = SDL_GetAudioStreamDevice(s_stream);
    if (s_dev == 0) {
        fprintf(stderr, "audio: SDL_GetAudioStreamDevice failed: %s\n", SDL_GetError());
        AUDIO_DEVICE_CLOSE();
        return -1;
    }
    got = want;
    if (SDL_GetAudioDeviceFormat(s_dev, &dev_spec, &dev_frames) &&
        dev_spec.freq > 0 && dev_spec.freq != want.freq) {
        got.freq = dev_spec.freq;
        if (!SDL_SetAudioStreamFormat(s_stream, &got, NULL)) got.freq = want.freq;
    }
    if (s_buffer_trace)
        fprintf(stderr, "[audio device] driver=%s rate=%d samples=%u channels=%u format=%u\n",
                SDL_GetCurrentAudioDriver(), got.freq, (unsigned)dev_frames,
                (unsigned)got.channels, (unsigned)got.format);
#else
    SDL_AudioSpec want, got;
    SDL_memset(&want, 0, sizeof(want));
    want.freq     = s_output_rate;
    want.format   = AUDIO_S16SYS;
    want.channels = 2;
    want.samples  = 1024;
    want.callback = genesis_audio_callback;

    /* Allow SDL to renegotiate the request; the bridge keys off got.freq. */
    s_dev = SDL_OpenAudioDevice(NULL, 0, &want, &got,
                                SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
    if (s_dev == 0) {
        fprintf(stderr, "audio: SDL_OpenAudioDevice failed: %s\n", SDL_GetError());
        return -1;
    }
    if (s_buffer_trace)
        fprintf(stderr, "[audio device] driver=%s rate=%d samples=%u channels=%u format=%u\n",
                SDL_GetCurrentAudioDriver(), got.freq, (unsigned)got.samples,
                (unsigned)got.channels, (unsigned)got.format);
#endif

    rab_config cfg;
    rab_config_defaults(&cfg);
    cfg.channels    = 2;
    cfg.source_rate = (double)psg_sample_rate; /* internal FM+PSG mix rate */
    cfg.host_rate   = (double)got.freq;         /* device rate (48 kHz) */
    /* Phase-1 stall concealment: a ~200 ms boot pre-roll hides the cold-start
     * hitch for free (the servo drains the excess down to target over time),
     * and stretch_enable (default 1) conceals brief producer stalls by a
     * pitch-preserving loop of recent audio instead of fading to silence. */
    cfg.preroll_ms     = 200.0;
    cfg.stretch_enable = 1;     /* conceal on (defaults to 1; pinned explicit) */
    if (rab_init(&s_bridge, &cfg) != 0) {
        fprintf(stderr, "audio: rab_init (DRC bridge) failed\n");
        AUDIO_DEVICE_CLOSE(); s_dev = 0;
        return -1;
    }
    s_bridge_ready   = 1;
    s_playback_enabled = 1;
    s_prev_underruns = 0;
    s_perf_freq = SDL_GetPerformanceFrequency();
    s_callback_peak_us = 0;
    memset(&s_host_timing, 0, sizeof s_host_timing);
    s_stats.min_queued_bytes = UINT32_MAX;  /* low-water: nothing sampled yet */

    /* No manual silence prime: the bridge holds output muted until its ring
     * reaches the pre-roll fill, then fades in (clean startup, no edge click). */
    AUDIO_DEVICE_RESUME();
    fprintf(stderr, "[audio] DRC bridge: %d Hz internal -> %d Hz device "
            "(preroll %.0f ms, conceal %s)\n",
            psg_sample_rate, got.freq, cfg.preroll_ms,
            cfg.stretch_enable ? "on" : "off");
    return 0;
}

void audio_close(void)
{
    s_extra_source = NULL;
    if (s_dev != 0) {
        AUDIO_DEVICE_LOCK();
        if (s_buffer_trace) {
            s_trace_conceals = s_bridge.stats.stretch_events;
            s_trace_repeated = s_bridge.stats.stretch_frames;
            s_trace_underruns = s_bridge.stats.underrun_events;
            s_trace_overflows = s_bridge.stats.overflow_drops;
            s_trace_final_fill_us = (uint64_t)(rab_fill_ms(&s_bridge) * 1000.0);
        }
        s_bridge_ready = 0;
        AUDIO_DEVICE_UNLOCK();
        AUDIO_DEVICE_CLOSE();
        s_dev = 0;
        rab_free(&s_bridge);
        s_playback_enabled = 0;
    }
    if (s_post_dump) { fclose(s_post_dump); s_post_dump = NULL; }
    if (s_buffer_trace && s_perf_freq) {
        uint64_t blocks = s_prepared_blocks + s_legacy_blocks;
        fprintf(stderr, "[audio buffer ownership] prepared=%llu fallback=%llu "
                "prepare_us=%.3f publish_body_us=%.3f publish_max_us=%.3f exclusion_us=%.3f\n",
                (unsigned long long)s_prepared_blocks,
                (unsigned long long)s_legacy_blocks,
                blocks ? 1e6 * (double)s_prepare_ticks / s_perf_freq / blocks : 0,
                blocks ? 1e6 * (double)s_publish_ticks / s_perf_freq / blocks : 0,
                1e6 * (double)s_publish_max_ticks / s_perf_freq,
                blocks ? 1e6 * (double)s_exclusion_ticks / s_perf_freq / blocks : 0);
        fprintf(stderr, "[audio callback ownership] callbacks=%llu callback_peak_us=%llu "
                "wait_peak_us=%llu conceals=%llu repeated=%llu underruns=%llu overflows=%llu fill_us=%llu\n",
                (unsigned long long)s_trace_callbacks,
                (unsigned long long)s_trace_callback_peak_us,
                (unsigned long long)s_trace_wait_peak_us,
                (unsigned long long)s_trace_conceals,
                (unsigned long long)s_trace_repeated,
                (unsigned long long)s_trace_underruns,
                (unsigned long long)s_trace_overflows,
                (unsigned long long)s_trace_final_fill_us);
    }
}

void audio_set_playback_enabled(int enabled)
{
    enabled = enabled != 0;
    if (s_dev == 0 || enabled == s_playback_enabled)
        return;

    /* Pausing waits for an in-flight callback. Reset under the device lock so
     * neither the producer nor consumer can retain pre-turbo samples. Without
     * this, the bridge's stall-concealment loop audibly repeats the final
     * normal-speed waveform for the duration of turbo. */
    if (!enabled)
        AUDIO_DEVICE_PAUSE();

    AUDIO_DEVICE_LOCK();
    rab_reset(&s_bridge);
    s_prev_underruns = 0;
    s_last_flush_pc = 0;
    AUDIO_DEVICE_UNLOCK();

    s_playback_enabled = enabled;
    if (enabled)
        AUDIO_DEVICE_RESUME();
}
void audio_set_host_modal(int active)
{
    s_host_modal = active != 0;
    if (!s_dev || !s_host_modal) return;
    /* A native modal window loop may stop producing frames. Allow the
     * existing buffer to play, then fade rather than repeating a waveform. */
    AUDIO_DEVICE_LOCK();
    s_bridge.cfg.stretch_enable = 0;
    s_bridge.concealing = 0;
    AUDIO_DEVICE_UNLOCK();
}
void audio_discard_playback(void)
{
    if (!s_dev) return;
    AUDIO_DEVICE_LOCK();
    rab_reset(&s_bridge); s_prev_underruns=0; s_last_flush_pc=0;
    AUDIO_DEVICE_UNLOCK();
}

void audio_flush(uint32_t wall_frame, int realtime,
                 const int16_t *fm_buf,  size_t fm_frames,
                 const int16_t *psg_buf, size_t psg_frames)
{
    if ((s_dev == 0 && !s_wav_file) || psg_buf == NULL || psg_frames == 0)
        return;

    if (psg_frames > OUT_BUF_FRAMES)
        psg_frames = OUT_BUF_FRAMES;

    /* Delivery observability: capture the flush-entry timestamp here. Snapshot
     * the bridge's callback-owned counters/fill under the publication lock
     * below, then record/print events after releasing it. The pre-publication
     * bridge ring fill (ms) is the
     * analogue of the old SDL-queue depth, and the bridge's own underrun
     * counter is the authoritative record of the device starving (a splice the
     * generated WAV stream can never show). The queued_bytes field now carries
     * ring fill in milliseconds. */
    uint32_t dt_us = 0;
    if (realtime) {
        Uint64 pc_now = SDL_GetPerformanceCounter();
        if (s_last_flush_pc)
            dt_us = (uint32_t)((pc_now - s_last_flush_pc) * 1000000ull
                               / s_perf_freq);
        s_last_flush_pc = pc_now;
    }

    /* Reference mixer approach: iterate at PSG rate (no PSG resampling at
     * ratio 1), upsample FM to the output rate via nearest-neighbour.
     * Divisors: PSG/8, FM/1 — same as clownmdemu-frontend-common/mixer.h.
     * This is now a FIXED ratio-1 conversion, never rate-modulated: the DRC
     * bridge owns the band-limited downsample to the device rate and the
     * clock-domain servo, so this mix never drops/duplicates a sample. */
    #define MIX_INTO(out_n)                                                  \
        for (size_t i = 0; i < (out_n); i++) {                               \
            size_t si = (out_n) == psg_frames ? i                            \
                        : i * psg_frames / (out_n);                          \
            int32_t p = (int32_t)psg_buf[si] / s_psg_vol_div;                \
            int32_t l = p;                                                   \
            int32_t r = p;                                                   \
            if (fm_buf != NULL && fm_frames > 0) {                           \
                size_t fi = si * fm_frames / psg_frames;                     \
                l += (int32_t)fm_buf[fi * 2 + 0] / FM_VOL_DIV;               \
                r += (int32_t)fm_buf[fi * 2 + 1] / FM_VOL_DIV;               \
            }                                                                \
            if (l >  32767) l =  32767; else if (l < -32768) l = -32768;     \
            if (r >  32767) r =  32767; else if (r < -32768) r = -32768;     \
            s_out[i * 2 + 0] = (int16_t)l;                                   \
            s_out[i * 2 + 1] = (int16_t)r;                                   \
        }

    /* Mix one video frame at the internal PSG rate into s_out (PSG ratio 1; FM
     * upsampled to PSG rate). This is the single mix, a FIXED conversion, so it
     * no longer crackles. The DRC bridge owns the downsample and the servo. */
    MIX_INTO(psg_frames);
    if (s_extra_source)
        s_extra_source(s_out, psg_frames, s_mix_rate);

    /* WAV capture taps the GENERATED stream at ratio 1, before master volume
     * and before the bridge — WAV content stays bit-deterministic across runs
     * and pacing modes (the paired-capture diffing contract). The delivery
     * rings, not the WAV, are the record of what the speaker got. */
    if (s_wav_file) {
        uint32_t bytes = (uint32_t)(psg_frames * 2 * sizeof(int16_t));
        if (s_wav_stream) genesis_host_stream_write(s_wav_stream, s_out, bytes);
        else fwrite(s_out, 1, bytes, s_wav_file);
        s_wav_data_bytes += bytes;
    }

    /* Master volume — speaker output only (applied after the WAV tap, so paired
     * captures stay bit-deterministic regardless of this setting). */
    if (s_master_vol != 256) {
        for (size_t i = 0; i < psg_frames * 2; i++) {
            int32_t sample = (int32_t)s_out[i] * s_master_vol / 256;
            if (sample > INT16_MAX) sample = INT16_MAX;
            if (sample < INT16_MIN) sample = INT16_MIN;
            s_out[i] = (int16_t)sample;
        }
    }

    /* Hand the mixed frame to the DRC bridge. Realtime only: in turbo there is
     * no device playback, so pushing would just overflow the ring. The lock
     * gives the single-producer/single-consumer guarantee against the pull
     * callback. The bridge's P-only controller + faded/pitch-preserving conceal
     * replace the old ±0.5% nearest-neighbor servo and the >8-frame hard drop
     * (every one of which was a discard = a click/crackle). */
    if (realtime && s_bridge_ready) {
        Uint64 prepare_begin = s_buffer_trace ? SDL_GetPerformanceCounter() : 0;
        if (s_playback_enabled) {
            for (size_t i = 0; i < psg_frames * 2; ++i)
                s_prepared[i] = (float)s_out[i] * (1.0f / 32768.0f);
        }
        if (s_buffer_trace && s_playback_enabled)
            s_prepare_ticks += SDL_GetPerformanceCounter() - prepare_begin;
        Uint64 begin = SDL_GetPerformanceCounter();
        AUDIO_DEVICE_LOCK();
        Uint64 locked_at = SDL_GetPerformanceCounter();
        s_host_timing.lock_us = (uint32_t)((locked_at - begin)
                                         * 1000000ull / s_perf_freq);
        rab_stats bst; rab_get_stats(&s_bridge, &bst);
        uint32_t fill_ms = (uint32_t)(rab_fill_ms(&s_bridge) + 0.5);
        s_host_timing.callback_us = s_callback_peak_us;
        s_callback_peak_us = 0;
        s_host_timing.conceal_events = s_bridge.stats.stretch_events;
        s_host_timing.concealed_frames = s_bridge.stats.stretch_frames;
        s_host_timing.fill_us = (uint32_t)(rab_fill_ms(&s_bridge) * 1000.0);
        if (s_playback_enabled) {
            Uint64 publish_begin = s_buffer_trace ? SDL_GetPerformanceCounter() : 0;
            int prepared = rab_try_push_prepared(&s_bridge, s_prepared, (int)psg_frames);
            if (!prepared) rab_push(&s_bridge, s_out, (int)psg_frames);
            /* Restore concealment only after a fresh frame is available. */
            s_bridge.cfg.stretch_enable = !s_host_modal;
            if (s_buffer_trace) {
                Uint64 ended = SDL_GetPerformanceCounter();
                Uint64 ticks = ended - publish_begin;
                s_publish_ticks += ticks;
                s_exclusion_ticks += ended - locked_at;
                if (ticks > s_publish_max_ticks) s_publish_max_ticks = ticks;
                if (prepared) ++s_prepared_blocks; else ++s_legacy_blocks;
                if (s_host_timing.lock_us > s_trace_wait_peak_us)
                    s_trace_wait_peak_us = s_host_timing.lock_us;
                s_trace_conceals = s_bridge.stats.stretch_events;
                s_trace_repeated = s_bridge.stats.stretch_frames;
                s_trace_underruns = s_bridge.stats.underrun_events;
                s_trace_overflows = s_bridge.stats.overflow_drops;
            }
        }
        AUDIO_DEVICE_UNLOCK();
        s_depth_ring[s_depth_head].wall_frame   = wall_frame;
        s_depth_ring[s_depth_head].queued_bytes = fill_ms;
        s_depth_ring[s_depth_head].wall_dt_us   = dt_us;
        s_depth_head = (s_depth_head + 1) % DEPTH_RING_SIZE;
        s_depth_count++;
        if (s_stats.total_flushes >= DELIVERY_WARMUP_FLUSHES) {
            if (fill_ms < s_stats.min_queued_bytes)
                s_stats.min_queued_bytes = fill_ms;
            if (bst.underrun_events != s_prev_underruns) {
                s_stats.underrun_flushes++;
                delivery_event(wall_frame, dt_us, 0);
            }
        }
        s_prev_underruns = bst.underrun_events;
        if (s_buffer_trace && (s_stats.total_flushes % 600) == 0)
            fprintf(stderr, "[audio bridge] flush=%u fill_ms=%u corr=%.4f "
                    "conceals=%llu repeated=%llu underruns=%llu overflows=%llu\n",
                    s_stats.total_flushes, fill_ms, bst.last_correction,
                    (unsigned long long)bst.stretch_events,
                    (unsigned long long)bst.stretch_frames,
                    (unsigned long long)bst.underrun_events,
                    (unsigned long long)bst.overflow_drops);
    } else if (!realtime) {
        s_stats.turbo_dropped_flushes++;
    }

    /* Stats */
    s_stats.last_fm_frames  = fm_frames;
    s_stats.last_psg_frames = psg_frames;
    s_stats.total_fm_frames  += fm_frames;
    s_stats.total_psg_frames += psg_frames;
    s_stats.total_flushes++;
}

/* =========================================================================
 * WAV capture
 * ========================================================================= */

static void wav_write_header(FILE *f, uint32_t sample_rate, uint32_t data_bytes)
{
    uint32_t total = 36 + data_bytes;
    uint16_t channels = 2;
    uint16_t bits = 16;
    uint32_t byte_rate = sample_rate * channels * (bits / 8);
    uint16_t block_align = channels * (bits / 8);

    fwrite("RIFF", 1, 4, f);
    fwrite(&total, 4, 1, f);
    fwrite("WAVE", 1, 4, f);
    fwrite("fmt ", 1, 4, f);
    uint32_t fmt_size = 16;
    fwrite(&fmt_size, 4, 1, f);
    uint16_t pcm = 1;
    fwrite(&pcm, 2, 1, f);
    fwrite(&channels, 2, 1, f);
    fwrite(&sample_rate, 4, 1, f);
    fwrite(&byte_rate, 4, 1, f);
    fwrite(&block_align, 2, 1, f);
    fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f);
    fwrite(&data_bytes, 4, 1, f);
}

int audio_wav_start(const char *path)
{
    if (s_wav_file) audio_wav_stop();
    s_wav_file = fopen(path, "wb");
    if (!s_wav_file) return -1;
    s_wav_data_bytes = 0;
    /* Write placeholder header — will be updated on stop */
    wav_write_header(s_wav_file, 223721, 0);
    s_wav_stream = genesis_host_stream_create(s_wav_file, 256u * 1024u);
    fprintf(stderr, "[audio] WAV capture started: %s\n", path);
    return 0;
}

void audio_wav_stop(void)
{
    if (!s_wav_file) return;
    /* Drain immutable PCM before seeking back to finalize the RIFF header. */
    int ok = genesis_host_stream_destroy(s_wav_stream);
    s_wav_stream = NULL;
    /* Rewrite header with correct data size */
    if (fseek(s_wav_file, 0, SEEK_SET)) ok = 0;
    else wav_write_header(s_wav_file, 223721, s_wav_data_bytes);
    if (ferror(s_wav_file)) ok = 0;
    if (fclose(s_wav_file)) ok = 0;
    s_wav_file = NULL;
    if (!ok) fprintf(stderr, "[audio] WAV capture write failed\n");
    fprintf(stderr, "[audio] WAV capture stopped: %u bytes\n", s_wav_data_bytes);
}

int audio_wav_active(void) { return s_wav_file != NULL; }

void audio_get_stats(AudioStats *out) { *out = s_stats; }
void audio_get_bridge_counts(uint64_t *pushed, uint64_t *overflow_drops)
{
    *pushed = *overflow_drops = 0;
    if (!s_dev || !s_bridge_ready) return;
    rab_stats stats;
    AUDIO_DEVICE_LOCK();
    rab_get_stats(&s_bridge, &stats);
    AUDIO_DEVICE_UNLOCK();
    *pushed = stats.pushed_frames;
    *overflow_drops = stats.overflow_drops;
}
void audio_get_host_timing(AudioHostTiming *out) { *out = s_host_timing; }
#if GENESIS_SDL3
/* SDL2's queued size is always 0 for a callback device; the SDL3 analogue is
 * what the stream holds beyond the bridge (0 when requests are answered in
 * full, as above). */
uint32_t audio_queued_bytes(void)
{
    int queued = s_stream ? SDL_GetAudioStreamQueued(s_stream) : 0;
    return queued > 0 ? (uint32_t)queued : 0;
}
#else
uint32_t audio_queued_bytes(void) { return s_dev ? SDL_GetQueuedAudioSize(s_dev) : 0; }
#endif

size_t audio_get_delivery_events(AudioDeliveryEvent *out, size_t max)
{
    uint32_t avail = s_evt_count < EVT_RING_SIZE ? s_evt_count : EVT_RING_SIZE;
    size_t n = avail < max ? avail : max;
    /* Oldest-first: start n entries back from the head. */
    uint32_t start = (s_evt_head + EVT_RING_SIZE - (uint32_t)n) % EVT_RING_SIZE;
    for (size_t i = 0; i < n; i++)
        out[i] = s_evt_ring[(start + i) % EVT_RING_SIZE];
    return n;
}

int audio_delivery_dump(const char *path)
{
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fprintf(f, "# audio delivery rings — queue depth at flush entry + anomaly events\n");
    fprintf(f, "# stats: flushes=%u dropped=%u turbo_dropped=%u underruns=%u min_queued=%u\n",
            s_stats.total_flushes, s_stats.dropped_flushes,
            s_stats.turbo_dropped_flushes, s_stats.underrun_flushes,
            s_stats.min_queued_bytes);
    fprintf(f, "# events (oldest first, ring holds last %u of %u total):\n",
            (unsigned)(s_evt_count < EVT_RING_SIZE ? s_evt_count : EVT_RING_SIZE),
            s_evt_count);
    {
        AudioDeliveryEvent evs[EVT_RING_SIZE];
        size_t n = audio_get_delivery_events(evs, EVT_RING_SIZE);
        for (size_t i = 0; i < n; i++)
            fprintf(f, "EVENT %s frame=%u flush=%u %s=%u\n",
                    evs[i].kind == 0 ? "UNDERRUN" : "DROP",
                    evs[i].wall_frame, evs[i].flush_index,
                    evs[i].kind == 0 ? "dt_us" : "queued",
                    evs[i].queued_bytes);
    }
    fprintf(f, "# depth ring (oldest first, last %u of %u realtime flushes):\n",
            (unsigned)(s_depth_count < DEPTH_RING_SIZE ? s_depth_count : DEPTH_RING_SIZE),
            s_depth_count);
    {
        uint32_t avail = s_depth_count < DEPTH_RING_SIZE ? s_depth_count : DEPTH_RING_SIZE;
        uint32_t start = (s_depth_head + DEPTH_RING_SIZE - avail) % DEPTH_RING_SIZE;
        for (uint32_t i = 0; i < avail; i++) {
            uint32_t idx = (start + i) % DEPTH_RING_SIZE;
            fprintf(f, "DEPTH frame=%u queued=%u dt_us=%u\n",
                    s_depth_ring[idx].wall_frame, s_depth_ring[idx].queued_bytes,
                    s_depth_ring[idx].wall_dt_us);
        }
    }
    fclose(f);
    return 0;
}
