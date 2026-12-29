/* input_script parsing: whole lines, full-match numbers, exact token counts.
 * Writes each case to the scratch path given as argv[1], then loads it. */
#include "../../runner/input_script.h"
#include "genesis_runtime.h"
#include "crash_report.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define rmdir _rmdir
#else
#include <sys/stat.h>
#include <unistd.h>
#endif
M68KState g_cpu;
void crash_report_dump_persistent(const char *r,const M68KState *c,uint32_t a,int w,uint64_t f)
{ (void)c;(void)a;(void)w;(void)f; fprintf(stderr,"%s\n",r); exit(1); }

static int s_failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"FAIL line %d (%s): %s\n",__LINE__,s_case,#c); s_failures++; } } while (0)
static const char *s_case;
static const char *s_path;

static uint32_t s_w_addr, s_w_value;
static int s_writes;
static void w8(uint32_t a,uint8_t v) { s_w_addr=a; s_w_value=v; s_writes++; }
static void w16(uint32_t a,uint16_t v) { s_w_addr=a; s_w_value=v; s_writes++; }
static void w32(uint32_t a,uint32_t v) { s_w_addr=a; s_w_value=v; s_writes++; }
static void tick(unsigned frame) { input_script_tick(frame,NULL,NULL,w8,w16,w32); }

static int load_text(const char *name, const char *text)
{
    s_case = name;
    FILE *f = fopen(s_path, "wb");
    if (!f || fputs(text, f) == EOF || fclose(f) != 0) {
        fprintf(stderr, "cannot write %s\n", s_path);
        exit(2);
    }
    s_writes = 0;
    return input_script_load(s_path);
}

static char *repeat(const char *head, char c, size_t count, const char *tail)
{
    size_t hl = strlen(head), tl = strlen(tail);
    char *s = malloc(hl + count + tl + 1);
    if (!s) exit(2);
    memcpy(s, head, hl);
    memset(s + hl, c, count);
    memcpy(s + hl + count, tail, tl + 1);
    return s;
}

static void refused(const char *name, const char *text)
{
    CHECK(!load_text(name, text));
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    s_path = argv[1];

    /* A comment longer than the line buffer stays a comment: its tail is not
     * run as a directive. */
    char *text = repeat("#", 'x', 2000, " EXIT 7\nWAIT 2\nEXIT 0\n");
    CHECK(load_text("long_comment", text));
    tick(0); CHECK(!input_script_should_exit());
    tick(1); CHECK(!input_script_should_exit());
    tick(2); CHECK(input_script_should_exit() && input_script_exit_code() == 0);
    free(text);

    /* A directive followed by a long comment. */
    text = repeat("WAIT 1 #", 'y', 2000, "\nEXIT 4\n");
    CHECK(load_text("long_trailing_comment", text));
    tick(0); CHECK(!input_script_should_exit());
    tick(1); CHECK(input_script_should_exit() && input_script_exit_code() == 4);
    free(text);

    /* A long line that is not a comment is refused, not split. */
    text = repeat("WAIT 1", ' ', 400, "EXIT 3\n");
    refused("long_directive", text);
    free(text);
    text = repeat("WAIT 1", ' ', 2000, "EXIT 3\n");
    refused("over_buffer_directive", text);
    free(text);
    text = repeat("SAVE_STATE ", 'a', 300, "\n");
    refused("long_path", text);
    free(text);

    /* Well-formed numbers still load, in every base each directive took. */
    CHECK(load_text("valid_forms",
        "WRITE_RAM8 0xFF0000 0xFF\r\n"
        "WRITE_RAM16 ff0002 FFFF\n"
        "WRITE_RAM32 FFFF0004 FFFFFFFF\n"
        "WAIT 0x2\n"
        "PRESS B 0\n"
        "PRESS\tA\t010\n"
        "RELEASE\n"
        "SCREENSHOT\n"
        "4294967295 -\n"
        "EXIT 255   # trailing comment\n"));
    tick(0);
    CHECK(s_writes == 3 && s_w_addr == 0xFFFF0004u && s_w_value == 0xFFFFFFFFu);
    CHECK(!input_script_should_exit());

    CHECK(load_text("frame_form", "10\tP2:RIGHT+A\n12 P2:-\n"));
    tick(10); CHECK(input_script_player_mask(1) == 0x48);
    tick(12); CHECK(input_script_player_mask(1) == 0);

    CHECK(load_text("exit_bare", "EXIT\n"));
    tick(0); CHECK(input_script_should_exit() && input_script_exit_code() == 0);

    /* Malformed numbers, values wider than the operation, extra tokens. */
    refused("ram8_bad_addr",   "WRITE_RAM8 FF00zz 1F\n");
    refused("ram8_wide_value", "WRITE_RAM8 FF0000 1FF\n");
    refused("ram16_wide_value","WRITE_RAM16 FF0000 10000\n");
    refused("ram32_wide_value","WRITE_RAM32 FF0000 100000000\n");
    refused("ram32_wide_addr", "WRITE_RAM32 100000000 0\n");
    refused("assert8_wide",    "ASSERT_RAM8 FF0000 100\n");
    refused("wait16_bad",      "WAIT_RAM16 FF0000 1zz\n");
    refused("ram_signed",      "WRITE_RAM8 -FF0000 1\n");
    refused("ram_extra",       "WRITE_RAM8 FF0000 1 2\n");
    refused("wait_word",       "WAIT abc\n");
    refused("wait_suffix",     "WAIT 10x\n");
    refused("wait_negative",   "WAIT -1\n");
    refused("wait_wide",       "WAIT 4294967296\n");
    refused("wait_extra",      "WAIT 1 2\n");
    refused("hold_extra",      "HOLD A B\n");
    refused("release_extra",   "RELEASE A B\n");
    refused("press_suffix",    "PRESS B 5x\n");
    refused("press_extra",     "PRESS B 5 6\n");
    refused("exit_extra",      "EXIT 2 extra\n");
    refused("exit_word",       "EXIT x\n");
    refused("state_extra",     "SAVE_STATE a.state b\n");
    refused("frame_wide",      "4294967296 START\n");
    refused("frame_glued",     "12START\n");

    /* A read error is not the end of the script. fopen opens a directory on
     * POSIX and the first read fails (EISDIR); Windows refuses at fopen. */
    s_case = "read_error";
    {
        char dir[1100];
        snprintf(dir, sizeof dir, "%s.dir", s_path);
        remove(dir);
#ifdef _WIN32
        _mkdir(dir);
#else
        mkdir(dir, 0700);
#endif
        CHECK(!input_script_load(dir));
        rmdir(dir);
    }

    if (s_failures) {
        fprintf(stderr, "input_script_parse: %d failed\n", s_failures);
        return 1;
    }
    puts("input_script_parse: whole lines, strict numbers and token counts OK");
    return 0;
}
