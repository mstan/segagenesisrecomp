#ifndef AUDIO_H
#define AUDIO_H

#include <stddef.h>
#include <stdint.h>

/*
 * Output sample rate is the PSG rate (~223721 Hz NTSC).
 * The reference mixer (clownmdemu-frontend-common/mixer.h) uses PSG as the
 * base rate so PSG never needs resampling.  FM is upsampled to match.
 */
int  audio_init(int psg_sample_rate);
void audio_close(void);
/* Host-device request for the next audio_init; internal emulation/mix rate
 * and WAV capture are unchanged. SDL may negotiate another supported rate. */
void audio_set_output_rate(int hz);

/* Host mixer selection, before audio_init. Both consume the same chip PCM;
 * neither touches chip state, so the choice is host-side only.
 *   AUDIO_MIXER_OUTPUT (default): mix at the output rate. PSG is box-averaged
 *     over each output sample's span, FM linearly interpolated; the device
 *     bridge then runs at ratio ~1.
 *   AUDIO_MIXER_EXACT: mix at the PSG rate (~223721 Hz) with FM held to it;
 *     the bridge downsamples. Sample-identical to the historical output. */
enum { AUDIO_MIXER_EXACT = 0, AUDIO_MIXER_OUTPUT = 1 };
void audio_set_mixer(int mixer);
int  audio_mixer(void);
const char *audio_mixer_name(int mixer);

/* Master output volume, 0..100 (settings.ini / launcher). Speaker stream only;
 * the WAV capture tap stays bit-exact. */
void audio_set_master_volume(int pct);

/* Pause speaker delivery during uncapped turbo. Re-enabling discards stale
 * pre-turbo audio and primes the clock-domain bridge from the current game
 * state, so turbo is silent and normal-speed playback resumes cleanly. WAV
 * capture is independent and remains active. */
void audio_set_playback_enabled(int enabled);
/* Discard device/DRC samples from the timeline abandoned by a quickload. */
void audio_discard_playback(void);

/* Optional game-owned source, mixed once per emulated frame at the internal
 * rate, before WAV capture, master volume and delivery. Add saturating stereo
 * samples in place. Registration, replacement and unregistration (NULL) run
 * on the emulation thread, never the SDL callback. The game owns source state
 * and must reset it on game reset/scene changes and unregister before freeing
 * it. audio_close also unregisters. A NULL source leaves base audio unchanged.
 * This API alone does not qualify extra host state for quickstates or netplay. */
typedef void (*AudioExtraSource)(int16_t *mix_stereo, size_t frames, double rate);
void audio_set_extra_source(AudioExtraSource source);

/*
 * Mix one video frame and push to the SDL ring buffer.
 *
 *   wall_frame — runner wall-frame number (delivery-ring stamp)
 *   realtime   — nonzero when the pacer is running at NTSC rate (not turbo);
 *                delivery anomalies (drops/underruns) are only meaningful —
 *                and only counted — in realtime mode
 *   fm_buf    — stereo int16 at FM rate  (~53267 Hz)
 *   fm_frames — number of FM stereo frames
 *   psg_buf   — mono   int16 at PSG rate (~223721 Hz)  ← output rate base
 *   psg_frames— number of PSG mono frames
 *
 * FM is upsampled to PSG rate; PSG is expanded mono→stereo.
 * Volume divisors match the reference: PSG÷8, FM÷1.
 */
void audio_flush(uint32_t wall_frame, int realtime,
                 const int16_t *fm_buf,  size_t fm_frames,
                 const int16_t *psg_buf, size_t psg_frames);

/*
 * WAV capture: write mixed stereo output to a .wav file.
 * Call audio_wav_start("out.wav") to begin, audio_wav_stop() to finalize.
 * While active, audio_flush() writes to both SDL and the WAV file.
 */
int  audio_wav_start(const char *path);
void audio_wav_stop(void);
int  audio_wav_active(void);

/* Audio stats for debug queries */
typedef struct {
    size_t last_fm_frames;
    size_t last_psg_frames;
    size_t total_fm_frames;
    size_t total_psg_frames;
    uint32_t total_flushes;
    uint32_t dropped_flushes;       /* realtime: SDL queue over hard cap */
    uint32_t turbo_dropped_flushes; /* turbo: expected, not an anomaly */
    uint32_t underrun_flushes;      /* realtime: queue found EMPTY at flush —
                                       the device starved (played silence)
                                       at some point since the last flush */
    uint32_t min_queued_bytes;      /* realtime low-water mark after warmup
                                       (UINT32_MAX until first sample) */
} AudioStats;
void audio_get_stats(AudioStats *out);
/* End-of-run measurement: bounded delivery ring input and overflow drops. */
void audio_get_bridge_counts(uint64_t *pushed, uint64_t *overflow_drops);
/* Main-thread snapshot captured under the existing device lock at flush.
 * Reading it adds no callback lock, I/O or guest-state dependency. */
typedef struct {
    uint64_t conceal_events;
    uint64_t concealed_frames;
    uint32_t lock_us;
    uint32_t callback_us;
    uint32_t fill_us;
} AudioHostTiming;
void audio_get_host_timing(AudioHostTiming *out);
uint32_t audio_queued_bytes(void);

/*
 * Always-on delivery observability (PRINCIPLES.md #17 — ring, not arm).
 *
 * The WAV capture and the [BOOP] detector both tap the GENERATED stream;
 * neither can see what the speaker actually played. A queue-cap drop or
 * an underrun splices the output waveform at the device while leaving
 * the WAV gapless — completely invisible to every generated-stream probe.
 * These rings record the delivery side of every realtime flush so a probe
 * can correlate a heard artifact with a drop/underrun after the fact.
 */
typedef struct {
    uint32_t wall_frame;
    uint32_t flush_index;
    uint32_t queued_bytes;  /* UNDERRUN: wall-clock us since the previous
                               flush (the stall length that starved the
                               queue). DROP: queue depth at the drop. */
    uint8_t  kind;          /* 0 = underrun (queue empty), 1 = drop (over cap) */
} AudioDeliveryEvent;

/* Copy the most recent events (oldest first); returns count copied. */
size_t audio_get_delivery_events(AudioDeliveryEvent *out, size_t max);

/* Dump the per-flush depth ring + event ring to a text file.
 * Returns 0 on success. Ring spans the last ~68 s of realtime flushes. */
int audio_delivery_dump(const char *path);

#endif /* AUDIO_H */
