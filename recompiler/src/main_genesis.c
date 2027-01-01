/*
 * main_genesis.c — GenesisRecomp entry point
 * Usage: GenesisRecomp.exe <rom.md|rom.bin> [--game <path/to/game.toml>]
 *        [--output-dir <directory>]
 * Output: <output-dir>/<prefix>_decls.h
 *       + <output-dir>/<prefix>_part00.c .. _part{N-1}.c (GENESIS_SPLIT_PART_COUNT TUs)
 *       + <output-dir>/<prefix>_dispatch.c
 */
#include <errno.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#endif
#include "rom_parser.h"
#include "function_finder.h"
#include "code_generator.h"
#include "codegen_diag.h"
#include "annotations.h"
#include "game_config.h"
#include "m68k_decoder.h"

#ifndef GENESIS_RECOMP_VERSION
#define GENESIS_RECOMP_VERSION "development"
#endif

static bool is_path_separator(char ch) {
    return ch == '/' || ch == '\\';
}

static bool create_one_directory(const char *path) {
    struct stat info;
    if (!path || !path[0]) return false;
    if (stat(path, &info) == 0)
        return (info.st_mode & S_IFDIR) != 0;
#ifdef _WIN32
    if (_mkdir(path) == 0) return true;
#else
    if (mkdir(path, 0777) == 0) return true;
#endif
    return errno == EEXIST && stat(path, &info) == 0 &&
           (info.st_mode & S_IFDIR) != 0;
}

static bool ensure_output_directory(const char *path) {
    if (!path || !path[0]) return false;

    char tmp[1024];
    size_t len = strlen(path);
    if (len >= sizeof(tmp)) return false;
    memcpy(tmp, path, len + 1);

    while (len > 1 && is_path_separator(tmp[len - 1])) {
#ifdef _WIN32
        if (len == 3 && tmp[1] == ':') break;
#endif
        tmp[--len] = '\0';
    }

    for (size_t i = 1; i < len; i++) {
        if (!is_path_separator(tmp[i])) continue;
#ifdef _WIN32
        if (i == 2 && tmp[1] == ':') continue;
#endif
        char saved = tmp[i];
        tmp[i] = '\0';
        if (tmp[0] && !create_one_directory(tmp)) return false;
        tmp[i] = saved;
    }

    return create_one_directory(tmp);
}

static bool make_output_path(char *dst, size_t dst_size,
                             const char *directory, const char *prefix,
                             const char *suffix) {
    int written = snprintf(dst, dst_size, "%s/%s_%s.c",
                           directory, prefix, suffix);
    return written >= 0 && (size_t)written < dst_size;
}

/* Record only instructions actually emitted into a part TU. Function ranges
 * include tables and unreachable gaps, so neither those ranges nor discovery
 * roots are a release-data exemption. The emitter writes one exact PC marker
 * after decoding each instruction; decode those markers again with the same
 * decoder to recover opcode and operand bytes. Software overlays are excluded:
 * release checks compare this map with the player's original cartridge only.
 */
static bool emit_release_code_map(const GenesisRom *rom, uint32_t original_size,
                                 const char *directory, const char *prefix)
{
    char path[1024];
    int length = snprintf(path, sizeof(path), "%s/%s_code.txt", directory, prefix);
    if (length < 0 || (size_t)length >= sizeof(path)) return false;
    FILE *output = fopen(path, "wb");
    uint8_t *seen = calloc(original_size, 1);
    if (!output || !seen) {
        if (output) fclose(output);
        free(seen);
        return false;
    }
    fprintf(output, "# Genesis decoded instruction bytes v1; original_size=%u\n", original_size);
    bool okay = true;
    for (unsigned part = 0; part < GENESIS_SPLIT_PART_COUNT && okay; ++part) {
        length = snprintf(path, sizeof(path), "%s/%s_part%02u.c", directory, prefix, part);
        if (length < 0 || (size_t)length >= sizeof(path)) { okay = false; break; }
        FILE *input = fopen(path, "r");
        if (!input) { okay = false; break; }
        char line[4096];
        while (fgets(line, sizeof(line), input)) {
            unsigned address;
            int consumed = 0;
            if (sscanf(line, " /* $%x */ %n", &address, &consumed) != 1 || !consumed)
                continue;
            const char *rest = line + consumed;
            while (isspace((unsigned char)*rest)) ++rest;
            if (*rest || address >= original_size || seen[address]) continue;
            M68KInstr instruction;
            if (!m68k_decode(rom, address, &instruction) || instruction.byte_length <= 0) {
                okay = false;
                break;
            }
            if ((uint32_t)instruction.byte_length > original_size - address) continue;
            seen[address] = 1;
            fprintf(output, "rom %06X ", address);
            for (int n = 0; n < instruction.byte_length; ++n)
                fprintf(output, "%02X", rom->rom_data[address + (uint32_t)n]);
            fputc('\n', output);
        }
        if (ferror(input)) okay = false;
        if (fclose(input)) okay = false;
    }
    if (ferror(output)) okay = false;
    if (fclose(output)) okay = false;
    free(seen);
    return okay;
}

