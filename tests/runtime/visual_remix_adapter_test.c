/* Visual Remix adapter with the implementation this build links: the public
 * stub, the public sample core, or a core named by RECOMP_REMIX_CORE_DIR.
 * argv[1] is the interface project's examples directory. */
#include "genesis_remix.h"

#include "recomp_remix_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures;
#define CHECK(c) do { if (!(c)) { ++g_failures; printf("FAIL %d: %s\n", __LINE__, #c); } } while (0)

static const char *kLog = "visual_remix_adapter_stderr.txt";
static char log_text[16384];
static const char *read_log(void)
{
    fflush(stderr);
    FILE *f = fopen(kLog, "rb");
    size_t n = f ? fread(log_text, 1, sizeof log_text - 1, f) : 0;
    if (f) fclose(f);
    log_text[n] = 0;
    return log_text;
}
static int count_of(const char *text, const char *what)
{
    int n = 0;
    for (const char *at = strstr(text, what); at; at = strstr(at + 1, what)) ++n;
    return n;
}
static int lines(void) { return count_of(read_log(), "\n"); }

enum { W = 320, H = 224 };
static uint32_t frame[W * H], frame_before[W * H];

static void fill_frame(void)
{
    for (int i = 0; i < W * H; ++i)
        frame[i] = 0xFF000000u | (uint32_t)((i * 2654435761u) >> 8);
    memcpy(frame_before, frame, sizeof frame);
}

/* A package that must be refused: exactly one log line, nothing left active. */
static void refused(const char *root, const char *game, const char *prefix)
{
    char error[256] = "";
    int w = 7, h = 7;
    const int before = lines();
    CHECK(genesis_remix_activate_package(game, "Example", root, error, sizeof error) != RRMX_STATUS_OK);
    CHECK(!genesis_remix_active() && error[0]);
    CHECK(lines() == before + 1);
    CHECK(count_of(read_log(), prefix) >= 1);
    CHECK(genesis_remix_process(frame, W, W, H, &w, &h) == NULL && w == 7 && h == 7);
    CHECK(lines() == before + 1);
}

int main(int argc, char **argv)
{
    char path[1024], out[64] = "untouched", error[256];
    const char *examples = argc > 1 ? argv[1] : "";
    RrmxBuildInfo info;
    int w = 7, h = 7;

    if (!freopen(kLog, "w", stderr)) return 2;
    memset(&info, 0, sizeof info);
    rrmx_api_get_build_info(&info);
    const int sample = info.core_present && info.version_tag && !strncmp(info.version_tag, "remix-sample", 12);
    fill_frame();

    /* Before any package: nothing happens and nothing is logged. */
    CHECK(!genesis_remix_active());
    CHECK(genesis_remix_process(frame, W, W, H, &w, &h) == NULL && w == 7 && h == 7);
    genesis_remix_begin_frame();
    genesis_remix_shutdown();
    CHECK(lines() == 0);

    snprintf(path, sizeof path, "%s/sample-remix-pack", examples);
    if (!info.core_present) {
        /* Stub: version text is the caller's own pointer, a package gets one notice. */
        const char *base = "1.2.3";
        CHECK(genesis_remix_format_build_version(base, out, sizeof out) == base);
        CHECK(genesis_remix_format_build_version(NULL, out, sizeof out) == NULL);
        CHECK(!strcmp(out, "untouched"));
        CHECK(genesis_remix_activate_package("example-game-us", "Example", path, error, sizeof error)
              == RRMX_STATUS_CORE_ABSENT);
        CHECK(!genesis_remix_active() && error[0]);
        CHECK(lines() == 1 && !strncmp(read_log(), "[genesis_remix] ", 16));
        CHECK(strstr(read_log(), " Running normally.\n") != NULL);
        CHECK(genesis_remix_process(frame, W, W, H, &w, &h) == NULL && w == 7 && h == 7);
        CHECK(!memcmp(frame, frame_before, sizeof frame));
        genesis_remix_shutdown();
        CHECK(lines() == 1);
        printf("visual_remix_adapter (stub)");
    } else {
        char expect[128];
        snprintf(expect, sizeof expect, "1.2.3+%s", info.version_tag ? info.version_tag : "");
        if (info.version_tag && info.version_tag[0]) {
            CHECK(!strcmp(genesis_remix_format_build_version("1.2.3", out, sizeof out), expect));
            CHECK(genesis_remix_format_build_version("1.2.3", NULL, 0) != NULL);
        }
        refused(NULL, "example-game-us", "[genesis_remix] package disabled: ");
        refused("", "example-game-us", "[genesis_remix] package disabled: ");
        if (sample) {
            static const char *const bad[] = { "malformed-remix-pack/bad_json", "malformed-remix-pack/bad_path",
                                               "malformed-remix-pack/bad_version", "no-such-pack" };
            for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
                snprintf(path, sizeof path, "%s/%s", examples, bad[i]);
                refused(path, "example-game-us", "[genesis_remix] package disabled: ");
            }
            snprintf(path, sizeof path, "%s/sample-remix-pack", examples);
            refused(path, "another-game", "[genesis_remix] package disabled: ");
            CHECK(count_of(read_log(), "[genesis_remix] package disabled: ") == 7);

            const int before = lines();
            for (int round = 0; round < 2; ++round) {
                const uint32_t *pixels;
                CHECK(genesis_remix_activate_package("example-game-us", "Example", path, error, sizeof error)
                      == RRMX_STATUS_OK);
                CHECK(genesis_remix_active() && !error[0]);
                for (int n = 0; n < 3; ++n) {
                    genesis_remix_begin_frame();
                    w = h = 0;
                    pixels = genesis_remix_process(frame, W, W, H, &w, &h);
                    CHECK(pixels != NULL && w == W * 2 && h == H * 2);
                    CHECK(pixels != frame);
                    CHECK(!memcmp(frame, frame_before, sizeof frame));
                }
                /* A different picture size right after works too. */
                pixels = genesis_remix_process(frame, W, 256, H, &w, &h);
                CHECK(pixels != NULL && w == 512 && h == H * 2);
                CHECK(!memcmp(frame, frame_before, sizeof frame));
                genesis_remix_shutdown();
                CHECK(!genesis_remix_active());
                CHECK(genesis_remix_process(frame, W, W, H, &w, &h) == NULL);
            }
            genesis_remix_shutdown();
            CHECK(lines() == before);
            printf("visual_remix_adapter (sample core)");
        } else {
            /* Another core: it may accept the public sample pack or say why not.
             * Either way the input stays untouched and failure is one line. */
            const int before = lines();
            const int status = genesis_remix_activate_package("example-game-us", "Example", path,
                                                              error, sizeof error);
            if (status == RRMX_STATUS_OK) {
                CHECK(genesis_remix_active() && lines() == before);
                genesis_remix_begin_frame();
                (void)genesis_remix_process(frame, W, W, H, &w, &h);
                CHECK(!memcmp(frame, frame_before, sizeof frame));
            } else {
                CHECK(!genesis_remix_active() && error[0] && lines() == before + 1);
                CHECK(genesis_remix_process(frame, W, W, H, &w, &h) == NULL);
            }
            genesis_remix_shutdown();
            genesis_remix_shutdown();
            CHECK(!genesis_remix_active());
            printf("visual_remix_adapter (core %s, sample pack status %d)",
                   info.version_tag ? info.version_tag : "", status);
        }
    }
    fflush(stderr);
    if (g_failures) { printf(": %d check(s) failed\n", g_failures); return 1; }
    printf(": OK\n");
    return 0;
}
