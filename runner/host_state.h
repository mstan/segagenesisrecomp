/* Included by main.c after its machine state declarations. Opt-in envelope;
 * existing games continue to use their unchanged GROWNS2 path. Raw machine
 * payloads are private to this exact source/compiler/architecture fingerprint. */
#include "host_link.h"
enum { HOST_STATE_SECTIONS=6, HOST_STATE_LIMIT=32*1024*1024 };
extern uint8_t g_ram[65536];
extern uint8_t g_rom[0x400000];
static Uint32 host_state_notice_until;
static void host_state_notice(const char *message)
{
    runner_notice(message);   /* Local change: on the picture too */
#if RECOMP_LAUNCHER
    if (s_runtime_ui.window) {
        char title[256]; snprintf(title,sizeof title,"%s - %s",g_game_spec.display_name,message);
        SDL_SetWindowTitle(s_runtime_ui.window,title); host_state_notice_until=SDL_GetTicks()+5000;
    }
#endif
}
typedef struct HostStateHeader {
    char magic[8], build[65];
    uint32_t rom, bytes, crc, section[HOST_STATE_SECTIONS];
} HostStateHeader;
static int host_machine_write(FILE *f,HostStateHeader *h)
{
    long at=ftell(f),end;
    glue_save_state(f); end=ftell(f); h->section[1]=(uint32_t)(end-at); at=end;
    if (fwrite(g_ram,1,65536,f)!=65536) return 0;
    h->section[2]=65536; at=ftell(f);
    if (!machine_save_state(f)) return 0;
    end=ftell(f); h->section[3]=(uint32_t)(end-at); at=end;
    if (!ym2612_save_state(f)) return 0;
    end=ftell(f); h->section[4]=(uint32_t)(end-at); at=end;
    if (!psg_save_state(f)) return 0;
    end=ftell(f); h->section[5]=(uint32_t)(end-at);
    return end>=0 && !ferror(f);
}
static int host_machine_read(FILE *f)
{
    glue_load_state(f);
    return fread(g_ram,1,65536,f)==65536 && machine_load_state(f) &&
        ym2612_load_state(f) && psg_load_state(f) && !ferror(f);
}
typedef struct HostStateWrite {
    FILE *file;
    HostStateHeader header;
    char temporary[640],path[512],target[512]; /* target: path, or the real file a linked slot leads to */
#ifdef _WIN32
    /* A linked slot's target (and the temporary beside it) in UTF-16: host_link_win_target returns UTF-8, which
     * the narrow calls would read in the ANSI code page. NULL for a plain slot, which keeps the narrow calls. */
    wchar_t *wide_temporary,*wide_target;
#endif
    Uint64 timing[6];
    SDL_Thread *thread;
    SDL_atomic_t done;
    int ok;
} HostStateWrite;
static HostStateWrite *host_state_writer;
static int host_state_target_linked(const HostStateWrite *w)
{
#ifdef _WIN32
    if(w->wide_target)return host_link_win_linked_wide(w->wide_target);
#endif
    return host_link_present(w->target);
}
static void host_state_remove_temporary(const HostStateWrite *w)
{
#ifdef _WIN32
    if(w->wide_temporary) { (void)_wremove(w->wide_temporary); return; }
#endif
    remove(w->temporary);
}

/* The worker owns only an immutable captured file/header, never live guest,
 * renderer or audio data. Flush/checksum/atomic commit may block on storage. */
