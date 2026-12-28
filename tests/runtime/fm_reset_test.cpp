/* A reset, by ym2612_init or the /IC port, leaves the FM chip as a fresh one:
 * the DAC enable ($2B), its data latch ($2A, low bit in $2C) and the address
 * register included. */
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>
extern "C" {
#include "audio/ym2612.h"
}
#define CHECK(c) do { if(!(c)) { std::fprintf(stderr,"FM reset line %d: %s\n",__LINE__,#c);std::exit(1); } } while(0)
using Pcm=std::vector<int16_t>;
static void reg(uint8_t addr,uint8_t value) { ym2612_write(0,addr);ym2612_write(1,value); }
/* Unfiltered output, so the wrapper's low-pass history cannot hide a level.
 * An idle chip is not zero: ymfm offsets each channel (dac_discontinuity). */
static Pcm drain(size_t samples)
{
    ym2612_advance(1008u*(uint32_t)samples);
    Pcm filtered(samples*2),raw(samples*2);
    CHECK(ym2612_render_pair(filtered.data(),raw.data(),samples)==samples);
    CHECK(ym2612_samples_available()==0);
    return raw;
}
static bool constant(const Pcm &pcm) { for(int16_t v:pcm)if(v!=pcm[0])return false;return true; }
/* Turn the DAC on without writing its data: it plays whatever the latch holds. */
static Pcm probe(void) { reg(0x2b,0x80);return drain(256); }
static Pcm idle;
static void sound_dac(void) { reg(0x2a,0xff);reg(0x2c,0x08);reg(0x2b,0x80);CHECK(drain(64)!=idle); }
static void fm_ic(void) { ym2612_write(5,0); }   /* AUDIO_PORT_FM_RESET */
/* A DAC left on at the centre value plays the idle level, so the enable is
 * checked with a full-scale latch and the latch on a separate reset. */
static void check_reset(void (*reset)(void),const Pcm &fresh)
{
    sound_dac();reset();
    reg(0x2a,0xff);CHECK(drain(64)==idle);   /* DAC enable cleared */
    sound_dac();reset();
    CHECK(drain(64)==idle);
    CHECK(probe()==fresh);                   /* DAC data latch cleared */
    reset();
    ym2612_write(1,0x08);                    /* data with no address written */
    CHECK(probe()==fresh);                   /* address register back at 0 */
}
int main()
{
    ym2612_init();
    idle=drain(64);CHECK(constant(idle));
    const Pcm fresh=probe();
    check_reset(ym2612_init,fresh);
    check_reset(fm_ic,fresh);
    std::puts("FM reset: init and /IC clear the DAC enable, data latch and address like a fresh chip");
    return 0;
}
