#include "host_atomic_file.h"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include <stdlib.h>
#include <string.h>
#include <recomp_persistence/atomic_file.h>
int genesis_atomic_file_store(const char *path, const void *data, size_t size) {
    return recomp_atomic_file_store(path, data, size);
}
char *genesis_native_path_to_utf8(const char *path) {
#ifdef _WIN32
    /* The callers' narrow paths come from GetModuleFileNameA and argv, which stay in the ANSI code page
     * even after SetFileApisToOEM(); only the CRT's fopen follows the file-API mode. */
    UINT cp = CP_ACP;
    int wn = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    wchar_t *w = wn > 0 ? malloc((size_t)wn * sizeof *w) : NULL;
    char *utf8 = NULL;
    if (w && MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, path, -1, w, wn)) {
        int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, NULL, 0, NULL, NULL);
        utf8 = n > 0 ? malloc((size_t)n) : NULL;
        if (utf8 && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, utf8, n, NULL, NULL)) {
            free(utf8);
            utf8 = NULL;
        }
    }
    free(w);
    return utf8;
#else
    size_t n = strlen(path) + 1;
    char *copy = malloc(n);
    if (copy) memcpy(copy, path, n);
    return copy;
#endif
}
