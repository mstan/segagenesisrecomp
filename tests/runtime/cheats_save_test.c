/* cheats_save_test -- genesis_cheats_save stores a cheat file whole: a save
 * that fails part-way (a file-size limit, as on a full disk) returns 0 and
 * leaves the file byte for byte as it was; a later save stores the switch;
 * entries the file gave no enable line get one; a cheat file that is a
 * symbolic link stays a link and its target is updated. A read that stops
 * part-way, a failed fclose of the read, and a link that cannot be resolved
 * each fail the save and leave the file (and the link) as they were. No ROM;
 * files in the directory given on the command line only. POSIX (the failures
 * are injected with RLIMIT_FSIZE and the hooks of cheats_save_faults.h). */
#include "cheats.h"

#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

/* cheats_save_faults.h is forced into this file too: the hooks below call the
 * real functions. */
#undef fgets
#undef ferror
#undef fclose
#undef realpath
int cheats_fault_read_after = -1, cheats_fault_fclose, cheats_fault_realpath;
static FILE *s_read_failed;
char *cheats_test_fgets(char *s, int n, FILE *f)
{
    if (cheats_fault_read_after == 0) { s_read_failed = f; return NULL; }
    if (cheats_fault_read_after > 0) cheats_fault_read_after--;
    return fgets(s, n, f);
}
int cheats_test_ferror(FILE *f) { return ferror(f) || f == s_read_failed; }
int cheats_test_fclose(FILE *f)
{
    if (f == s_read_failed) s_read_failed = NULL;
    int r = fclose(f);
    if (cheats_fault_fclose) { cheats_fault_fclose = 0; return EOF; }
    return r;
}
char *cheats_test_realpath(const char *path, char *resolved)
{
    if (cheats_fault_realpath) { errno = EIO; return NULL; }
    return realpath(path, resolved);
}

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

static char *slurp(const char *path, long *size)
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
    if (size) *size = n;
    return b;
}

static int entries(const char *dir)
{
    DIR *d = opendir(dir);
    int n = 0;
    if (!d) return -1;
    for (struct dirent *e; (e = readdir(d));)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) n++;
    closedir(d);
    return n;
}

/* A database file with `count` entries, each with an enable line. */
static int write_db(const char *path, int count)
{
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    fprintf(f, "cheats = %d\n", count);
    for (int i = 0; i < count; ++i)
        fprintf(f, "cheat%d_desc = \"Cheat number %d with a long description\"\n"
                   "cheat%d_code = \"FF%04X:01\"\ncheat%d_enable = false\n", i, i, i, i * 2, i);
    return fclose(f) == 0;
}

