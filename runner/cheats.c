/* cheats.c - Local change: run-time cheats from a RetroArch-format .cht file.
 * See cheats.h for the file format and what a code can and cannot change. */
#include "cheats.h"

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>   /* GetModuleHandleA: RAM location for memory scanners */
#define cheats_mkdir(p) _mkdir(p)
#else
#include <sys/stat.h>
#define cheats_mkdir(p) mkdir(p, 0755)
#endif

#include "include/genesis_host_mem.h"   /* glue_poke8 / glue_poke16 */
#include "host_atomic_file.h"

extern uint8_t g_rom[0x400000];
extern uint8_t g_ram[0x10000];   /* Genesis work RAM $FF0000-$FFFFFF, 68K byte order */

#define MAX_CHEATS 256
#define MAX_CODES  16

enum { C_RAM8, C_RAM16, C_ROM8, C_ROM16, C_RAM8_LOCK };
enum { SRC_DB, SRC_CUSTOM };

typedef struct CheatCode {
    uint32_t addr;
    uint16_t val;
    uint16_t orig;     /* ROM patches: the bytes they replaced */
    int last, have_last; /* C_RAM8_LOCK: the value being kept */
    int kind;
} CheatCode;

typedef struct Cheat {
    int src;           /* SRC_DB or SRC_CUSTOM: the file it came from */
    int file_index;    /* N in cheatN_* */
    char name[96];
    char code[256];
    int enabled, valid, ncodes, applied;
    CheatCode c[MAX_CODES];
} Cheat;

static Cheat s_cheats[MAX_CHEATS];
static int s_count, s_dirty[2];
static char s_paths[2][700];

/* ---- code parsing -------------------------------------------------------- */

static const char GG_CHARS[] = "ABCDEFGHJKLMNPRSTVWXYZ0123456789";

/* Genesis Game Genie, as Genesis Plus GX decodes it (libretro.c,
 * decode_cheat): 8 characters, 5 bits each, scattered into a 24-bit ROM
 * address and a 16-bit value. `s` is the code without its dash. */
static int decode_game_genie(const char *s, uint32_t *addr, uint16_t *val)
{
    uint32_t a = 0;
    uint16_t d = 0;
    for (int i = 0; i < 8; ++i) {
        const char *p = strchr(GG_CHARS, toupper((unsigned char)s[i]));
        if (!p || !s[i]) return 0;
        int n = (int)(p - GG_CHARS);
        switch (i) {
        case 0: d |= (uint16_t)(n << 3); break;
        case 1: d |= (uint16_t)(n >> 2); a |= (uint32_t)(n & 3) << 14; break;
        case 2: a |= (uint32_t)n << 9; break;
        case 3: a |= (uint32_t)(n & 0xF) << 20 | (uint32_t)(n >> 4) << 8; break;
        case 4: d |= (uint16_t)((n & 1) << 12); a |= (uint32_t)(n >> 1) << 16; break;
        case 5: d |= (uint16_t)((n & 1) << 15 | (n >> 1) << 8); break;
        case 6: d |= (uint16_t)((n >> 3) << 13); a |= (uint32_t)(n & 7) << 5; break;
        case 7: a |= (uint32_t)n; break;
        }
    }
    *addr = a; *val = d;
    return 1;
}

static int all_hex(const char *s, size_t n)
{
    if (!n) return 0;
    for (size_t i = 0; i < n; ++i) if (!isxdigit((unsigned char)s[i])) return 0;
    return 1;
}

/* Classify one address/value pair. width: 1 byte, 2 word. */
static int make_code(CheatCode *c, uint32_t addr, uint16_t val, int width)
{
    addr &= 0xFFFFFFu;
    if (addr >= 0xE00000u) {                       /* work RAM and its mirrors */
        c->addr = 0xFF0000u | (addr & 0xFFFFu);
        if (width == 2 && (c->addr & 1u)) return 0;
        c->kind = width == 2 ? C_RAM16 : C_RAM8;
    } else if (addr < 0x400000u) {                 /* cartridge ROM */
        c->addr = width == 2 ? (addr & ~1u) : addr;
        c->kind = width == 2 ? C_ROM16 : C_ROM8;
    } else return 0;                               /* I/O, VDP, Z80: refused */
    c->val = width == 2 ? val : (uint16_t)(val & 0xFFu);
    return 1;
}

