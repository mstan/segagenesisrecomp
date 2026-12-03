#include "image_mods.h"
#include "app_config.h"
#include "genesis_runtime.h"
#include "mod_transaction.h"
#ifndef GENESIS_IMAGE_MODS_PARSER
#define GENESIS_IMAGE_MODS_PARSER 0
#endif
#if GENESIS_IMAGE_MODS_PARSER
#include "ips_patch.h"
#endif

#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static const GenesisImageMod *s_mods;
static size_t s_count;
static unsigned char *s_enabled;
static char s_settings[600], s_resources[600], s_error[256];

#if GENESIS_IMAGE_MODS_PARSER
static void describe_error(const GenesisImageMod *mod, const char *problem)
{
    snprintf(s_error, sizeof s_error, "%s: %s", mod->name, problem);
}
#endif

static int valid_hash(const char *text)
{
    if (!text || strlen(text) != 64) return 0;
    for (unsigned i = 0; i < 64; ++i)
        if (!((text[i] >= '0' && text[i] <= '9') ||
              (text[i] >= 'a' && text[i] <= 'f'))) return 0;
    return 1;
}

#if GENESIS_IMAGE_MODS_PARSER
static int hash_matches(const void *bytes, size_t size, const char *expected)
{
    static const char digits[] = "0123456789abcdef";
    uint8_t hash[32];
    if (!rmod_sha256_bytes(bytes, size, hash)) return 0;
    for (unsigned i = 0; i < 32; ++i)
        if (expected[2 * i] != digits[hash[i] >> 4] ||
            expected[2 * i + 1] != digits[hash[i] & 15]) return 0;
    return 1;
}
#endif

static int mod_index(const char *id)
{
    if (id) for (size_t i = 0; i < s_count; ++i)
        if (!strcmp(id, s_mods[i].id)) return (int)i;
    return -1;
}

static char *trim_text(char *text)
{
    while (isspace((unsigned char)*text)) ++text;
    char *end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) *--end = 0;
    return text;
}

int genesis_image_mods_configure(const GenesisImageMod *mods, size_t count,
                                 const char *settings_path,
                                 const char *resource_root)
{
    free(s_enabled);
    s_enabled = NULL;
    s_mods = NULL;
    s_count = 0;
    s_error[0] = 0;
    if (!count) return 1;
#if !GENESIS_IMAGE_MODS_PARSER
    snprintf(s_error, sizeof s_error, "Image mods are unavailable in this application.");
    return 0;
#endif
    if (!mods || count > INT_MAX / 2 || count > (SIZE_MAX - 32u) / 220u ||
        !settings_path || !resource_root ||
        strlen(settings_path) >= sizeof s_settings ||
        strlen(resource_root) >= sizeof s_resources - 2) {
        snprintf(s_error, sizeof s_error, "Invalid image mod configuration.");
        return 0;
    }
    for (size_t i = 0; i < count; ++i) {
        const GenesisImageMod *m = &mods[i];
        if (!m->id || !*m->id || strlen(m->id) > 60 || !m->name ||
            !*m->name || !m->patch_path || !*m->patch_path ||
            !valid_hash(m->patch_sha256) || !valid_hash(m->output_sha256) ||
            !m->output_size || m->output_size > sizeof g_rom) {
            snprintf(s_error, sizeof s_error, "Invalid image mod description.");
            return 0;
        }
        for (const char *p = m->id; *p; ++p)
            if (!(isalnum((unsigned char)*p) || *p == '.' || *p == '-' || *p == '_')) {
                snprintf(s_error, sizeof s_error, "Invalid image mod identity.");
                return 0;
            }
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(m->id, mods[j].id)) {
                snprintf(s_error, sizeof s_error, "Duplicate image mod identity.");
                return 0;
            }
    }
    s_enabled = calloc(count, sizeof *s_enabled);
    if (!s_enabled) {
        snprintf(s_error, sizeof s_error, "Unable to load image mod settings.");
        return 0;
    }
    s_mods = mods;
    s_count = count;
    strcpy(s_settings, settings_path);
    strcpy(s_resources, resource_root);
    size_t root_length = strlen(s_resources);
    if (root_length && s_resources[root_length - 1] != '/' && s_resources[root_length - 1] != '\\')
        strcat(s_resources, "/");
    for (size_t i = 0; i < count; ++i)
        s_enabled[i] = mods[i].default_enabled != 0;
    FILE *file = fopen(settings_path, "rb");
    if (!file) return 1;
    char line[512];
    int section = -1;
    while (fgets(line, sizeof line, file)) {
        char *text = trim_text(line);
        if (*text == '[') {
            char *close = strchr(text, ']');
            section = -1;
            if (close) {
                *close = 0;
                if (!strncmp(text + 1, "mods.image.", 11))
                    section = mod_index(text + 12);
            }
        } else if (section >= 0) {
            char *equals = strchr(text, '=');
            if (equals) {
                *equals = 0;
                if (!strcmp(trim_text(text), "enabled"))
                    s_enabled[section] = atoi(trim_text(equals + 1)) != 0;
            }
        }
    }
    fclose(file);
    return 1;
}

