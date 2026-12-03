#include "clone_driver_runtime.h"
#include <string.h>

static uint32_t source_index(const GenesisCloneRuntimeBinding *p,size_t word)
{
    return ((uint32_t)word+p->first_index+(uint32_t)p->index_bias)&p->index_mask;
}

int genesis_clone_bind_runtime(uint8_t *program,size_t program_bytes,
    const uint8_t *source,size_t source_bytes,
    const GenesisCloneRuntimeBinding *bindings,size_t count)
{
    if(!count)return 1;
    if(!program||!source||!bindings)return 0;
    uintptr_t a=(uintptr_t)program,b=(uintptr_t)source;
    if((a>=b && a-b<source_bytes)||(b>=a && b-a<program_bytes))return 0;
    for(size_t n=0;n<count;n++) {
        const GenesisCloneRuntimeBinding *p=&bindings[n];
        if(!p->bytes||p->destination>program_bytes||p->bytes>program_bytes-p->destination)return 0;
        if(p->kind==GENESIS_CLONE_BIND_COPY &&
           (p->source>source_bytes||p->bytes>source_bytes-p->source))return 0;
        if(p->kind>GENESIS_CLONE_BIND_WORDS)return 0;
        if(p->kind==GENESIS_CLONE_BIND_WORDS &&
           ((p->bytes&1)||!p->multiplier||!p->divisor||p->clamp>65535||
            p->little_endian>1||p->cycle_or_shift>32||
            (p->cycle_or_shift!=32 && !p->cycle_words)))return 0;
        if(p->kind==GENESIS_CLONE_BIND_WORDS)for(size_t word=0;word<p->bytes/2;word++) {
            uint32_t index=source_index(p,word);
            uint64_t at=(uint64_t)p->source+2ull*(p->cycle_words?index%p->cycle_words:index);
            if(at>source_bytes||source_bytes-at<2)return 0;
            if(p->cycle_or_shift!=32 &&
               index/p->cycle_words>(65535u>>p->cycle_or_shift))return 0;
        }
        for(size_t j=0;j<n;j++) {
            const GenesisCloneRuntimeBinding *q=&bindings[j];
            if((p->destination>=q->destination && p->destination-q->destination<q->bytes)||
               (q->destination>=p->destination && q->destination-p->destination<p->bytes))return 0;
        }
    }
    for(size_t n=0;n<count;n++) {
        const GenesisCloneRuntimeBinding *p=&bindings[n];
        uint8_t *out=program+p->destination;
        if(p->kind==GENESIS_CLONE_BIND_ZERO)memset(out,0,p->bytes);
        else if(p->kind==GENESIS_CLONE_BIND_COPY)memcpy(out,source+p->source,p->bytes);
        else for(size_t at=0;at<p->bytes;at+=2) {
            uint32_t index=source_index(p,at/2);
            size_t offset=p->source+2ull*(p->cycle_words?index%p->cycle_words:index);
            const uint8_t *in=source+offset;
            uint16_t raw=p->little_endian?((uint16_t)in[1]*256+in[0]):((uint16_t)in[0]*256+in[1]);
            int64_t value=(int64_t)raw*p->multiplier+p->add;
            value/=p->divisor;
            if(value<0)value=0;
            if(value>p->clamp)value=p->clamp;
            if(p->cycle_or_shift!=32)value|=(index/p->cycle_words)<<p->cycle_or_shift;
            out[at]=(uint8_t)(value>>8);out[at+1]=(uint8_t)value;
        }
    }
    return 1;
}