static int parse_one(const char *tok, CheatCode *out)
{
    size_t n = strlen(tok);
    const char *colon = strchr(tok, ':');
    char buf[16];
    /* Game Genie: XXXX-XXXX */
    if (n == 9 && tok[4] == '-') {
        uint32_t a; uint16_t v;
        memcpy(buf, tok, 4); memcpy(buf + 4, tok + 5, 4); buf[8] = 0;
        return decode_game_genie(buf, &a, &v) && make_code(out, a, v, 2);
    }
    /* AAAAAA:LOCK - keep a RAM counter where it is: a drop of exactly one
     * (a lost life) is undone; every other change the game makes stands. */
    if (colon && strlen(colon + 1) == 4 && toupper((unsigned char)colon[1]) == 'L' &&
        toupper((unsigned char)colon[2]) == 'O' && toupper((unsigned char)colon[3]) == 'C' &&
        toupper((unsigned char)colon[4]) == 'K') {
        size_t an = (size_t)(colon - tok);
        if (an < 1 || an > 6 || !all_hex(tok, an)) return 0;
        memcpy(buf, tok, an); buf[an] = 0;
        if (!make_code(out, (uint32_t)strtoul(buf, NULL, 16), 0, 1) || out->kind != C_RAM8) return 0;
        out->kind = C_RAM8_LOCK;
        out->have_last = 0;
        return 1;
    }
    /* AAAAAA:VV / AAAAAA:VVVV */
    if (colon) {
        size_t an = (size_t)(colon - tok), vn = n - an - 1;
        if (an < 1 || an > 6 || !all_hex(tok, an) || (vn != 2 && vn != 4) ||
            !all_hex(colon + 1, vn)) return 0;
        memcpy(buf, tok, an); buf[an] = 0;
        uint32_t a = (uint32_t)strtoul(buf, NULL, 16);
        uint16_t v = (uint16_t)strtoul(colon + 1, NULL, 16);
        return make_code(out, a, v, vn == 4 ? 2 : 1);
    }
    /* AAAAAAVVVV (Action Replay without the colon) */
    if (n == 10 && all_hex(tok, 10)) {
        memcpy(buf, tok, 6); buf[6] = 0;
        uint32_t a = (uint32_t)strtoul(buf, NULL, 16);
        uint16_t v = (uint16_t)strtoul(tok + 6, NULL, 16);
        return make_code(out, a, v, 2);
    }
    /* Game Genie written without its dash */
    if (n == 8 && !all_hex(tok, 8)) {
        uint32_t a; uint16_t v;
        return decode_game_genie(tok, &a, &v) && make_code(out, a, v, 2);
    }
    return 0;
}

static void parse_codes(Cheat *ch)
{
    char work[256];
    snprintf(work, sizeof work, "%s", ch->code);
    ch->ncodes = 0;
    ch->valid = 1;
    for (char *t = strtok(work, "+,; \t"); t; t = strtok(NULL, "+,; \t")) {
        if (ch->ncodes >= MAX_CODES || !parse_one(t, &ch->c[ch->ncodes])) {
            ch->valid = 0;
            fprintf(stderr, "[cheats] \"%s\": cannot use code \"%s\"\n", ch->name, t);
            continue;
        }
        ++ch->ncodes;
    }
    if (!ch->ncodes) ch->valid = 0;
}

/* ---- file ---------------------------------------------------------------- */

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) ++s;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

static char *unquote(char *s)
{
    size_t n = strlen(s);
    if (n >= 2 && s[0] == '"' && s[n - 1] == '"') { s[n - 1] = 0; return s + 1; }
    return s;
}