/* Sets the soft file-size limit; *old (when given) gets the one it replaces. */
static int set_fsize_limit(rlim_t soft, rlim_t *old)
{
    struct rlimit rl;
    if (getrlimit(RLIMIT_FSIZE, &rl)) return 0;
    if (old) *old = rl.rlim_cur;
    rl.rlim_cur = soft;
    return setrlimit(RLIMIT_FSIZE, &rl) == 0;
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: cheats_save_test DIR\n"); return 2; }
    char root[900], dir[1000], cdir[1100], db[1200], custom[1200], real_dir[1100], real_db[1200];
    snprintf(root, sizeof root, "%s", argv[1]);
    mkdir(root, 0755);
    snprintf(dir, sizeof dir, "%s/plain/", root);
    snprintf(cdir, sizeof cdir, "%scheats", dir);
    mkdir(dir, 0755);
    CHECK(mkdir(cdir, 0755) == 0 || errno == EEXIST);
    snprintf(db, sizeof db, "%s/game.cht", cdir);
    snprintf(custom, sizeof custom, "%s/game.custom.cht", cdir);
    CHECK(write_db(db, 200));
    /* A custom file whose entry has no enable line yet. */
    FILE *f = fopen(custom, "wb");
    CHECK(f);
    fprintf(f, "cheats = 1\ncheat0_desc = \"Mine\"\ncheat0_code = \"FF0100:02\"");
    CHECK(fclose(f) == 0);

    CHECK(genesis_cheats_load(dir, NULL, NULL) == 201);
    long before_size = 0;
    char *before = slurp(db, &before_size);
    CHECK(before && before_size > 8192);
    int files = entries(cdir);

    /* 1. A save that fails part-way leaves the file as it was. */
    genesis_cheats_set_enabled(0, 1);
    signal(SIGXFSZ, SIG_IGN);
    rlim_t inherited;
    CHECK(set_fsize_limit((rlim_t)(before_size / 2), &inherited));
    CHECK(genesis_cheats_save() == 0);
    CHECK(set_fsize_limit(inherited, NULL));   /* the inherited limit, which may be finite */
    long after_size = 0;
    char *after = slurp(db, &after_size);
    CHECK(after && after_size == before_size && memcmp(after, before, (size_t)before_size) == 0);
    CHECK(entries(cdir) == files);   /* no temporary file left behind */
    free(after);

    /* 2. The next save stores the switch; every other line is kept. */
    CHECK(genesis_cheats_save() == 1);
    after = slurp(db, &after_size);
    CHECK(after && after_size == before_size - 1);   /* "false" -> "true" on one line */
    CHECK(strstr(after, "cheat0_enable = true\n") && strstr(after, "cheat1_enable = false\n"));
    CHECK(strstr(after, "cheat199_code = \"FF018E:01\"\ncheat199_enable = false\n"));
    CHECK(entries(cdir) == files);
    free(after);

    /* 3. An entry with no enable line gets one, after a line break. */
    genesis_cheats_set_enabled(200, 1);
    CHECK(genesis_cheats_save() == 1);
    after = slurp(custom, NULL);
    CHECK(after && !strcmp(after, "cheats = 1\ncheat0_desc = \"Mine\"\ncheat0_code = \"FF0100:02\"\n"
                                  "cheat0_enable = true\n"));
    free(after);
    free(before);

    /* 5. A read that stops part-way (after 100 of 601 lines) fails the save;
     * the partial text is not stored. The next save stores the switch. */
    before = slurp(db, &before_size);
    CHECK(before);
    genesis_cheats_set_enabled(1, 1);
    cheats_fault_read_after = 100;
    CHECK(genesis_cheats_save() == 0);
    cheats_fault_read_after = -1;
    after = slurp(db, &after_size);
    CHECK(after && after_size == before_size && memcmp(after, before, (size_t)before_size) == 0);
    free(after);
    CHECK(genesis_cheats_save() == 1);
    after = slurp(db, NULL);
    CHECK(after && strstr(after, "cheat1_enable = true\n") && strstr(after, "cheat199_enable = false\n"));
    free(after);
    free(before);

    /* 6. A failed fclose of the read fails the save too. */
    before = slurp(db, &before_size);
    CHECK(before);
    genesis_cheats_set_enabled(2, 1);
    cheats_fault_fclose = 1;
    CHECK(genesis_cheats_save() == 0);
    after = slurp(db, &after_size);
    CHECK(after && after_size == before_size && memcmp(after, before, (size_t)before_size) == 0);
    free(after);
    CHECK(genesis_cheats_save() == 1);
    after = slurp(db, NULL);
    CHECK(after && strstr(after, "cheat2_enable = true\n"));
    free(after);
    free(before);
    CHECK(entries(cdir) == files);

    /* 4. A cheat file that is a symbolic link stays a link; its target changes. */
    snprintf(real_dir, sizeof real_dir, "%s/real", root);
    snprintf(real_db, sizeof real_db, "%s/game.cht", real_dir);
    mkdir(real_dir, 0755);
    CHECK(write_db(real_db, 4));
    snprintf(dir, sizeof dir, "%s/linked/", root);
    snprintf(cdir, sizeof cdir, "%scheats", dir);
    snprintf(db, sizeof db, "%s/game.cht", cdir);
    mkdir(dir, 0755);
    CHECK(mkdir(cdir, 0755) == 0 || errno == EEXIST);
    unlink(db);
    CHECK(symlink(real_db, db) == 0);
    CHECK(genesis_cheats_load(dir, NULL, NULL) == 4);
    genesis_cheats_set_enabled(3, 1);
    CHECK(genesis_cheats_save() == 1);
    struct stat st;
    CHECK(lstat(db, &st) == 0 && S_ISLNK(st.st_mode));
    after = slurp(real_db, NULL);
    CHECK(after && strstr(after, "cheat3_enable = true\n") && strstr(after, "cheat2_enable = false\n"));
    free(after);
    CHECK(entries(real_dir) == 1);

    /* 7. A link that cannot be resolved at save time is refused: nothing is
     * stored at the link's own path, so the link and its target stay. */
    before = slurp(real_db, &before_size);
    CHECK(before);
    genesis_cheats_set_enabled(2, 1);
    cheats_fault_realpath = 1;
    CHECK(genesis_cheats_save() == 0);
    cheats_fault_realpath = 0;
    CHECK(lstat(db, &st) == 0 && S_ISLNK(st.st_mode));
    after = slurp(real_db, &after_size);
    CHECK(after && after_size == before_size && memcmp(after, before, (size_t)before_size) == 0);
    free(after);
    free(before);
    CHECK(genesis_cheats_save() == 1);
    CHECK(lstat(db, &st) == 0 && S_ISLNK(st.st_mode));
    after = slurp(real_db, NULL);
    CHECK(after && strstr(after, "cheat2_enable = true\n"));
    free(after);

    printf("cheats_save: all cases passed\n");
    return 0;
}
