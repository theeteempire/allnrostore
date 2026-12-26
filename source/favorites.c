#include "favorites.h"
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>
#include <unistd.h>
static bool valid(const char* s) {
    if (!s || !*s || strlen(s) >= FAVORITES_NAME) return false;
    for (; *s; ++s) if ((unsigned char)*s < 32 || (unsigned char)*s == 127) return false;
    return true;
}
bool favorites_has(const Favorites* f, const char* name) {
    for (unsigned i=0;i<f->count;i++) if (!strcmp(f->names[i],name)) return true;
    return false;
}
bool favorites_load(Favorites* f,const char* path) {
    FILE* fp=fopen(path,"rb");
    if (!fp) return errno==ENOENT;
    Favorites* next=calloc(1,sizeof *next);
    if (!next) { fclose(fp); return false; }
    char line[FAVORITES_NAME+2]; bool ok=true;
    while (fgets(line,sizeof line,fp)) {
        size_t n=strlen(line);
        if (!n || line[n-1]!='\n') {ok=false;break;}
        line[--n]=0;
        if (!valid(line)||next->count==FAVORITES_MAX||favorites_has(next,line)) {ok=false;break;}
        strcpy(next->names[next->count++],line);
    }
    if(ferror(fp)) ok=false;
    fclose(fp);
    if(ok) *f=*next;
    free(next); return ok;
}
bool favorites_toggle(Favorites* f,const char* path,const char* name) {
    if(!valid(name)) return false;
    Favorites* next=malloc(sizeof *next);
    if(!next) return false;
    *next=*f;
    unsigned i=0; while(i<next->count && strcmp(next->names[i],name)) i++;
    if(i<next->count) {if(i+1<next->count) memmove(next->names[i],next->names[i+1],(next->count-i-1)*FAVORITES_NAME);next->count--;}
    else if(next->count<FAVORITES_MAX) strcpy(next->names[next->count++],name);
    else {free(next);return false;}
    bool ok=favorites_save(next,path);
    if(ok)*f=*next;
    free(next);return ok;
}
bool favorites_save(const Favorites* f,const char* path) {
    if(!f||f->count>FAVORITES_MAX)return false;
    for(unsigned i=0;i<f->count;i++) {
        if(!valid(f->names[i]))return false;
        for(unsigned j=0;j<i;j++)if(!strcmp(f->names[i],f->names[j]))return false;
    }
    char tmp[1024];
    int n=snprintf(tmp,sizeof tmp,"%s.tmp",path);
    if(n<0||(size_t)n>=sizeof tmp)return false;
    FILE* fp=fopen(tmp,"wb");
    if(!fp)return false;
    bool ok=true;
    for(unsigned i=0;i<f->count;i++)if(fprintf(fp,"%s\n",f->names[i])<0)ok=false;
    if(fflush(fp)!=0)ok=false;
    if(fclose(fp)!=0)ok=false;
    if(ok&&rename(tmp,path)==0)return true;
    remove(tmp);return false;
}