static Cheat *slot_for(int src, int file_index, int first)
{
    for (int i = first; i < s_count; ++i)
        if (s_cheats[i].file_index == file_index) return &s_cheats[i];
    if (s_count >= MAX_CHEATS) return NULL;
    Cheat *c = &s_cheats[s_count++];
    memset(c, 0, sizeof *c);
    c->src = src;
    c->file_index = file_index;
    return c;
}

static void restore_all(void);

/* Append the entries of one file (src: SRC_DB or SRC_CUSTOM) to the list. */
static int read_file(const char *path, int src)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    int first = s_count;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *s = trim(line);
        if (!*s || *s == '#' || *s == ';') continue;
        char *eq = strchr(s, '=');
        if (!eq || strncmp(s, "cheat", 5) || !isdigit((unsigned char)s[5])) continue;
        *eq = 0;
        char *key = trim(s), *val = unquote(trim(eq + 1));
        char *field = NULL;
        int idx = (int)strtol(key + 5, &field, 10);
        if (!field || *field != '_' || idx < 0) continue;
        Cheat *c = slot_for(src, idx, first);
        if (!c) continue;
        if (!strcmp(field, "_desc")) snprintf(c->name, sizeof c->name, "%s", val);
        else if (!strcmp(field, "_code")) snprintf(c->code, sizeof c->code, "%s", val);
        else if (!strcmp(field, "_enable"))
            c->enabled = !strcmp(val, "true") || !strcmp(val, "1");
    }
    fclose(f);
    /* Drop entries without a code; keep the rest in file order. */
    int kept = first;
    for (int i = first; i < s_count; ++i) {
        if (!s_cheats[i].code[0]) continue;
        s_cheats[kept] = s_cheats[i];
        Cheat *c = &s_cheats[kept++];
        if (!c->name[0]) snprintf(c->name, sizeof c->name, "CHEAT %d", c->file_index + 1);
        parse_codes(c);
    }
    s_count = kept;
    for (int i = first + 1; i < s_count; ++i)     /* sort by file index */
        for (int j = i; j > first && s_cheats[j - 1].file_index > s_cheats[j].file_index; --j) {
            Cheat t = s_cheats[j]; s_cheats[j] = s_cheats[j - 1]; s_cheats[j - 1] = t;
        }
    s_dirty[src] = 0;
    fprintf(stderr, "[cheats] %d entr%s from %s\n", s_count - first,
            s_count - first == 1 ? "y" : "ies", path);
    return 1;
}

/* (Re)read both files: database entries first, then the custom ones. */
static void read_all(void)
{
    restore_all();
    s_count = 0;
    if (s_paths[SRC_DB][0]) read_file(s_paths[SRC_DB], SRC_DB);
    if (s_paths[SRC_CUSTOM][0]) read_file(s_paths[SRC_CUSTOM], SRC_CUSTOM);
}

static void file_safe_name(const char *in, char *out, size_t cap)
{
    size_t j = 0;
    for (; *in && j + 1 < cap; ++in)
        out[j++] = strchr("<>:\"/\\|?*", *in) || (unsigned char)*in < 32 ? '_' : *in;
    out[j] = 0;
    char *t = trim(out);
    if (t != out) memmove(out, t, strlen(t) + 1);
}

