/*
 * input_script.c — see input_script.h for the format spec.
 *
 * Implementation is a step-machine over a pre-parsed instruction
 * array. Each tick processes instructions until one blocks (WAIT,
 * WAIT_RAM*) or the array runs out. ASSERTs that fail call the
 * crash-report dump and exit. Held-button mask survives tick
 * boundaries until explicitly RELEASEd.
 */

#include "input_script.h"
#include "crash_report.h"
#include "genesis_runtime.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

/* Case-insensitive compare: _stricmp is the MSVC CRT spelling; on POSIX
 * the equivalent is strcasecmp from <strings.h>. */
#ifndef _WIN32
#include <strings.h>
#define _stricmp strcasecmp
#endif

/* ---- Op codes ---- */

typedef enum {
    OP_WAIT,
    OP_AT,             /* block until absolute frame arg32 */
    OP_SETMASK,        /* replace player arg32's held mask with button_mask */
    OP_HOLD,
    OP_RELEASE,        /* arg=0xFF means RELEASE_ALL */
    OP_PRESS,          /* arg = button, count = frames to hold */
    OP_ASSERT_RAM8,
    OP_WAIT_RAM8,
    OP_ASSERT_RAM16,
    OP_WAIT_RAM16,
    OP_WRITE_RAM8,
    OP_WRITE_RAM16,
    OP_WRITE_RAM32,
    OP_WRITE_CPU_A7,
    OP_RESTART_GAME,
    OP_SCREENSHOT,
    OP_SAVE_STATE,
    OP_LOAD_STATE,
    OP_DUMP_RAM,
    OP_DUMP_VRAM,
    OP_EXIT,
} OpCode;

typedef struct {
    OpCode    op;
    uint32_t  arg32;       /* WAIT count, RAM addr, EXIT code */
    uint32_t  arg32b;      /* RAM expected value, PRESS frames */
    uint8_t   button_mask; /* HOLD/RELEASE/PRESS button bit */
    int       line_no;     /* source line for error messages */
    char      str[260];    /* path/string argument */
} ScriptOp;

/* ---- State ---- */

#define MAX_OPS 32768
#define SCRIPT_PLAYERS 6
static ScriptOp s_ops[MAX_OPS];
static int      s_op_count = 0;
static int      s_pc       = 0;     /* next op to execute */
static int      s_active   = 0;
static uint64_t s_wait_until_frame = 0;
static uint8_t  s_held_mask[SCRIPT_PLAYERS];
static uint8_t  s_players_used[SCRIPT_PLAYERS];
static unsigned s_parse_player;
static int      s_exit_pending     = 0;
static int      s_exit_code        = 0;
static char     s_pending_screenshot[260];
static char     s_pending_save_state[260];
static char     s_pending_load_state[260];
static uint32_t s_pending_restart_game;
static char     s_pending_ram_dump[260];
static char     s_pending_vram_dump[260];

/* One deadline per button/player: presses cannot exhaust a small timer pool. */
static uint64_t s_press_until[SCRIPT_PLAYERS][8];

/* ---- Button name parsing ---- */

static int parse_button(const char *s, uint8_t *out) {
    if      (!_stricmp(s, "UP"))    *out = 1u << 0;
    else if (!_stricmp(s, "DOWN"))  *out = 1u << 1;
    else if (!_stricmp(s, "LEFT"))  *out = 1u << 2;
    else if (!_stricmp(s, "RIGHT")) *out = 1u << 3;
    else if (!_stricmp(s, "B"))     *out = 1u << 4;
    else if (!_stricmp(s, "C"))     *out = 1u << 5;
    else if (!_stricmp(s, "A"))     *out = 1u << 6;
    else if (!_stricmp(s, "START")) *out = 1u << 7;
    else return 0;
    return 1;
}

/* ---- Parser ---- */

static int parse_u24_hex(const char *text, int allow_zero, uint32_t *out)
{
    char *end = NULL;
    errno = 0;
    unsigned long value = strtoul(text, &end, 16);
    if (errno == ERANGE || end == text || *end != '\0'
        || value > 0xFFFFFFul || (!allow_zero && value == 0))
        return 0;
    *out = (uint32_t)value;
    return 1;
}

