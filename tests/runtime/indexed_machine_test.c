/* Actual scheduler/VDP/Z80 code versus the direct ARGB row path in
 * pixel_reference/genesis_machine.c. Only guest glue and bus I/O
 * are fixture stubs: this is adapter/raster qualification, not game execution. */
#include "genesis_machine.h"
#include "genesis_frame_pixels.h"
#include "game_spec.h"
#include "chip_trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do{if(!(x)){fprintf(stderr,"indexed line%d: %s\n",__LINE__,#x);exit(1);}}while(0)
extern GenesisMachine original_g_machine;
void original_machine_init(void);
void original_machine_run_frame_ex(GenesisScanlineSink,void *,const GenesisScanlineProducer *);
size_t original_machine_rb_save(void *,size_t);
unsigned long g_snd_frame,g_snd_vint,g_snd_mc;
unsigned g_snd_line,g_snd_pcz;
int g_snd_trace;
uint8_t g_rom[0x400000];
const GameSpec g_game_spec={0};

enum { STRIDE=1024, ROWS=480 };
typedef struct Result {
    uint32_t frame[ROWS][STRIDE];
    unsigned widths[ROWS],argb,indexed,accepts,producer,host,guest,interrupts;
    unsigned marks,vints,line_cycles; /* line starts told to the bus, V-ints, 68K cycles run in this line */
    uint64_t status_trace;
    uint8_t state[sizeof(GenesisMachine)+128];size_t state_size;
} Result;
typedef struct Context { Result *result;unsigned cookie;int route,mode; } Context;
static GenesisMachine *active_machine;
static Context *active_context;

void gbus_init(GenesisBus *b,GVDP *v){memset(b,0,sizeof *b);b->vdp=v;}
uint16_t gbus_read16(GenesisBus *b,uint32_t a){(void)b;(void)a;return 0;}
uint8_t gbus_z80_read(GenesisBus *b,uint16_t a){(void)b;(void)a;return 0;}
void gbus_z80_write(GenesisBus *b,uint16_t a,uint8_t v){(void)b;(void)a;(void)v;}
void glue_run_game_chunk(uint32_t cycles)
{
    GVDP *v=&active_machine->vdp;unsigned line=v->scanline;Result *r=active_context->result;
    /* 488 cycles a line; the first vblank line takes its V-int 112 cycles in. */
    unsigned first_vblank=line==(unsigned)gvdp_screen_height(v);
    if(!first_vblank)CHECK(cycles==488 && !r->line_cycles);
    else if(!r->line_cycles)CHECK(cycles==112 && !r->vints);
    else CHECK(r->line_cycles==112 && cycles==376 && r->vints==1);
    r->line_cycles+=cycles;
    if(r->line_cycles==488){r->line_cycles=0;++r->guest;}
    unsigned entry=line%64;uint16_t color=(uint16_t)((line*39u)&0xeeeu);
    v->cram[entry]=color;v->colour_updated(v->colour_updated_user,entry,color);
    if(line%11==0)active_context->result->status_trace=active_context->result->status_trace*131u+gvdp_read_control(v);
}
/* The bus is told where the 68K stands at each line start and at the V-int. */
void gbus_hblank_mark_line(uint32_t cycles)
{CHECK(cycles==active_context->result->line_cycles);++active_context->result->marks;}
void glue_own_interrupt(int level,GVDP *v)
{
    CHECK(v==&active_machine->vdp && (level==4 || level==6));
    if(level==6){CHECK(active_context->result->line_cycles==112);++active_context->result->vints;}
    ++active_context->result->interrupts;
}
int glue_own_vint_service_latched(GVDP *v){CHECK(v==&active_machine->vdp);return 0;}
int glue_own_hint_service_latched(GVDP *v){CHECK(v==&active_machine->vdp);return 0;}