static void write_template(const char *path, const char *game, const char *db_name)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f,
        "# %s - YOUR OWN cheats for the in-game menu (Esc > Assist tools / cheats).\n"
        "#\n"
        "# Two files are read, both in RetroArch's .cht format:\n"
        "#   %s   a cheat database file (e.g. from libretro-database);\n"
        "#        replace it freely, it is never edited except for on/off switches\n"
        "#   this file   your own cheats, listed after the database's\n"
        "#\n"
        "# Each entry appears in the menu as its name with an ON/OFF switch; the\n"
        "# menu writes the switch back to cheatN_enable when it closes. Number the\n"
        "# entries cheat0, cheat1, ... and keep `cheats =` at the total.\n"
        "#\n"
        "#   cheats = 1\n"
        "#   cheat0_desc = \"Infinite lives\"\n"
        "#   cheat0_code = \"FF1234:09\"\n"
        "#   cheat0_enable = false\n"
        "#\n"
        "# Codes (join several in one entry with +):\n"
        "#   AAAAAA:VV     RAM $E00000-$FFFFFF: write byte VV every frame\n"
        "#   AAAAAA:VVVV   RAM: write word VVVV every frame; on ROM addresses\n"
        "#                 ($000000-$3FFFFF) it replaces the data read there\n"
        "#   AAAAAAVVVV    Action Replay, same as AAAAAA:VVVV\n"
        "#   XXXX-XXXX     Game Genie (a ROM patch)\n"
        "#   AAAAAA:LOCK   keep a RAM counter (lives, bombs...) at the value it has:\n"
        "#                 a drop of exactly one is undone, other changes stand\n"
        "#\n"
        "# This port's code is recompiled ahead of time: ROM patches reach data\n"
        "# the game reads, never its instructions. RAM codes always work.\n"
        "# Use Reload cheats in the menu after editing this file.\n"
        "\n"
        "cheats = 0\n", game, db_name);
    fclose(f);
}

int genesis_cheats_load(const char *dir, const char *rom_path, const char *game_name)
{
    char cdir[600], stem[128] = "", name[128] = "", try_path[700];
    snprintf(cdir, sizeof cdir, "%scheats", dir ? dir : "");
    if (rom_path) {
        const char *b = rom_path, *p;
        if ((p = strrchr(b, '/'))) b = p + 1;
        if ((p = strrchr(b, '\\'))) b = p + 1;
        snprintf(stem, sizeof stem, "%s", b);
        char *dot = strrchr(stem, '.');
        if (dot) *dot = 0;
    }
    if (game_name) file_safe_name(game_name, name, sizeof name);
    s_paths[SRC_DB][0] = s_paths[SRC_CUSTOM][0] = 0;
    /* The database file: first of <rom stem>, <game name>, game. */
    const char *tries[3] = {stem, name, "game"}, *base = NULL;
    for (int i = 0; i < 3 && !base; ++i) {
        if (!tries[i][0]) continue;
        snprintf(try_path, sizeof try_path, "%s/%s.cht", cdir, tries[i]);
        FILE *f = fopen(try_path, "rb");
        if (f) { fclose(f); base = tries[i]; snprintf(s_paths[SRC_DB], sizeof s_paths[SRC_DB], "%s", try_path); }
    }
    /* The custom file sits next to it: <same name>.custom.cht. */
    if (!base) base = name[0] ? name : stem[0] ? stem : "game";
    snprintf(s_paths[SRC_CUSTOM], sizeof s_paths[SRC_CUSTOM], "%s/%s.custom.cht", cdir, base);
    {
        FILE *f = fopen(s_paths[SRC_CUSTOM], "rb");
        if (f) fclose(f);
        else {   /* leave a commented template where the user will look */
            char db_name[160];
            snprintf(db_name, sizeof db_name, "%s.cht", base);
            cheats_mkdir(cdir);
            write_template(s_paths[SRC_CUSTOM], name[0] ? game_name : "This game", db_name);
            fprintf(stderr, "[cheats] custom cheat template written to %s\n", s_paths[SRC_CUSTOM]);
        }
    }
    read_all();
    /* For finding new cheats with a memory scanner (cheats/README.md): where
     * the Genesis work RAM lives in this process. Offset N in it is $FF0000+N. */
#ifdef _WIN32
    {
        uintptr_t mod = (uintptr_t)GetModuleHandleA(NULL);
        fprintf(stderr, "[cheats] work RAM $FF0000-$FFFFFF is at %p (\"GenesisPort.exe\"+%llX in Cheat Engine)\n",
                (void *)g_ram, (unsigned long long)((uintptr_t)g_ram - mod));
    }
#else
    fprintf(stderr, "[cheats] work RAM $FF0000-$FFFFFF is at %p\n", (void *)g_ram);
#endif
    return s_count;
}

