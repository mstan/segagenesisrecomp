/*
 * ym2612_ymfm.cpp — AGPL-free YM2612 (FM) implementation behind the stable
 * `ym2612_*` C API, backed by ymfm (Aaron Giles, BSD-3-Clause; vendored under
 * runner/external/ymfm/). Drop-in replacement for the clownmdemu-backed
 * ym2612.c — selected by the PERMISSIVE_FM CMake option. Exactly one of the two
 * TUs is compiled, so the symbols never collide.
 *
 * Architecture parity with ym2612.c (so the mixer/resampler is untouched):
 *   - Same public API (ym2612_init/advance/write/render/samples_available/
 *     sample_rate) declared in ym2612.h.
 *   - Same output sample rate: 53267 Hz. The real YM2612 is clocked at the 68K
 *     clock (master/7 = 7670453 Hz) and emits one stereo sample every 144 chip
 *     clocks, so one output sample = 144 * 7 = 1008 MASTER cycles. ym2612_advance
 *     takes MASTER cycles and emits one ymfm sample per 1008 of them, carrying
 *     the remainder across calls — identical cadence to the old master/7/144 path.
 *
 * Why no timer/busy emulation: this wrapper is a *shadow synth* driven purely by
 * the register-write event stream. Status/timer reads by the SMPS driver are
 * still serviced by the emulator core's own FM, never by this wrapper, so the
 * only audio-visible effect of timers would be CSM mode (timer-A key-on), which
 * the Sonic SMPS drivers do not use. ymfm's own reference player (vgmrender)
 * likewise uses the default no-op timer interface and produces correct FM music.
 */
#include "ymfm_opn.h"

extern "C" {
#include "ym2612.h"
}

#include <cstring>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <vector>

#ifndef GENESIS_FM_BLOCK_SAMPLES
#define GENESIS_FM_BLOCK_SAMPLES 1
#endif