static int host_state_write_finish(void *context)
{
    HostStateWrite *w=context;
    FILE *f=w->file; HostStateHeader *h=&w->header;
    int ok=!fseek(f,sizeof *h,SEEK_SET) && genesis_state_crc32_file(f,h->bytes,&h->crc);
    ok=ok && !fseek(f,0,SEEK_SET) && fwrite(h,sizeof *h,1,f)==1 && !fflush(f);
    w->timing[3]=SDL_GetPerformanceCounter();
    if(fclose(f))ok=0;
    w->timing[4]=SDL_GetPerformanceCounter();
    /* A slot that became a link, or a linked slot that now leads elsewhere, after
     * host_state_save_now resolved it is not stored: the store fails and a later save resolves the
     * slot again. A change made between this check and the rename is still missed (no portable
     * rename refuses a link destination). */
    char *now=NULL;
    if(ok && (host_state_target_linked(w) || !host_link_target(w->path,&now) ||
              strcmp(now?now:w->path,w->target))) {
        fprintf(stderr,"[SAVE] %s became a link or was pointed elsewhere during the save; nothing was renamed\n",w->path);
        ok=0;
    }
    free(now);
    if(ok) {
#ifdef _WIN32
        ok=(w->wide_target?MoveFileExW(w->wide_temporary,w->wide_target,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH):
            MoveFileExA(w->temporary,w->target,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))!=0;
#else
        ok=rename(w->temporary,w->target)==0;
#endif
    }
    if(!ok)host_state_remove_temporary(w); /* Only this request's unique temporary file. */
    w->timing[5]=SDL_GetPerformanceCounter();w->ok=ok;
    SDL_AtomicSet(&w->done,1);
    return 0;
}
static int host_state_collect(int wait)
{
    HostStateWrite *w=host_state_writer;
    if(!w)return 1;
    if(!wait && !SDL_AtomicGet(&w->done))return 0;
    if(w->thread)SDL_WaitThread(w->thread,NULL);
    int ok=w->ok;
    if(getenv("GENESIS_STATE_TIMING")) {
        double us=1e6/(double)SDL_GetPerformanceFrequency();
        fprintf(stderr,"[SAVE-TIMING] capture_us=%.1f serialize_us=%.1f checksum_us=%.1f close_us=%.1f commit_us=%.1f\n",
            (w->timing[1]-w->timing[0])*us,(w->timing[2]-w->timing[1])*us,
            (w->timing[3]-w->timing[2])*us,(w->timing[4]-w->timing[3])*us,(w->timing[5]-w->timing[4])*us);
    }
    fprintf(stderr,"[SAVE] %s %s\n",ok?"saved":"failed (previous state retained)",w->path);
    genesis_local_states_save_finished(w->path,ok);
    /* atexit also drains an explicit script exit; SDL may already be down. */
    if(SDL_WasInit(SDL_INIT_VIDEO))host_state_notice(ok?"State saved":"Save failed: previous state retained");
#ifdef _WIN32
    free(w->wide_temporary);free(w->wide_target);
#endif
    free(w);host_state_writer=NULL;return ok;
}
static void host_state_shutdown(void) { (void)host_state_collect(1); }
static int host_state_save_now(const char *path)
{
    Uint64 timing[3]={SDL_GetPerformanceCounter(),0,0};
    HostStateHeader h={0};
    memcpy(h.magic,"GRHOST2",8);
    if (!g_game_spec.state_build_id || strlen(g_game_spec.state_build_id)>=sizeof h.build) return 0;
    strcpy(h.build,g_game_spec.state_build_id);
    if (!s_original_rom_identity_valid) return 0;
    h.rom=s_original_rom_crc;
    size_t size=g_game_spec.state_size();
    if (!size || size>HOST_STATE_LIMIT) return 0;
    uint8_t *host=malloc(size); if (!host) return 0;
    int ok=g_game_spec.state_save(host,size);
    timing[1]=SDL_GetPerformanceCounter();
    if (!ok) { free(host); host_state_notice("Save failed: wait for supported gameplay"); fprintf(stderr,"[SAVE] The game adapter cannot save in its current mode.\n"); return 0; }
    /* A slot that is a symbolic link is stored at its real target (the temporary beside it, so the
     * rename stays on one file system and the link survives); a link whose target cannot be reached
     * refuses this save, so nothing replaces the link. Only the last path component counts. */
    char *real=NULL,target[512];
    if (!host_link_target(path,&real) || strlen(real?real:path)>=sizeof target) {
        fprintf(stderr,"[SAVE] %s is a link whose target %s; not saved, the link stays as it is\n",path,
                real?"has too long a path":"cannot be reached");
        free(host); free(real);
        return 0;
    }
#ifdef _WIN32
    const int linked=real!=NULL;
#endif
    strcpy(target,real?real:path); free(real);
    char tmp[640]; snprintf(tmp,sizeof tmp,"%s.tmp.%llu",target,(unsigned long long)SDL_GetPerformanceCounter());
#ifdef _WIN32
    /* The resolved target is UTF-8: the temporary, the re-check, the rename and the clean-up use UTF-16 for it,
     * never the ANSI code page. A target that cannot be converted refuses the save. */
    wchar_t *wide_tmp=NULL,*wide_target=NULL;
    if (linked && (!(wide_tmp=host_link_win_wide(tmp)) || !(wide_target=host_link_win_wide(target)))) {
        fprintf(stderr,"[SAVE] %s is a link whose target path cannot be converted; not saved, the link stays as it is\n",path);
        free(wide_tmp); free(host);
        return 0;
    }
    FILE *f=wide_tmp?_wfopen(wide_tmp,L"w+b"):fopen(tmp,"w+b");
    if (!f) { free(wide_tmp); free(wide_target); free(host); return 0; }
#else
    FILE *f=fopen(tmp,"w+b");
    if (!f) { free(host); return 0; }
#endif
    h.section[0]=(uint32_t)size;
    ok=fwrite(&h,sizeof h,1,f)==1 && fwrite(host,1,size,f)==size && host_machine_write(f,&h);
    timing[2]=SDL_GetPerformanceCounter();
    free(host);
    long end=ftell(f);
    if (end<(long)sizeof h || end-(long)sizeof h>HOST_STATE_LIMIT) ok=0;
    if (ok) h.bytes=(uint32_t)(end-sizeof h);
    HostStateWrite *w=ok?calloc(1,sizeof *w):NULL;
#ifdef _WIN32
    if(!w) { fclose(f);if(wide_tmp)(void)_wremove(wide_tmp);else remove(tmp);free(wide_tmp);free(wide_target);
             host_state_notice("Save failed: previous state retained");return 0; }
    w->wide_temporary=wide_tmp;w->wide_target=wide_target;
#else
    if(!w) { fclose(f);remove(tmp);host_state_notice("Save failed: previous state retained");return 0; }
#endif
    w->file=f;w->header=h;
    memcpy(w->timing,timing,sizeof timing);
    strcpy(w->temporary,tmp);strcpy(w->path,path);strcpy(w->target,target);
    host_state_writer=w;
    static int shutdown_registered;
    if(!shutdown_registered){atexit(host_state_shutdown);shutdown_registered=1;}
    w->thread=SDL_CreateThread(host_state_write_finish,"state-writer",w);
    if(!w->thread) { host_state_write_finish(w);return host_state_collect(1); }
    host_state_notice("Saving state...");
    return 1;
}
static char host_state_pending[512];
static unsigned host_state_pending_frames;
static int host_state_save(const char *path)
{
    /* Recorded accepted saves must not become busy rejections merely because
     * uncapped playback reaches the next request before storage catches up.
     * Draining here advances no guest tick or mutable simulation state. */
    host_state_collect(genesis_replay_playing());
    if(host_state_writer){host_state_notice("Save already in progress");return 0;}
    if (strlen(path)>=sizeof host_state_pending || *host_state_pending) return 0;
    strcpy(host_state_pending,path); host_state_pending_frames=0;
    glue_state_boundary_request(1);
    fprintf(stderr,"[SAVE] queued for the next completed gameplay tick: %s\n",path);
    host_state_notice("Saving at next gameplay tick...");
    return 1;
}
static void host_state_tick(void)
{
    host_state_collect(0);
#if RECOMP_LAUNCHER
    if (host_state_notice_until && (Sint32)(SDL_GetTicks()-host_state_notice_until)>=0) {
        if (s_runtime_ui.window) SDL_SetWindowTitle(s_runtime_ui.window,g_game_spec.display_name);
        host_state_notice_until=0;
    }
#endif
    /* Rewind snapshots include scheduler flags, whereas the save queue is
     * process-local. Reconcile both directions: an old requested bit must
     * not park a later level without a capture to release it, and a live
     * capture must remain armed after restoring an earlier clear bit. */
    glue_state_boundary_request(*host_state_pending!=0);
    if (!*host_state_pending) return;
    if (glue_state_boundary_ready()) {
        if(!host_state_save_now(host_state_pending)) {
            genesis_local_states_save_finished(host_state_pending,0);
            host_state_notice("Save failed: previous state retained");
        }
    } else if (++host_state_pending_frames<120) return;
    else { host_state_notice("Save unavailable in the current game mode");
        genesis_local_states_save_finished(host_state_pending,0);
        fprintf(stderr,"[SAVE] no resumable game boundary; previous state retained.\n"); }
    host_state_pending[0]=0; glue_state_boundary_request(0);
}
static int host_state_load(const char *path)
{
    if(*host_state_pending) {
        host_state_notice("Save capture pending: load after confirmation");
        fprintf(stderr,"[LOAD] rejected: save capture still pending; previous slot not loaded.\n");return 0;
    }
    if(!host_state_collect(1)) {
        host_state_notice("Latest save failed: previous state retained");return 0;
    }
    glue_state_boundary_request(0);
    HostStateHeader h={0},expected={0};
    FILE *f=fopen(path,"rb"),*backup=NULL,*staged=NULL;
    uint8_t *body=NULL; int ok=0;
    if (!f) goto done;
    if (fread(&h,sizeof h,1,f)!=1 || memcmp(h.magic,"GRHOST2",8) ||
        !g_game_spec.state_build_id || h.build[64] || strcmp(h.build,g_game_spec.state_build_id) ||
        !s_original_rom_identity_valid || h.rom!=s_original_rom_crc ||
        !h.bytes || h.bytes>HOST_STATE_LIMIT || h.section[0]!=g_game_spec.state_size()) goto done;
    uint64_t total=0; for (unsigned i=0;i<HOST_STATE_SECTIONS;++i) total+=h.section[i];
    if (total!=h.bytes) goto done;
    body=malloc(h.bytes); if (!body) goto done;
    if (fread(body,1,h.bytes,f)!=h.bytes || fgetc(f)!=EOF || ferror(f) ||
        rom_crc32(body,h.bytes)!=h.crc || !g_game_spec.state_load(body,h.section[0],0)) goto done;
    /* Check every fixed section and the opaque FM length BEFORE mutating RAM,
     * CPU, audio or host simulation. Also retain a rollback for I/O failures. */
    backup=tmpfile(); staged=tmpfile(); if (!backup || !staged) goto done;
    if (!host_machine_write(backup,&expected)) goto done;
    size_t fm_at=0;
    for (unsigned i=1;i<HOST_STATE_SECTIONS;++i) {
        if (h.section[i]!=expected.section[i]) goto done;
        if (i<4) fm_at+=h.section[i];
    }
    uint32_t fm_size=0,old_fm_size=0;
    memcpy(&fm_size,body+h.section[0]+fm_at,sizeof fm_size);
    if (fseek(backup,(long)fm_at,SEEK_SET) || fread(&old_fm_size,sizeof old_fm_size,1,backup)!=1 || fm_size!=old_fm_size) goto done;
    if (fwrite(body+h.section[0],1,h.bytes-h.section[0],staged)!=h.bytes-h.section[0] || fflush(staged)) goto done;
    rewind(staged);
    if (!host_machine_read(staged)) { rewind(backup); host_machine_read(backup); goto done; }
    uint8_t mode=g_game_layout.game_mode_addr?glue_peek8(g_game_layout.game_mode_addr):0u;
    uint32_t pc=0;
    if (!game_spec_resolve_save_resume_pc(
            &g_game_spec,g_game_layout.game_mode_addr!=0,mode,&pc)) {
        fprintf(stderr,"[LOAD] unsupported restored game mode $%02X; state cannot resume safely\n",mode);
        rewind(backup);
        host_machine_read(backup);
        goto done;
    }
    /* apply cannot fail after successful preflight; game adapters own no disk
     * writes and cannot select a serialized filesystem path. */
    ok=g_game_spec.state_load(body,h.section[0],1);
    if (!ok) { rewind(backup); host_machine_read(backup); goto done; }
    audio_discard_playback(); /* host payload restored deferred chip events */
    if (pc) glue_restart_game_fiber(pc);
done:
    if (f) fclose(f); if (backup) fclose(backup); if (staged) fclose(staged); free(body);
    fprintf(stderr,"[LOAD] %s %s\n",ok?"loaded":"rejected: missing, damaged, incompatible build or configuration",path);
    host_state_notice(ok?"State loaded":"Load rejected: file missing, damaged, or setup/build mismatch");
    return ok;
}