static void put16(uint8_t *p,unsigned value){p[0]=(uint8_t)(value>>8);p[1]=(uint8_t)value;}
static void host_sprites(void *user,const GVDP *v,const GVDPSpriteLayer *layer)
{
    Context *c=(Context *)user;CHECK(c==active_context && v==&active_machine->vdp);++c->result->host;
    uint32_t palette[GVDP_HOST_PALETTE_SIZE];
    for(unsigned i=0;i<GVDP_HOST_PALETTE_SIZE;++i)palette[i]=0x80000000u|((unsigned)layer->line*0x010307u+i*0x030503u);
    gvdp_set_host_palette(palette,GVDP_HOST_PALETTE_SIZE);
    if(layer->total>9){layer->index[9]=GVDP_HOST_PALETTE_BASE;layer->opaque[9]=1;layer->high[9]=1;}
}
static void setup(Context *c,int reference)
{
    active_machine=reference?&original_g_machine:&g_machine;active_context=c;
    g_snd_frame=0;g_snd_line=0;gvdp_set_host_sprites(NULL,NULL);gvdp_set_host_palette(NULL,0);
    gvdp_set_ws_extra(0);gvdp_set_unlimited_sprites(0);gvdp_rb_set_pending_stall(0);
    if(reference)original_machine_init();else machine_init();
    GVDP *v=&active_machine->vdp;v->reg[0]=0x10;v->reg[1]=(uint8_t)(0x60|(c->mode==4?8:0));
    v->reg[2]=0x30;v->reg[3]=0x2c;v->reg[4]=7;v->reg[5]=0x68;v->reg[10]=5;
    v->reg[12]=(uint8_t)((c->mode==1?0:1)|(c->mode==2?6:0)|(c->mode==4?8:0));v->reg[16]=1;
    uint32_t seed=17;
    for(unsigned i=0;i<sizeof v->vram;++i){seed=seed*1664525u+1013904223u;v->vram[i]=(uint8_t)(seed>>24);}
    memset(v->vram+64,0x11,64);
    for(unsigned i=0;i<22;++i){uint8_t *sat=v->vram+0xd000+i*8;put16(sat,c->mode==2?256:128);put16(sat+2,i==21?0:i+1);put16(sat+4,2);put16(sat+6,128);}
    for(unsigned i=0;i<64;++i){uint16_t color=(uint16_t)((i*71)&0xeeeu);v->cram[i]=color;v->colour_updated(v->colour_updated_user,i,color);}
    if(c->mode==3)gvdp_set_ws_extra(16);
    if(c->mode>=3)gvdp_set_host_sprites(host_sprites,c);
}
static Context *context(void *user)
{Context *c=(Context *)user;CHECK(c==active_context && c->cookie==0x95b3u);return c;}
static void store(Context *c,int line,const uint32_t *argb,int width)
{
    CHECK(line>=0 && line<ROWS && width>0 && width<=STRIDE);c->result->widths[line]=(unsigned)width;
    memcpy(c->result->frame[line],argb,(size_t)width*4);
    /* Identical active-only overlay after expansion; one application per row. */
    c->result->frame[line][width-1]^=0x00453319u;
}
static void argb_sink(void *user,int line,const uint32_t *argb,int width)
{Context *c=context(user);++c->result->argb;store(c,line,argb,width);}
static void drop_sink(void *user,int line,const uint32_t *argb,int width)
{(void)user;(void)line;(void)argb;(void)width;}
static int accepts(void *user,int line,int width)
{
    Context *c=context(user);CHECK(width>0);++c->result->accepts;
    return c->route==1 || (c->route==3 && !(line&1));
}
static void indexed_sink(void *user,int line,const uint8_t *indices,int width,const uint32_t *palette)
{
    Context *c=context(user);uint32_t row[STRIDE];++c->result->indexed;
    genesis_pixels_expand(row,indices,width,palette,GVDP_OUTPUT_PALETTE_SIZE,0xff000000u);store(c,line,row,width);
}
static int producer_enabled(void *user){Context *c=context(user);return c->route==10 ? 3 : c->route==5 || c->route==6;}
static void produce(void *user,const GVDP *v,int line,int width,GenesisNativeRow get,void *ctx,const GVDPRasterRow *raster)
{
    Context *c=context(user);CHECK(v==&active_machine->vdp);++c->result->producer;
    if(c->route==10)CHECK((raster!=NULL)==(active_machine==&g_machine));
    if(c->route==5 || c->route==10){
        GVDP before=*v;unsigned host=c->result->host;
        const uint32_t *a=get(ctx);CHECK(get(ctx)==a);
        if(raster)CHECK(!memcmp(&before,v,sizeof before) && c->result->host==host);
        argb_sink(c,line,a,gvdp_active_width(v));
    }
    else {uint32_t row[STRIDE];CHECK(width<=STRIDE);for(int x=0;x<width;++x)row[x]=0xff332211u+(unsigned)x;store(c,line,row,width);}
}
static void run(Result *result,int reference,int route,int mode)
{
    memset(result,0,sizeof *result);Context c={result,0x95b3u,route,mode};setup(&c,reference);
    GenesisScanlineProducer producer={producer_enabled,produce};
    GenesisIndexedSink adapter={&c,route==8?NULL:argb_sink,route>=4?NULL:indexed_sink,accepts};
    GenesisScanlineSink sink=argb_sink;void *user=&c;
    if(route==7)sink=NULL;
    else if(route==8 || route==9){sink=reference?drop_sink:genesis_indexed_sink_adapter;user=reference?NULL:route==9?NULL:&adapter;}
    else if(!reference && route){sink=genesis_indexed_sink_adapter;user=&adapter;}
    if(reference)original_machine_run_frame_ex(sink,user,route==5||route==6||route==7||route==10?&producer:NULL);
    else machine_run_frame_ex(sink,user,route==5||route==6||route==7||route==10?&producer:NULL);
    CHECK(result->guest==262 && result->marks==263 && result->vints==1 && !result->line_cycles);
    CHECK(active_machine->master_cycle==262u*3420u && g_snd_frame==1);
    CHECK(result->producer==(route==5||route==6||route==10?(mode==2?448u:mode==4?240u:224u):0));
    if(!reference && route==1){
#if GENESIS_FINAL_PIXEL_PIPELINE
        CHECK(result->indexed>0 && result->argb==0);
#else
        CHECK(result->indexed==0 && result->argb>0);
#endif
    }
    if(!reference && route==2)CHECK(result->indexed==0 && result->argb>0);
    result->state_size=reference?original_machine_rb_save(result->state,sizeof result->state):machine_rb_save(result->state,sizeof result->state);CHECK(result->state_size>0);
    gvdp_set_host_sprites(NULL,NULL);gvdp_set_host_palette(NULL,0);
}
int main(void)
{
    Result *a=(Result *)malloc(sizeof *a),*b=(Result *)malloc(sizeof *b);CHECK(a&&b);
    for(int mode=0;mode<6;++mode)for(int route=0;route<11;++route){
        run(a,1,route,mode);run(b,0,route,mode);
        CHECK(a->state_size==b->state_size && !memcmp(a->state,b->state,a->state_size));
        CHECK(!memcmp(a->frame,b->frame,sizeof a->frame) && !memcmp(a->widths,b->widths,sizeof a->widths));
        CHECK(a->status_trace==b->status_trace && a->host==b->host && a->guest==b->guest && a->marks==b->marks && a->interrupts==b->interrupts);
    }
    free(a);free(b);puts("66 reference-machine adapter/context/status/palette/interlace/producer cases exact, including presented capture memoization");return 0;
}
