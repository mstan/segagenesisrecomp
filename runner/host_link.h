#ifndef GENESIS_HOST_LINK_H
#define GENESIS_HOST_LINK_H
/* A battery save or a state slot may be a symbolic link (a cloud-sync, Syncthing or SD-card copy). Renaming a
 * temporary file over its path would replace the link with a plain file, so the writers resolve the last path
 * component first and store beside the real target. Included by main.c (runner_sram_store) and host_state.h. */
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
/* 1 when the handle (opened with FILE_FLAG_OPEN_REPARSE_POINT, then closed here) is a symbolic link or junction, or
 * its reparse tag cannot be read; 0 when the open failed (absent or not openable: fopen or the store decides, as
 * before) or another kind of file (cloud-files placeholders included). */
static inline int host_link_win_handle_linked(HANDLE h)
{
    if (h == INVALID_HANDLE_VALUE) return 0;
    FILE_ATTRIBUTE_TAG_INFO ti;
    int linked = !GetFileInformationByHandleEx(h, FileAttributeTagInfo, &ti, sizeof ti) ||
                 ((ti.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                  (ti.ReparseTag == IO_REPARSE_TAG_SYMLINK || ti.ReparseTag == IO_REPARSE_TAG_MOUNT_POINT));
    CloseHandle(h);
    return linked;
}
/* As host_link_win_handle_linked, for a path in the ANSI code page (as fopen takes it). */
static inline int host_link_win_linked(const char *path)
{
    return host_link_win_handle_linked(
        CreateFileA(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                    OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL));
}
/* As host_link_win_linked, for a UTF-16 path. */
static inline int host_link_win_linked_wide(const wchar_t *path)
{
    return host_link_win_handle_linked(
        CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                    OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL));
}
/* A UTF-8 path (as host_link_win_target returns it) in UTF-16, which the caller frees; NULL when it is not valid
 * UTF-8 or memory runs out. The narrow calls (fopen, MoveFileExA) would read it in the ANSI code page. */
static inline wchar_t *host_link_win_wide(const char *utf8)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
    wchar_t *wide = n > 0 ? malloc((size_t)n * sizeof *wide) : NULL;
    if (wide && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, wide, n)) {
        free(wide);
        wide = NULL;
    }
    return wide;
}
/* The real file a link leads to, in UTF-8 as the atomic store takes it; NULL when it cannot be reached. */
static inline char *host_link_win_target(const char *path)
{
    HANDLE h = CreateFileA(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    char *real = NULL;
    DWORD cap = GetFinalPathNameByHandleW(h, NULL, 0, FILE_NAME_NORMALIZED);
    wchar_t *wide = cap ? malloc(cap * sizeof *wide) : NULL;
    DWORD n = wide ? GetFinalPathNameByHandleW(h, wide, cap, FILE_NAME_NORMALIZED) : 0;
    if (n && n < cap) {
        int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, NULL, 0, NULL, NULL);
        real = bytes ? malloc((size_t)bytes) : NULL;
        if (real && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, real, bytes, NULL, NULL)) {
            free(real);
            real = NULL;
        }
    }
    free(wide);
    CloseHandle(h);
    return real;
}
#else
#include <sys/stat.h>
#endif
/* 1 when path itself is a link now (POSIX lstat; Windows as host_link_win_linked). */
static inline int host_link_present(const char *path)
{
#ifdef _WIN32
    return host_link_win_linked(path);
#else
    struct stat lst;
    return lstat(path, &lst) == 0 && S_ISLNK(lst.st_mode);
#endif
}
/* Where a store to path goes. 1: *real is NULL (not a link: store at path) or the link's real target, which the
 * caller frees. 0: path is a link whose target cannot be reached (dangling, looping or unreadable; POSIX sets
 * errno); nothing may be stored, so the link stays as it is. Only the last path component counts. */
static inline int host_link_target(const char *path, char **real)
{
    *real = NULL;
    if (!host_link_present(path)) return 1;
#ifdef _WIN32
    *real = host_link_win_target(path);
#else
    *real = realpath(path, NULL);
#endif
    return *real != NULL;
}
#endif
