/* app_config_store_test -- a settings save on every platform: the first one
 * creates settings.ini, the next one replaces it, and neither leaves its
 * temporary file. Off Windows fchmod always fails here, as on a file system
 * without modes (exFAT, the Switch's SD card). */
#include "app_config.h"
#include "input_map.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#undef fchmod
int app_config_test_fchmod(int fd, mode_t mode) { (void)fd; (void)mode; errno = ENOSYS; return -1; }
#endif

#define CHECK(c) do {if(!(c)){fprintf(stderr,"line %d: %s\n",__LINE__,#c);return 1;}}while(0)
InputMap g_input_map;
void launcher_binds_set_zapper(int mouse_enabled, int crosshair) { (void)mouse_enabled; (void)crosshair; }
const char *input_button_name(GenesisButton b) {
    static const char *names[] = {"Up","Down","Left","Right","A","B","C","Start","X","Y","Z","Mode"};
    return names[b];
}

/* Entries named `<path>.tmp.*`. */
static int leaked(const char *path)
{
    int n = 0;
#ifdef _WIN32
    char pattern[600];
    WIN32_FIND_DATAA e;
    snprintf(pattern, sizeof pattern, "%s.tmp.*", path);
    HANDLE h = FindFirstFileA(pattern, &e);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do ++n; while (FindNextFileA(h, &e));
    FindClose(h);
#else
    char dir[512], prefix[256];
    const char *slash = strrchr(path, '/');
    snprintf(dir, sizeof dir, "%.*s", slash ? (int)(slash - path) + 1 : 1, slash ? path : ".");
    snprintf(prefix, sizeof prefix, "%s.tmp.", slash ? slash + 1 : path);
    DIR *d = opendir(dir);
    if (!d) return -1;
    for (struct dirent *e; (e = readdir(d)); ) n += !strncmp(e->d_name, prefix, strlen(prefix));
    closedir(d);
#endif
    return n;
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    const char *path = argv[1];
    remove(path);
    app_config_defaults();
    g_app_config.volume = 41;
    CHECK(app_config_save(path) && !leaked(path));
    g_app_config.volume = 73;
    CHECK(app_config_save(path) && !leaked(path));
    g_app_config.volume = 0;
    CHECK(app_config_load(path) && g_app_config.volume == 73);
    remove(path);
    puts("app_config_store: a first save and a replacing save OK");
    return 0;
}
