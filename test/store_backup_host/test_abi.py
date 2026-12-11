"""Exercise actual ABI mutation ordering and remote path gate with synthetic files."""
from pathlib import Path
import subprocess,tempfile,os,shlex
r=Path(__file__).resolve().parents[2];a=(r/'src/kernel/abi.c').read_text();net=(r/'src/net/remote.c').read_text()
def section(s,start,end):return s[s.index(start):s.index(end,s.index(start))]
parts=section(a,'static int a_fs_open(','static int64_t a_fs_read(')+section(a,'static int64_t a_fs_write(','static int a_fs_sync(')+section(a,'static int a_fs_rename(','static int a_fs_mkdir(')
remote=section(net,'static int card_ok(','static void path_err(')
pre=r'''
#define main backup_logic_test_main
#include "test_store_backup.c"
#undef main
#define PROG_MAX_FDS 2
typedef unsigned char BYTE;
#define FA_CREATE_ALWAYS 8
#define FA_OPEN_ALWAYS 16
struct prog_fd {FIL f;int d,used,dir;uint32_t root,oflags;char path[300];};
struct prog {struct prog_fd fds[2];int card_gone;};
static struct prog app;
static struct prog *P(void){return &app;}
static int mkpath(struct prog *p,uint32_t root,const char *path,char *out,size_t cap,int write){(void)p;(void)root;(void)write;snprintf(out,cap,"1:/system/%s",path);return 0;}
static struct prog_fd *fd_get(struct prog *p,int fd){return fd>=0&&fd<2&&p->fds[fd].used?&p->fds[fd]:0;}
static int map_fr(FRESULT r){return r?PIN_E_IO:0;}
static FRESULT f_opendir(int *d,const char *p){(void)d;(void)p;return FR_DISK_ERR;}
static FRESULT f_truncate(FIL *f){f->node->size=f->pos;return FR_OK;}
static FRESULT f_lseek(FIL *f,unsigned n){f->pos=n;return FR_OK;}
#define f_size(f) ((f)->node->size)
#define f_tell(f) ((f)->pos)
typedef uint64_t FSIZE_t;
#define card_state_t int
#define CARD_READY 1
#define CARD_FOREIGN 2
#define CARD_NEWER 3
static int storage_state(void){return CARD_READY;}
static int migration_busy(void){return 0;}
static int sys_ok(void){return 1;}
static int remote_sysdrive_number(void){return 1;}
'''
# Remote f_stat resolves each LFN alias, including an intermediate directory.
remote=remote.replace('f_stat(out, &fi)','alias_stat(out, &fi)')
alias=r'''
static FRESULT alias_stat(const char *p,FILINFO *f){
 memset(f,0,sizeof *f);
 if(!strcmp(p,"1:/system/STOREM~1")) {memcpy(f->fname,"store-migration-backup",23);return FR_OK;}
 if(!strcmp(p,"0:/pinstant/ACCOUN~1.JSO")){memcpy(f->fname,"account.json",13);return FR_OK;}
 return f_stat(p,f);
}
'''
post=r'''
int main(void){
 backup_logic_test_main();
 fresh();fail_write=1;assert(a_fs_open(PIN_ROOT_SYSTEM,"stores.json.pin-tmp",PIN_O_WRITE|PIN_O_CREATE|PIN_O_TRUNC)==PIN_E_IO);intact();assert(!find(sources[1]));
 fresh();put(sources[1],"replacement");fail_write=1;assert(a_fs_rename(PIN_ROOT_SYSTEM,"stores.json.pin-tmp","stores.json")==PIN_E_IO);intact();assert(find(sources[1]));
 fresh();fail_write=1;assert(a_fs_remove(PIN_ROOT_SYSTEM,"stores.json")==PIN_E_IO);intact();
 fresh();memset(&app,0,sizeof app);app.fds[0].used=1;memcpy(app.fds[0].path,sources[0],strlen(sources[0])+1);assert(f_open(&app.fds[0].f,sources[0],FA_WRITE)==FR_OK);
 fail_write=1;assert(a_fs_write(0,"new",3)==PIN_E_IO);intact();
 app.fds[0].oflags=PIN_O_WRITE;assert(a_fs_seek(0,4096,PIN_SEEK_SET)==PIN_E_IO);intact();
 app.fds[0].oflags=PIN_O_CREATE;assert(a_fs_seek(0,4096,PIN_SEEK_SET)==PIN_E_IO);intact();
 fresh();int fd=a_fs_open(PIN_ROOT_SYSTEM,"stores.json",PIN_O_WRITE|PIN_O_TRUNC);assert(fd>=0);assert(find(sources[0])->size==0);assert(find(copies[0])->size==strlen("[{fake-account-opaque}]"));
 char out[300];assert(map_path("sys:/system/store-migration-backup/complete.bin",out,sizeof out)==-3);
 assert(map_path("sys:/system/STOREM~1/system-stores.bin",out,sizeof out)==-3);
 assert(map_path("card:/pinstant/ACCOUN~1.JSO",out,sizeof out)==-3);
 assert(map_path("card:/pinstant/account.json.pin-tmp",out,sizeof out)==-3);
 assert(map_path("sys:/system/stores.json.bak. ",out,sizeof out)==-3);
 assert(map_path("sys:/system/../store-migration-backup",out,sizeof out)==-1);
 assert(!map_path("card:/pinstant/games/example/game.elf",out,sizeof out));
 puts("store ABI: backup precedes open/truncate/restored-write/extend/rename/unlink; remote aliases/card/traversal refused");
}
'''
with tempfile.TemporaryDirectory(prefix='store-guard-')as d:
 c=Path(d)/'test.c';exe=Path(d)/'test.exe';c.write_text(pre+parts+alias+remote+post)
 subprocess.run([os.environ.get('CC','clang')]+shlex.split(os.environ.get('STORE_TEST_FLAGS',''))+['-std=c11','-DSTORE_BACKUP_HOST','-Wall','-Wextra','-Werror','-Wno-unused-function','-Isrc/kernel','-Itest/store_backup_host',str(c),'-o',str(exe)],cwd=r,check=True)
 subprocess.run([str(exe)],check=True)
