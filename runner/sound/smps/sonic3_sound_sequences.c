#include "sonic3_sound_assets.h"
#include "sonic3_sound_legacy.h"
#include "smps_ids.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_NODES=16384, KINDS=4 };
typedef struct Node {
    uint16_t pc,target,output;
    uint8_t kind,length,encoded;
} Node;
typedef struct Convert {
    S3SoundSource source;
    const S3SoundProfile *profile;
    const uint8_t *rom;
    uint8_t *bank;
    size_t capacity,cursor,input_size;
    uint32_t input_bank,input_base;
    int bad,count,voices,restore_seen;
    unsigned psg_base,mod_base;
    const uint8_t *dac_map;
    uint8_t *drums;
    uint32_t last_pc,last_op;
    int map[0x8000*KINDS];
    Node nodes[MAX_NODES];
    S3SoundAssetStats stats;
} Convert;
static unsigned rb(Convert *c,uint32_t p)
{
    size_t size=c->input_size?c->input_size:c->source.rom_size;
    if(p<c->input_base || p-c->input_base>=size){c->bad=1;return 0;}
    return c->rom[p-c->input_base];
}
static unsigned rw(Convert *c,uint32_t p){return rb(c,p)|(rb(c,p+1)<<8);}
static unsigned zb(Convert *c,uint32_t p)
{if(p>=sizeof c->source.z80){c->bad=1;return 0;}return c->source.z80[p];}
static unsigned zw(Convert *c,uint32_t p){return zb(c,p)|(zb(c,p+1)<<8);}
static void ww(Convert *c,size_t p,unsigned v)
{if(p>c->capacity || c->capacity-p<2){c->bad=1;return;}c->bank[p]=(uint8_t)(v>>8);c->bank[p+1]=(uint8_t)v;}
static void wl(Convert *c,size_t p,uint32_t v){ww(c,p,v>>16);ww(c,p+2,v);}
static int table(Convert *c,uint32_t address,size_t bytes)
{
    const uint32_t BASE=c->profile ? c->profile->bank_base : 0;
    return BASE && address>=BASE && address-BASE<=c->cursor && bytes<=c->cursor-(address-BASE);
}
static int node(Convert *c,unsigned pc,unsigned kind)
{
    if(pc<0x8000 || pc>0xFFFF || kind>=KINDS || c->count>=MAX_NODES){c->bad=1;return 0;}
    unsigned key=(pc-0x8000)*KINDS+kind;
    if(c->map[key]>=0)return c->map[key];
    int n=c->count++;c->map[key]=n;c->nodes[n]=(Node){(uint16_t)pc,0,0,(uint8_t)kind,0,0};return n;
}
static int find_node(Convert *c,unsigned pc,unsigned kind)
{
    if(pc<0x8000 || pc>0xFFFF || kind>=KINDS){c->bad=1;return 0;}
    int n=c->map[(pc-0x8000)*KINDS+kind];if(n<0){c->bad=1;return 0;}return n;
}
static int order(const void *a,const void *b)
{
    const Node *x=(const Node*)a,*y=(const Node*)b;
    if(x->kind!=y->kind)return x->kind<y->kind?-1:1;
    return x->pc<y->pc?-1:x->pc>y->pc;
}
static unsigned parameter_length(unsigned op)
{
    static const uint8_t lengths[32]={1,1,1,0,1,2,1,0,1,0,1,3,1,1,2,1,4,2,0,1,1,1,2,4,2,0,0,1,2,1,4,0};
    return lengths[op-0xE0];
}
static unsigned psg_id(Convert *c,unsigned id)
{
    if(id>c->source.volume_count){c->bad=1;return 0;}
    return id?id+c->psg_base:0;
}
static unsigned mod_id(Convert *c,unsigned id)
{
    unsigned env=id&63u;
    if(!(id&0xC0) && env){
        if(env>c->source.modulation_count){c->bad=1;return 0;}
        return env+c->mod_base;
    }
    return id;
}
static int convert_song(Convert *c,uint32_t input,size_t dest,int music)
{
    unsigned roots[10],kinds[10],headers[10],root_count=0,header;
    unsigned competition_loop=0;
    int prototype_oneup=music && c->source.prototype &&
        input==s3_sound_music_source(&c->source,c->rom,0x2A);
    int competition_at_jump=c->profile && c->profile->prototype_competition_at_jump;
    int prototype_competition=music && c->source.prototype && !competition_at_jump && input==0xD4CB8;
    c->input_bank=input&~0x7FFFu;c->count=0;c->voices=-1;memset(c->map,0xFF,sizeof c->map);
    unsigned fm=music?rb(c,input+2):0,psg=music?rb(c,input+3):0;
    if(music){
        if(fm<1 || fm>7 || psg>3){c->bad=1;return 0;}
        header=8+fm*4+psg*6;
        if(dest>c->capacity || header>c->capacity-dest){c->bad=1;return 0;}
        for(unsigned k=0;k<4;k++)c->bank[dest+k]=(uint8_t)rb(c,input+k);
        c->bank[dest+4]=0;c->bank[dest+5]=1; /* native S3 PSG ties */
        c->bank[dest+6]=(uint8_t)rb(c,input+4);c->bank[dest+7]=(uint8_t)rb(c,input+5);
        for(unsigned i=0;i<fm+psg;i++){
            unsigned old=input+6+(i<fm?i*4:fm*4+(i-fm)*6),out=old-input+2;
            /* The prototype stops every 1-UP channel without a restore
             * command. FM5 echoes FM1 four ticks later and finishes last.
             * Keep its graph separate so its final stop can restore the
             * preceding music without cutting off that echo. */
            unsigned kind=i==0?1:i>=fm?2:prototype_oneup && i==fm-1?3:0;
            roots[root_count]=rw(c,old);kinds[root_count]=kind;headers[root_count++]=out;
            unsigned n=i<fm?4:6;for(unsigned k=0;k<n;k++)c->bank[dest+out+k]=(uint8_t)rb(c,old+k);
            if(i>=fm){
                c->bank[dest+out+3]<<=3;
                c->bank[dest+out+4]=(uint8_t)mod_id(c,rb(c,old+4));
                c->bank[dest+out+5]=(uint8_t)psg_id(c,rb(c,old+5));
            }
        }
        if(fm>1)c->voices=0;
        if(competition_at_jump && c->source.prototype &&
           input==s3_sound_music_source(&c->source,c->rom,0x2D)){
            static const uint8_t setup[]={0xEF,0x0D,0xE1,0x03,0xF0,0x0F,0x01,0x06,0x06,0x80,0x60};
            if(fm<6)return 0;
            uint32_t start=c->input_bank+(roots[2]&0x7FFFu);
            if(start>c->source.rom_size-sizeof setup || memcmp(c->rom+start,setup,sizeof setup))return 0;
            competition_loop=roots[2]+sizeof setup;
        }
    }else{
        unsigned tracks=rb(c,input+3);
        if(tracks<1 || tracks>6){c->bad=1;return 0;}
        header=4+tracks*6;
        if(dest>c->capacity || header>c->capacity-dest){c->bad=1;return 0;}
        for(unsigned k=0;k<header;k++)c->bank[dest+k]=(uint8_t)rb(c,input+k);
        for(unsigned i=0;i<tracks;i++){
            unsigned old=input+4+i*6,out=old-input,ch=rb(c,old+1),kind=ch&128?2:0;
            if(ch!=2 && ch!=4 && ch!=5 && ch!=0x80 && ch!=0xA0 && ch!=0xC0){c->bad=1;return 0;}
            roots[root_count]=rw(c,old+2);kinds[root_count]=kind;headers[root_count++]=out+2;
            if(kind==2)c->bank[dest+out+5]<<=3;else c->voices=0;
        }
    }
    for(unsigned i=0;i<root_count;i++)node(c,roots[i],kinds[i]);
    for(int i=0;i<c->count && !c->bad;i++){
        Node *n=&c->nodes[i];uint32_t pc=c->input_bank+(n->pc&0x7FFFu);unsigned op=rb(c,pc),length=1,encoded=1;
        c->last_pc=pc;c->last_op=op;
        if(n->kind==1 && op>=0x81 && op<0xE0){
            if(c->drums)c->drums[op&127]=1;
            unsigned banks=c->source.standalone_sonic3?0xDC:0xD6;
            if(c->source.prototype ? op>0x9B : op>0xC4 || ((uint32_t)c->source.z80[banks+(op&0x7F)]<<15)>=c->source.rom_size){c->bad=1;break;}
        }
        if(op>=0xE0){
            length=1+parameter_length(op);encoded=length+1;
            if(op==0xE7)encoded=1;
            else if(op==0xE9)encoded=0; /* Clone queues own spindash pitch */
            else if(op==0xE2)encoded=rb(c,pc+1)==0xFF?2:0;
            else if(op==0xE5)encoded=3;
            else if(op==0xE6&&n->kind==2)encoded=3;
            else if(op==0xFF){
                unsigned sub=rb(c,pc+1);
                if(sub==0){length=3;encoded=3;}
                else if(sub==7){length=2;encoded=0;} /* queue reset is internal */
                else {c->bad=1;break;}
            }else if(op==0xEB || op==0xF1 || op==0xFD || op==0xFE){c->bad=1;break;}
            if(op==0xE2&&rb(c,pc+1)==0xFF)c->restore_seen=1;
            if(op==0xEF){unsigned voice=rb(c,pc+1);if(voice>=128){c->bad=1;break;}if((int)voice>c->voices)c->voices=(int)voice;}
        }
        if(pc+length>c->input_bank+0x8000){c->bad=1;break;}
        n->length=(uint8_t)length;n->encoded=(uint8_t)encoded;
        /* The verified November FBZ1 FM5 stream has a stray nA0 between
         * nA6 and its duration at $BBD73. It adds twelve ticks every loop.
         * Omit only that source byte, as in the corrected retail stream. */
        if(c->source.prototype && pc==0xBBD73 && op==0x8A)n->encoded=0;
        if(op==0xF6 || op==0xF7 || op==0xF8 || op==0xFC){n->target=(uint16_t)rw(c,pc+length-2);node(c,n->target,n->kind);}
        /* November CNZ1 FM5 jumps past its initial voice/detune/modulation
         * setup. Replay that setup at each phrase boundary, leaving the
         * source ROM and all other tracks unchanged. */
        if(c->source.prototype && c->profile && c->profile->prototype_cnz_repair && pc==0xB911D&&op==0xF6&&n->target==0x8F35){n->target=0x8F2A;node(c,n->target,n->kind);}
        /* Competition FM2 and its delayed FM5 echo share this phrase.
         * Move its setup after the one-time $60 rest, inside the loop;
         * otherwise later passes retain voice $0E and detune zero. */
        if(competition_at_jump && n->kind==0 && op==0xF6 && n->target==competition_loop)n->encoded+=12;
        if(prototype_competition && n->kind==0){
            if(pc==0xD5067 || pc==0xD5069 || pc==0xD506B)n->encoded=0;
            if(pc==0xD5072)n->encoded+=12;
        }
        if(op!=0xE3 && op!=0xF2 && op!=0xF9 && op!=0xF6)node(c,n->pc+length,n->kind);
    }
    if(c->bad)return 0;
    qsort(c->nodes,(size_t)c->count,sizeof c->nodes[0],order);
    unsigned size=header;
    for(int i=0;i<c->count;i++){
        Node *n=&c->nodes[i];if(size>0x7FFF){c->bad=1;return 0;}n->output=(uint16_t)size;size+=n->encoded;c->map[(n->pc-0x8000)*KINDS+n->kind]=i;
    }
    unsigned voices=(unsigned)(c->voices+1);
    if(size+voices*25>0x7FFF || size+voices*25>c->capacity-dest){c->bad=1;return 0;}
    for(unsigned i=0;i<root_count;i++)ww(c,dest+headers[i],c->nodes[find_node(c,roots[i],kinds[i])].output);
    static const uint8_t commands[32]={0,1,4,0x18,0x1C,6,6,0,0x1D,0,0x19,0,0x0C,0x1B,0x20,0x0D,0x21,0,0x10,0x11,0x22,0x13,0x14,0x15,0x16,3,0x12,9,0x1E,0,0,0};
    for(int i=0;i<c->count && !c->bad;i++){
        Node *n=&c->nodes[i];uint32_t pc=c->input_bank+(n->pc&0x7FFFu);size_t out=dest+n->output;unsigned op=rb(c,pc);
        if(!n->encoded)continue;
        if((prototype_competition && n->kind==0 && pc==0xD5072) ||
           (competition_at_jump && n->kind==0 && op==0xF6 && n->target==competition_loop)){
            static const uint8_t setup[]={0xFF,0x0D,0x0D,0xFF,1,3,0xFF,0x21,15,1,6,6};
            memcpy(c->bank+out,setup,sizeof setup);out+=sizeof setup;
        }
        if(op<0xE0){
            c->bank[out]=(uint8_t)(n->kind==1 && op>=0x81 && c->dac_map?c->dac_map[op&127]:op+(c->source.prototype && n->kind==1 && op>=0x81?70:0));
            continue;
        }
        if(op==0xE7){c->bank[out]=0xFE;continue;}
        if(n->kind==2&&(op==0xE5||op==0xE6)){
            /* These FM-only commands still separate an implicit-duration
             * PSG note from a following duration-only event. Removing them
             * joins those two events and changes percussion timing. Clone's
             * panning command consumes its argument and does nothing on PSG. */
            c->bank[out]=0xFF;c->bank[out+1]=0;c->bank[out+2]=0;continue;
        }
        c->bank[out]=0xFF;c->bank[out+1]=commands[op-0xE0];
        if(op==0xF2 && n->kind==3)c->bank[out+1]=4;
        if(op==0xE2)continue;
        if(op==0xFF){c->bank[out+1]=0x0A;c->bank[out+2]=(uint8_t)rb(c,pc+2);continue;}
        if(op==0xE5){
            /* Retail discards the first parameter, then changes FM volume
             * using the second. The PSG form was handled above. */
            c->bank[out+1]=6;c->bank[out+2]=(uint8_t)rb(c,pc+2);continue;
        }
        for(unsigned j=1;j<n->length;j++)c->bank[out+j+1]=(uint8_t)rb(c,pc+j);
        if(op==0xF5)c->bank[out+2]=(uint8_t)psg_id(c,rb(c,pc+1));
        if(op==0xF4){
            unsigned id=rb(c,pc+1);
            /* November's F4 handler increments its zero-based argument;
             * FF consequently disables the envelope. Headers are one-based. */
            if(c->source.prototype && c->profile && c->profile->prototype_modulation_increment)id=(id+1)&255u;
            c->bank[out+2]=(uint8_t)mod_id(c,id);
        }
        /* Retail's absolute key command is biased by $40; Clone stores
         * the signed transpose directly. Credits changes key repeatedly. */
        if(op==0xED)c->bank[out+2]=(uint8_t)(rb(c,pc+1)-0x40u);
        if(op==0xEC){unsigned v=rb(c,pc+1);c->bank[out+2]=(uint8_t)(((v<<3)&0x7F)|(v&0x80));}
        if(n->target){
            int target=c->nodes[find_node(c,n->target,n->kind)].output;
            int relative=target-(n->output+n->encoded-(op==0xF8?0:1));
            if(relative<-32768 || relative>32767){c->bad=1;return 0;}
            ww(c,out+n->encoded-2,(unsigned)relative);
        }
    }
    /* Retail uses operators 4/3/2/1 with TL last; Clone uses 4/2/3/1
     * with TL second. Preserve the original S3 carrier bits verbatim. */
    unsigned vp=rw(c,input);ww(c,dest,size);
    static const unsigned reorder[]={0,2,1,3};
    for(unsigned v=0;v<voices;v++){
        uint32_t addr=vp+v*25;
        if(vp>=0x8000)addr=c->input_bank+(addr&0x7FFFu);
        else if(addr+25>0x1C00){c->bad=1;return 0;}
        uint8_t voice[25];for(unsigned k=0;k<25;k++)voice[k]=(uint8_t)(vp<0x8000?zb(c,addr+k):rb(c,addr+k));
        c->bank[dest+size]=voice[0];
        for(unsigned k=0;k<4;k++){
            c->bank[dest+size+1+k]=voice[1+reorder[k]];
            c->bank[dest+size+5+k]=voice[21+reorder[k]];
            for(unsigned group=0;group<4;group++)c->bank[dest+size+9+group*4+k]=voice[5+group*4+reorder[k]];
        }
        size+=25;
    }
    c->stats.nodes+=(uint32_t)c->count;return (int)size;
}
static int envelopes(Convert *c,const S3SoundLayout *l)
{
    const uint32_t BASE=l->profile->bank_base;
    unsigned first=0x2000;
    for(unsigned i=0;i<c->source.volume_count;i++){unsigned ptr=zw(c,c->source.volume_pointers+i*2);if(ptr<first)first=ptr;}
    unsigned end=c->source.music_pointers;
    if(first>=end || end>0x2000 || end-first>c->capacity-c->cursor)return 0;
    memcpy(c->bank+c->cursor,c->source.z80+first,end-first);
    for(unsigned i=0;i<c->source.volume_count;i++){
        unsigned ptr=zw(c,c->source.volume_pointers+i*2);if(ptr<first || ptr>=end)return 0;
        wl(c,l->psg_index-BASE+(i+c->psg_base)*4,BASE+(uint32_t)c->cursor+ptr-first);
    }
    c->cursor+=end-first;
    for(unsigned i=0;i<c->source.modulation_count;i++){
        unsigned src=zw(c,c->source.modulation_pointers+i*2);
        uint8_t out[128];unsigned n=2;out[0]=0x84;out[1]=1;int complete=0;
        for(unsigned j=0;j<120;j++){
            unsigned value=zb(c,src+j);
            if(value==0x83){out[n++]=0x81;complete=1;break;}
            out[n++]=(uint8_t)value;
            if(value==0x82){
                unsigned target=zb(c,src+(++j));
                if(c->profile->retail_envelope_loop_repair && !c->source.prototype &&
                   (c->source.standalone_sonic3 || c->source.rom_size==0x200000u) &&
                   i==3 && src==0x1338 && j==13 && target==0 && zb(c,13)==9)target=zb(c,13);
                if(target>=j)return 0;out[n++]=(uint8_t)(target+2);complete=1;break;
            }
        }
        if(!complete || n>c->capacity-c->cursor)return 0;
        memcpy(c->bank+c->cursor,out,n);wl(c,l->modulation_index-BASE+(i+c->mod_base)*4,BASE+(uint32_t)c->cursor);c->cursor+=n;
    }
    return !c->bad;
}
static int build_sequences(const uint8_t *rom,size_t size,const S3SoundSource *decoded,
                            const S3SoundLayout *l,uint8_t *bank,size_t capacity,
                            S3SoundAssetStats *stats,char *error,size_t error_size)
{
    const uint32_t BASE=l && l->profile ? l->profile->bank_base : 0;
    if(!rom || !l || !l->profile || !BASE || !bank || capacity>0x400000 || (capacity&1) || l->program_size>capacity || l->program_size<84 ||
       (decoded && (decoded->rom_size!=size || (size!=0x200000 && size!=0x400000)))){if(error && error_size)snprintf(error,error_size,"Invalid sound output layout");return 0;}
    uintptr_t a=(uintptr_t)rom,b=(uintptr_t)bank;
    if((b>=a && b-a<size) || (a>=b && a-b<capacity)){if(error && error_size)snprintf(error,error_size,"Sound output aliases ROM");return 0;}
    Convert *c=(Convert*)calloc(1,sizeof *c);if(!c)return 0;
    c->profile=l->profile;c->rom=rom;c->bank=bank;c->capacity=capacity;c->cursor=l->program_size;
    int ok;
    if(decoded){c->source=*decoded;ok=1;}
    else ok=s3_sound_read_source(rom,size,&c->source,error,error_size);
    if(ok)ok=table(c,l->music_index,51*4) && table(c,l->sound_index,169*4) && table(c,l->psg_index,51*4) && table(c,l->modulation_index,8*4);
    c->cursor=(c->cursor+1)&~(size_t)1;
    unsigned failed_id=0;int music=1;
    for(unsigned i=1;ok && i<=c->source.music_count;i++){
        uint32_t source=s3_sound_music_source(&c->source,rom,i);if(!source)continue;
        failed_id=i;int bytes=convert_song(c,source,c->cursor,1);if(bytes<=0){ok=0;break;}
        /* Clone's metadata uses tempo 1 for speed shoes, and keeps the
         * drowning countdown at PAL speed when running on PAL hardware. */
        wl(c,l->music_index-BASE+(i-1)*4,0x01000000u|(BASE+(uint32_t)c->cursor)|(i==0x31?1u:0u));c->cursor=((c->cursor+(unsigned)bytes)+1)&~(size_t)1;++c->stats.music;
    }
    if(ok)music=0;
    for(unsigned i=0x33;ok && i<=0xDB;i++){
        uint32_t source=s3_sound_sfx_source(&c->source,rom,i);failed_id=i;
        int bytes=convert_song(c,source,c->cursor,0);if(bytes<=0){ok=0;break;}
        wl(c,l->sound_index-BASE+(i-0x33)*4,BASE+(uint32_t)c->cursor);c->cursor=((c->cursor+(unsigned)bytes)+1)&~(size_t)1;++c->stats.sfx;
    }
    if(ok)ok=envelopes(c,l);
    if(c->bad)ok=0;
    if(ok){c->stats.bytes=(uint32_t)c->cursor;if(stats)*stats=c->stats;if(error && error_size)*error=0;}
    else if(error && error_size)snprintf(error,error_size,"Unable to convert %s $%02X at $%06X, command $%02X",music?"music":"SFX",failed_id,c->last_pc,c->last_op);
    free(c);return ok;
}
int s3_sound_build_sequences(const uint8_t *rom,size_t size,const S3SoundLayout *l,
                             uint8_t *bank,size_t capacity,S3SoundAssetStats *stats,char *error,size_t error_size)
{return build_sequences(rom,size,NULL,l,bank,capacity,stats,error,error_size);}
int s3_sound_build_sequences_from_source(const uint8_t *rom,size_t size,const S3SoundSource *source,
                                         const S3SoundLayout *l,uint8_t *bank,size_t capacity,
                                         S3SoundAssetStats *stats,char *error,size_t error_size)
{
    if(!source)return 0;
    return build_sequences(rom,size,source,l,bank,capacity,stats,error,error_size);
}
int s3_sound_build_prototype_music(const uint8_t *rom,size_t size,const S3SoundLayout *l,
                                   uint8_t *bank,size_t capacity,uint32_t *used,int standalone_s3,
                                   char *error,size_t error_size)
{
    const uint32_t BASE=l && l->profile ? l->profile->bank_base : 0;
    if(!l || !l->profile || !BASE || !bank || !used || capacity>0x400000 || *used>capacity ||
       *used<l->program_size || l->program_size<84)return 0;
    uintptr_t a=(uintptr_t)rom,b=(uintptr_t)bank;
    if((b>=a && b-a<size) || (a>=b && a-b<capacity))return 0;
    Convert *c=(Convert*)calloc(1,sizeof *c);if(!c)return 0;
    c->profile=l->profile;c->rom=rom;c->bank=bank;c->capacity=capacity;c->cursor=*used;
    c->psg_base=64;c->mod_base=8;
    int ok=s3_sound_read_prototype(rom,size,&c->source,error,error_size);
    if(ok)ok=table(c,l->music_index,51*4) && table(c,l->psg_index,103*4) && table(c,l->modulation_index,18*4);
    unsigned failed_id=0;
    for(unsigned i=1;ok && i<=51;i++){
        /* The prototype's unused $2E differs from retail's miniboss.
         * S3 uses spare $33 for the separate Super replacement; $32 must
         * retain its retail Ending, absent from this donor. S&K uses $33
         * for Credits, and likewise retains its own Ending. */
        unsigned super_slot=l->profile->prototype_super_slot;
        unsigned donor=i==super_slot&&standalone_s3?0x2E:i==0x33?0x26:i==0x2E?0x18:i;
        if(l->profile->preserve_ending_slot && i==0x32)continue;
        if(!l->profile->preserve_ending_slot && standalone_s3 && i>0x32)continue;
        uint32_t source=s3_sound_music_source(&c->source,rom,donor);
        if(!source)continue;
        failed_id=i;
        c->cursor=(c->cursor+1)&~(size_t)1;
        int bytes=convert_song(c,source,c->cursor,1);
        if(bytes<=0){ok=0;break;}
        wl(c,l->music_index-BASE+(i-1)*4,0x01000000u|(BASE+(uint32_t)c->cursor)|(i==0x31?1u:0u));
        c->cursor+=bytes;
    }
    if(ok)ok=envelopes(c,l);
    if(c->bad)ok=0;
    if(ok){*used=(uint32_t)((c->cursor+1)&~(size_t)1);if(error && error_size)*error=0;}
    else if(error && error_size && (!*error || failed_id))
        snprintf(error,error_size,"Unable to convert prototype music $%02X at $%06X, command $%02X",failed_id,c->last_pc,c->last_op);
    free(c);return ok;
}

