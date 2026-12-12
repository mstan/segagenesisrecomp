/*
 * mixer.c — cycle-stamped event drain + sample render.
 *
 * Called once per wall frame from glue_end_of_wall_frame. Walks every
 * queued (cycle_stamp, port, value) event in order, advancing the YM2612
 * and PSG by the cycle delta BEFORE each write so envelope/LFO state
 * progresses between writes. After all events, advances to frame_end_cycle
 * and renders the full wall-frame's worth of samples.
 *
 * The advance-between-writes step is the architectural fix for the
 * boop/squelch artifact — writes no longer collapse onto a single FM-
 * sample boundary because the chip's sample clock genuinely ticks between
 * them at their real cycle spacing.
 */
#include "mixer.h"
#include "event_queue.h"
#include "event_order.h"
#include "ym2612.h"
#include "sn76489.h"
#include "fm_shadow.h"   /* verified-enhancement FM shadow (default OFF) */
#include <stdlib.h>
#include <string.h>

/* These are host presentation state, never chip/snapshot state. Each paired
 * stream advances identically regardless of the selected output. */
static int s_filter_bypass,s_filter_started;
static unsigned s_fm_filter_mix,s_psg_filter_mix;
static unsigned s_fm_filter_span=266,s_psg_filter_span=1118;
static int s_audition_enabled;
static int16_t s_aud_fm[8192*2],s_aud_fm_raw[8192*2],s_aud_psg[8192],s_aud_psg_raw[8192];
void audio_mixer_set_audition(int enabled,unsigned channels)
{
    s_audition_enabled=enabled!=0;
    ym2612_set_audition_channels(enabled?channels&127u:127u);
    psg_set_audition_channels(enabled?(channels>>7)&15u:15u);
}


void audio_mixer_set_filter_bypass(int bypass)
{
    s_filter_bypass=bypass!=0;
    if(!s_filter_started) {
        s_fm_filter_mix=s_filter_bypass?s_fm_filter_span:0;
        s_psg_filter_mix=s_filter_bypass?s_psg_filter_span:0;
    }
}

static void filter_present(int16_t *out,const int16_t *raw,size_t count,
                           unsigned channels,unsigned *mix,unsigned span,int apply)
{
    unsigned target=s_filter_bypass?span:0;
    if(!*mix && !target)return; /* Default PCM remains byte-identical. */
    for(size_t i=0;i<count;++i) {
        if(apply && *mix)for(unsigned c=0;c<channels;++c) {
            size_t p=i*channels+c;
            out[p]=(int16_t)(((int64_t)out[p]*(span-*mix)+(int64_t)raw[p]*(*mix))/span);
        }
        if(*mix<target)++*mix;
        else if(*mix>target)--*mix;
    }
}

void audio_mixer_init(void)
{
    ym2612_init();
    psg_init();
    /* Arm the FM shadow if opted in (GENESIS_AUDIO_SHADOW). Default OFF ⇒
     * every fm_shadow_* call below is a cheap no-op and audio is
     * byte-identical to the canon path. */
    fm_shadow_init();
    s_fm_filter_span=ym2612_sample_rate()/200u;
    s_psg_filter_span=psg_sample_rate()/200u;
    if(!s_fm_filter_span)s_fm_filter_span=1;
    if(!s_psg_filter_span)s_psg_filter_span=1;
    s_filter_started=0;
    audio_mixer_set_filter_bypass(s_filter_bypass);
}

/* The own backend pushes events from two stamp axes (68K instruction counter
 * for 68K-origin writes, raster cursor for Z80-origin writes — see
 * genesis_machine.c "Audio write stamping"), and its scheduler runs the 68K
 * V-int handler as one lump out of raster order. So the queue's PUSH order is
 * not stamp order. Applying in push order with the monotonic clamp below
 * would collapse whichever source arrives late — the write-collapse bug.
 * Stable timestamp ordering reconstructs the modeled timeline. The
 * oracle build's stamps come from one clock already in order, so the sort is
 * a no-op there. Natural runs also preserve sorted deferred bursts instead
 * of repeatedly comparison-sorting their complete remaining payload. */

/* Boop-bisection toggles (env, read once). Each DISABLES one mixer mechanism
 * that CLAIMS to fix the boop, so we can A/B which one actually causes the jump
 * SFX trailing-boop. Default 0 = current (shipping) behavior. Dev-only. */