int genesis_cheats_reload(void)
{
    read_all();
    return s_count;
}

const char *genesis_cheats_path(void) { return s_paths[SRC_CUSTOM]; }
const char *genesis_cheats_db_path(void) { return s_paths[SRC_DB]; }
int genesis_cheats_count(void) { return s_count; }

static Cheat *at(int i) { return (i >= 0 && i < s_count) ? &s_cheats[i] : NULL; }
const char *genesis_cheats_name(int i) { Cheat *c = at(i); return c ? c->name : ""; }
const char *genesis_cheats_code(int i) { Cheat *c = at(i); return c ? c->code : ""; }
int genesis_cheats_valid(int i)   { Cheat *c = at(i); return c && c->valid; }
int genesis_cheats_enabled(int i) { Cheat *c = at(i); return c && c->enabled; }
int genesis_cheats_is_custom(int i) { Cheat *c = at(i); return c && c->src == SRC_CUSTOM; }

void genesis_cheats_set_enabled(int i, int on)
{
    Cheat *c = at(i);
    if (!c || c->enabled == (on != 0)) return;
    c->enabled = on != 0;
    s_dirty[c->src] = 1;
}

/* Append to a growing buffer; 0 when out of memory. */
static int text_add(char **text, size_t *len, size_t *cap, const char *s)
{
    size_t n = strlen(s);
    while (*len + n + 1 > *cap) {
        char *bigger = (char *)realloc(*text, *cap * 2);
        if (!bigger) return 0;
        *text = bigger; *cap *= 2;
    }
    memcpy(*text + *len, s, n + 1);
    *len += n;
    return 1;
}

/* Rewrite one file's cheatN_enable lines from the entries read from it. The
 * new text is stored whole (a temporary file renamed over the old one), so a
 * save that fails part-way leaves the file as it was. */
static int save_file(int src)
{
    const char *path = s_paths[src];
    if (!s_dirty[src] || !path[0]) return 1;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t cap = 1 << 16, len = 0;
    char *text = (char *)malloc(cap), line[512];
    char done[MAX_CHEATS] = {0};
    if (!text) { fclose(f); return 0; }
    text[0] = 0;
    while (fgets(line, sizeof line, f)) {
        char out[600];
        snprintf(out, sizeof out, "%s", line);
        const char *s = line;
        while (isspace((unsigned char)*s)) ++s;
        char *field = NULL;
        if (!strncmp(s, "cheat", 5) && isdigit((unsigned char)s[5])) {
            int idx = (int)strtol(s + 5, &field, 10);
            if (field && !strncmp(field, "_enable", 7) &&
                (isspace((unsigned char)field[7]) || field[7] == '=')) {
                for (int i = 0; i < s_count; ++i)
                    if (s_cheats[i].src == src && s_cheats[i].file_index == idx) {
                        snprintf(out, sizeof out, "cheat%d_enable = %s\n", idx,
                                 s_cheats[i].enabled ? "true" : "false");
                        done[i] = 1;
                    }
            }
        }
        if (!text_add(&text, &len, &cap, out)) { free(text); fclose(f); return 0; }
    }
    /* A read that stopped part-way must not be stored over the whole file. */
    int read_error = ferror(f);
    if (fclose(f) != 0 || read_error) { free(text); return 0; }
    int ok = !(len && text[len - 1] != '\n') || text_add(&text, &len, &cap, "\n");
    for (int i = 0; ok && i < s_count; ++i)   /* entries the file gave no enable line */
        if (s_cheats[i].src == src && !done[i]) {
            char out[64];
            snprintf(out, sizeof out, "cheat%d_enable = %s\n", s_cheats[i].file_index,
                     s_cheats[i].enabled ? "true" : "false");
            ok = text_add(&text, &len, &cap, out);
        }
#ifndef _WIN32
    /* A cheat file that is a symbolic link is stored beside its target, so the
     * rename keeps the link (the store itself does not resolve links). A link
     * that cannot be resolved fails the save: nothing is stored at its path. */
    struct stat st;
    char *real = NULL;
    if (ok && lstat(path, &st) == 0 && S_ISLNK(st.st_mode)) {
        real = realpath(path, NULL);
        if (!real) {
            fprintf(stderr, "[cheats] could not resolve the cheat file link %s (%s); not saved\n", path,
                    strerror(errno));
            ok = 0;
        }
    }
    ok = ok && genesis_atomic_file_store(real ? real : path, text, len);
    free(real);
#else
    /* The store takes UTF-8; path comes from GetModuleFileNameA/argv, in the ANSI code page. */
    char *utf8 = ok ? genesis_native_path_to_utf8(path) : NULL;
    ok = ok && utf8 && genesis_atomic_file_store(utf8, text, len);
    free(utf8);
#endif
    free(text);
    if (ok) s_dirty[src] = 0;
    return ok;
}

