// Visual Remix end to end through the real preloaded mod runtime: a package is
// only data, and only the player's saved choice on the Mods page activates it.
// The runtime reads its catalog once per process, so argv[1] picks one case.
#include "genesis_remix.h"
#include "preloaded_mods.h"

#include "recomp_remix_api.h"

#include <SDL.h>
#include <cstdio>
#include <cstring>
#include <string>

static int g_failures;
#define CHECK(c) do { if (!(c)) { ++g_failures; printf("FAIL %d: %s\n", __LINE__, #c); } } while (0)

// The frontend's settings writer; nothing here asks the runtime to save.
extern "C" int app_config_save(const char *) { return 1; }

static std::string read_file(const std::string &path)
{
    std::string text;
    if (FILE *f = fopen(path.c_str(), "rb")) {
        char buffer[4096];
        for (size_t n; (n = fread(buffer, 1, sizeof buffer, f)) > 0;) text.append(buffer, n);
        fclose(f);
    }
    return text;
}
static int count_of(const std::string &text, const char *what)
{
    int n = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++n;
    return n;
}

static const char kGame[] = "example-game-us";
static const char kImage[] = "00000000000000000000000000000000000000000000000000000000000000aa";
static const char kOther[] = "00000000000000000000000000000000000000000000000000000000000000bb";
enum { W = 320, H = 224 };
static uint32_t frame[W * H], frame_before[W * H];

int main(int argc, char **argv)
{
    const std::string mode = argc > 1 ? argv[1] : "";
    const std::string log = "visual_remix_mods_" + mode + "_stderr.txt";
    const std::string settings = "visual_remix_mods_" + mode + "_settings.ini";
    const char *package = mode == "wrong_game" ? "example.wrong-game" : "example.remix";
    const bool on = mode == "enabled" || mode == "unregistered" || mode == "wrong_image" || mode == "wrong_game";
    if (!on && mode != "disabled" && mode != "disabled_again") { printf("unknown case\n"); return 2; }
    if (!freopen(log.c_str(), "w", stderr)) return 2;

    // What the Mods page saves for the player's choice.
    remove(settings.c_str());
    if (mode != "disabled") {
        FILE *f = fopen(settings.c_str(), "wb");
        if (!f) return 2;
        fprintf(f, "[mods.preloaded/%s/remix]\nenabled = %d\n", package, on ? 1 : 0);
        fclose(f);
    }
    for (int i = 0; i < W * H; ++i) frame[i] = 0xFF000000u | uint32_t(i * 2654435761u >> 8);
    memcpy(frame_before, frame, sizeof frame);

    RrmxBuildInfo info{};
    rrmx_api_get_build_info(&info);
    const bool sample = info.core_present && info.version_tag && !strncmp(info.version_tag, "remix-sample", 12);

    // The same order as the frontend.
    if (mode != "unregistered") genesis_remix_register_mod_plugin();
    genesis_preloaded_mod_initialize(settings.c_str(), kGame);
    CHECK(!genesis_preloaded_mod_register_plugin("late.plugin")); // too late: the catalog is read
    genesis_preloaded_mod_bind_image(mode == "wrong_image" ? kOther : kImage);
    CHECK(!genesis_remix_active());
    genesis_remix_start(kGame, "Example Game");

    int w = 7, h = 7;
    genesis_remix_begin_frame();
    const uint32_t *pixels = genesis_remix_process(frame, W, W, H, &w, &h);
    CHECK(!memcmp(frame, frame_before, sizeof frame));
    fflush(stderr);
    const std::string text = read_file(log);
    const int remix_lines = count_of(text, "[genesis_remix]");
    const int enabled = genesis_preloaded_mod_feature_enabled(package, "remix");

    char name[128], feature[128], root[1024];
    const int named = genesis_preloaded_mod_plugin_package(GENESIS_REMIX_PLUGIN_ID, name, sizeof name,
                                                           feature, sizeof feature, root, sizeof root);
    if (mode == "disabled" || mode == "disabled_again") {
        CHECK(!enabled && !named && !genesis_remix_active() && !pixels && w == 7 && h == 7);
        CHECK(text.empty());
    } else if (mode == "unregistered") {
        // An executable that does not provide the plugin refuses the feature and says so once.
        CHECK(!enabled && !named && !genesis_remix_active() && !pixels);
        CHECK(text == "[mods] example.remix/remix: This build does not include the plugin this mod needs.\n");
    } else if (mode == "wrong_image") {
        CHECK(!enabled && !named && !genesis_remix_active() && !pixels);
        CHECK(text.empty());
    } else {
        CHECK(named && !strcmp(name, package) && !strcmp(feature, "remix"));
        CHECK(!read_file(std::string(root) + "/remix.json").empty());
        if (mode == "enabled" && sample) {
            CHECK(enabled && genesis_remix_active() && pixels && w == W * 2 && h == H * 2);
            CHECK(text.empty());
        } else if (mode == "enabled" && info.core_present) {
            // Another core decides about the public sample pack; a refusal is one line.
            CHECK(genesis_remix_active() ? remix_lines == 0 : remix_lines == 1);
        } else {
            // The stub, or a pack made for another game: one line, the game runs normally.
            CHECK(!genesis_remix_active() && !pixels && w == 7 && h == 7);
            CHECK(remix_lines == 1);
            if (!info.core_present) CHECK(text.find(" Running normally.\n") != std::string::npos);
            else if (sample) CHECK(text.find("[genesis_remix] package disabled: ") == 0);
            // The mod runtime also keeps the reason for its Mods page.
            CHECK(count_of(text, "\n") <= 2);
        }
    }
    genesis_remix_shutdown();
    genesis_remix_shutdown();
    CHECK(!genesis_remix_active());
    if (g_failures) { printf("%d check(s) failed\n", g_failures); return 1; }
    printf("visual_remix_mods %s: OK (%s)\n", mode.c_str(),
           !info.core_present ? "stub" : sample ? "sample core" : "core");
    return 0;
}
