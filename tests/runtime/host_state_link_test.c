/* A state slot that is a symbolic link is stored through the link, never over
 * it. Drives the production host_state.h writer (as host_state_test.c does)
 * against a slot path in a temporary folder and a link target in a sibling
 * folder. No ROM. The cases below run on POSIX; Windows runs its own set
 * (after them).
 *
 *   plain          a plain slot is written and loads (baseline);
 *   working        slot -> other/real.state: real.state gets the state, the
 *                  slot is still the same link, and the state loads through it;
 *   dangling       slot -> other/absent.state: the store fails, the link is
 *                  unchanged and no file is created in either folder;
 *   loop           slot -> slot: the store fails, the link is unchanged;
 *   swap_working, swap_dangling
 *                  a plain slot is replaced by a link (to another state, or to
 *                  nothing) while the store is in progress: after the store
 *                  looked at the slot and before its rename (injected from the
 *                  capture, which runs between the two). The store fails, the
 *                  link and its target are unchanged. A link made between the
 *                  last check and the rename is not covered;
 *   retarget       slot -> other/real.state is pointed at other/second.state
 *                  during the capture: the store fails, both targets keep
 *                  their contents and the slot is the new link.
 *
 * Windows (symbolic links need administrator rights or developer mode; it
 * exits 77, skipped, when CreateSymbolicLinkW is not allowed):
 *   plain, working, dangling
 *                  as above;
 *   working_utf8   slot -> other\caf\u00e9.state (e acute): as working. The
 *                  resolved target is UTF-8; read in a non-UTF-8 ANSI code
 *                  page by the narrow calls it would be stored as
 *                  other\caf\u00c3\u00a9.state while the save reports
 *                  success, so that name must not appear either.
 *
 * Every case runs with the writer thread and with the synchronous fallback,
 * and no case may leave a temporary file in either folder. */
#define SDL_MAIN_HANDLED
#if defined(_WIN32) && !defined(_WIN32_WINNT)
/* Included first, a prebuilt SDL2's SDL_config_windows.h pulls in winsdkver.h,
 * which then sets Windows Server 2003 (no FILE_ATTRIBUTE_TAG_INFO). */
#define _WIN32_WINNT 0x0601
#endif
#include "../../runner/sdl_compat.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <wchar.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include "../../runner/game_spec.h"
#include "../../runner/state_crc.h"
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"FAIL line %d (%s): %s\n",__LINE__,g_case,#x); exit(1); } } while(0)
#define RECOMP_LAUNCHER 0
uint8_t g_ram[65536],g_rom[0x400000];
static const char *g_case="setup";
static uint32_t s_original_rom_crc;
static int s_original_rom_identity_valid;
static uint8_t adapter[16];
static uint32_t machine=17,glue=23,fm=29,psg=31;
static void runner_notice(const char *m) { (void)m; }
static int genesis_replay_playing(void) { return 0; }
static void genesis_local_states_save_finished(const char *path,int ok) { (void)path;(void)ok; }
static size_t state_size(void) { return sizeof adapter; }
static int state_save(void *p,size_t n) { memcpy(p,adapter,n);return 1; }
static int state_load(const void *p,size_t n,int apply) {
    if(n!=sizeof adapter)return 0;
    if(apply)memcpy(adapter,p,n);
    return 1;
}
const GameSpec g_game_spec={
    .display_name="Link test",
    .state_build_id="test-build",
    .expected_rom_size=sizeof g_rom,
    .state_size=state_size,
    .state_save=state_save,
    .state_load=state_load,
    .resume_main_loop_pc=0x1000
};
static const struct { uint32_t game_mode_addr; } g_game_layout={0};
static uint32_t rom_crc32(const uint8_t *p,size_t n) { return ~genesis_state_crc32_update(UINT32_MAX,p,n); }

/* swap: replace the slot with a link to swap_to while the state is captured
 * (swap_from_link: the slot was a link already, else a plain file). */
