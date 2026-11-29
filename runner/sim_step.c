/* sim_step.c -- one simulation tick from sealed inputs (see sim_step.h). */
#include "sim_step.h"
#include "diagnostic_replay.h"
#include "game_spec.h"
#include "genesis_stage.h"

#include <string.h>

#include "glue.h"
#include "audio/mixer.h"
#include "video/genesis_bus.h"
#include "video/genesis_machine.h"

/* One NTSC wall frame of master cycles: the audio chips advance this far every
 * tick whatever the 68K did (see main.c's comment history on why the drain is
 * the wall frame, not g_audio_cycle_counter). */
#define GENESIS_SIM_WALL_FRAME_MASTER_CYCLES 895780u

/* glue.c frame bookkeeping (not in glue.h; main.c historically declared
 * them at the call site). */
extern void glue_reset_frame_sync(void);
extern void glue_run_game_frame(void);
extern void glue_service_vblank(void);

static GenesisSimInput s_in;
static uint32_t        s_ticks;

/* Drain target when the caller supplies none: the chips must still advance
 * (a NULL mixer output skips ym2612_render/psg_render, i.e. the chip clock). */
#define SIM_SCRATCH_FM_FRAMES  4096
#define SIM_SCRATCH_PSG_FRAMES 16384
static int16_t s_scratch_fm[SIM_SCRATCH_FM_FRAMES * 2];
static int16_t s_scratch_psg[SIM_SCRATCH_PSG_FRAMES];

uint16_t genesis_sim_pad(int player)
{
    return (player >= 0 && player < GENESIS_SIM_MAX_PLAYERS) ? s_in.pad[player] : 0u;
}

uint32_t genesis_sim_human_mask(void) { return s_in.human_mask; }
const GenesisSimInput *genesis_sim_input(void) { return &s_in; }
void genesis_sim_input_restore(const GenesisSimInput *in) { if (in) s_in = *in; }
uint32_t genesis_sim_tick_count(void) { return s_ticks; }
void genesis_sim_set_tick_count(uint32_t n) { s_ticks = n; }

int genesis_sim_step(const GenesisSimInput *in, const GenesisSimAudio *audio,
                     const GenesisSimHooks *hooks)
{
    static const GenesisSimHooks no_hooks;
    if (!hooks) hooks = &no_hooks;
    /* A tick with no scanline sink presents nothing (rollback replay, the
     * determinism probe): its work is charged to the unpresented bank. */
    const int bank = gstage_set_bank(!hooks->sink);
    const int fine = gstage_set_fine(!(g_gunit[!hooks->sink][GUNIT_TICKS] % GSTAGE_FINE_PERIOD));
    const GenesisStage outer = gstage_enter(GSTAGE_SIM);
    gunit_add(GUNIT_TICKS, 1);
    GenesisSimInput sealed=in?*in:s_in;
    (void)gstage_enter(GSTAGE_REPLAY);
    if(!genesis_replay_begin(&sealed)){gstage_leave(outer);(void)gstage_set_fine(fine);(void)gstage_set_bank(bank);return 0;}
    gstage_leave(GSTAGE_SIM);
    s_in=sealed;

    /* Game-owned simulation changes run once per sealed tick, including
     * deterministic replay and rollback. Fractional presentation never
     * enters this path. Rejected replay input must not execute a callback. */
    if(g_game_spec.on_frame_pre)g_game_spec.on_frame_pre(s_ticks);

    glue_reset_frame_sync();
    {
        const GenesisStage s = gstage_enter(GSTAGE_M68K);
        glue_run_game_frame();
        gstage_leave(s);
    }
    for (int port = 0; port < 2; port++) {
        machine_set_pad_type(port, s_in.pad_type[port]);
        machine_set_pad(port, s_in.pad[port]);
    }
    if (hooks->pre_raster) hooks->pre_raster(hooks->ctx);
    glue_sched_frame_begin();        /* scheduler rule: busy-wait streaks restart */
    machine_run_frame_ex(hooks->sink, hooks->sink_user, hooks->producer);

    {
        GenesisSimAudio scratch = { s_scratch_fm, SIM_SCRATCH_FM_FRAMES, NULL,
                                    s_scratch_psg, SIM_SCRATCH_PSG_FRAMES, NULL };
        const GenesisSimAudio *a = (audio && audio->fm && audio->psg) ? audio : &scratch;
        size_t fm_n = 0, psg_n = 0;
        const GenesisStage s = gstage_enter(GSTAGE_AUDIO_SYNTH);
        audio_mixer_drain(GENESIS_SIM_WALL_FRAME_MASTER_CYCLES,
                          a->fm,  a->fm_cap,  &fm_n,
                          a->psg, a->psg_cap, &psg_n);
        gstage_leave(s);
        gunit_add(GUNIT_FM_SAMPLES, fm_n);
        gunit_add(GUNIT_PSG_SAMPLES, psg_n);
        if (a->fm_count)  *a->fm_count  = fm_n;
        if (a->psg_count) *a->psg_count = psg_n;
    }
    if (hooks->post_drain && !hooks->post_drain(hooks->ctx)) {
        gstage_leave(outer);
        (void)gstage_set_fine(fine);
        (void)gstage_set_bank(bank);
        return 0;
    }

    {
        const GenesisStage s = gstage_enter(GSTAGE_M68K);
        glue_service_vblank();
        gstage_leave(s);
    }
    glue_end_of_wall_frame();
    if(g_game_spec.on_frame_post)g_game_spec.on_frame_post(s_ticks);
    s_ticks++;
    {
        const GenesisStage s = gstage_enter(GSTAGE_REPLAY);
        if (genesis_replay_recording()) gunit_add(GUNIT_REPLAY_TICKS, 1);
        genesis_replay_end();
        gstage_leave(s);
    }
    gstage_leave(outer);
    (void)gstage_set_fine(fine);
    (void)gstage_set_bank(bank);
    return 1;
}
