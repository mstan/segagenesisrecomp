/* Build-host frontend for guarded cartridge Z80 programs. No runtime decoder. */
#include "z80_codegen.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { RAM_SIZE=8192, PAGES=16, PAGE_SIZE=1024, MAX_IMAGES=32 };
static uint8_t images[MAX_IMAGES][RAM_SIZE];

static int copy_body(FILE *out, FILE *body)
{
    long remaining=ftell(body);
    if(remaining<0||fseek(body,0,SEEK_SET))return 0;
    char buffer[4096];
    while(remaining){size_t n=(size_t)remaining<sizeof buffer?(size_t)remaining:sizeof buffer;
        if(fread(buffer,1,n,body)!=n||fwrite(buffer,1,n,out)!=n)return 0;
        remaining-=(long)n;}
    return 1;
}
static void preamble(FILE *f)
{
    fputs("/* Generated instruction bodies; original image bytes are not embedded as assets. */\n"
          "#include <z80_ops.h>\nextern Z80State g_z80;\n",f);
}
int main(int argc,char **argv)
{
    if(argc<3||argc>MAX_IMAGES+2){fprintf(stderr,"usage: GenesisZ80Recomp OUTPUT_DIRECTORY RAM_IMAGE...\n");return 2;}
    const unsigned count=(unsigned)argc-2;
    for(unsigned i=0;i<count;i++){
        FILE *f=fopen(argv[i+2],"rb");
        if(!f){perror(argv[i+2]);return 1;}
        size_t n=fread(images[i],1,RAM_SIZE,f);int tail=fgetc(f);fclose(f);
        if(n!=RAM_SIZE||tail!=EOF){fprintf(stderr,"Expected one 8192-byte RAM image: %s\n",argv[i+2]);return 1;}
    }
    FILE *body=tmpfile(),*scratch=tmpfile();
    if(!body||!scratch){perror("Z80 frontend scratch");return 1;}
    unsigned emitted=0,unsupported=0;
    for(unsigned page=0;page<PAGES;page++){
        char path[4096];
        if(snprintf(path,sizeof path,"%s/z80_page%02u.c",argv[1],page)>=(int)sizeof path)return 1;
        FILE *out=fopen(path,"wb");if(!out){perror(path);return 1;}
        preamble(out);
        fprintf(out,"void genesis_z80_page%02u(void) { Z80State *s=&g_z80; switch(s->pc) {\n",page);
        for(unsigned address=page*PAGE_SIZE;address<(page+1)*PAGE_SIZE;address++){
            fprintf(out,"case 0x%04X:\n",address);
            Z80Insn decoded[MAX_IMAGES];unsigned valid=0;
            for(unsigned image=0;image<count;image++){
                uint8_t bytes[4];for(unsigned j=0;j<4;j++)bytes[j]=images[image][(address+j)&(RAM_SIZE-1)];
                Z80Insn in;if(!z80_decode(bytes,4,(uint16_t)address,&in)||in.illegal||address+in.length>0x4000)continue;
                unsigned duplicate=0;
                for(unsigned previous=0;previous<valid;previous++)
                    if(in.length==decoded[previous].length&&!memcmp(in.raw,decoded[previous].raw,in.length)){duplicate=1;break;}
                if(duplicate)continue;
                decoded[valid++]=in;
                rewind(body);
                Z80EmitResult result=z80_emit_step_body_with_scratch(body,scratch,&in,(uint16_t)address);
                if(result==Z80_EMIT_IO){fprintf(stderr,"Cannot emit Z80 program\n");return 1;}
                if(result!=Z80_EMIT_OK){unsupported++;continue;}
                fputs("if (",out);
                for(unsigned j=0;j<in.length;j++)fprintf(out,"%ssms_read8(0x%04X)==0x%02X",j?" && ":"",(address+j)&0xffff,in.raw[j]);
                fputs(") {\n",out);
                if(!copy_body(out,body))return 1;
                fputs("return; }\n",out);emitted++;
            }
            /* The shared frontend guards opcode shape and reads supported
             * mutable operands live. Other writes use the counted interpreter. */
            for(unsigned image=0;image<valid;image++){
                unsigned duplicate=0;
                for(unsigned previous=0;previous<image;previous++)
                    if(decoded[image].prefix==decoded[previous].prefix&&decoded[image].opcode==decoded[previous].opcode){duplicate=1;break;}
                if(duplicate)continue;
                Z80EmitResult result=z80_emit_live_operand_case_with_scratch(out,scratch,&decoded[image],(uint16_t)address);
                if(result==Z80_EMIT_IO)return 1;
            }
            fputs("break;\n",out);
        }
        fputs("default: break; } sms_dispatch_miss(s->pc); }\n",out);
        if(fclose(out))return 1;
    }
    char path[4096];snprintf(path,sizeof path,"%s/z80_program.c",argv[1]);
    FILE *out=fopen(path,"wb");if(!out)return 1;
    preamble(out);
    for(unsigned page=0;page<PAGES;page++)fprintf(out,"void genesis_z80_page%02u(void);\n",page);
    fputs("void genesis_z80_program_step(void) { switch(g_z80.pc >> 10) {\n",out);
    for(unsigned page=0;page<PAGES;page++)fprintf(out,"case %u: genesis_z80_page%02u(); return;\n",page,page);
    fputs("default: sms_dispatch_miss(g_z80.pc); return; } }\n",out);
    if(fclose(out)||fclose(body)||fclose(scratch))return 1;
    printf("Native cartridge Z80: %u RAM programs, %u guarded bodies, %u unsupported candidates use counted fallback\n",count,emitted,unsupported);
    return 0;
}
