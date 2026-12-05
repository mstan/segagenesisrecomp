/* Default Genesis binding for the shared slot browser and rbengine history. */
#include "local_states.h"
#include "rb_state.h"
#include "game_spec.h"
int runner_save_state_file(const char *);
int runner_load_state_file(const char *);
static int capture(void *ctx,uint32_t tick,uint8_t **data,size_t *capacity,size_t *size)
{ return genesis_rb_capture(ctx,tick,data,capacity,size); }
static int load(void *ctx,const void *data,size_t size)
{ (void)ctx;return genesis_rb_load(data,size); }
static int save_file(void *ctx,const char *path)
{ (void)ctx;return runner_save_state_file(path); }
static int load_file(void *ctx,const char *path)
{ (void)ctx;return runner_load_state_file(path); }
static size_t presentation_save(void *ctx,void *data,size_t size)
{ (void)ctx;return g_game_spec.video->presentation_state_save(data,size); }
static int presentation_load(void *ctx,const void *data,size_t size,int apply)
{ (void)ctx;return g_game_spec.video->presentation_state_load(data,size,apply); }
static void loaded(void *ctx)
{
    (void)ctx;
    if(g_game_spec.on_state_loaded)g_game_spec.on_state_loaded();
    if(g_game_spec.video && g_game_spec.video->presentation_reset)g_game_spec.video->presentation_reset();
}
const GenesisLocalStateHost *genesis_local_states_host(void)
{
    static GenesisLocalStateHost host;
    host=(GenesisLocalStateHost){.capture=capture,.load=load,.save_file=save_file,.load_file=load_file,.loaded=loaded};
    if(g_game_spec.video && g_game_spec.video->presentation_state_save)host.presentation_save=presentation_save;
    if(g_game_spec.video && g_game_spec.video->presentation_state_load)host.presentation_load=presentation_load;
    return &host;
}
