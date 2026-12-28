/* settings.ini is rewritten as a whole: a save that fails part-way (full disk,
 * file-size limit, I/O error) must leave the previous file intact and leave no
 * temporary file behind. POSIX only: the failure is injected with RLIMIT_FSIZE. */
#include "app_config.h"
#include "game_video.h"
#include "input_map.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>

#define CHECK(c) do {if(!(c)){fprintf(stderr,"line %d: %s\n",__LINE__,#c);return 1;}}while(0)
InputMap g_input_map;
void launcher_binds_set_zapper(int mouse_enabled,int crosshair) {(void)mouse_enabled;(void)crosshair;}
const char *input_button_name(GenesisButton b) {
    static const char *names[]={"Up","Down","Left","Right","A","B","C","Start","X","Y","Z","Mode"};
    return names[b];
}
static long file_size(const char *p){struct stat st;return stat(p,&st)==0?(long)st.st_size:-1;}
/* Entries beside `path` named `<basename>.tmp.*`: the unique temporary files of a save.
 * The planted stale `<basename>.tmp` has no trailing dot and is not counted. */
static int leaked(const char *path)
{
    char dir[512],prefix[256];const char *slash=strrchr(path,'/');
    snprintf(dir,sizeof dir,"%.*s",slash?(int)(slash-path)+1:1,slash?path:".");
    snprintf(prefix,sizeof prefix,"%s.tmp.",slash?slash+1:path);
    DIR *d=opendir(dir);if(!d)return -1;
    int n=0;struct dirent *e;
    while((e=readdir(d)))if(!strncmp(e->d_name,prefix,strlen(prefix)))++n;
    closedir(d);return n;
}
static int limit_file_size(rlim_t n){struct rlimit r;r.rlim_cur=n;r.rlim_max=RLIM_INFINITY;return setrlimit(RLIMIT_FSIZE,&r);}
static int mode_of(const char *p){struct stat st;return stat(p,&st)==0?(int)(st.st_mode&07777):-1;}

int main(int argc,char **argv)
{
    CHECK(argc==2);
    char path[512],tmp[520],link[520],target[520];
    snprintf(path,sizeof path,"%s",argv[1]);snprintf(tmp,sizeof tmp,"%s.tmp",path);
    snprintf(link,sizeof link,"%s.link",path);snprintf(target,sizeof target,"%s.real",path);
    signal(SIGXFSZ,SIG_IGN); /* the over-limit write fails with EFBIG instead of killing the process */
    remove(path);remove(tmp);remove(link);remove(target);
    app_config_defaults();
    g_app_config.volume=37;
    CHECK(app_config_save(path));
    long good=file_size(path);CHECK(good>1000);
    CHECK(leaked(path)==0); /* a good save leaves no temporary file */
    FILE *f=fopen(path,"rb");CHECK(f);
    char *before=malloc((size_t)good);CHECK(before&&fread(before,1,(size_t)good,f)==(size_t)good);fclose(f);

    /* A save that runs out of room part-way reports failure and keeps the old file. */
    g_app_config.volume=99;
    if(limit_file_size((rlim_t)(good/2))!=0){perror("setrlimit(RLIMIT_FSIZE) could not inject the failure");return 1;}
    int saved=app_config_save(path);
    if(limit_file_size(RLIM_INFINITY)!=0){perror("setrlimit(RLIMIT_FSIZE) could not lift the limit");return 1;}
    CHECK(!saved);
    CHECK(file_size(path)==good);
    f=fopen(path,"rb");CHECK(f);
    char *after=malloc((size_t)good);CHECK(after&&fread(after,1,(size_t)good,f)==(size_t)good);fclose(f);
    CHECK(!memcmp(before,after,(size_t)good));
    CHECK(leaked(path)==0);
    app_config_defaults();CHECK(app_config_load(path)&&g_app_config.volume==37);

    /* The retry once room is back stores the new value. */
    g_app_config.volume=99;CHECK(app_config_save(path));CHECK(leaked(path)==0);
    app_config_defaults();CHECK(app_config_load(path)&&g_app_config.volume==99);

    /* A stale <path>.tmp (an older build, another process) is neither used nor removed. */
    f=fopen(tmp,"wb");CHECK(f);fputs("stale",f);fclose(f);
    g_app_config.volume=55;CHECK(app_config_save(path));
    char stale[8]={0};f=fopen(tmp,"rb");CHECK(f&&fread(stale,1,5,f)==5&&!strcmp(stale,"stale"));fclose(f);
    app_config_defaults();CHECK(app_config_load(path)&&g_app_config.volume==55);
    remove(tmp);

    /* Replacing the file keeps its mode. */
    CHECK(chmod(path,0640)==0);
    g_app_config.volume=56;CHECK(app_config_save(path));
    CHECK(mode_of(path)==0640);

    /* A new file gets the mode fopen would have given: 0666 minus the umask. */
    {mode_t um=umask(0);umask(um);
     remove(path);g_app_config.volume=57;CHECK(app_config_save(path));
     CHECK(mode_of(path)==(int)(0666&~um));CHECK(leaked(path)==0);}

    /* A settings.ini that is a link is written through, never replaced by a plain file. */
    CHECK(rename(path,target)==0);CHECK(symlink(target,link)==0);
    g_app_config.volume=12;CHECK(app_config_save(link));
    struct stat st;CHECK(lstat(link,&st)==0&&S_ISLNK(st.st_mode));
    app_config_defaults();CHECK(app_config_load(target)&&g_app_config.volume==12);
    CHECK(leaked(target)==0);
    remove(link);

    /* A link whose target does not exist yet is written through too (relative target). */
    const char *base=strrchr(target,'/');base=base?base+1:target;
    remove(target);CHECK(symlink(base,link)==0);
    g_app_config.volume=21;CHECK(app_config_save(link));
    CHECK(lstat(link,&st)==0&&S_ISLNK(st.st_mode));
    app_config_defaults();CHECK(app_config_load(target)&&g_app_config.volume==21);
    CHECK(leaked(target)==0);
    remove(link);remove(target);free(before);free(after);
    puts("PASS a failed or interrupted settings save keeps the previous file; the stale temporary file and the mode are kept; links, dangling ones too, are written through");
    return 0;
}