/* Full-match unsigned number: digits only (no sign, no blanks), the whole
 * token, and no more than max. base 0 takes 0x hex and 0 octal, as strtoul. */
static int parse_uint(const char *text, int base, uint32_t max, uint32_t *out)
{
    char *end = NULL;
    if (!isxdigit((unsigned char)text[0])) return 0;
    errno = 0;
    unsigned long value = strtoul(text, &end, base);
    if (errno == ERANGE || end == text || *end != '\0' || value > max)
        return 0;
    *out = (uint32_t)value;
    return 1;
}

/* Address and value of the ASSERT/WAIT/WRITE_RAM* directives, in hex; the
 * value may not be wider than the operation. */
static int parse_ram_args(const char *addr, const char *value, uint32_t max,
                          ScriptOp *o)
{
    return parse_uint(addr, 16, 0xFFFFFFFFu, &o->arg32)
        && parse_uint(value, 16, max, &o->arg32b);
}

static int parse_line(char *line, int line_no) {
    /* Strip comment + trailing whitespace */
    char *hash = strchr(line, '#');
    if (hash) *hash = '\0';
    char *end = line + strlen(line);
    while (end > line && isspace((unsigned char)end[-1])) *--end = '\0';
    char *p = line;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == '\0') return 1;     /* blank line OK */

    /* Frame-indexed form (shared with nesrecomp): "<frame> [P<n>:]BUTTONS".
     * BUTTONS is "-" (none) or names joined by '+', e.g. "RIGHT+A". The
     * listed set REPLACES that player's held buttons at that frame. */
    if (isdigit((unsigned char)*p)) {
        char *q = p, num[16];
        while (isdigit((unsigned char)*q)) q++;
        if (!isspace((unsigned char)*q) || (size_t)(q - p) >= sizeof num) goto bad;
        memcpy(num, p, (size_t)(q - p));
        num[q - p] = '\0';
        uint32_t fr;
        if (!parse_uint(num, 10, 0xFFFFFFFFu, &fr)) goto bad;
        while (*q && isspace((unsigned char)*q)) q++;
        unsigned pl = 0;
        if ((q[0] == 'P' || q[0] == 'p') && q[1] >= '1' && q[1] < '1' + SCRIPT_PLAYERS && q[2] == ':') {
            pl = (unsigned)(q[1] - '1'); q += 3;
        }
        uint8_t mask = 0;
        if (*q && !(q[0] == '-' && !q[1])) {
            char buf[128];
            if (strlen(q) >= sizeof buf) goto bad;
            snprintf(buf, sizeof buf, "%s", q);
            for (char *t = strtok(buf, "+"); t; t = strtok(NULL, "+")) {
                uint8_t m;
                if (!parse_button(t, &m)) goto bad;
                mask |= m;
            }
        } else if (!*q) goto bad;
        if (s_op_count + 2 > MAX_OPS) {
            fprintf(stderr, "input_script: too many directives (>%d)\n", MAX_OPS);
            return 0;
        }
        s_ops[s_op_count].op = OP_AT; s_ops[s_op_count].arg32 = fr;
        s_ops[s_op_count].line_no = line_no; s_op_count++;
        s_ops[s_op_count].op = OP_SETMASK; s_ops[s_op_count].arg32 = pl;
        s_ops[s_op_count].button_mask = mask; s_ops[s_op_count].line_no = line_no;
        s_op_count++;
        s_players_used[pl] = 1;
        return 1;
    }

    if (s_op_count >= MAX_OPS) {
        fprintf(stderr, "input_script: too many directives (>%d)\n", MAX_OPS);
        return 0;
    }
    ScriptOp *o = &s_ops[s_op_count];
    o->line_no = line_no;
    o->str[0]  = '\0';

    /* Split into at most three tokens; a fourth token, or a token too long
     * for its field, refuses the line. n is the number of tokens. */
    char tok[64], a1[260], a2[260];
    char *field[3] = { tok, a1, a2 };
    size_t cap[3] = { sizeof tok, sizeof a1, sizeof a2 };
    int n = 0;
    for (const char *s = p; *s; ) {
        size_t len = strcspn(s, " \t\r\n\v\f");
        if (n == 3 || len >= cap[n]) goto bad;
        memcpy(field[n], s, len);
        field[n++][len] = '\0';
        s += len;
        while (*s && isspace((unsigned char)*s)) s++;
    }

    if (!_stricmp(tok, "PLAYER")) {
        if (n != 2 || strlen(a1) != 1 || a1[0] < '1' || a1[0] >= '1' + SCRIPT_PLAYERS) goto bad;
        s_parse_player = (unsigned)(a1[0] - '1');
        s_players_used[s_parse_player] = 1;
        return 1;
    }

    if (!_stricmp(tok, "WAIT") && n == 2) {
        o->op    = OP_WAIT;
        if (!parse_uint(a1, 0, 0xFFFFFFFFu, &o->arg32)) goto bad;
    } else if (!_stricmp(tok, "HOLD") && n == 2) {
        if (!parse_button(a1, &o->button_mask)) goto bad;
        o->op = OP_HOLD;
        o->arg32 = s_parse_player;
        s_players_used[s_parse_player] = 1;
    } else if (!_stricmp(tok, "RELEASE") && n <= 2) {
        o->op = OP_RELEASE;
        o->arg32 = s_parse_player;
        if (n == 2) {
            if (!parse_button(a1, &o->button_mask)) goto bad;
        } else {
            o->button_mask = 0xFF;  /* sentinel: release all */
        }
    } else if (!_stricmp(tok, "PRESS") && n == 3) {
        if (!parse_button(a1, &o->button_mask)) goto bad;
        o->op     = OP_PRESS;
        o->arg32 = s_parse_player;
        s_players_used[s_parse_player] = 1;
        if (!parse_uint(a2, 0, 0xFFFFFFFFu, &o->arg32b)) goto bad;
    } else if ((!_stricmp(tok, "ASSERT_RAM8") || !_stricmp(tok, "WAIT_RAM8")) && n == 3) {
        o->op     = !_stricmp(tok, "ASSERT_RAM8") ? OP_ASSERT_RAM8 : OP_WAIT_RAM8;
        if (!parse_ram_args(a1, a2, 0xFFu, o)) goto bad;
    } else if ((!_stricmp(tok, "ASSERT_RAM16") || !_stricmp(tok, "WAIT_RAM16")) && n == 3) {
        o->op     = !_stricmp(tok, "ASSERT_RAM16") ? OP_ASSERT_RAM16 : OP_WAIT_RAM16;
        if (!parse_ram_args(a1, a2, 0xFFFFu, o)) goto bad;
    } else if (!_stricmp(tok, "WRITE_RAM8") && n == 3) {
        o->op     = OP_WRITE_RAM8;
        if (!parse_ram_args(a1, a2, 0xFFu, o)) goto bad;
    } else if (!_stricmp(tok, "WRITE_RAM16") && n == 3) {
        o->op     = OP_WRITE_RAM16;
        if (!parse_ram_args(a1, a2, 0xFFFFu, o)) goto bad;
    } else if (!_stricmp(tok, "WRITE_RAM32") && n == 3) {
        o->op     = OP_WRITE_RAM32;
        if (!parse_ram_args(a1, a2, 0xFFFFFFFFu, o)) goto bad;
    } else if (!_stricmp(tok, "WRITE_CPU_A7") && n == 2) {
        o->op = OP_WRITE_CPU_A7;
        if (!parse_u24_hex(a1, 1, &o->arg32)) goto bad;
    } else if (!_stricmp(tok, "RESTART_GAME") && n == 2) {
        o->op = OP_RESTART_GAME;
        if (!parse_u24_hex(a1, 0, &o->arg32)) goto bad;
    } else if (!_stricmp(tok, "SCREENSHOT") && n <= 2) {
        o->op = OP_SCREENSHOT;
        if (n >= 2) snprintf(o->str, sizeof(o->str), "%s", a1);
        else        snprintf(o->str, sizeof(o->str), "screenshot.png");
    } else if (!_stricmp(tok, "SAVE_STATE") && n == 2) {
        o->op = OP_SAVE_STATE;
        snprintf(o->str, sizeof(o->str), "%s", a1);
    } else if (!_stricmp(tok, "LOAD_STATE") && n == 2) {
        o->op = OP_LOAD_STATE;
        snprintf(o->str, sizeof(o->str), "%s", a1);
    } else if (!_stricmp(tok, "DUMP_RAM") && n == 2) {
        o->op = OP_DUMP_RAM;
        snprintf(o->str, sizeof(o->str), "%s", a1);
    } else if (!_stricmp(tok, "DUMP_VRAM") && n == 2) {
        o->op = OP_DUMP_VRAM;
        snprintf(o->str, sizeof(o->str), "%s", a1);
    } else if (!_stricmp(tok, "EXIT") && n <= 2) {
        o->op    = OP_EXIT;
        o->arg32 = 0;
        if (n == 2 && !parse_uint(a1, 0, 0xFFFFFFFFu, &o->arg32)) goto bad;
    } else {
        goto bad;
    }
    s_op_count++;
    return 1;