static uint32_t read32(const uint8_t *p)
{return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];}
static void write32(uint8_t *p,uint32_t n)
{p[0]=(uint8_t)(n>>24);p[1]=(uint8_t)(n>>16);p[2]=(uint8_t)(n>>8);p[3]=(uint8_t)n;}
static unsigned append_sample(uint8_t *bank,size_t cap,uint32_t *used,
                              const S3SoundPCMLayout *l,unsigned *next,
                              const uint8_t *bytes,size_t length,unsigned rate,unsigned flags)
{
    const uint32_t BASE=l && l->profile ? l->profile->bank_base : 0;
    if(!l || !l->profile || !BASE || !length||rate<1||rate>255)return 0;
    for(unsigned i=0;i<*next;i++){
        const uint8_t *d=bank+l->sample_table-BASE+i*10;
        uint32_t start=read32(d+2),end=read32(d+6);
        if(d[0]!=flags||d[1]!=rate||start<BASE||end<start||end-BASE>*used||end-start!=length)continue;
        if(!memcmp(bank+start-BASE,bytes,length))return i+0x81;
    }
    if(l->profile->reserve_logo_sample && *next==l->sega_id-0x81u)++*next;
    if(*next>=l->sample_count||*next>=126||*used>cap||length>cap-*used)return 0;
    uint8_t *d=bank+l->sample_table-BASE+(*next)*10;memset(d,0,10);d[0]=(uint8_t)flags;d[1]=(uint8_t)rate;
    write32(d+2,BASE+*used);memcpy(bank+*used,bytes,length);*used+=(uint32_t)length;write32(d+6,BASE+*used);
    unsigned slot=(*next)++;
    return slot+0x81;
}
typedef struct PreparedMusicDonor {
    const uint8_t *rom;size_t size;
    uint8_t *samples,*bank;uint32_t sample_used;
    S3SoundSource source;
    uint8_t map[128];int source_valid,envelopes_ready;
} PreparedMusicDonor;
void s3_sound_music_cache_free(S3SoundMusicCache *cache)
{
    if(!cache)return;
    for(unsigned d=0;d<S3_ROM_DONOR_COUNT;d++){
        PreparedMusicDonor *p=cache->donors[d];if(p){free(p->samples);free(p);cache->donors[d]=NULL;}
    }
}
static int build_track(const uint8_t *rom,size_t size,const S3SoundSource *decoded,
                        unsigned donor,unsigned song,unsigned target,
                        const S3SoundLayout *l,const S3SoundPCMLayout *pcm,const uint8_t *program,
                        uint8_t *bank,size_t cap,uint32_t *used,unsigned *next_sample,
                        S3SoundMusicCache *cache,char *error,size_t error_size)
{
    const uint32_t BASE=l && l->profile ? l->profile->bank_base : 0;
    if(!rom||!l||!l->profile||!BASE||!pcm||pcm->profile!=l->profile||!program||!bank||!used||!next_sample||!cache||donor>=l->profile->donor_count||l->profile->donor_count>GENESIS_SMPS_MAX_DONORS||
       !target||target>51||*used<l->program_size||*used>cap||cap>0x400000||
       l->psg_index<BASE||l->psg_index-BASE+256*4>l->program_size||pcm->sample_count<126 ||
       (decoded && (decoded->rom_size!=size || (size!=0x200000 && size!=0x400000) ||
                    donor<=S3_DONOR_WAI || donor==S3_DONOR_SEP14 ||
                    (donor==S3_DONOR_PROTO && !decoded->prototype))))return 0;
    uint32_t dest=(*used+1)&~1u;if(dest>cap||cap-dest<0x8000)return 0;
    /* Retail PSG envelope $26 differs between Sonic 3 and S&K. Keep their
     * tables separate when several events use different cartridges. */
    unsigned psg_base=l->profile->psg_bases[donor];uint8_t drums[128]={0},map[128]={0};int bytes=0,ok=0;
    const char *stage="source";unsigned item=song;
    Convert *c=NULL;S3LegacySource *legacy=NULL;
    PreparedMusicDonor *prepared=cache->donors[donor];
    if(!prepared){prepared=calloc(1,sizeof *prepared);if(!prepared)return 0;cache->donors[donor]=prepared;prepared->rom=rom;prepared->size=size;prepared->bank=bank;}
    if(prepared->rom!=rom||prepared->size!=size||prepared->bank!=bank)return 0;
    if(donor<=S3_DONOR_WAI || donor==S3_DONOR_SEP14){
        legacy=malloc(sizeof *legacy);if(!legacy)goto done;
        if(!s3_legacy_music_source(rom,size,donor,song,legacy))goto done;
        legacy->profile=l->profile;
        stage="sequence";bytes=s3_legacy_song(legacy,bank+dest,cap-dest,psg_base,NULL,drums,error,error_size);
    }else{
        c=calloc(1,sizeof *c);if(!c)goto done;
        c->profile=l->profile;c->rom=rom;c->bank=bank;c->capacity=cap;c->cursor=dest;c->psg_base=psg_base;c->mod_base=donor==S3_DONOR_PROTO?8:18;c->drums=drums;
        if(!prepared->source_valid){
            if(decoded){prepared->source=*decoded;prepared->source_valid=1;}
            else prepared->source_valid=donor==S3_DONOR_PROTO?s3_sound_read_prototype(rom,size,&prepared->source,error,error_size):s3_sound_read_source(rom,size,&prepared->source,error,error_size);
            if(!prepared->source_valid)goto done;
        }
        c->source=prepared->source;
        unsigned src=s3_sound_music_source(&c->source,rom,song);if(!src)goto done;
        bytes=convert_song(c,src,dest,1);
    }
    if(bytes<=0)goto done;*used=dest+(uint32_t)bytes;
    for(unsigned i=1;i<128;i++)if(drums[i]){
        stage="DAC sample";item=i+0x80;
        if(prepared->map[i]){map[i]=prepared->map[i];continue;}
        if(!prepared->samples){
            prepared->samples=calloc(1,0x400000);if(!prepared->samples)goto done;
            memcpy(prepared->samples,program,l->program_size);prepared->sample_used=l->program_size;
            if(!legacy&&!(donor==S3_DONOR_PROTO?s3_sound_build_prototype_pcm(rom,size,pcm,prepared->samples,0x400000,&prepared->sample_used,error,error_size):
                decoded?s3_sound_build_pcm_from_source(rom,size,&prepared->source,pcm,prepared->samples,0x400000,&prepared->sample_used,error,error_size):
                        s3_sound_build_pcm(rom,size,pcm,prepared->samples,0x400000,&prepared->sample_used,error,error_size)))goto done;
        }
        unsigned rate,length,flags=2;const uint8_t *wave;
        if(legacy){
            int n=s3_legacy_sample(legacy,i+0x80,prepared->samples,0x400000,&rate);if(n<=0)goto done;length=(unsigned)n;wave=prepared->samples;
        }else{
            unsigned slot=i-1+(donor==S3_DONOR_PROTO?70:0);if(slot>=pcm->sample_count)goto done;
            const uint8_t *d=prepared->samples+pcm->sample_table-BASE+slot*10;uint32_t start=read32(d+2),end=read32(d+6);
            if((d[0]&15)!=2||start<BASE||end<start||end-BASE>prepared->sample_used)goto done;
            flags=d[0];rate=d[1];length=end-start;wave=prepared->samples+start-BASE;
        }
        unsigned id=append_sample(bank,cap,used,pcm,next_sample,wave,length,rate,flags);if(!id)goto done;map[i]=prepared->map[i]=(uint8_t)id;
    }
    if(legacy){
        bytes=s3_legacy_song(legacy,bank+dest,cap-dest,psg_base,map,drums,error,error_size);if(bytes<=0)goto done;
        if(!prepared->envelopes_ready)for(unsigned env=1;env<=legacy->env_count;env++){
            stage="PSG envelope";item=env;uint8_t values[256];int n=s3_legacy_envelope(legacy,env,values);if(n<=0||(size_t)n>cap-*used)goto done;
            memcpy(bank+*used,values,(size_t)n);write32(bank+l->psg_index-BASE+(psg_base+env-1)*4,BASE+*used);*used+=(unsigned)n;
        }
    }else{
        c->dac_map=map;c->drums=NULL;
        bytes=convert_song(c,s3_sound_music_source(&c->source,rom,song),dest,1);if(bytes<=0)goto done;
        if(!prepared->envelopes_ready){c->cursor=*used;if(!envelopes(c,l))goto done;*used=(uint32_t)c->cursor;}
    }
    prepared->envelopes_ready=1;
    write32(bank+l->music_index-BASE+(target-1)*4,((legacy?legacy->fast_tempo:1u)<<24)|(BASE+dest)|((target==l->profile->pal_track)||(legacy&&legacy->force_pal)));*used=(*used+1)&~1u;ok=1;
done:
    if(!ok&&error&&error_size&&!*error)snprintf(error,error_size,"Unable to prepare %s $%02X from music source %u",stage,item,donor);
    free(legacy);free(c);return ok;
}
int s3_sound_build_track(const uint8_t *rom,size_t size,unsigned donor,unsigned song,unsigned target,
                         const S3SoundLayout *l,const S3SoundPCMLayout *pcm,const uint8_t *program,
                         uint8_t *bank,size_t cap,uint32_t *used,unsigned *next_sample,
                         S3SoundMusicCache *cache,char *error,size_t error_size)
{return build_track(rom,size,NULL,donor,song,target,l,pcm,program,bank,cap,used,next_sample,cache,error,error_size);}
int s3_sound_build_track_from_source(const uint8_t *rom,size_t size,const S3SoundSource *source,
                                      unsigned donor,unsigned song,unsigned target,
                                      const S3SoundLayout *l,const S3SoundPCMLayout *pcm,const uint8_t *program,
                                      uint8_t *bank,size_t cap,uint32_t *used,unsigned *next_sample,
                                      S3SoundMusicCache *cache,char *error,size_t error_size)
{
    if(!source)return 0;
    return build_track(rom,size,source,donor,song,target,l,pcm,program,bank,cap,used,next_sample,cache,error,error_size);
}
int s3_sound_build_event(const uint8_t *rom,size_t size,unsigned donor,unsigned theme,unsigned target,
                         const S3SoundLayout *l,const S3SoundPCMLayout *pcm,const uint8_t *program,
                         uint8_t *bank,size_t cap,uint32_t *used,unsigned *next_sample,char *error,size_t error_size)
{
    static const unsigned ids[3][S3_THEME_COUNT]={{7,14,15,13,6},{23,26,27,25,22},{0x2A,0x27,0x28,0x29,0x2C}};
    if(!l||!l->profile||theme>=S3_THEME_COUNT||donor>=l->profile->donor_count)return 0;
    S3SoundMusicCache cache={0};
    int ok=s3_sound_build_track(rom,size,donor,ids[donor==S3_DONOR_S1?0:(donor<=S3_DONOR_WAI||donor==S3_DONOR_SEP14)?1:2][theme],target,l,pcm,program,bank,cap,used,next_sample,&cache,error,error_size);
    s3_sound_music_cache_free(&cache);return ok;
}

