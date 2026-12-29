/* cheats_save_faults.h -- forced into cheats_save_test's sources (-include) so
 * the test can make runner/cheats.c see a read that stops part-way, a failed
 * fclose, or a link that cannot be resolved. Unarmed, each hook is the plain
 * call. Test-only; nothing in the runner includes this. */
#ifndef CHEATS_SAVE_FAULTS_H
#define CHEATS_SAVE_FAULTS_H
#include <stdio.h>
#include <stdlib.h>

/* After this many lines fgets reports a read error (-1: never). */
extern int cheats_fault_read_after;
/* 1: the next fclose of a stream opened for reading reports failure. */
extern int cheats_fault_fclose;
/* 1: realpath fails. */
extern int cheats_fault_realpath;

char *cheats_test_fgets(char *s, int n, FILE *f);
int cheats_test_ferror(FILE *f);
int cheats_test_fclose(FILE *f);
char *cheats_test_realpath(const char *path, char *resolved);

#define fgets cheats_test_fgets
#define ferror cheats_test_ferror
#define fclose cheats_test_fclose
#define realpath cheats_test_realpath
#endif
