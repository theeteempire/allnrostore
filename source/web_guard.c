#include "web_guard.h"
#include <ctype.h>
#include <string.h>
#include <stdio.h>
#include <arpa/inet.h>
static int equal_key(const char* a,const char* b,size_t n) {
    for(size_t i=0;i<n;i++) if(tolower((unsigned char)a[i])!=tolower((unsigned char)b[i])) return 0;
    return 1;
}
bool web_request_allowed(const char* headers,uint16_t port) {
    char host[64]="",origin[128]="",site[32]="";
    bool have_host=false,have_origin=false,have_site=false;
    const char* p=strstr(headers,"\r\n");
    if(!p) return false;
    p+=2;
    while(*p) {
        const char* e=strstr(p,"\r\n");
        if(!e) return false;
        if(e==p) break;
        const char* colon=memchr(p,':',(size_t)(e-p));
        if(!colon || *p==' ' || *p=='\t') return false;
        size_t k=(size_t)(colon-p);
        char* dest=NULL; size_t cap=0; bool* seen=NULL;
        if(k==4&&equal_key(p,"Host",k)) {dest=host;cap=sizeof host;seen=&have_host;}
        else if(k==6&&equal_key(p,"Origin",k)) {dest=origin;cap=sizeof origin;seen=&have_origin;}
        else if(k==14&&equal_key(p,"Sec-Fetch-Site",k)) {dest=site;cap=sizeof site;seen=&have_site;}
        if(dest) {
            const char* v=colon+1;while(v<e&&(*v==' '||*v=='\t')) v++;
            const char* end=e;while(end>v&&(end[-1]==' '||end[-1]=='\t')) end--;
            size_t n=(size_t)(end-v);
            if(*seen||!n||n>=cap) return false;
            memcpy(dest,v,n);dest[n]=0;*seen=true;
        }
        p=e+2;
    }
    if(!have_host) return false;
    char ip[64];strcpy(ip,host);
    char* sep=strchr(ip,':');
    if(!sep) return false;
    *sep=0;
    char expected_port[8];snprintf(expected_port,sizeof expected_port,"%u",(unsigned)port);
    struct in_addr addr;
    if(strcmp(sep+1,expected_port)||inet_pton(AF_INET,ip,&addr)!=1) return false;
    if(have_origin) {
        char expected[80];snprintf(expected,sizeof expected,"http://%s",host);
        if(strcmp(origin,expected)) return false;
    }
    if(have_site && strcmp(site,"same-origin") && strcmp(site,"none")) return false;
    return true;
}
