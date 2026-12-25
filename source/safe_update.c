#include "safe_update.h"
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>
bool update_sha_valid(const char* s) {
    if(!s||strlen(s)!=64) return false;
    for(;*s;s++) if(!isxdigit((unsigned char)*s)) return false;
    return true;
}
bool update_url_allowed(const char* s) {
    const char* prefix="https://github.com/theeteempire/allnrostore/releases/download/";
    if(!s || strncmp(s,prefix,strlen(prefix))) return false;
    const char *p=s+strlen(prefix), *slash=strchr(p,'/');
    if(!slash || slash==p || strcmp(slash+1,"allnrostore.nro")) return false;
    for(;p<slash;p++) if(!isalnum((unsigned char)*p)&&*p!='.'&&*p!='-'&&*p!='_') return false;
    return true;
}
int update_swap(const char* target,const char* staged,const char* rollback,const char* hash,UpdateVerify verify) {
    struct stat st;
    if(!update_sha_valid(hash)||!verify(staged,hash)) return -1;
    if(stat(target,&st)!=0||!S_ISREG(st.st_mode)) return -2;
    if(stat(rollback,&st)==0||errno!=ENOENT) return -3;
    if(rename(target,rollback)!=0) return -4;
    if(rename(staged,target)!=0) return rename(rollback,target)==0 ? -5 : -6;
    if(!verify(target,hash)) {
        if(remove(target)!=0||rename(rollback,target)!=0) return -6;
        return -7;
    }
    return 0;
}