/* Raw S3-family Z80 SMPS data uses $8000-based, little-endian pointers and
 * an embedded instrument table. Reuse the cartridge graph converter so
 * custom input has the same command validation and native timing contract. */
int s3_sound_convert_custom(const uint8_t *input,size_t bytes,const S3SoundSource *source,
                            uint8_t *out,size_t capacity,S3SoundCustomInfo *info,char *error,size_t en)
{
    if(!input||bytes<10||bytes>0x8000||input[2]<1||input[2]>7||input[3]>3||
       bytes<6u+input[2]*4u+input[3]*6u||!out||capacity<8||capacity>0x8000||
       (input[0]|((unsigned)input[1]<<8))<0x8000) {
        if(error&&en)snprintf(error,en,"Use an S3 Z80 SMPS bank based at $8000 with embedded instruments");return 0;
    }
    Convert *c=calloc(1,sizeof *c);if(!c)return 0;
    if(source)c->source=*source;
    else{c->source.rom_size=0x400000;c->source.volume_count=51;c->source.modulation_count=8;}
    c->source.prototype=0;c->rom=input;c->input_base=0x8000;c->input_size=bytes;c->bank=out;c->capacity=capacity;c->cursor=0;
    int n=convert_song(c,0x8000,0,1),ok=n>0&&!c->bad;
    if(ok&&info){info->bytes=(unsigned)n;info->restores=c->restore_seen!=0;}
    if(!ok&&error&&en)snprintf(error,en,"Invalid or unsupported S3 SMPS sequence at $%04X, command $%02X",c->last_pc&0xFFFFu,c->last_op);
    free(c);return ok;
}
