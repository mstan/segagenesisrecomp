/* cheats_save_path_test -- genesis_cheats_save stores a cheat file whose folder
 * name is not ASCII ("José"). On Windows the folder is named in the ANSI code
 * page, as the runner's paths are (init_exe_dir takes GetModuleFileNameA), and
 * the narrow fopen that reads the file takes that encoding; elsewhere the name
 * is UTF-8. Skipped (77) when the Windows code page cannot write the name. A
 * cheat file that is a symbolic link stays one and its target is updated, where
 * the account may create links (cheats_save_test covers it on POSIX too). No
 * ROM; files under the directory given on the command line only. */
#include "cheats.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define make_dir(p) mkdir((p), 0755)
#endif

/* What cheats.c uses from the rest of the runner. */
uint8_t g_rom[0x400000];
uint8_t g_ram[0x10000];
uint8_t glue_peek8(uint32_t a) { (void)a; return 0; }
uint16_t glue_peek16(uint32_t a) { (void)a; return 0; }
uint32_t glue_peek32(uint32_t a) { (void)a; return 0; }
void glue_poke8(uint32_t a, uint8_t v) { (void)a; (void)v; }
void glue_poke16(uint32_t a, uint16_t v) { (void)a; (void)v; }
void glue_poke32(uint32_t a, uint32_t v) { (void)a; (void)v; }

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "line %d: %s\n", __LINE__, #c); return 1; } } while (0)

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = (char *)malloc((size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    if (b) b[n] = 0;
    fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: cheats_save_path_test DIR\n"); return 2; }
    char name[32], dir[1000], cdir[1100], db[1200];
#ifdef _WIN32
    BOOL lossy = FALSE;
    int n = WideCharToMultiByte(CP_ACP, 0, L"Jos\u00e9", -1, name, sizeof name, NULL, &lossy);
    if (!n || lossy) { printf("SKIP: the ANSI code page cannot write the folder name\n"); return 77; }
#else
    snprintf(name, sizeof name, "Jos\xc3\xa9");
#endif
    CHECK(make_dir(argv[1]) == 0 || errno == EEXIST);
    snprintf(dir, sizeof dir, "%s/%s/", argv[1], name);
    snprintf(cdir, sizeof cdir, "%scheats", dir);
    snprintf(db, sizeof db, "%s/game.cht", cdir);
    CHECK(make_dir(dir) == 0 || errno == EEXIST);
    CHECK(make_dir(cdir) == 0 || errno == EEXIST);
    FILE *f = fopen(db, "wb");
    CHECK(f);
    fprintf(f, "cheats = 1\ncheat0_desc = \"One\"\ncheat0_code = \"FF0100:02\"\ncheat0_enable = false\n");
    CHECK(fclose(f) == 0);

    CHECK(genesis_cheats_load(dir, NULL, NULL) == 1);
    genesis_cheats_set_enabled(0, 1);
    CHECK(genesis_cheats_save() == 1);
    char *after = slurp(db);
    CHECK(after && strstr(after, "cheat0_enable = true\n"));
    free(after);

    char real_db[1300];
    snprintf(real_db, sizeof real_db, "%s/real.cht", dir);
    remove(real_db);
    CHECK(rename(db, real_db) == 0);
#ifdef _WIN32
    char full[1400];
    CHECK(GetFullPathNameA(real_db, sizeof full, full, NULL));
    int linked = CreateSymbolicLinkA(db, full, 0x2 /* ALLOW_UNPRIVILEGED_CREATE */) != 0;
#else
    int linked = symlink("../real.cht", db) == 0;
#endif
    if (linked) {
        genesis_cheats_set_enabled(0, 0);
        CHECK(genesis_cheats_save() == 1);
#ifdef _WIN32
        CHECK(GetFileAttributesA(db) & FILE_ATTRIBUTE_REPARSE_POINT);
#else
        struct stat st;
        CHECK(lstat(db, &st) == 0 && S_ISLNK(st.st_mode));
#endif
        after = slurp(real_db);
        CHECK(after && strstr(after, "cheat0_enable = false\n"));
        free(after);
    } else printf("the link case was skipped: this account cannot create symbolic links\n");
    CHECK(remove(db) == 0);
    remove(real_db);
    printf("cheats_save_path: all cases passed\n");
    return 0;
}
