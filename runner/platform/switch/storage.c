/* libnx rename does not replace an existing file. Supply the POSIX contract
 * expected by settings and native saves, retaining the old file until the
 * complete replacement succeeds and restoring it if the second move fails.
 * A process interrupted between moves is recovered on its next fopen. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <switch.h>
static Mutex s_storage_lock;
#define STORAGE_LOCK() mutexLock(&s_storage_lock)
#define STORAGE_UNLOCK() mutexUnlock(&s_storage_lock)

int __real_rename(const char *from,const char *to);
FILE *__real_fopen(const char *path,const char *mode);
const char *genesis_switch_nro_path(void);
static const char s_backup_suffix[]=".genesis-replace-backup";

static char *backup_path(const char *path)
{
    size_t size=strlen(path)+sizeof s_backup_suffix;
    char *out=malloc(size);
    if(out)snprintf(out,size,"%s%s",path,s_backup_suffix);
    return out;
}
/* libnx stat opens each regular file and asks for its size. Only the
 * directory entry type and mount are needed to decide how to rename. */
static FsFileSystem *file_device(const char *path)
{
    char resolved[FS_MAX_PATH];
    FsFileSystem *fs=NULL;
    FsDirEntryType type;
    if(fsdevTranslatePath(path,&fs,resolved) || !fs ||
       R_FAILED(fsFsGetEntryType(fs,resolved,&type)))return NULL;
    return type==FsDirEntryType_File ? fs : NULL;
}

/* Keep the first detailed failure per run, even if a later raw rename
 * fails too. Called with s_storage_lock held, so bypass the fopen wrapper. */
static void save_error(const char *stage,int failure,const char *target,int rollback)
{
    static int logged;
    int priority=!strcmp(stage,"rename") || !strcmp(stage,"cleanup") ? 1 : 2;
    if(logged>=priority)return;
    const char *nro=genesis_switch_nro_path();
    const char *slash=nro ? strrchr(nro,'/') : NULL;
    if(!slash)return;
    char log_path[FS_MAX_PATH];
    int n=snprintf(log_path,sizeof log_path,"%.*sswitch-save-error.log",(int)(slash-nro+1),nro);
    if(n<0 || (size_t)n>=sizeof log_path)return;
    const char *base=target;
    for(const char *p=target;*p;p++)if(*p=='/' || *p=='\\' || *p==':')base=p+1;
    const char *suffix=strstr(base,".tmp-");
    size_t len=strcspn(base,"\r\n");
    if(suffix && (size_t)(suffix-base)<len)len=(size_t)(suffix-base);
    if(len>80)len=80;
    FILE *log=__real_fopen(log_path,"wb");
    if(!log)return;
    int wrote=fprintf(log,"stage=%s errno=%d target=%.*s rollback_errno=%d\n",
                      stage,failure,(int)len,base,rollback);
    if(!fclose(log) && wrote>0)logged=priority;
}

int __wrap_rename(const char *from,const char *to)
{
    if(!from || !to){errno=EINVAL;return -1;}
    if(!strcmp(from,to)){struct stat info;return stat(from,&info);}
    STORAGE_LOCK();
    int result=-1,failure=0,rollback=0;
    const char *stage="rename";
    /* Some filesystem results become EIO rather than EEXIST in libnx.
     * Never ask it to overwrite a file or infer existence from errno. */
    FsFileSystem *fs=file_device(to);
    if(!fs || file_device(from)!=fs) {
        result=__real_rename(from,to);
        if(result)failure=errno;
        goto done;
    }
    stage="backup";
    char *backup=backup_path(to);
    if(!backup){failure=ENOMEM;goto done;}
    if(!strcasecmp(from,backup)){failure=EINVAL;free(backup);goto done;}
    /* An existing destination is a committed complete replacement. An older
     * backup can remain if its post-commit cleanup was interrupted. */
    if(file_device(backup) && remove(backup)){failure=errno;free(backup);goto done;}
    if(__real_rename(to,backup)){failure=errno;free(backup);goto done;}
    stage="publish";
    if(__real_rename(from,to)==0) {
        result=0;
        if(remove(backup))save_error("cleanup",errno,to,0);
    } else {
        failure=errno;
        if(__real_rename(backup,to))rollback=errno;
    }
    free(backup);
done:
    if(result)save_error(stage,failure,to,rollback);
    STORAGE_UNLOCK();
    if(result)errno=failure;
    return result;
}

FILE *__wrap_fopen(const char *path,const char *mode)
{
    if(!path || !mode){errno=EINVAL;return NULL;}
    STORAGE_LOCK();
    struct stat info;
    if(stat(path,&info) && errno==ENOENT) {
        char *backup=backup_path(path);
        if(backup) {
            if(file_device(backup)) {
                if(__real_rename(backup,path)) {
                    int failure=errno;
                    save_error("recover",failure,path,0);
                    free(backup);STORAGE_UNLOCK();errno=failure;return NULL;
                }
                fprintf(stderr,"[storage] recovered %s\n",path);
            }
            free(backup);
        }
    }
    FILE *file=__real_fopen(path,mode);
    int failure=errno;
    /* EEXIST is a normal collision. The writer retries with a fresh name. */
    if(!file && failure!=EEXIST && !strcmp(mode,"wbx") && strstr(path,".tmp-"))
        save_error("open-temp",failure,path,0);
    STORAGE_UNLOCK();
    if(!file)errno=failure;
    return file;
}