bad:
    fprintf(stderr, "input_script: parse error at line %d: %s\n", line_no, p);
    return 0;
}

int input_script_load(const char *path) {
    s_op_count = 0;
    s_pc = 0;
    s_active = 0;
    s_wait_until_frame = 0;
    memset(s_held_mask, 0, sizeof s_held_mask);
    memset(s_players_used, 0, sizeof s_players_used);
    s_parse_player = 0;
    s_exit_pending = 0;
    s_pending_screenshot[0] = '\0';
    s_pending_save_state[0] = '\0';
    s_pending_load_state[0] = '\0';
    s_pending_restart_game = 0;
    s_pending_ram_dump[0] = '\0';
    s_pending_vram_dump[0] = '\0';
    memset(s_press_until, 0, sizeof s_press_until);
    if (!path) return 0;

    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "input_script: cannot open '%s'\n", path);
        return 0;
    }
    /* Read whole lines: what does not fit is consumed and dropped, so a long
     * line never reaches parse_line in pieces. A truncated line is accepted
     * only when a '#' comment starts inside the buffer. */
    char line[1024];
    int line_no = 0;
    for (;;) {
        size_t len = 0;
        int c, any = 0, truncated = 0;
        while ((c = fgetc(f)) != EOF) {
            any = 1;
            if (c == '\n') break;
            if (len + 1 < sizeof line) line[len++] = (char)c;
            else truncated = 1;
        }
        if (ferror(f)) {
            fprintf(stderr, "input_script: read error in '%s' at line %d\n", path, line_no + 1);
            fclose(f);
            return 0;
        }
        if (!any) break;
        line[len] = '\0';
        line_no++;
        if (truncated && !strchr(line, '#')) {
            fprintf(stderr, "input_script: line %d is longer than %d bytes\n",
                    line_no, (int)sizeof line - 1);
            fclose(f);
            return 0;
        }
        if (!parse_line(line, line_no)) { fclose(f); return 0; }
    }
    fclose(f);
    s_active = 1;
    fprintf(stderr, "input_script: loaded %d directives from %s\n", s_op_count, path);
    return 1;
}

