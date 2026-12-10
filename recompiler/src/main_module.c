/* Function-level recompiler for one program image loaded at a fixed address
 * (a disc program, a RAM-resident system program or a BIOS). Same discovery
 * and emitter as cartridge titles; the image is caller-owned and never
 * embedded. Entry points come from the caller (headers, vectors) and from
 * committed seed evidence; the image bytes bound every discovered function. */
#include "code_generator.h"
#include "codegen_diag.h"
#include "function_finder.h"
#include "game_config.h"
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint8_t *bytes; uint32_t base, size; } Image;
static void fail(const char *message){fprintf(stderr,"M68kModuleRecomp: %s\n",message);exit(1);}
static uint32_t number(const char *s)
{
    char *end=NULL;errno=0;unsigned long n=strtoul(s,&end,0);
    if(errno || !*s || *end || n>0xFFFFFFu)fail("invalid 24-bit address");
    return (uint32_t)n;
}
static uint8_t *read_file(const char *path,uint32_t *size)
{
    FILE *f=fopen(path,"rb");if(!f)fail("cannot open image");
    if(fseek(f,0,SEEK_END))fail("cannot size image");
    long n=ftell(f);if(n<=0 || n>0x1000000)fail("image size out of range");
    rewind(f);uint8_t *bytes=malloc((size_t)n);if(!bytes)fail("out of memory");
    if(fread(bytes,1,(size_t)n,f)!=(size_t)n)fail("cannot read image");
    fclose(f);*size=(uint32_t)n;return bytes;
}
/* "@vectors": the 68000 vector table at the image start (a BIOS). */
static uint32_t *vector_entries(const Image *image,int *count)
{
    if(image->base || image->size<0x100)fail("@vectors needs an image at address 0");
    uint32_t *out=malloc(64*sizeof *out);size_t used=0;
    if(!out)fail("out of memory");
    for(unsigned v=1;v<64;++v) {
        const uint8_t *p=image->bytes+v*4u;
        uint32_t pc=(((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3])&0xFFFFFFu;
        if(pc<0x100u || (pc&1u) || pc+2u>image->size)continue;
        size_t k=0;while(k<used && out[k]!=pc)++k;
        if(k==used)out[used++]=pc;
    }
    if(!used)fail("no vector entry inside the image");
    *count=(int)used;return out;
}
static uint32_t *read_entries(const char *path,const Image *image,int *count)
{
    if(!strcmp(path,"@vectors"))return vector_entries(image,count);
    FILE *f=fopen(path,"rb");if(!f)fail("cannot open entries file");
    size_t capacity=256,used=0;uint32_t *out=malloc(capacity*sizeof *out);
    char token[64];
    while(fscanf(f,"%63s",token)==1) {
        if(token[0]=='#'){int c;while((c=fgetc(f))!=EOF && c!='\n'){}continue;}
        uint32_t pc=number(token);
        if((pc&1u) || pc<image->base || pc-image->base+2u>image->size)fail("entry outside image or odd");
        if(used==capacity){capacity*=2;out=realloc(out,capacity*sizeof *out);if(!out)fail("out of memory");}
        out[used++]=pc;
    }
    fclose(f);
    if(!used)fail("entries file must name at least one entry");
    *count=(int)used;return out;
}

int main(int argc,char **argv)
{
    if(argc<7 || argc>8) {
        fprintf(stderr,"usage: M68kModuleRecomp <image> <base> <entries-file|@vectors> <output-dir> <prefix> <symbol-prefix> [parts]\n");
        return 1;
    }
    Image image={0};
    image.bytes=read_file(argv[1],&image.size);image.base=number(argv[2]);
    if((image.base&1u) || image.size>0x1000000u-image.base)fail("image does not fit the 24-bit address space");
    int entry_count=0;uint32_t *entries=read_entries(argv[3],&image,&entry_count);
    /* A flat view of the address space up to the image end: bytes outside
     * the image read as zero and are never discovered (finder bounds). */
    GenesisRom rom={0};
    rom.rom_size=image.base+image.size;
    rom.rom_data=calloc(rom.rom_size,1);if(!rom.rom_data)fail("out of memory");
    memcpy(rom.rom_data+image.base,image.bytes,image.size);
    rom.initial_pc=entries[0];
    function_finder_set_bounds(image.base,image.base+image.size);
    GameConfig cfg={0};game_config_init_empty(&cfg);
    cfg.extra_funcs=entries;cfg.extra_func_count=entry_count;
    codegen_set_module(argv[6],image.base,image.size,argc>7?atoi(argv[7]):1);
    char code_map[4096];
    if(snprintf(code_map,sizeof code_map,"%s/%s_code.map",argv[4],argv[5])>=(int)sizeof code_map)
        fail("output path too long");
    codegen_set_module_code_map(code_map);
    FunctionList functions={0};
    function_finder_run(&rom,&functions,&cfg,NULL);
    char dispatch[4096];
    if(snprintf(dispatch,sizeof dispatch,"%s/%s_dispatch.c",argv[4],argv[5])>=(int)sizeof dispatch)
        fail("output path too long");
    AnnotationTable annotations={0};
    if(!codegen_emit(&rom,&functions,argv[4],argv[5],dispatch,&annotations,&cfg,false))
        fail("code generation failed");
    printf("M68kModuleRecomp: %s base $%06X size %u: %d entries, %d functions\n",
           argv[5],image.base,image.size,entry_count,functions.count);
    codegen_diag_print_summary(stderr);
    function_list_free(&functions);free(entries);free(image.bytes);free(rom.rom_data);
    return 0;
}