static int s_mix_toggle_read = 0;
static int s_no_spread = 0, s_no_pairguard = 0, s_no_leftover = 0, s_no_clamp = 0;
static AudioMixerExecutor s_executor;
static void *s_executor_context;
void audio_mixer_set_shadow_executor(AudioMixerExecutor executor,void *context)
{s_executor=executor;s_executor_context=context;}
static int mixer_outputs_disjoint(const int16_t *fm,size_t fm_cap,
                                  const int16_t *psg,size_t psg_cap)
{
    if(!fm || !psg || !fm_cap || !psg_cap)return 1;
    if(fm_cap>SIZE_MAX/(2u*sizeof *fm) || psg_cap>SIZE_MAX/sizeof *psg)return 0;
    size_t fn=fm_cap*2u*sizeof *fm,pn=psg_cap*sizeof *psg;
    uintptr_t f=(uintptr_t)fm,p=(uintptr_t)psg;
    return f<=p ? p-f>=fn : f-p>=pn;
}
typedef struct MixerChipJob {
    const AudioOrderedEvent *events;size_t count;
    uint32_t end;int16_t *output;size_t capacity,written;
    int keep_psg_leftover;
    int16_t *raw_output;
} MixerChipJob;
static void mixer_fm_job(void *context)
{
    MixerChipJob *job=(MixerChipJob *)context;uint32_t previous=0;
    for(size_t i=0;i<job->count;i++){
        AudioEvent e=job->events[i].e;if(e.port==AUDIO_PORT_PSG)continue;
        if(e.cycle_stamp<previous)e.cycle_stamp=previous;
        uint32_t delta=e.cycle_stamp-previous;
        if(delta)ym2612_advance(delta);
        switch(e.port){
            case AUDIO_PORT_FM1_ADDR:ym2612_write(0,e.value);break;
            case AUDIO_PORT_FM1_DATA:ym2612_write(1,e.value);break;
            case AUDIO_PORT_FM2_ADDR:ym2612_write(2,e.value);break;
            case AUDIO_PORT_FM2_DATA:ym2612_write(3,e.value);break;
            case AUDIO_PORT_FM_RESET:ym2612_write(AUDIO_PORT_FM_RESET,0);break;
            default:break;
        }
        previous=e.cycle_stamp;
    }
    if(job->end>previous)ym2612_advance(job->end-previous);
    size_t available=ym2612_samples_available();job->written=available<job->capacity?available:job->capacity;
    if(job->output && job->written) {
        if(s_audition_enabled)ym2612_peek_audition(s_aud_fm,s_aud_fm_raw,job->written);
        ym2612_render_pair(job->output,job->raw_output,job->written);
    }
}
static void mixer_psg_job(void *context)
{
    MixerChipJob *job=(MixerChipJob *)context;uint32_t previous=0;
    for(size_t i=0;i<job->count;i++){
        AudioEvent e=job->events[i].e;if(e.port!=AUDIO_PORT_PSG)continue;
        if(e.cycle_stamp<previous)e.cycle_stamp=previous;
        if(e.cycle_stamp>previous)psg_advance(e.cycle_stamp-previous);
        psg_write(e.value);previous=e.cycle_stamp;
    }
    if(job->end>previous)psg_advance(job->end-previous);
    if(!job->keep_psg_leftover)psg_reset_leftover();
    size_t available=psg_samples_available();job->written=available<job->capacity?available:job->capacity;
    if(job->output && job->written) {
        if(s_audition_enabled)psg_peek_audition(s_aud_psg,s_aud_psg_raw,job->written);
        psg_render_pair(job->output,job->raw_output,job->written);
    }
}
typedef struct {MixerChipJob *fm,*psg;} MixerMainJob;
static void mixer_main_job(void *context)
{
    MixerMainJob *job=(MixerMainJob *)context;
    mixer_fm_job(job->fm);mixer_psg_job(job->psg);
}
static void mixer_shadow_job(void *context)
{
    MixerChipJob *job=(MixerChipJob *)context;uint32_t previous=0;
    for(size_t i=0;i<job->count;i++){
        AudioEvent e=job->events[i].e;if(e.port==AUDIO_PORT_PSG)continue;
        if(e.cycle_stamp<previous)e.cycle_stamp=previous;
        if(e.cycle_stamp>previous)fm_shadow_advance(e.cycle_stamp-previous);
        if(e.port<=AUDIO_PORT_FM_RESET)fm_shadow_write(e.port,e.value);
        previous=e.cycle_stamp;
    }
    if(job->end>previous)fm_shadow_advance(job->end-previous);
}
static void mixer_read_toggles(void) {
    if (s_mix_toggle_read) return;
    s_mix_toggle_read = 1;
    const char *e;
    if ((e = getenv("GENESIS_MIXER_NO_SPREAD"))    && *e && *e!='0') s_no_spread   = 1;
    if ((e = getenv("GENESIS_MIXER_NO_PAIRGUARD")) && *e && *e!='0') s_no_pairguard= 1;
    if ((e = getenv("GENESIS_MIXER_NO_LEFTOVER"))  && *e && *e!='0') s_no_leftover = 1;
    if ((e = getenv("GENESIS_MIXER_NO_CLAMP"))     && *e && *e!='0') s_no_clamp    = 1;
    if (s_no_spread||s_no_pairguard||s_no_leftover||s_no_clamp)
        fprintf(stderr, "[MIXER-TOGGLE] no_spread=%d no_pairguard=%d no_leftover=%d no_clamp=%d\n",
                s_no_spread, s_no_pairguard, s_no_leftover, s_no_clamp);
}