void input_script_tick(uint64_t frame,
                       input_script_read8_fn  r8,
                       input_script_read16_fn r16,
                       input_script_write8_fn  w8,
                       input_script_write16_fn w16,
                       input_script_write32_fn w32)
{
    if (!s_active) return;

    /* Auto-release any PRESS that has timed out. */
    for (unsigned p = 0; p < SCRIPT_PLAYERS; ++p) {
        for (unsigned b = 0; b < 8; ++b) {
            if (s_press_until[p][b] && frame >= s_press_until[p][b]) {
                s_held_mask[p] &= (uint8_t)~(1u << b);
                s_press_until[p][b] = 0;
            }
        }
    }

    /* Honor outstanding WAIT. */
    if (frame < s_wait_until_frame) return;

    /* Drain instructions until we block. */
    while (s_pc < s_op_count) {
        ScriptOp *o = &s_ops[s_pc];
        switch (o->op) {
            case OP_WAIT:
                s_wait_until_frame = frame + o->arg32;
                s_pc++;
                if (frame < s_wait_until_frame) return;
                break;

            case OP_AT:
                if (frame < o->arg32) return;
                s_pc++;
                break;

            case OP_SETMASK:
                s_held_mask[o->arg32] = o->button_mask;
                for (unsigned b = 0; b < 8; ++b) s_press_until[o->arg32][b] = 0;
                s_pc++;
                break;

            case OP_HOLD:
                s_held_mask[o->arg32] |= o->button_mask;
                for (unsigned b = 0; b < 8; ++b)
                    if (o->button_mask & (1u << b)) s_press_until[o->arg32][b] = 0;
                s_pc++;
                break;

            case OP_RELEASE:
                s_held_mask[o->arg32] &= (uint8_t)~o->button_mask;
                for (unsigned b = 0; b < 8; ++b)
                    if (o->button_mask & (1u << b)) s_press_until[o->arg32][b] = 0;
                s_pc++;
                break;

            case OP_PRESS: {
                for (unsigned b = 0; b < 8; ++b) {
                    if (!(o->button_mask & (1u << b))) continue;
                    if (o->arg32b) s_held_mask[o->arg32] |= o->button_mask;
                    else s_held_mask[o->arg32] &= (uint8_t)~o->button_mask;
                    s_press_until[o->arg32][b] = o->arg32b ? frame + o->arg32b : 0;
                }
                s_pc++;
                break;
            }

            case OP_ASSERT_RAM8: {
                uint8_t v = r8 ? r8(o->arg32) : 0;
                if (v != (uint8_t)o->arg32b) {
                    char reason[160];
                    snprintf(reason, sizeof(reason),
                             "input_script line %d: ASSERT_RAM8 $%06X expected $%02X got $%02X",
                             o->line_no, o->arg32, (uint8_t)o->arg32b, v);
                    crash_report_dump_persistent(reason, &g_cpu, o->arg32, 0, frame);
                    exit(3);
                }
                s_pc++;
                break;
            }

            case OP_WAIT_RAM8: {
                uint8_t v = r8 ? r8(o->arg32) : 0;
                if (v != (uint8_t)o->arg32b) return;   /* keep blocking */
                s_pc++;
                break;
            }

            case OP_ASSERT_RAM16: {
                uint16_t v = r16 ? r16(o->arg32) : 0;
                if (v != (uint16_t)o->arg32b) {
                    char reason[160];
                    snprintf(reason, sizeof(reason),
                             "input_script line %d: ASSERT_RAM16 $%06X expected $%04X got $%04X",
                             o->line_no, o->arg32, (uint16_t)o->arg32b, v);
                    crash_report_dump_persistent(reason, &g_cpu, o->arg32, 0, frame);
                    exit(3);
                }
                s_pc++;
                break;
            }

            case OP_WAIT_RAM16: {
                uint16_t v = r16 ? r16(o->arg32) : 0;
                if (v != (uint16_t)o->arg32b) return;
                s_pc++;
                break;
            }

            case OP_WRITE_RAM8:
                if (w8) w8(o->arg32, (uint8_t)o->arg32b);
                fprintf(stderr, "[input_script] WRITE_RAM8 at frame %llu ($%06X=$%02X)\n",
                        (unsigned long long)frame, o->arg32, (uint8_t)o->arg32b);
                s_pc++;
                break;

            case OP_WRITE_RAM16:
                if (w16) w16(o->arg32, (uint16_t)o->arg32b);
                fprintf(stderr, "[input_script] WRITE_RAM16 at frame %llu ($%06X=$%04X)\n",
                        (unsigned long long)frame, o->arg32, (uint16_t)o->arg32b);
                s_pc++;
                break;

            case OP_WRITE_RAM32:
                if (w32) w32(o->arg32, (uint32_t)o->arg32b);
                fprintf(stderr, "[input_script] WRITE_RAM32 at frame %llu ($%06X=$%08X)\n",
                        (unsigned long long)frame, o->arg32, (uint32_t)o->arg32b);
                s_pc++;
                break;

            case OP_WRITE_CPU_A7:
                g_cpu.A[7] = o->arg32;
                fprintf(stderr, "[input_script] WRITE_CPU_A7 at frame %llu ($%06X)\n",
                        (unsigned long long)frame, o->arg32);
                s_pc++;
                break;

            case OP_RESTART_GAME:
                s_pending_restart_game = o->arg32;
                fprintf(stderr, "[input_script] RESTART_GAME requested at frame %llu (pc=$%06X)\n",
                        (unsigned long long)frame, o->arg32);
                s_pc++;
                break;

            case OP_SCREENSHOT:
                snprintf(s_pending_screenshot, sizeof(s_pending_screenshot), "%s", o->str);
                /* Wired by the main loop next frame — see input_script_pending_screenshot. */
                fprintf(stderr, "[input_script] SCREENSHOT requested at frame %llu (path=%s)\n",
                        (unsigned long long)frame, o->str);
                s_pc++;
                break;

            case OP_SAVE_STATE:
                snprintf(s_pending_save_state, sizeof(s_pending_save_state), "%s", o->str);
                fprintf(stderr, "[input_script] SAVE_STATE requested at frame %llu (path=%s)\n",
                        (unsigned long long)frame, o->str);
                s_pc++;
                break;

            case OP_LOAD_STATE:
                snprintf(s_pending_load_state, sizeof(s_pending_load_state), "%s", o->str);
                fprintf(stderr, "[input_script] LOAD_STATE requested at frame %llu (path=%s)\n",
                        (unsigned long long)frame, o->str);
                s_pc++;
                break;

            case OP_DUMP_RAM:
                snprintf(s_pending_ram_dump, sizeof(s_pending_ram_dump), "%s", o->str);
                fprintf(stderr, "[input_script] DUMP_RAM requested at frame %llu (path=%s)\n",
                        (unsigned long long)frame, o->str);
                s_pc++;
                break;

            case OP_DUMP_VRAM:
                snprintf(s_pending_vram_dump, sizeof(s_pending_vram_dump), "%s", o->str);
                fprintf(stderr, "[input_script] DUMP_VRAM requested at frame %llu (path=%s)\n",
                        (unsigned long long)frame, o->str);
                s_pc++;
                break;

            case OP_EXIT:
                s_exit_pending = 1;
                s_exit_code    = (int)o->arg32;
                fprintf(stderr, "[input_script] EXIT %d at frame %llu\n",
                        s_exit_code, (unsigned long long)frame);
                s_pc++;
                return;
        }
    }
}