int genesis_cheats_save(void)
{
    int a = save_file(SRC_DB), b = save_file(SRC_CUSTOM);
    return a && b;
}

/* ---- applying ------------------------------------------------------------ */

static void apply_rom(Cheat *c)
{
    for (int k = 0; k < c->ncodes; ++k) {
        CheatCode *x = &c->c[k];
        if (x->kind == C_ROM16) {
            x->orig = (uint16_t)(g_rom[x->addr] << 8 | g_rom[x->addr + 1]);
            g_rom[x->addr] = (uint8_t)(x->val >> 8);
            g_rom[x->addr + 1] = (uint8_t)x->val;
        } else if (x->kind == C_ROM8) {
            x->orig = g_rom[x->addr];
            g_rom[x->addr] = (uint8_t)x->val;
        }
    }
    c->applied = 1;
}

static void restore_rom(Cheat *c)
{
    for (int k = c->ncodes - 1; k >= 0; --k) {
        CheatCode *x = &c->c[k];
        if (x->kind == C_ROM16) {
            g_rom[x->addr] = (uint8_t)(x->orig >> 8);
            g_rom[x->addr + 1] = (uint8_t)x->orig;
        } else if (x->kind == C_ROM8) g_rom[x->addr] = (uint8_t)x->orig;
    }
    c->applied = 0;
}

/* Undo every applied ROM patch, newest first, so overlapping patches end on
 * the original bytes. */
static void restore_all(void)
{
    for (int i = s_count - 1; i >= 0; --i)
        if (s_cheats[i].applied) restore_rom(&s_cheats[i]);
}

void genesis_cheats_frame(int active)
{
    int changed = 0;
    for (int i = 0; i < s_count; ++i) {
        int want = active && s_cheats[i].enabled && s_cheats[i].valid;
        if (want != s_cheats[i].applied) { changed = 1; break; }
    }
    if (changed) {
        restore_all();
        for (int i = 0; i < s_count; ++i)
            if (active && s_cheats[i].enabled && s_cheats[i].valid) apply_rom(&s_cheats[i]);
    }
    for (int i = 0; i < s_count; ++i) {   /* locks restart from the live value */
        Cheat *c = &s_cheats[i];
        if (!active || !c->enabled || !c->valid)
            for (int k = 0; k < c->ncodes; ++k) c->c[k].have_last = 0;
    }
    if (!active) return;
    for (int i = 0; i < s_count; ++i) {
        Cheat *c = &s_cheats[i];
        if (!c->enabled || !c->valid) continue;
        for (int k = 0; k < c->ncodes; ++k) {
            const CheatCode *x = &c->c[k];
            if (x->kind == C_RAM8) glue_poke8(x->addr, (uint8_t)x->val);
            else if (x->kind == C_RAM8_LOCK) {
                CheatCode *lk = &c->c[k];
                int cur = glue_peek8(lk->addr);
                if (lk->have_last && cur == ((lk->last - 1) & 0xFF))
                    glue_poke8(lk->addr, (uint8_t)lk->last);   /* undo the lost life */
                else { lk->last = cur; lk->have_last = 1; }
            }
            else if (x->kind == C_RAM16) glue_poke16(x->addr, x->val);
        }
    }
}