void genesis_image_mods_save(FILE *file)
{
    for (size_t i = 0; i < s_count; ++i)
        fprintf(file, "[mods.image.%s]\nenabled = %d\n\n",
                s_mods[i].id, s_enabled[i]);
}

#if GENESIS_IMAGE_MODS_PARSER
static int read_patch(const GenesisImageMod *mod, uint8_t **bytes, size_t *size)
{
    char path[1200];
    if (snprintf(path, sizeof path, "%s%s", s_resources, mod->patch_path) >= (int)sizeof path)
        return 0;
    FILE *file = fopen(path, "rb");
    if (!file) {
        describe_error(mod, "This installed mod is missing. Restore it from the release download.");
        return 0;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file); return 0;
    }
    long length = ftell(file);
    if (length <= 0 || (unsigned long)length > 64u * 1024u * 1024u ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file); return 0;
    }
    uint8_t *data = malloc((size_t)length);
    if (!data) { fclose(file); return 0; }
    int ok = fread(data, 1, (size_t)length, file) == (size_t)length;
    if (fclose(file) != 0) ok = 0;
    if (!ok || !hash_matches(data, (size_t)length, mod->patch_sha256)) {
        free(data);
        describe_error(mod, "The installed mod is damaged. Restore it from the release download.");
        return 0;
    }
    *bytes = data;
    *size = (size_t)length;
    return 1;
}

int genesis_image_mods_apply(void)
{
    s_error[0] = 0;
    size_t original_size;
    const uint8_t *original = genesis_mod_original(&original_size);
    if (!s_count) return 1;
    if (!original) {
        snprintf(s_error, sizeof s_error, "The original cartridge is unavailable.");
        return 0;
    }
    uint8_t **outputs = calloc(s_count, sizeof *outputs);
    rmod_patch *patches = NULL;
    size_t patch_count = 0, patch_capacity = 0;
    size_t effective_size = 0;
    /* Identity uses resource content, never its install directory. */
    size_t plan_capacity = s_count * (60u + 2u * 64u + 32u) + 32u;
    char *plan = malloc(plan_capacity);
    int result = 0;
    if (!outputs || !plan) goto done;
    strcpy(plan, "genesis-image-mods-v1\n");
    size_t plan_length = strlen(plan);
    for (size_t i = 0; i < s_count; ++i) {
        if (!s_enabled[i]) continue;
        const GenesisImageMod *mod = &s_mods[i];
        uint8_t *patch = NULL, *output = NULL;
        size_t patch_size = 0, output_size = 0;
        if (!read_patch(mod, &patch, &patch_size)) goto done;
        int ok = rom_patch_apply(original, original_size, patch, patch_size,
                                 &output, &output_size);
        free(patch);
        if (!ok || output_size != mod->output_size ||
            !hash_matches(output, output_size, mod->output_sha256)) {
            free(output);
            describe_error(mod, "It does not match this cartridge. Use the supported original cartridge.");
            goto done;
        }
        uint8_t *padded = calloc(sizeof g_rom, 1);
        if (!padded) { free(output); goto done; }
        memcpy(padded, output, output_size);
        free(output);
        outputs[i] = padded;
        if (output_size > effective_size) effective_size = output_size;
        int written = snprintf(plan + plan_length, plan_capacity - plan_length,
                               "%s %s %s %zu\n", mod->id, mod->patch_sha256,
                               mod->output_sha256, output_size);
        if (written < 0 || (size_t)written >= plan_capacity - plan_length) goto done;
        plan_length += (size_t)written;
        size_t limit = original_size > output_size ? original_size : output_size;
        for (size_t at = 0; at < limit;) {
            if (original[at] == padded[at]) { ++at; continue; }
            size_t start = at++;
            while (at < limit && original[at] != padded[at]) ++at;
            if (patch_count == patch_capacity) {
                size_t next = patch_capacity ? patch_capacity * 2 : 64;
                if (next > SIZE_MAX / sizeof *patches) goto done;
                rmod_patch *grown = realloc(patches, next * sizeof *patches);
                if (!grown) goto done;
                patches = grown; patch_capacity = next;
            }
            patches[patch_count++] = (rmod_patch){"cartridge", start,
                original + start, padded + start, at - start};
        }
    }
    if (!effective_size) { result = 1; goto done; }
    if (!genesis_mod_apply(plan, patches, patch_count)) {
        snprintf(s_error, sizeof s_error, "%s", genesis_mod_error());
        goto done;
    }
    g_rom_size = (uint32_t)effective_size;
    result = 1;
done:
    if (!result && !*s_error)
        snprintf(s_error, sizeof s_error, "Unable to prepare the selected image mods.");
    if (outputs) for (size_t i = 0; i < s_count; ++i) free(outputs[i]);
    free(outputs); free(patches); free(plan);
    return result;
}
#else
int genesis_image_mods_apply(void) { return s_count == 0; }
#endif