void audio_mixer_drain(uint32_t frame_end_cycle,
                       int16_t *fm_stereo_out, size_t fm_cap, size_t *fm_written,
                       int16_t *psg_mono_out,  size_t psg_cap, size_t *psg_written)
{
    mixer_read_toggles();

    /* Always-on APPLIED-order capture (env GENESIS_AUDIO_APPLIEDDUMP=<path>):
     * records every FM/PSG write in the order + timing the mixer actually
     * feeds the chip THIS frame — the POST-drain (sorted + spread + clamped)
     * stream — vs the PRE-drain push stream captured by event_queue.c's
     * WRITEDUMP. Each row carries the event's push index within the frame
     * (pi=), so a diff tool can pinpoint where the stamp sort reordered a
     * write away from its issue order — i.e. where the own backend's two-axis
     * stamps disagree with the faithful push order (which matches the oracle
     * at envelope corr 1.000). No-op unless the env is set. */
    static FILE *s_ad = NULL; static int s_ad_init = 0;
    if (!s_ad_init) {
        s_ad_init = 1;
        const char *p = getenv("GENESIS_AUDIO_APPLIEDDUMP");
        if (p && *p) s_ad = fopen(p, "w");
    }
    extern unsigned long g_snd_frame;

    /* Per-chip monotonic cycle trackers. Each chip advances only at its
     * own write events (plus the frame tail), matching clownmdemu's
     * per-chip SyncFM / SyncPSG pattern. Advancing both chips on every
     * event (previous implementation) entangled their sample clocks and
     * introduced PSG noise-LFSR desync with clownmdemu's reference. */
    uint32_t fm_prev  = 0;
    uint32_t psg_prev = 0;

    /* Collect the frame's events, then sort by stamp (stable). */
    enum { DRAIN_CAP = 262144 };   /* matches event_queue.c QUEUE_CAP */
    static AudioOrderedEvent evs[DRAIN_CAP];
    static union {AudioOrderedEvent ordered[DRAIN_CAP];AudioEvent deferred[DRAIN_CAP];} scratch;
    size_t n = 0;
    {
        AudioEvent pe;
        while (n < DRAIN_CAP && audio_event_pop(&pe)) {
            evs[n].e=pe;evs[n].idx=(uint32_t)n;++n;
        }
    }

    /* Pair guard: give each FM ADDRESS write the stamp of its matching DATA
     * write (the next FM event on the same part, which is its adjacent push
     * in practice). With equal stamps and the stable tiebreak, no foreign
     * event can sort between an address write and the data write that
     * completes it, so the synth's address latch can never be clobbered
     * mid-pair by cross-axis interleaving. */
    audio_event_order(evs,scratch.ordered,n,!s_no_pairguard);

    /* Multi-frame spreading: a handler that runs long (the Sega-scream PCM
     * V-int feeds ~118k DAC writes whose stamps span ~129 frames of machine
     * time) queues events far beyond this wall frame. Apply only events
     * stamped within the frame; DEFER the rest to subsequent drains with
     * the frame's span subtracted — the burst then plays at its real pace
     * across the debt-repayment frames, exactly as on hardware, instead of
     * collapsing into one frame (or, pre-clamp, stretching the sample
     * budget). The split point backs up over a trailing incomplete FM
     * (address, data) pair so a pair never straddles the boundary with a
     * foreign write able to sort between its halves next frame. */
    size_t n_apply = n;
    if (!s_no_spread) {
    while (n_apply > 0 && evs[n_apply - 1].e.cycle_stamp > frame_end_cycle)
        n_apply--;
    if (n_apply > 0) {
        uint8_t lastp = evs[n_apply - 1].e.port;
        if (lastp == AUDIO_PORT_FM1_ADDR || lastp == AUDIO_PORT_FM2_ADDR)
            n_apply--;   /* keep the orphan address with its deferred data */
    }
    }
    if (n_apply < n) {
        AudioEvent *defer=scratch.deferred;
        size_t d = 0;
        for (size_t i = n_apply; i < n; i++) {
            AudioEvent e = evs[i].e;
            e.cycle_stamp = e.cycle_stamp > frame_end_cycle
                            ? e.cycle_stamp - frame_end_cycle : 0;
            defer[d++] = e;
        }
        audio_event_requeue(defer, d);
    }

    /* Both serial and worker execution consume the same paired chip output.
     * Selection/fade stays on the owner after shadow verification and join. */
    static int16_t raw_fm[8192*2],raw_psg[8192];
    if(s_executor && fm_shadow_enabled() &&
       mixer_outputs_disjoint(fm_stereo_out,fm_cap,psg_mono_out,psg_cap)){
        MixerChipJob fm={evs,n_apply,frame_end_cycle,fm_stereo_out,fm_cap,0,0,raw_fm};
        MixerChipJob psg={evs,n_apply,frame_end_cycle,psg_mono_out,psg_cap,0,s_no_leftover,raw_psg};
        MixerMainJob main_job={&fm,&psg};
        s_executor(mixer_main_job,&main_job,mixer_shadow_job,&fm,s_executor_context);
        if(fm.output && fm.written)fm_shadow_verify_and_substitute(fm.output,fm.written);
        if(s_audition_enabled) {
            if(fm.output && fm.written)memcpy(fm.output,s_aud_fm,fm.written*2*sizeof *fm.output);
            if(psg.output && psg.written)memcpy(psg.output,s_aud_psg,psg.written*sizeof *psg.output);
        }
        if(fm.output && fm.written)
            filter_present(fm.output,s_audition_enabled?s_aud_fm_raw:raw_fm,fm.written,2,&s_fm_filter_mix,s_fm_filter_span,s_audition_enabled||!fm_shadow_active());
        if(psg.output && psg.written)
            filter_present(psg.output,s_audition_enabled?s_aud_psg_raw:raw_psg,psg.written,1,&s_psg_filter_mix,s_psg_filter_span,1);
        if((fm.output && fm.written) || (psg.output && psg.written))s_filter_started=1;
        /* Diagnostics retain the original merged applied order and clamped
         * stamps. The owner logs only after both jobs really completed. */
        if(s_ad)for(size_t i=0;i<n_apply;i++){
            AudioEvent e=evs[i].e;uint32_t *previous=e.port==AUDIO_PORT_PSG?&psg_prev:&fm_prev;
            if(e.cycle_stamp<*previous)e.cycle_stamp=*previous;
            *previous=e.cycle_stamp;
            if(e.port==AUDIO_PORT_PSG)
                fprintf(s_ad,"f=%lu APP PSG $%02X cyc=%u pi=%u\n",g_snd_frame,e.value,e.cycle_stamp,(unsigned)evs[i].idx);
            else fprintf(s_ad,"f=%lu APP FM  p%u $%02X cyc=%u pi=%u\n",g_snd_frame,e.port,e.value,e.cycle_stamp,(unsigned)evs[i].idx);
        }
        if(fm_written)*fm_written=fm.written;
        if(psg_written)*psg_written=psg.written;
        return;
    }
    for (size_t i = 0; i < n_apply; i++) {
        AudioEvent e = evs[i].e;
        if (e.port == AUDIO_PORT_PSG) {
            if (e.cycle_stamp < psg_prev) e.cycle_stamp = psg_prev;
            uint32_t delta = e.cycle_stamp - psg_prev;
            if (delta > 0) psg_advance(delta);
            psg_write(e.value);
            psg_prev = e.cycle_stamp;
        } else {
            /* FM ports 0..3 */
            if (e.cycle_stamp < fm_prev) e.cycle_stamp = fm_prev;
            uint32_t delta = e.cycle_stamp - fm_prev;
            if (delta > 0) { ym2612_advance(delta); fm_shadow_advance(delta); }
            /* Mirror the identical port/value into the shadow chip (no-op
             * unless GENESIS_AUDIO_SHADOW is on) so it tracks the same
             * register-write timeline as canon. */
            switch (e.port) {
                case AUDIO_PORT_FM1_ADDR: ym2612_write(0, e.value); fm_shadow_write(0, e.value); break;
                case AUDIO_PORT_FM1_DATA: ym2612_write(1, e.value); fm_shadow_write(1, e.value); break;
                case AUDIO_PORT_FM2_ADDR: ym2612_write(2, e.value); fm_shadow_write(2, e.value); break;
                case AUDIO_PORT_FM2_DATA: ym2612_write(3, e.value); fm_shadow_write(3, e.value); break;
                case AUDIO_PORT_FM_RESET: ym2612_write(AUDIO_PORT_FM_RESET, 0); fm_shadow_write(AUDIO_PORT_FM_RESET, 0); break;
                default: break;
            }
            fm_prev = e.cycle_stamp;
        }
        if (s_ad) {
            if (e.port == AUDIO_PORT_PSG)
                fprintf(s_ad, "f=%lu APP PSG $%02X cyc=%u pi=%u\n",
                        g_snd_frame, e.value, e.cycle_stamp, (unsigned)evs[i].idx);
            else
                fprintf(s_ad, "f=%lu APP FM  p%u $%02X cyc=%u pi=%u\n",
                        g_snd_frame, e.port, e.value, e.cycle_stamp, (unsigned)evs[i].idx);
        }
    }

    /* Tail-advance each chip to end of wall frame. */
    if (frame_end_cycle > fm_prev) {
        ym2612_advance(frame_end_cycle - fm_prev);
        fm_shadow_advance(frame_end_cycle - fm_prev);
    }
    if (frame_end_cycle > psg_prev) psg_advance (frame_end_cycle - psg_prev);

    /* Match clownmdemu's per-Iterate sync-state reset: the sub-sample
     * fractional cycle carried across is discarded at each frame
     * boundary there (sync.psg.current_cycle is a per-Iterate local
     * that resets to 0). Our persistent leftover caused sub-sample
     * drift that may have been the boop source on long runs. */
    if (!s_no_leftover) psg_reset_leftover();

    /* Copy generated samples into the caller's buffers. */
    size_t fm_avail  = ym2612_samples_available();
    size_t psg_avail = psg_samples_available();
    size_t fm_n  = fm_avail  < fm_cap  ? fm_avail  : fm_cap;
    size_t psg_n = psg_avail < psg_cap ? psg_avail : psg_cap;

    /* Chip scratch capacity is8192 samples. Drain paired outputs once, leaving
     * the canonical queues/filter history independent of this preference. */
    if(fm_stereo_out && fm_n>0) {
        if(s_audition_enabled)ym2612_peek_audition(s_aud_fm,s_aud_fm_raw,fm_n);
        ym2612_render_pair(fm_stereo_out,raw_fm,fm_n);
    }
    if(psg_mono_out && psg_n>0) {
        if(s_audition_enabled)psg_peek_audition(s_aud_psg,s_aud_psg_raw,psg_n);
        psg_render_pair(psg_mono_out,raw_psg,psg_n);
    }

    /* Verified-enhancement FM shadow: feed (canon, shadow) to the verifier and
     * substitute the shadow FM samples into fm_stereo_out only when proven;
     * revert loudly (DEGRADED) on divergence. No-op unless GENESIS_AUDIO_SHADOW
     * is on, so this keeps fm_stereo_out byte-identical by default. Canon FM
     * (just rendered above) remains the authoritative stream and the oracle. */
    if (fm_stereo_out && fm_n > 0) fm_shadow_verify_and_substitute(fm_stereo_out, fm_n);

    /* Enhanced FM remains an explicit separate choice. Never feed unfiltered
     * native samples to its verifier or replace its proven output silently. */
    if(s_audition_enabled) {
        if(fm_stereo_out && fm_n>0)memcpy(fm_stereo_out,s_aud_fm,fm_n*2*sizeof *fm_stereo_out);
        if(psg_mono_out && psg_n>0)memcpy(psg_mono_out,s_aud_psg,psg_n*sizeof *psg_mono_out);
    }
    if(fm_stereo_out && fm_n>0)
        filter_present(fm_stereo_out,s_audition_enabled?s_aud_fm_raw:raw_fm,fm_n,2,&s_fm_filter_mix,s_fm_filter_span,s_audition_enabled||!fm_shadow_active());
    if(psg_mono_out && psg_n>0)
        filter_present(psg_mono_out,s_audition_enabled?s_aud_psg_raw:raw_psg,psg_n,1,&s_psg_filter_mix,s_psg_filter_span,1);
    if((fm_stereo_out && fm_n>0) || (psg_mono_out && psg_n>0))s_filter_started=1;

    if (fm_written)  *fm_written  = fm_n;
    if (psg_written) *psg_written = psg_n;
}