/* Map separately assembled software after the original cartridge bytes.
 * Keep ROM identity and the on-disk input intact. The extra region exists
 * in memory for function discovery and native translation only. */
static bool load_software_overlay(GenesisRom *rom, const char *address_text,
                                  const char *path)
{
    char *end = NULL;
    errno = 0;
    unsigned long address = strtoul(address_text, &end, 0);
    if (errno || end == address_text || *end || address < rom->rom_size ||
        address >= GENESIS_ROM_MAX_SIZE) {
        fprintf(stderr, "[GenesisRecomp] Invalid software overlay address: %s\n", address_text);
        return false;
    }
    FILE *file = fopen(path, "rb");
    if (!file) {
        fprintf(stderr, "[GenesisRecomp] Cannot open software overlay: %s\n", path);
        return false;
    }
    long size = -1;
    if (fseek(file, 0, SEEK_END) == 0)
        size = ftell(file);
    if (size <= 0 || (unsigned long)size > GENESIS_ROM_MAX_SIZE - address ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        fprintf(stderr, "[GenesisRecomp] Software overlay does not fit: %s\n", path);
        return false;
    }
    uint32_t image_size = (uint32_t)(address + (unsigned long)size);
    uint8_t *image = realloc(rom->rom_data, image_size);
    if (!image) {
        fclose(file);
        return false;
    }
    rom->rom_data = image;
    memset(image + rom->rom_size, 0xff, address - rom->rom_size);
    size_t count = fread(image + address, 1, (size_t)size, file);
    fclose(file);
    if (count != (size_t)size) {
        fprintf(stderr, "[GenesisRecomp] Could not read software overlay: %s\n", path);
        return false;
    }
    rom->rom_size = image_size;
    printf("[GenesisRecomp] Mapped %ld software bytes at $%06lX\n", size, address);
    return true;
}