static char slot[600];
static int swap_armed;
#ifndef _WIN32
static char other[600],swap_to[700];
static int swap_from_link;
#endif
static void swap_slot(void)
{
    if(!swap_armed)return;
    swap_armed=0;
#ifdef _WIN32
    CHECK(!"no swap case on Windows");
#else
    struct stat st;
    CHECK(lstat(slot,&st)==0&&(swap_from_link?S_ISLNK(st.st_mode):S_ISREG(st.st_mode)));   /* what the store saw */
    CHECK(!unlink(slot)&&!symlink(swap_to,slot));
#endif
}
static void glue_save_state(FILE *f) { (void)fwrite(&glue,sizeof glue,1,f); }
static void glue_load_state(FILE *f) { (void)fread(&glue,sizeof glue,1,f); }
static int machine_save_state(FILE *f) { swap_slot();return fwrite(&machine,sizeof machine,1,f)==1; }
static int machine_load_state(FILE *f) { return fread(&machine,sizeof machine,1,f)==1; }
static int ym2612_save_state(FILE *f) { uint32_t n=sizeof fm;return fwrite(&n,sizeof n,1,f)==1&&fwrite(&fm,sizeof fm,1,f)==1; }
static int ym2612_load_state(FILE *f) { uint32_t n;return fread(&n,sizeof n,1,f)==1&&n==sizeof fm&&fread(&fm,sizeof fm,1,f)==1; }
static int psg_save_state(FILE *f) { return fwrite(&psg,sizeof psg,1,f)==1; }
static int psg_load_state(FILE *f) { return fread(&psg,sizeof psg,1,f)==1; }
static void glue_state_boundary_request(int b) { (void)b; }
static int glue_state_boundary_ready(void) { return 1; }
static uint8_t glue_peek8(uint32_t p) { return g_ram[p&65535]; }
static void glue_restart_game_fiber(uint32_t pc) { (void)pc; }
static void audio_discard_playback(void) {}

static int fail_thread;
static SDL_Thread *test_create_thread(SDL_ThreadFunction fn,const char *name,void *p) {
    return fail_thread?NULL:SDL_CreateThread(fn,name,p);
}
#undef SDL_CreateThread
#define SDL_CreateThread test_create_thread
#include "../../runner/host_state.h"
#undef SDL_CreateThread

static void set_guest(uint8_t value) { memset(adapter,value,sizeof adapter);memset(g_ram,value,sizeof g_ram);machine=value; }
static void check_guest(uint8_t value) {
    CHECK(adapter[0]==value&&adapter[15]==value&&g_ram[0]==value&&g_ram[65535]==value&&machine==value);
}
static int save(void) { return host_state_save_now(slot) && host_state_collect(1); }
#ifndef _WIN32
static char root[512],real_state[700],absent[700],second[700];
static void write_text(const char *path,const char *text) {
    FILE *f=fopen(path,"wb");CHECK(f&&fputs(text,f)!=EOF&&!fclose(f));
}
static int holds_text(const char *path,const char *text) {
    char got[64]={0};FILE *f=fopen(path,"rb");if(!f)return 0;
    size_t n=fread(got,1,sizeof got-1,f);fclose(f);return n==strlen(text)&&!memcmp(got,text,n);
}
static int is_link_to(const char *path,const char *to) {
    char got[700];ssize_t n=readlink(path,got,sizeof got-1);
    if(n<0)return 0;got[n]=0;return !strcmp(got,to);
}
static int entries(const char *dir) {   /* every name but . and .., and no temporary file */
    DIR *d=opendir(dir);CHECK(d);int n=0;struct dirent *e;
    while((e=readdir(d))) {
        if(!strcmp(e->d_name,".")||!strcmp(e->d_name,".."))continue;
        if(strstr(e->d_name,".tmp"))fprintf(stderr,"left behind: %s/%s\n",dir,e->d_name),n+=1000;
        ++n;
    }
    closedir(d);return n;
}
static void reset(void) {
    unlink(slot);unlink(real_state);unlink(absent);unlink(second);
    CHECK(entries(root)==1&&entries(other)==0);   /* root holds only `other` */
}

static void run_cases(void)
{
    g_case="plain";reset();
    set_guest(1);CHECK(save());
    struct stat st;CHECK(lstat(slot,&st)==0&&S_ISREG(st.st_mode));
    set_guest(9);CHECK(host_state_load(slot));check_guest(1);
    CHECK(entries(root)==2&&entries(other)==0);

    g_case="working";reset();
    write_text(real_state,"OLD");CHECK(!symlink(real_state,slot));
    set_guest(2);CHECK(save());
    CHECK(is_link_to(slot,real_state));CHECK(!holds_text(real_state,"OLD"));
    set_guest(9);CHECK(host_state_load(slot));check_guest(2);
    set_guest(9);CHECK(host_state_load(real_state));check_guest(2);
    CHECK(entries(root)==2&&entries(other)==1);

    g_case="dangling";reset();
    CHECK(!symlink(absent,slot));
    set_guest(3);CHECK(!save());
    CHECK(is_link_to(slot,absent));CHECK(lstat(absent,&st)!=0);
    CHECK(entries(root)==2&&entries(other)==0);

    g_case="loop";reset();
    CHECK(!symlink(slot,slot));
    set_guest(4);CHECK(!save());
    CHECK(is_link_to(slot,slot));CHECK(entries(root)==2&&entries(other)==0);

    g_case="swap_working";reset();
    write_text(slot,"PLAIN");write_text(real_state,"OLD");
    strcpy(swap_to,real_state);swap_armed=1;
    set_guest(5);CHECK(!save());CHECK(!swap_armed);
    CHECK(is_link_to(slot,real_state));CHECK(holds_text(real_state,"OLD"));
    CHECK(entries(root)==2&&entries(other)==1);

    g_case="swap_dangling";reset();
    write_text(slot,"PLAIN");
    strcpy(swap_to,absent);swap_armed=1;
    set_guest(6);CHECK(!save());CHECK(!swap_armed);
    CHECK(is_link_to(slot,absent));CHECK(lstat(absent,&st)!=0);
    CHECK(entries(root)==2&&entries(other)==0);

    g_case="retarget";reset();
    write_text(real_state,"OLD");write_text(second,"SECOND");CHECK(!symlink(real_state,slot));
    strcpy(swap_to,second);swap_from_link=1;swap_armed=1;
    set_guest(7);CHECK(!save());CHECK(!swap_armed);swap_from_link=0;
    CHECK(is_link_to(slot,second));CHECK(holds_text(real_state,"OLD"));CHECK(holds_text(second,"SECOND"));
    CHECK(entries(root)==2&&entries(other)==2);
    reset();
}