uint8_t input_script_player_mask(int player) {
    return s_active && player >= 0 && player < SCRIPT_PLAYERS ? s_held_mask[player] : 0;
}
bool input_script_player_used(int player) {
    return s_active && player >= 0 && player < SCRIPT_PLAYERS && s_players_used[player];
}
uint8_t input_script_held_mask(void) { return input_script_player_mask(0); }
bool    input_script_should_exit(void){ return s_exit_pending != 0; }
int     input_script_exit_code  (void){ return s_exit_code;    }
bool    input_script_active     (void){ return s_active != 0;  }

static bool take_pending_path(char *pending, char *out, size_t out_cap)
{
    if (!pending[0])
        return false;
    if (out && out_cap)
        snprintf(out, out_cap, "%s", pending);
    pending[0] = '\0';
    return true;
}

bool input_script_take_save_state(char *out, size_t out_cap)
{
    return take_pending_path(s_pending_save_state, out, out_cap);
}

bool input_script_take_screenshot(char *out, size_t out_cap)
{
    return take_pending_path(s_pending_screenshot, out, out_cap);
}

bool input_script_take_load_state(char *out, size_t out_cap)
{
    return take_pending_path(s_pending_load_state, out, out_cap);
}

bool input_script_take_restart_game(uint32_t *pc)
{
    if (!s_pending_restart_game)
        return false;
    if (pc)
        *pc = s_pending_restart_game;
    s_pending_restart_game = 0;
    return true;
}

bool input_script_take_ram_dump(char *out, size_t out_cap)
{
    return take_pending_path(s_pending_ram_dump, out, out_cap);
}

bool input_script_take_vram_dump(char *out, size_t out_cap)
{
    return take_pending_path(s_pending_vram_dump, out, out_cap);
}

int input_script_mutates_state(void)
{
    for (int i = 0; i < s_op_count; i++)
        switch (s_ops[i].op) {
        case OP_WRITE_RAM8: case OP_WRITE_RAM16: case OP_WRITE_RAM32:
        case OP_WRITE_CPU_A7:
        case OP_RESTART_GAME: case OP_SAVE_STATE: case OP_LOAD_STATE:
            return 1;
        default: break;
        }
    return 0;
}