int main(int argc, char *argv[]) {
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        printf("GenesisRecomp %s\n", GENESIS_RECOMP_VERSION);
        return 0;
    }
    bool help = argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0);
    if (argc < 2 || help) {
        fprintf(help ? stdout : stderr,
            "Usage: GenesisRecomp <rom.md|rom.bin> [--game <path/to/game.toml>] "
            "[--output-dir <directory>] [--reverse-debug] "
            "[--fail-on-unsupported] [--software-overlay <address> <file>]\n");
        return help ? 0 : 1;
    }

    const char *rom_path  = argv[1];
    const char *game_path = NULL;
    const char *output_dir = "generated";
    const char *overlay_addresses[16], *overlay_files[16];
    unsigned overlay_count = 0;
    bool reverse_debug = false;
    bool fail_on_unsupported = false;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--game") == 0 && i+1 < argc) game_path = argv[++i];
        else if (strcmp(argv[i], "--output-dir") == 0 && i+1 < argc)
            output_dir = argv[++i];
        else if (strcmp(argv[i], "--software-overlay") == 0) {
            if (overlay_count == 16 || i + 2 >= argc) {
                fprintf(stderr, "[GenesisRecomp] Supply an address and file for each software overlay (maximum 16)\n");
                return 1;
            }
            overlay_addresses[overlay_count] = argv[++i];
            overlay_files[overlay_count++] = argv[++i];
        }
        else if (strcmp(argv[i], "--reverse-debug") == 0) reverse_debug = true;
        else if (strcmp(argv[i], "--fail-on-unsupported") == 0) fail_on_unsupported = true;
        else if (strcmp(argv[i], "--dump-functions") == 0 && i+1 < argc)
            codegen_set_dump_functions_path(argv[++i]);
        else {
            bool needs_value = strcmp(argv[i], "--game") == 0 ||
                               strcmp(argv[i], "--output-dir") == 0 ||
                               strcmp(argv[i], "--dump-functions") == 0;
            fprintf(stderr, "[GenesisRecomp] %s '%s'\n",
                    needs_value ? "missing value for option" : "unknown option", argv[i]);
            return 1;
        }
    }

    if (reverse_debug)
        printf("[GenesisRecomp] --reverse-debug ON: emitting sgrdb_write* "
               "hooks + g_rdb_current_func. Runner must be built with "
               "-DSONIC_REVERSE_DEBUG=ON.\n");

    printf("[GenesisRecomp] Loading ROM: %s\n", rom_path);

    /* Parse ROM */
    GenesisRom rom = {0};
    if (!rom_parse(rom_path, &rom)) {
        fprintf(stderr, "[GenesisRecomp] Failed to parse ROM\n");
        return 1;
    }
    printf("[GenesisRecomp] ROM: %u bytes, \"%s\"\n", rom.rom_size, rom.domestic_name);

    printf("[GenesisRecomp] Vectors: RESET_SSP=$%08X  RESET_PC=$%08X\n",
           rom.initial_sp, rom.initial_pc);
    printf("[GenesisRecomp] Checksum: $%04X (header), $%04X (computed)\n",
           rom.header_checksum, rom.computed_checksum);

    const uint32_t original_rom_size = rom.rom_size;

    for (unsigned i = 0; i < overlay_count; ++i) {
        if (!load_software_overlay(&rom, overlay_addresses[i], overlay_files[i])) {
            rom_free(&rom);
            return 1;
        }
    }

    /* Load game config */
    GameConfig cfg = {0};
    if (game_path) {
        if (game_config_load(&cfg, game_path))
            printf("[GenesisRecomp] Game config: %s  (prefix='%s', %d jump tables, "
                   "%d extra funcs)\n",
                   game_path, cfg.output_prefix,
                   cfg.jump_table_count, cfg.extra_func_count);
        else {
            /* A config that failed to load is partly applied; generating
             * from it would silently drop the rejected settings. */
            fprintf(stderr, "[GenesisRecomp] ERROR: could not load game config '%s'\n", game_path);
            return 1;
        }
    } else {
        game_config_init_empty(&cfg);
        printf("[GenesisRecomp] No --game config; using empty dispatch tables\n");
    }

    /* Determine output prefix */
    char output_prefix[128];
    if (cfg.output_prefix[0]) {
        snprintf(output_prefix, sizeof(output_prefix), "%s", cfg.output_prefix);
    } else {
        const char *base = rom_path;
        const char *s = rom_path;
        while (*s) { if (*s == '/' || *s == '\\') base = s+1; s++; }
        size_t len = strlen(base);
        const char *dot = strrchr(base, '.');
        if (dot) len = (size_t)(dot - base);
        if (len >= sizeof(output_prefix)) len = sizeof(output_prefix) - 1;
        memcpy(output_prefix, base, len);
        output_prefix[len] = '\0';
        for (char *p = output_prefix; *p; p++) if (*p == ' ') *p = '_';
    }

    /* Load annotations */
    AnnotationTable at = {0};
    {
        char ann_path[512];
        if (cfg.annotations_path[0]) {
            snprintf(ann_path, sizeof(ann_path), "%s", cfg.annotations_path);
        } else {
            const char *dot = strrchr(rom_path, '.');
            if (dot) {
                size_t n = (size_t)(dot - rom_path);
                if (n >= sizeof(ann_path) - 20) n = sizeof(ann_path) - 20;
                memcpy(ann_path, rom_path, n);
                snprintf(ann_path + n, sizeof(ann_path) - n,
                         "_annotations.csv");
            } else {
                snprintf(ann_path, sizeof(ann_path), "%s_annotations.csv", rom_path);
            }
        }
        if (annotations_load(&at, ann_path))
            printf("[GenesisRecomp] Annotations: %d entries from %s\n", at.count, ann_path);
    }

    if (!ensure_output_directory(output_dir)) {
        fprintf(stderr, "[GenesisRecomp] Could not create output directory '%s'\n",
                output_dir);
        rom_free(&rom);
        annotations_free(&at);
        return 1;
    }

    /* Find all functions via BSR/JSR/RTS graph walk */
    static FunctionList funcs = {0};
    function_finder_run(&rom, &funcs, &cfg, output_dir);
    printf("[GenesisRecomp] Found %d functions\n", funcs.count);

    /* Emit C. The full-translation-unit path is gone: codegen_emit now
     * writes <output_dir>/<output_prefix>_decls.h plus
     * GENESIS_SPLIT_PART_COUNT balanced <output_prefix>_partNN.c TUs
     * directly (it needs output_dir/output_prefix, not one precomputed
     * path, since it owns N+1 output filenames). Dispatch/layout/cycles
     * are unaffected. */
    char out_dispatch[1024], out_layout[1024], out_cycles[1024];
    if (!make_output_path(out_dispatch, sizeof(out_dispatch), output_dir, output_prefix, "dispatch") ||
        !make_output_path(out_layout, sizeof(out_layout), output_dir, output_prefix, "layout") ||
        !make_output_path(out_cycles, sizeof(out_cycles), output_dir, output_prefix, "cycles")) {
        fprintf(stderr, "[GenesisRecomp] Output path is too long\n");
        rom_free(&rom);
        function_list_free(&funcs);
        return 1;
    }

    if (!codegen_emit(&rom, &funcs, output_dir, output_prefix, out_dispatch, &at, &cfg, reverse_debug)) {
        fprintf(stderr, "[GenesisRecomp] Code generation failed\n");
        rom_free(&rom);
        function_list_free(&funcs);
        return 1;
    }
    if (!emit_release_code_map(&rom, original_rom_size, output_dir, output_prefix)) {
        fprintf(stderr, "[GenesisRecomp] Could not write decoded instruction map\n");
        rom_free(&rom);
        function_list_free(&funcs);
        annotations_free(&at);
        return 1;
    }

    /* Emit the per-instruction cycle-cost table (populated during codegen) so
     * the runtime interpreter / Tier-3 floor charge the SAME costs the
     * recompiled code does. See emit_insn_cost_table in code_generator.c. */
    { extern void emit_insn_cost_table(FILE *);
      FILE *cf = fopen(out_cycles, "wb");
      if (cf) { emit_insn_cost_table(cf); fclose(cf);
                printf("[GenesisRecomp] Emitted %s\n", out_cycles); }
      else fprintf(stderr, "[GenesisRecomp] WARN: could not write %s\n", out_cycles); }

    /* Emit per-game RAM layout TU. Hard build failure if the game.toml
     * has no [ram_layout] — shared runner code now reads g_game_layout
     * unconditionally and would crash without it. */
    if (!game_config_emit_layout(&cfg, out_layout)) {
        rom_free(&rom);
        function_list_free(&funcs);
        return 1;
    }

    printf("[GenesisRecomp] Done. Output:\n"
           "  %s/%s_decls.h\n"
           "  %s/%s_part00.c .. %s_part%02d.c  (%d files)\n"
           "  %s\n  %s\n",
           output_dir, output_prefix,
           output_dir, output_prefix, output_prefix, GENESIS_SPLIT_PART_COUNT - 1,
           GENESIS_SPLIT_PART_COUNT,
           out_dispatch, out_layout);

    /* Always print the unsupported summary so coverage misses are visible
     * without grepping the generated C. --fail-on-unsupported turns any
     * non-zero count into a hard build failure. */
    codegen_diag_print_summary(stderr);
    int diag_total = codegen_diag_total();

    rom_free(&rom);
    function_list_free(&funcs);
    annotations_free(&at);

    if (fail_on_unsupported && diag_total > 0) {
        fprintf(stderr, "[GenesisRecomp] --fail-on-unsupported: %d unsupported "
                        "events; failing build.\n", diag_total);
        return 2;
    }
    return 0;
}