int main(int argc,char **argv)
{
    CHECK(argc==2);CHECK(!GENESIS_SDL_RC(SDL_Init(GENESIS_SDL_INIT_TIMER)));
    s_original_rom_crc=rom_crc32(g_rom,sizeof g_rom);s_original_rom_identity_valid=1;
    char base[400];CHECK(snprintf(base,sizeof base,"%s/host-state-link-XXXXXX",argv[1])<(int)sizeof base);
    CHECK(mkdtemp(base));
    char *canonical=realpath(base,NULL);CHECK(canonical&&strlen(canonical)<sizeof root);
    strcpy(root,canonical);free(canonical);
    snprintf(slot,sizeof slot,"%s/slot.state",root);
    snprintf(other,sizeof other,"%s/other",root);CHECK(!mkdir(other,0700));
    snprintf(real_state,sizeof real_state,"%s/real.state",other);
    snprintf(absent,sizeof absent,"%s/absent.state",other);
    snprintf(second,sizeof second,"%s/second.state",other);
    run_cases();
    fail_thread=1;run_cases();fail_thread=0;
    CHECK(!rmdir(other)&&!rmdir(root));
    SDL_Quit();
    puts("host_state_link PASS: plain, working, dangling, loop, swap_working, swap_dangling, retarget (thread and synchronous)");
    return 0;
}
#else
/* Windows. The slot and its folders are ASCII (the slot goes through the narrow calls, as the runner passes it);
 * only a link target's name is not. Files are made and checked with the wide calls. */
