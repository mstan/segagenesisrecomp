/* Consumer-level replay checks. Queue storage belongs to the shared provider;
 * this fixture checks records and input ownership through its public API. */
#define SDL_MAIN_HANDLED
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../runner/rb_digest.h"
#include "../../runner/replay_hash.h"
#include "../../runner/replay_writer.c"
#define CHECK(c) do { if(!(c)){fprintf(stderr,"replay hash line %d: %s\n",__LINE__,#c);return 1;} } while(0)
static void expected_record(char *out,size_t cap,unsigned frame,const void *const *parts,const size_t *sizes)
{
    uint32_t hashes[4];
    for(unsigned i=0;i<4;++i){uint64_t full=XXH64(parts[i],sizes[i],0);hashes[i]=(uint32_t)full^(uint32_t)(full>>32);}
    snprintf(out,cap,"H %u %08x %08x %08x %08x\n",frame,hashes[0],hashes[1],hashes[2],hashes[3]);
}
static int output_contains(const char *path,const char *expected)
{
    FILE *f=fopen(path,"rb");if(!f)return 0;
    char text[8192];size_t n=fread(text,1,sizeof text-1,f);text[n]=0;
    int valid=!ferror(f);if(fclose(f))valid=0;
    return valid&&strstr(text,expected)!=NULL;
}
int main(void)
{
    unsigned char bytes[65537],coop[33],views[7],vram[257];
    for(size_t i=0;i<sizeof bytes;++i)bytes[i]=(unsigned char)(i*17+(i>>8));
    memset(coop,0x3C,sizeof coop);memset(views,0xA5,sizeof views);memset(vram,0x59,sizeof vram);
    const size_t lengths[]={0,1,31,32,33,255,256,4096,65537};
    for(size_t i=0;i<sizeof lengths/sizeof *lengths;++i){
        size_t sizes[]={lengths[i],lengths[i]?sizeof coop:0,lengths[i]?sizeof views:0,lengths[i]?sizeof vram:0};
        const void *parts[]={lengths[i]?bytes:NULL,lengths[i]?coop:NULL,lengths[i]?views:NULL,lengths[i]?vram:NULL};
        unsigned char *data[]={bytes,coop,views,vram};
        uint64_t full=XXH64(parts[0],sizes[0],0);
        CHECK(genesis_replay_hash(parts[0],sizes[0])==((uint32_t)full^(uint32_t)(full>>32)));
        GenesisReplayHash streamed;genesis_replay_hash_init(&streamed);
        size_t split=sizes[0]/3;
        CHECK(genesis_replay_hash_update(&streamed,bytes,split));CHECK(genesis_replay_hash_update(&streamed,NULL,0));
        CHECK(genesis_replay_hash_update(&streamed,bytes+split,sizes[0]-split));
        CHECK(genesis_replay_hash_finish(&streamed)==((uint32_t)full^(uint32_t)(full>>32)));
        char path[80];snprintf(path,sizeof path,"replay-hash-%u.replay",(unsigned)i);
        GenesisReplayWriter *writer=recomp_replay_create_profile(RECOMP_REPLAY_GENESIS32,4096);CHECK(writer);
        CHECK(GenesisReplayWriterBegin(writer,path,"GENESISREPLAY 1\n","","",""));
        char expected[64];expected_record(expected,sizeof expected,UINT32_MAX,parts,sizes);
        CHECK(GenesisReplayWriterFrame(writer,UINT32_MAX,parts[0],sizes[0],parts[1],sizes[1],parts[2],sizes[2],parts[3],sizes[3]));
        uint32_t hashes[4];
        for(unsigned p=0;p<4;++p){uint64_t digest=XXH64(parts[p],sizes[p],0);hashes[p]=(uint32_t)digest^(uint32_t)(digest>>32);}
        CHECK(GenesisReplayWriterHashes(writer,UINT32_MAX,hashes));hashes[0]^=1;
        for(unsigned p=0;p<4;++p)if(sizes[p])data[p][sizes[p]-1]^=1;
        CHECK(GenesisReplayWriterEnd(writer));CHECK(!GenesisReplayWriterDestroy(writer));
        CHECK(output_contains(path,expected));
        for(unsigned p=0;p<4;++p)if(sizes[p]){
            char changed[64];expected_record(changed,sizeof changed,UINT32_MAX,parts,sizes);CHECK(strcmp(changed,expected));
            data[p][sizes[p]-1]^=1;
        }
        CHECK(!remove(path));
    }
    CHECK(!GenesisReplayWriterFrame(NULL,0,NULL,0,NULL,0,NULL,0,NULL,0));
    for(unsigned part=0;part<4;++part){
        const void *parts[]={bytes,coop,views,vram};parts[part]=NULL;
        GenesisReplayWriter *writer=GenesisReplayWriterCreate();CHECK(writer);
        CHECK(!GenesisReplayWriterFrame(writer,0,parts[0],1,parts[1],1,parts[2],1,parts[3],1));
        CHECK(GenesisReplayWriterError(writer));CHECK(GenesisReplayWriterDestroy(writer));
    }
    puts("Replay checksum: byte coverage, streaming fold, immutable frame records and invalid-part rejection PASS");
    return 0;
}