namespace {

/* 68K / YM2612 chip clock (NTSC master / 7). sample_rate = clock / 144 = 53267. */
constexpr uint32_t YM_CLOCK = 7670453u;
/* MASTER cycles per emitted stereo sample: 144 chip clocks * 7 (master/68K). */
constexpr uint32_t MASTER_PER_SAMPLE = 144u * 7u; /* = 1008 */

/* Output gain (level match vs the reference render — audio.c mixes FM at
 * FM_VOL_DIV=1, so the match happens here). The reference scales each 9-bit
 * channel sample by 128/8 = x16; ymfm::ym2612 scales the 6-channel sum by
 * 128*64/(6*65) = x21.005 effective per channel (ymfm_opn.cpp generate()).
 * At unity gain that left every FM+DAC voice a flat +2.3 dB over the
 * correctly-leveled PSG — measured as a uniform 1.30-1.32x in all bands with
 * envelope correlation 1.000 (tools/synth_replay), heard as the GHZ bass
 * "boop". Correction: 16 / (8192/390) = 6240/8192 = 195/256 exactly. */
constexpr int32_t YM_GAIN_NUM = 195;
constexpr int32_t YM_GAIN_DEN = 256;

/* Minimal interface: all-default (no timers, no busy, no external memory). */
struct YmfmIface : public ymfm::ymfm_interface {};

YmfmIface       s_iface;
ymfm::ym2612  *s_chip = nullptr;
int             s_inited = 0;

/* Output scratch ring, mirroring ym2612.c's so ym2612_render semantics match. */
constexpr size_t FM_SCRATCH_STEREO_SAMPLES = 8192;
int16_t s_scratch[FM_SCRATCH_STEREO_SAMPLES * 2];
int16_t s_raw_scratch[FM_SCRATCH_STEREO_SAMPLES * 2];
int16_t s_aud_scratch[FM_SCRATCH_STEREO_SAMPLES * 2];
int16_t s_aud_raw[FM_SCRATCH_STEREO_SAMPLES * 2];
struct AuditionState { unsigned mask;int32_t previous[2],output[2]; };
AuditionState s_aud={127,{0,0},{0,0}};
size_t  s_scratch_write = 0; /* next free stereo-sample index */
size_t  s_scratch_read  = 0; /* next unread stereo-sample index */
/* An all-channel queue is the canonical PCM. Allocate its separate logical
 * representation only when a partial selection joins queued samples. */
bool s_aud_separate = false;
bool s_aud_canonical_history = false;

uint32_t s_master_accum = 0; /* leftover MASTER cycles below one sample */

/* Hardware FM output low-pass — the real Genesis filters the FM DAC output, and
 * clownmdemu models it (low-pass-filter.c, coefficients 6.910, 4.910) after
 * FM_OutputSamples. ymfm emits the bare chip output (excess >8 kHz energy); this
 * filter both matches the reference render and is hardware-correct. A cutoff
 * sweep confirmed these coefficients minimise spectral distance to the
 * reference (~6.7 dB; the remainder is the ymfm-vs-clownmdemu core itself).
 *   out = ((in + prevIn)*SAMPLE_MAGIC + prevOut*OUTPUT_MAGIC) >> 16 */
constexpr int32_t FM_LPF_SAMPLE_MAGIC = 9484;  /* round(1.000 * 65536 / 6.910) */
constexpr int32_t FM_LPF_OUTPUT_MAGIC = 46568; /* round(4.910 * 65536 / 6.910) */
int32_t s_fm_lpf_prev[2] = {0, 0};
int32_t s_fm_lpf_out[2]  = {0, 0};

inline AuditionState audition_state() {
    AuditionState state=s_aud;
    if(s_aud_canonical_history) {
        std::memcpy(state.previous,s_fm_lpf_prev,sizeof state.previous);
        std::memcpy(state.output,s_fm_lpf_out,sizeof state.output);
    }
    return state;
}
inline void separate_audition_queue() {
    if(s_aud_separate)return;
    const size_t bytes=(s_scratch_write-s_scratch_read)*2*sizeof *s_scratch;
    std::memcpy(s_aud_scratch+s_scratch_read*2,s_scratch+s_scratch_read*2,bytes);
    std::memcpy(s_aud_raw+s_scratch_read*2,s_raw_scratch+s_scratch_read*2,bytes);
    s_aud_separate=true;
}

inline int16_t clamp16(int32_t v) {
    if (v > 32767)  return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

inline int32_t fm_lpf(int ch, int32_t in) {
    int64_t o = ((int64_t)(in + s_fm_lpf_prev[ch]) * FM_LPF_SAMPLE_MAGIC
               + (int64_t)s_fm_lpf_out[ch] * FM_LPF_OUTPUT_MAGIC) / 65536;
    s_fm_lpf_prev[ch] = in;
    int32_t out = clamp16((int32_t)o);
    s_fm_lpf_out[ch] = out;
    return out;
}

inline void audition_sample(size_t index,int32_t left,int32_t right) {
    int32_t input[2]={left,right};
    for(unsigned side=0;side<2;++side) {
        int32_t value=input[side];
        s_aud_raw[index*2+side]=clamp16(value);
        if(s_aud.mask==127) {
            s_aud.previous[side]=s_fm_lpf_prev[side];s_aud.output[side]=s_fm_lpf_out[side];
            s_aud_scratch[index*2+side]=s_scratch[index*2+side];
        } else {
            int64_t filtered=((int64_t)(value+s_aud.previous[side])*FM_LPF_SAMPLE_MAGIC+
                (int64_t)s_aud.output[side]*FM_LPF_OUTPUT_MAGIC)/65536;
            s_aud.previous[side]=value;s_aud.output[side]=clamp16((int32_t)filtered);
            s_aud_scratch[index*2+side]=(int16_t)s_aud.output[side];
        }
    }
}

/* A mixed queue keeps separate PCM until drained. Normal playback has no
 * duplicate samples or per-sample audition history to maintain. */
inline void audition_full_span(size_t first,size_t count) {
    if(s_aud_separate) {
        std::memcpy(s_aud_scratch+first*2,s_scratch+first*2,count*2*sizeof *s_scratch);
        std::memcpy(s_aud_raw+first*2,s_raw_scratch+first*2,count*2*sizeof *s_raw_scratch);
    }
    s_aud_canonical_history=true;
}

#if !GENESIS_FM_BLOCK_SAMPLES
void emit_one_sample() {
    if (s_scratch_write >= FM_SCRATCH_STEREO_SAMPLES) {
        /* Scratch full — consumer didn't drain. Shouldn't happen at
         * ~888 samples/frame into an 8192 buffer; drop to stay safe. */
        return;
    }
    ymfm::ym2612::output_data out,audition;
    if(s_aud.mask==127)s_chip->generate(&out,1);
    else s_chip->generate_audition(&out,&audition,1,s_aud.mask);
    int32_t l = out.data[0] * YM_GAIN_NUM / YM_GAIN_DEN;
    int32_t r = out.data[1] * YM_GAIN_NUM / YM_GAIN_DEN;
    s_scratch[s_scratch_write * 2 + 0] = (int16_t)fm_lpf(0, l);   /* hardware FM output LPF (matches reference; tames ymfm's excess highs) */
    s_scratch[s_scratch_write * 2 + 1] = (int16_t)fm_lpf(1, r);
    s_raw_scratch[s_scratch_write * 2 + 0] = clamp16(l);
    s_raw_scratch[s_scratch_write * 2 + 1] = clamp16(r);
    if(s_aud.mask==127)audition_full_span(s_scratch_write,1);
    else audition_sample(s_scratch_write,audition.data[0]*YM_GAIN_NUM/YM_GAIN_DEN,
                         audition.data[1]*YM_GAIN_NUM/YM_GAIN_DEN);
    s_scratch_write++;
}
#else
void emit_samples(uint32_t count) {
    size_t available = FM_SCRATCH_STEREO_SAMPLES - s_scratch_write;
    if (count > available) count = (uint32_t)available;
    /* No register write can occur within this advance interval. Keep ymfm's
     * exact sample sequence and the serial LPF, amortizing the outer calls. */
    ymfm::ym2612::output_data block[64],audition[64];
    while (count) {
        uint32_t chunk = count < 64 ? count : 64;
        const size_t first=s_scratch_write;
        if(s_aud.mask==127) {
            s_chip->generate(block,chunk);
            for(uint32_t i=0;i<chunk;++i) {
                int32_t l=block[i].data[0]*YM_GAIN_NUM/YM_GAIN_DEN;
                int32_t r=block[i].data[1]*YM_GAIN_NUM/YM_GAIN_DEN;
                s_scratch[s_scratch_write*2]=(int16_t)fm_lpf(0,l);
                s_scratch[s_scratch_write*2+1]=(int16_t)fm_lpf(1,r);
                s_raw_scratch[s_scratch_write*2]=clamp16(l);
                s_raw_scratch[s_scratch_write*2+1]=clamp16(r);
                ++s_scratch_write;
            }
            audition_full_span(first,chunk);
        } else {
          s_chip->generate_audition(block,audition,chunk,s_aud.mask);
          for (uint32_t i = 0; i < chunk; ++i) {
            int32_t l = block[i].data[0] * YM_GAIN_NUM / YM_GAIN_DEN;
            int32_t r = block[i].data[1] * YM_GAIN_NUM / YM_GAIN_DEN;
            s_scratch[s_scratch_write * 2] = (int16_t)fm_lpf(0, l);
            s_scratch[s_scratch_write * 2 + 1] = (int16_t)fm_lpf(1, r);
            s_raw_scratch[s_scratch_write * 2] = clamp16(l);
            s_raw_scratch[s_scratch_write * 2 + 1] = clamp16(r);
            audition_sample(s_scratch_write,audition[i].data[0]*YM_GAIN_NUM/YM_GAIN_DEN,
                            audition[i].data[1]*YM_GAIN_NUM/YM_GAIN_DEN);
            ++s_scratch_write;
          }
        }
        count -= chunk;
    }
}
#endif

/* ymfm::ym2612::reset() resets the FM engine only. The DAC enable ($2B),
 * data latch ($2A, low bit in $2C) and address register are kept outside it
 * and would survive, so a reset left the DAC on and playing its last value.
 * Clear them as on a fresh chip, the address last. */
void reset_chip() {
    s_chip->reset();
    s_chip->write(0, 0x2b); s_chip->write(1, 0x00);
    s_chip->write(0, 0x2a); s_chip->write(1, 0x80);
    s_chip->write(0, 0x2c); s_chip->write(1, 0x00);
    s_chip->write(0, 0x00);
}

} /* namespace */

extern "C" void ym2612_init(void) {
    if (!s_chip)
        s_chip = new ymfm::ym2612(s_iface);
    reset_chip();
    s_scratch_write = s_scratch_read = 0;
    s_aud_separate=s_aud.mask!=127;s_aud_canonical_history=false;
    s_master_accum = 0;
    s_fm_lpf_prev[0] = s_fm_lpf_prev[1] = 0;
    s_fm_lpf_out[0]  = s_fm_lpf_out[1]  = 0;
    std::memset(s_aud.previous,0,sizeof s_aud.previous);
    std::memset(s_aud.output,0,sizeof s_aud.output);
    s_inited = 1;
}

extern "C" void ym2612_advance(uint32_t cycles_master) {
    if (!s_inited) ym2612_init();
    if (cycles_master == 0) return;
    s_master_accum += cycles_master;
#if GENESIS_FM_BLOCK_SAMPLES
    if (s_master_accum >= MASTER_PER_SAMPLE) {
        uint32_t count = s_master_accum / MASTER_PER_SAMPLE;
        s_master_accum %= MASTER_PER_SAMPLE;
        emit_samples(count);
    }
#else
    while (s_master_accum >= MASTER_PER_SAMPLE) {
        s_master_accum -= MASTER_PER_SAMPLE;
        emit_one_sample();
    }
#endif
}

extern "C" void ym2612_write(uint8_t port, uint8_t value) {
    if (!s_inited) ym2612_init();
    /* port 0/1 = part-1 address/data, port 2/3 = part-2 address/data —
     * exactly ymfm::ym2612::write()'s offset convention. */
    if (port <= 3)
        s_chip->write(port, value);
    else if (port == 5)     /* AUDIO_PORT_FM_RESET: /IC pulled low */
        reset_chip();
}

extern "C" size_t ym2612_render(int16_t *out, size_t sample_count) {
    return ym2612_render_pair(out, nullptr, sample_count);
}

extern "C" void ym2612_set_audition_channels(unsigned mask) {
    s_aud=audition_state();s_aud_canonical_history=false;
    mask&=127u;if(mask!=127u)separate_audition_queue();s_aud.mask=mask;
}
extern "C" size_t ym2612_peek_audition(int16_t *filtered,int16_t *unfiltered,size_t count) {
    size_t available=s_scratch_write-s_scratch_read;if(count>available)count=available;
    if(filtered)std::memcpy(filtered,(s_aud_separate?s_aud_scratch:s_scratch)+s_scratch_read*2,count*2*sizeof *filtered);
    if(unfiltered)std::memcpy(unfiltered,(s_aud_separate?s_aud_raw:s_raw_scratch)+s_scratch_read*2,count*2*sizeof *unfiltered);
    return count;
}

extern "C" size_t ym2612_render_pair(int16_t *filtered, int16_t *unfiltered, size_t sample_count) {
    if ((!filtered && !unfiltered) || sample_count == 0) return 0;
    size_t available = s_scratch_write - s_scratch_read;
    size_t copy = sample_count < available ? sample_count : available;
    if (copy > 0) {
        if (filtered) std::memcpy(filtered, &s_scratch[s_scratch_read * 2], copy * 2 * sizeof(int16_t));
        if (unfiltered) std::memcpy(unfiltered, &s_raw_scratch[s_scratch_read * 2], copy * 2 * sizeof(int16_t));
        s_scratch_read += copy;
    }
    if (s_scratch_read >= s_scratch_write) {
        s_scratch_read = s_scratch_write = 0;
        s_aud_separate=s_aud.mask!=127;
    }
    return copy;
}

extern "C" size_t ym2612_samples_available(void) {
    return s_scratch_write - s_scratch_read;
}

extern "C" uint32_t ym2612_sample_rate(void) {
    /* ymfm: ym2612 emits clock/144. With YM_CLOCK = 7670453 -> 53267 Hz,
     * matching ym2612.c so audio.c's FM->PSG resampler is unchanged. */
    if (!s_chip) return YM_CLOCK / 144u;
    return s_chip->sample_rate(YM_CLOCK);
}

/* Save-state hooks (own-backend snapshots): full ymfm chip state via
 * ymfm_saved_state (size-prefixed blob; the size is whatever the vendored
 * ymfm version serializes — the format is private to a build), plus this
 * wrapper's sample-clock remainder and output-LPF state. The output scratch
 * ring is transient (drained every frame) and is reset on load. */
extern "C" int ym2612_save_state(FILE *f) {
    if (!s_inited) ym2612_init();
    std::vector<uint8_t> buf;
    ymfm::ymfm_saved_state st(buf, true);
    s_chip->save_restore(st);
    uint32_t n = (uint32_t)buf.size();
    if (fwrite(&n, sizeof n, 1, f) != 1) return 0;
    if (n && fwrite(buf.data(), 1, n, f) != n) return 0;
    if (fwrite(&s_master_accum, sizeof s_master_accum, 1, f) != 1) return 0;
    if (fwrite(s_fm_lpf_prev, sizeof s_fm_lpf_prev, 1, f) != 1) return 0;
    if (fwrite(s_fm_lpf_out,  sizeof s_fm_lpf_out,  1, f) != 1) return 0;
    AuditionState audition=audition_state();
    if (fwrite(&audition,sizeof audition,1,f)!=1)return 0;
    return 1;
}

#include "cosim.h"
/* Full FM chip state hashed for benchmark regression and differential co-sim.
 * Same surface as
 * ym2612_save_state (the opaque ymfm blob via save_restore + wrapper LPF /
 * sample-clock remainder) but folded into an FNV-1a hash instead of a FILE.
 * save_restore in save-mode is a pure read — side-effect-free on the chip. */
extern "C" uint64_t ym2612_cosim_hash(void) {
    if (!s_inited) ym2612_init();
    std::vector<uint8_t> buf;
    ymfm::ymfm_saved_state st(buf, true);
    s_chip->save_restore(st);
    uint64_t h = cosim_fnv_bytes(cosim_fnv_init(), buf.data(), buf.size());
    h = cosim_fnv_u32(h, s_master_accum);
    h = cosim_fnv_bytes(h, s_fm_lpf_prev, sizeof s_fm_lpf_prev);
    h = cosim_fnv_bytes(h, s_fm_lpf_out,  sizeof s_fm_lpf_out);
    return h;
}

extern "C" size_t ym2612_rb_save(void *dst, size_t cap) {
    if (!s_inited) ym2612_init();
    std::vector<uint8_t> buf;
    ymfm::ymfm_saved_state st(buf, true);
    s_chip->save_restore(st);
    uint32_t n = (uint32_t)buf.size();
    uint32_t pend = (uint32_t)(s_scratch_write - s_scratch_read);
    size_t need = sizeof n + n + sizeof s_master_accum + sizeof s_fm_lpf_prev +
                  sizeof s_fm_lpf_out + sizeof s_aud + sizeof pend + (size_t)pend * 8u * sizeof(int16_t);
    if (!dst) return need;
    if (cap < need) return 0;
    uint8_t *o = (uint8_t *)dst;
    std::memcpy(o, &n, sizeof n); o += sizeof n;
    if (n) { std::memcpy(o, buf.data(), n); o += n; }
    std::memcpy(o, &s_master_accum, sizeof s_master_accum); o += sizeof s_master_accum;
    std::memcpy(o, s_fm_lpf_prev, sizeof s_fm_lpf_prev); o += sizeof s_fm_lpf_prev;
    std::memcpy(o, s_fm_lpf_out, sizeof s_fm_lpf_out); o += sizeof s_fm_lpf_out;
    AuditionState audition=audition_state();
    std::memcpy(o,&audition,sizeof audition);o+=sizeof audition;
    std::memcpy(o, &pend, sizeof pend); o += sizeof pend;
    std::memcpy(o, &s_scratch[s_scratch_read * 2], (size_t)pend * 2u * sizeof(int16_t));
    o += (size_t)pend * 2u * sizeof(int16_t);
    std::memcpy(o, &s_raw_scratch[s_scratch_read * 2], (size_t)pend * 2u * sizeof(int16_t));
    o+=(size_t)pend*2u*sizeof(int16_t);
    std::memcpy(o,(s_aud_separate?s_aud_scratch:s_scratch)+s_scratch_read*2,(size_t)pend*2u*sizeof(int16_t));o+=(size_t)pend*2u*sizeof(int16_t);
    std::memcpy(o,(s_aud_separate?s_aud_raw:s_raw_scratch)+s_scratch_read*2,(size_t)pend*2u*sizeof(int16_t));
    return need;
}

extern "C" int ym2612_rb_load(const void *src, size_t len) {
    if (!s_inited) ym2612_init();
    const uint8_t *i = (const uint8_t *)src;
    const uint8_t *end = i + len;
    uint32_t n = 0, pend = 0;
    if (!src || len < sizeof n) return 0;
    std::memcpy(&n, i, sizeof n); i += sizeof n;
    size_t fixed = sizeof s_master_accum + sizeof s_fm_lpf_prev + sizeof s_fm_lpf_out + sizeof s_aud + sizeof pend;
    if (n > (1u << 20) || (size_t)(end - i) < (size_t)n + fixed) return 0;
    std::memcpy(&pend, i + n + fixed - sizeof pend, sizeof pend);
    if (pend > FM_SCRATCH_STEREO_SAMPLES ||
        (size_t)(end - i) != (size_t)n + fixed + (size_t)pend * 8u * sizeof(int16_t)) return 0;
    AuditionState audition;
    std::memcpy(&audition,i+n+sizeof s_master_accum+sizeof s_fm_lpf_prev+sizeof s_fm_lpf_out,sizeof audition);
    if(audition.mask>127)return 0;
    std::vector<uint8_t> buf(i, i + n); i += n;
    ymfm::ymfm_saved_state st(buf, false);
    s_chip->save_restore(st);
    std::memcpy(&s_master_accum, i, sizeof s_master_accum); i += sizeof s_master_accum;
    std::memcpy(s_fm_lpf_prev, i, sizeof s_fm_lpf_prev); i += sizeof s_fm_lpf_prev;
    std::memcpy(s_fm_lpf_out, i, sizeof s_fm_lpf_out); i += sizeof s_fm_lpf_out;
    std::memcpy(&s_aud,i,sizeof s_aud);i+=sizeof s_aud;
    i += sizeof pend;
    std::memcpy(s_scratch, i, (size_t)pend * 2u * sizeof(int16_t));
    i += (size_t)pend * 2u * sizeof(int16_t);
    std::memcpy(s_raw_scratch, i, (size_t)pend * 2u * sizeof(int16_t));i+=(size_t)pend*2u*sizeof(int16_t);
    std::memcpy(s_aud_scratch,i,(size_t)pend*2u*sizeof(int16_t));i+=(size_t)pend*2u*sizeof(int16_t);
    std::memcpy(s_aud_raw,i,(size_t)pend*2u*sizeof(int16_t));
    s_scratch_read = 0;
    s_scratch_write = pend;
    s_aud_separate=pend!=0 || s_aud.mask!=127;s_aud_canonical_history=false;
    return 1;
}

extern "C" int ym2612_load_state(FILE *f) {
    if (!s_inited) ym2612_init();
    uint32_t n=0,master=0;int32_t previous[2],output[2];AuditionState audition;
    if(fread(&n,sizeof n,1,f)!=1 || n>(1u<<20))return 0;
    std::vector<uint8_t> buf(n);
    if(n && fread(buf.data(),1,n,f)!=n)return 0;
    if(fread(&master,sizeof master,1,f)!=1 || master>=MASTER_PER_SAMPLE ||
       fread(previous,sizeof previous,1,f)!=1 || fread(output,sizeof output,1,f)!=1 ||
       fread(&audition,sizeof audition,1,f)!=1 || audition.mask>127)return 0;
    ymfm::ymfm_saved_state st(buf,false);s_chip->save_restore(st);
    s_master_accum=master;std::memcpy(s_fm_lpf_prev,previous,sizeof previous);
    std::memcpy(s_fm_lpf_out,output,sizeof output);s_aud=audition;
    s_scratch_read=s_scratch_write=0;s_aud_separate=s_aud.mask!=127;
    s_aud_canonical_history=false;return 1;
}
