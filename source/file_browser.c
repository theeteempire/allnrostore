#define _POSIX_C_SOURCE 200809L
#include "file_browser.h"
#include "path_safe.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
bool fb_component(const char* x) {
    if(!x||!path_safe_relative(x)||strchr(x,'/')||!strcmp(x,".")) return false;
    size_t n=strlen(x);
    return n && x[n-1]!='.' && x[n-1]!=' ';
}
static bool relative_ok(const char* x) {
    if (!x || !*x) return true;
    const char* p=x;
    while (*p) {
        const char* slash=strchr(p,'/');
        size_t n=slash?(size_t)(slash-p):strlen(p);
        if(n==0||n>255)return false;
        char part[256];memcpy(part,p,n);part[n]=0;
        if(!fb_component(part))return false;
        if(!slash)return true;
        p=slash+1;if(!*p)return false;
    }
    return true;
}
bool fb_join(char* out,size_t cap,const char* root,const char* rel) {
    if(!root||!*root||!relative_ok(rel))return false;
    int n=snprintf(out,cap,"%s%s%s",root,root[strlen(root)-1]=='/'?"":"/",rel?rel:"");
    return n>=0&&(size_t)n<cap;
}
static bool within(const char* p,const char* base) {
    size_t n=strlen(base);
    return !strncasecmp(p,base,n)&&(p[n]==0||p[n]=='/');
}
bool fb_writable(const char* rel) {
    if(!rel||!relative_ok(rel))return false;
    if(within(rel,"allnrostore/files"))return strcasecmp(rel,"allnrostore/files")!=0;
    if(!within(rel,"switch")||!strcasecmp(rel,"switch"))return false;
    static const char* blocked[]={"switch/allnrostore","switch/brewstore","switch/sw2store","switch/ounceshell","switch/sw2transfer","switch/shortcuts.txt","switch/allnrostore.nro","switch/sw2store.nro","switch/brewstore.nro","switch/ounceshell.nro","switch/sw2transfer.nro"};
    for(size_t i=0;i<sizeof blocked/sizeof blocked[0];i++)if(within(rel,blocked[i])) return false;
    return true;
}
static int cmp(const void* a,const void* b) {
    const FbEntry *x=a,*y=b;
    if(x->dir!=y->dir)return x->dir?-1:1;
    return strcasecmp(x->name,y->name);
}
int fb_scan(FileBrowser* f,const char* root) {
    char dir[FB_PATH*2];if(!fb_join(dir,sizeof dir,root,f->relative))return -1;
    DIR* d=opendir(dir);if(!d)return -1;
    f->count=0;f->truncated=false;
    struct dirent* e;
    while((e=readdir(d))) {
        if(!fb_component(e->d_name))continue;
        if(f->count==FB_MAX){f->truncated=true;break;}
        char path[FB_PATH*2+256];int n=snprintf(path,sizeof path,"%s/%s",dir,e->d_name);
        struct stat st;
        if(n<0||(size_t)n>=sizeof path||lstat(path,&st)!=0||(!S_ISREG(st.st_mode)&&!S_ISDIR(st.st_mode)))continue;
        FbEntry* row=&f->entries[f->count++];snprintf(row->name,sizeof row->name,"%s",e->d_name);
        row->dir=S_ISDIR(st.st_mode);row->size=row->dir?0:(uint64_t)st.st_size;
    }
    closedir(d);qsort(f->entries,f->count,sizeof f->entries[0],cmp);return 0;
}
static bool relative_child(const FileBrowser* f,const char* name,char* rel,size_t cap) {
    if(!fb_component(name))return false;
    int n=snprintf(rel,cap,"%s%s%s",f->relative,f->relative[0]?"/":"",name);
    return n>=0&&(size_t)n<cap;
}
static int change(FileBrowser* f,const char* root,const char* rel) {
    char old[FB_PATH];snprintf(old,sizeof old,"%s",f->relative);
    snprintf(f->relative,sizeof f->relative,"%s",rel);
    if(fb_scan(f,root)==0)return 0;
    snprintf(f->relative,sizeof f->relative,"%s",old);return -1;
}
int fb_enter(FileBrowser* f,const char* root,size_t i) {
    char rel[FB_PATH];if(i>=f->count||!f->entries[i].dir||!relative_child(f,f->entries[i].name,rel,sizeof rel))return -1;
    return change(f,root,rel);
}
int fb_parent(FileBrowser* f,const char* root) {
    char rel[FB_PATH];snprintf(rel,sizeof rel,"%s",f->relative);
    char* slash=strrchr(rel,'/');if(slash)*slash=0;else rel[0]=0;
    return change(f,root,rel);
}
static bool writable_child(const FileBrowser* f,const char* root,const char* name,char* path,size_t cap) {
    char rel[FB_PATH];
    return relative_child(f,name,rel,sizeof rel)&&fb_writable(rel)&&fb_join(path,cap,root,rel);
}
int fb_mkdir(const FileBrowser* f,const char* root,const char* name) {
    char p[FB_PATH*2];if(!writable_child(f,root,name,p,sizeof p))return -1;
    return mkdir(p,0777);
}
int fb_rename(const FileBrowser* f,const char* root,size_t i,const char* name) {
    char a[FB_PATH*2],b[FB_PATH*2];struct stat st;
    if(i>=f->count||!writable_child(f,root,f->entries[i].name,a,sizeof a)||!writable_child(f,root,name,b,sizeof b)||
       lstat(a,&st)!=0||(!S_ISREG(st.st_mode)&&!S_ISDIR(st.st_mode)))return -1;
    if(lstat(b,&st)==0||errno!=ENOENT)return -1; /* never overwrite */
    return rename(a,b);
}
int fb_copy(const FileBrowser* f,const char* root,size_t i,const char* name) {
    char a[FB_PATH*2],b[FB_PATH*2];struct stat st;
    if(i>=f->count||f->entries[i].dir||!writable_child(f,root,f->entries[i].name,a,sizeof a)||!writable_child(f,root,name,b,sizeof b)||
       lstat(a,&st)!=0||!S_ISREG(st.st_mode)||st.st_size<0||(uint64_t)st.st_size>64ULL*1024*1024)return -1;
    struct stat dest; if(lstat(b,&dest)==0||errno!=ENOENT)return -1;
    char tmp[FB_PATH*2+32];int n=snprintf(tmp,sizeof tmp,"%s.allnro-partial",b);
    if(n<0||(size_t)n>=sizeof tmp)return -1;
    FILE* in=fopen(a,"rb");if(!in)return -1;
    int fd=open(tmp,O_WRONLY|O_CREAT|O_EXCL,0666);if(fd<0){fclose(in);return -1;}
    FILE* out=fdopen(fd,"wb");if(!out){close(fd);remove(tmp);fclose(in);return -1;}
    unsigned char* buf=malloc(128*1024);bool ok=buf!=NULL;uint64_t copied=0;
    if(buf){size_t n;while((n=fread(buf,1,128*1024,in))!=0){if(fwrite(buf,1,n,out)!=n){ok=false;break;}copied+=n;if(copied>(uint64_t)st.st_size){ok=false;break;}}}
    if(ferror(in)||copied!=(uint64_t)st.st_size)ok=false;
    free(buf);fclose(in);if(fflush(out)!=0)ok=false;if(fclose(out)!=0)ok=false;
    if(!ok||lstat(b,&dest)==0||errno!=ENOENT||rename(tmp,b)!=0){remove(tmp);return -1;}return 0;
}
