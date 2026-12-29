#ifndef GENESIS_HOST_ATOMIC_FILE_H
#define GENESIS_HOST_ATOMIC_FILE_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* UTF-8 path; exclusive same-directory temporary, commit then atomic replace.
 * Failure preserves the prior destination. Concurrent independent writers
 * have disjoint temporaries. NULL data is permitted only for zero bytes. */
int genesis_atomic_file_store(const char *, const void *, size_t);
/* A path in the runner's narrow encoding (what fopen and the Windows A
 * functions take: the ANSI code page) as UTF-8, for the store above. A new
 * malloc'd string the caller frees; NULL when out of memory or the path does
 * not convert. Elsewhere narrow paths are already UTF-8: a copy. */
char *genesis_native_path_to_utf8(const char *);
#ifdef __cplusplus
}
#endif
#endif
