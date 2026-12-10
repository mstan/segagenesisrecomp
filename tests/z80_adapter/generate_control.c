/* Regenerate the existing synthetic control fixture with the shared frontend. */
#include "z80_codegen.h"
#include <stdint.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    static const uint8_t input[] = {0xfb,0x76,0xdb,0x01,0xd3,0x01,0x00,0x00};
    if (argc != 4) return 2;
    FILE *out = fopen(argv[1], "w"), *header = fopen(argv[2], "w");
    FILE *scratch = fopen(argv[3], "w+b");
    if (!out || !header || !scratch) return 1;
    fputs("#pragma once\n#include <stdint.h>\n#include <sms_runtime.h>\n"
          "#include <z80_ops.h>\nextern const uint32_t proof_control_code_crc32;\n"
          "extern const uint32_t proof_control_code_size;\n"
          "void proof_control_step(void);\n", header);
    fputs("/* Generated from the synthetic control fixture. */\n"
          "#include \"proof_control_step.h\"\n"
          "const uint32_t proof_control_code_crc32=0x38218b78u;\n"
          "const uint32_t proof_control_code_size=8;\n"
          "void proof_control_step(void) { Z80State *s=&g_z80; switch(s->pc) {\n", out);
    for (unsigned pc = 0; pc < sizeof input; ++pc) {
        Z80Insn ins;
        if (!z80_decode(input + pc, sizeof input - pc, (uint16_t)pc, &ins) || ins.illegal)
            return 1;
        fprintf(out, "case %u: if (", pc);
        for (unsigned i = 0; i < ins.length; ++i)
            fprintf(out, "%ssms_read8(%u)==0x%02x", i ? " && " : "", pc+i, ins.raw[i]);
        fputs(") {\n", out);
        if (z80_emit_step_body_with_scratch(out, scratch, &ins, (uint16_t)pc) != Z80_EMIT_OK)
            return 1;
        fputs("return; } break;\n", out);
    }
    fputs("default: break; } sms_dispatch_miss(s->pc); }\n", out);
    int failed = ferror(out) || ferror(header) || ferror(scratch);
    failed |= fclose(out) != 0;
    failed |= fclose(header) != 0;
    failed |= fclose(scratch) != 0;
    failed |= remove(argv[3]) != 0;
    return failed ? 1 : 0;
}
