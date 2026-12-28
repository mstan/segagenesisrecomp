/* A state slot that is a symbolic link is stored through the link, never over
 * it. Drives the production host_state.h writer (as host_state_test.c does)
 * against a slot path in a temporary folder and a link target in a sibling
 * folder. No ROM. POSIX only: on Windows it exits 77 (skipped).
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
 * Every case runs with the writer thread and with the synchronous fallback,
 * and no case may leave a temporary file in either folder. */
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
int main(void) { puts("host_state_link: skipped (POSIX symbolic links only)"); return 77; }
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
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
static char slot[600],other[600],swap_to[700];
static int swap_armed,swap_from_link;
static void swap_slot(void)
{
    if(!swap_armed)return;
    swap_armed=0;
    struct stat st;
    CHECK(lstat(slot,&st)==0&&(swap_from_link?S_ISLNK(st.st_mode):S_ISREG(st.st_mode)));   /* what the store saw */
    CHECK(!unlink(slot)&&!symlink(swap_to,slot));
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

static char root[512],real_state[700],absent[700],second[700];
static void set_guest(uint8_t value) { memset(adapter,value,sizeof adapter);memset(g_ram,value,sizeof g_ram);machine=value; }
static void check_guest(uint8_t value) {
    CHECK(adapter[0]==value&&adapter[15]==value&&g_ram[0]==value&&g_ram[65535]==value&&machine==value);
}
static int save(void) { return host_state_save_now(slot) && host_state_collect(1); }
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
    CHECK(argc==2);CHECK(!SDL_Init(SDL_INIT_TIMER));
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
#endif