const char *genesis_image_mods_error(void) { return s_error; }

#if RECOMP_LAUNCHER
#include "recomp_launcher.h"
static const RecompLauncherCModProvider *s_base;

static int package_count(void *ctx)
{
    (void)ctx;
    return (s_base && s_base->package_count ? s_base->package_count(s_base->ctx) : 0) + (int)s_count;
}
static int feature_count(void *ctx)
{
    (void)ctx;
    return (s_base && s_base->feature_count ? s_base->feature_count(s_base->ctx) : 0) + (int)s_count;
}
static int package_get(void *ctx, int index, RecompLauncherCModPackage *out)
{
    (void)ctx;
    int base_count = s_base && s_base->package_count ? s_base->package_count(s_base->ctx) : 0;
    if (index < base_count) return s_base->package_get && s_base->package_get(s_base->ctx, index, out);
    index -= base_count;
    if (!out || index < 0 || (size_t)index >= s_count) return 0;
    const GenesisImageMod *mod = &s_mods[index];
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%s", mod->id);
    snprintf(out->version, sizeof out->version, "1");
    snprintf(out->name, sizeof out->name, "%s", mod->name);
    snprintf(out->author, sizeof out->author, "%s", mod->author ? mod->author : "");
    snprintf(out->description, sizeof out->description, "%s", mod->description ? mod->description : "");
    out->enabled = s_enabled[index];
    return 1;
}
static int feature_get(void *ctx, int index, RecompLauncherCModFeature *out)
{
    (void)ctx;
    int base_count = s_base && s_base->feature_count ? s_base->feature_count(s_base->ctx) : 0;
    if (index < base_count) return s_base->feature_get && s_base->feature_get(s_base->ctx, index, out);
    index -= base_count;
    if (!out || index < 0 || (size_t)index >= s_count) return 0;
    const GenesisImageMod *mod = &s_mods[index];
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "enabled");
    snprintf(out->package_id, sizeof out->package_id, "%s", mod->id);
    snprintf(out->package_version, sizeof out->package_version, "1");
    snprintf(out->package_name, sizeof out->package_name, "%s", mod->name);
    snprintf(out->name, sizeof out->name, "%s", mod->name);
    snprintf(out->group, sizeof out->group, "Language and content");
    snprintf(out->author, sizeof out->author, "%s", mod->author ? mod->author : "");
    snprintf(out->description, sizeof out->description, "%s", mod->description ? mod->description : "");
    snprintf(out->status, sizeof out->status, "%s", s_enabled[index] ? "On when you play" : "Off; original cartridge content");
    out->enabled = s_enabled[index];
    return 1;
}
static int set_enabled(void *ctx, const char *package, int enabled)
{
    (void)ctx;
    int index = mod_index(package);
    if (index >= 0) { s_enabled[index] = enabled != 0; return 1; }
    return s_base && s_base->set_enabled && s_base->set_enabled(s_base->ctx, package, enabled);
}
static int feature_enable(void *ctx, const char *package, const char *feature, int enabled)
{
    (void)ctx;
    int index = mod_index(package);
    if (index >= 0) {
        if (!feature || strcmp(feature, "enabled")) return 0;
        s_enabled[index] = enabled != 0;
        return 1;
    }
    return s_base && s_base->feature_enable && s_base->feature_enable(s_base->ctx, package, feature, enabled);
}
static int commit(void *ctx, const char *image_path)
{
    (void)ctx;
    s_error[0] = 0;
    if (s_base && s_base->commit) return s_base->commit(s_base->ctx, image_path);
    if (app_config_save(s_settings)) return 1;
    snprintf(s_error, sizeof s_error, "Unable to save image mod settings.");
    return 0;
}
static const char *last_error(void *ctx)
{
    (void)ctx;
    return *s_error ? s_error : s_base && s_base->last_error ? s_base->last_error(s_base->ctx) : "";
}
const RecompLauncherCModProvider *genesis_image_mods_provider(const RecompLauncherCModProvider *base)
{
    static RecompLauncherCModProvider provider;
    if (!s_count) return base;
    s_base = base;
    if (base) provider = *base; else memset(&provider, 0, sizeof provider);
    provider.package_count = package_count; provider.package_get = package_get;
    provider.feature_count = feature_count; provider.feature_get = feature_get;
    provider.set_enabled = set_enabled; provider.feature_enable = feature_enable;
    provider.commit = commit; provider.last_error = last_error;
    /* Settings and diagnostics commits belong on the UI owner, never a worker. */
    provider.commit_worker_safe = 0;
    return &provider;
}
#else
const struct RecompLauncherCModProvider *genesis_image_mods_provider(
    const struct RecompLauncherCModProvider *base) { return base; }
#endif
