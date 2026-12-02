#ifndef GENESIS_RUNTIME_PATHS_H
#define GENESIS_RUNTIME_PATHS_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#else
#include <unistd.h>
#endif

/* Paths are relative to the program, independent of the settings/work directory.
 * No build-machine source directory is compiled into the program. */
static inline int genesis_executable_directory(char *out, size_t capacity)
{
    if (!out || capacity < 2) return 0;
#ifdef _WIN32
    DWORD length = GetModuleFileNameA(NULL, out, (DWORD)capacity);
    if (!length || length >= capacity) return 0;
#elif defined(__APPLE__)
    uint32_t length = (uint32_t)capacity;
    if (_NSGetExecutablePath(out, &length)) return 0;
#else
    ssize_t length = readlink("/proc/self/exe", out, capacity - 1);
    if (length <= 0 || (size_t)length >= capacity - 1) return 0;
    out[length] = 0;
#endif
    char *slash = strrchr(out, '/'), *backslash = strrchr(out, '\\');
    char *end = slash && (!backslash || slash > backslash) ? slash : backslash;
    if (!end) return 0;
    if (end == out) end[1] = 0; else *end = 0;
    return 1;
}
#endif