static wchar_t wroot[400],wother[420],wslot[440],wreal[460],wutf8[460],wmangled[460],wabsent[460];
static void wpath(wchar_t *out,size_t cap,const wchar_t *dir,const wchar_t *name) {
    CHECK(_snwprintf(out,cap,L"%ls\\%ls",dir,name)>0&&wcslen(out)<cap-1);
}
static void write_text(const wchar_t *path,const char *text) {
    FILE *f=_wfopen(path,L"wb");CHECK(f&&fputs(text,f)!=EOF&&!fclose(f));
}
static int holds_text(const wchar_t *path,const char *text) {
    char got[64]={0};FILE *f=_wfopen(path,L"rb");if(!f)return 0;
    size_t n=fread(got,1,sizeof got-1,f);fclose(f);return n==strlen(text)&&!memcmp(got,text,n);
}
static int exists(const wchar_t *path) { return GetFileAttributesW(path)!=INVALID_FILE_ATTRIBUTES; }
static int plain_file(const wchar_t *path) {
    DWORD a=GetFileAttributesW(path);
    return a!=INVALID_FILE_ATTRIBUTES&&!(a&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY));
}
static int reparse_point(const wchar_t *path) {
    DWORD a=GetFileAttributesW(path);
    return a!=INVALID_FILE_ATTRIBUTES&&(a&FILE_ATTRIBUTE_REPARSE_POINT);
}
static int make_link(const wchar_t *from,const wchar_t *to) {
    return CreateSymbolicLinkW(from,to,SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)!=0;
}
/* 1 when path is a symbolic link whose real file is to (both must exist). */
static int is_link_to(const wchar_t *path,const wchar_t *to) {
    if(!reparse_point(path))return 0;
    wchar_t a[600],b[600];HANDLE h;DWORD na=0,nb=0;
    h=CreateFileW(path,FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,OPEN_EXISTING,0,NULL);
    if(h!=INVALID_HANDLE_VALUE){na=GetFinalPathNameByHandleW(h,a,600,FILE_NAME_NORMALIZED);CloseHandle(h);}
    h=CreateFileW(to,FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,OPEN_EXISTING,0,NULL);
    if(h!=INVALID_HANDLE_VALUE){nb=GetFinalPathNameByHandleW(h,b,600,FILE_NAME_NORMALIZED);CloseHandle(h);}
    return na&&na<600&&nb&&nb<600&&!wcscmp(a,b);
}
static int entries(const wchar_t *dir) {   /* every name but . and .., and no temporary file */
    wchar_t pattern[480];wpath(pattern,480,dir,L"*");
    WIN32_FIND_DATAW e;HANDLE d=FindFirstFileW(pattern,&e);CHECK(d!=INVALID_HANDLE_VALUE);int n=0;
    do {
        if(!wcscmp(e.cFileName,L".")||!wcscmp(e.cFileName,L".."))continue;
        if(wcsstr(e.cFileName,L".tmp"))fprintf(stderr,"left behind: %ls\\%ls\n",dir,e.cFileName),n+=1000;
        ++n;
    } while(FindNextFileW(d,&e));
    FindClose(d);return n;
}
static void reset(void) {
    DeleteFileW(wslot);DeleteFileW(wreal);DeleteFileW(wutf8);DeleteFileW(wmangled);DeleteFileW(wabsent);
    CHECK(entries(wroot)==1&&entries(wother)==0);   /* root holds only `other` */
}
static void run_cases(void)
{
    g_case="plain";reset();
    set_guest(1);CHECK(save());CHECK(plain_file(wslot));
    set_guest(9);CHECK(host_state_load(slot));check_guest(1);
    CHECK(entries(wroot)==2&&entries(wother)==0);

    g_case="working";reset();
    write_text(wreal,"OLD");CHECK(make_link(wslot,wreal));
    set_guest(2);CHECK(save());
    CHECK(is_link_to(wslot,wreal));CHECK(!holds_text(wreal,"OLD"));
    set_guest(9);CHECK(host_state_load(slot));check_guest(2);
    CHECK(entries(wroot)==2&&entries(wother)==1);

    g_case="dangling";reset();
    CHECK(make_link(wslot,wabsent));
    set_guest(3);CHECK(!save());
    CHECK(reparse_point(wslot));CHECK(!exists(wabsent));
    CHECK(entries(wroot)==2&&entries(wother)==0);

    g_case="working_utf8";reset();
    write_text(wutf8,"OLD");CHECK(make_link(wslot,wutf8));
    set_guest(4);CHECK(save());
    CHECK(!exists(wmangled));
    CHECK(is_link_to(wslot,wutf8));CHECK(!holds_text(wutf8,"OLD"));
    set_guest(9);CHECK(host_state_load(slot));check_guest(4);
    CHECK(entries(wroot)==2&&entries(wother)==1);
    reset();
}
int main(int argc,char **argv)
{
    CHECK(argc==2);CHECK(!GENESIS_SDL_RC(SDL_Init(GENESIS_SDL_INIT_TIMER)));
    s_original_rom_crc=rom_crc32(g_rom,sizeof g_rom);s_original_rom_identity_valid=1;
    for(const char *c=argv[1];*c;++c)CHECK((unsigned char)*c<0x80);   /* the slot path stays ASCII */
    CHECK(snprintf(slot,sizeof slot,"%s\\host-state-link-%lu",argv[1],(unsigned long)GetCurrentProcessId())<(int)sizeof slot-16);
    CHECK(MultiByteToWideChar(CP_ACP,0,slot,-1,wroot,400)>0);
    CHECK(CreateDirectoryW(wroot,NULL));
    wpath(wother,420,wroot,L"other");CHECK(CreateDirectoryW(wother,NULL));
    strcat(slot,"\\slot.state");wpath(wslot,440,wroot,L"slot.state");
    wpath(wreal,460,wother,L"real.state");wpath(wabsent,460,wother,L"absent.state");
    wpath(wutf8,460,wother,L"caf\u00e9.state");
    wpath(wmangled,460,wother,L"caf\u00c3\u00a9.state");   /* the UTF-8 bytes C3 A9 read as code page 1252 */
    write_text(wreal,"probe");
    if(!make_link(wslot,wreal)) {
        DWORD e=GetLastError();DeleteFileW(wreal);RemoveDirectoryW(wother);RemoveDirectoryW(wroot);
        printf("host_state_link: skipped (CreateSymbolicLinkW failed, error %lu: needs administrator or developer mode)\n",
               (unsigned long)e);
        return 77;
    }
    DeleteFileW(wslot);DeleteFileW(wreal);
    run_cases();
    fail_thread=1;run_cases();fail_thread=0;
    CHECK(RemoveDirectoryW(wother)&&RemoveDirectoryW(wroot));
    SDL_Quit();
    printf("host_state_link PASS: plain, working, dangling, working_utf8 (thread and synchronous; ANSI code page %u)\n",
           GetACP());
    return 0;
}
#endif
