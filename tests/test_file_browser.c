#define _POSIX_C_SOURCE 200809L
#include "file_browser.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
int main(void) {
    char dir[]="/tmp/allnro-fb-XXXXXX";assert(mkdtemp(dir));assert(!chdir(dir));
    assert(!mkdir("switch",0777));assert(!mkdir("switch/allnrostore",0777));assert(!mkdir("switch/example",0777));
    FILE* fp=fopen("switch/data.txt","wb");assert(fp);assert(fputs("data",fp)>=0);assert(!fclose(fp));
    FileBrowser* f=calloc(1,sizeof *f);assert(f);
    assert(!fb_scan(f,dir)&&f->count==1);assert(!fb_enter(f,dir,0));
    assert(!strcmp(f->relative,"switch") && f->count==3 && f->entries[0].dir);
    assert(!fb_component("..")&&!fb_component("a/b")&&!fb_component("bad.")&&!fb_component("a:b"));
    assert(!fb_writable("switch/ALLNROSTORE/data")&&!fb_writable("kaihen/plugins/ftpd")&&!fb_writable("switch"));
    assert(fb_rename(f,dir,0,"old")!=0);assert(fb_rename(f,dir,2,"example")!=0);
    assert(!fb_copy(f,dir,2,"copy.txt"));assert(fb_copy(f,dir,2,"copy.txt")!=0);
    assert(!fb_rename(f,dir,2,"data.txt.trash"));assert(!fb_mkdir(f,dir,"new"));assert(fb_mkdir(f,dir,"../escape")!=0);
    assert(!fb_scan(f,dir));assert(!fb_parent(f,dir));assert(!strcmp(f->relative,""));
    fp=fopen("switch/copy.txt","rb");assert(fp);char b[8]={0};assert(fread(b,1,4,fp)==4&&!strcmp(b,"data"));fclose(fp);
    unlink("switch/copy.txt");unlink("switch/data.txt.trash");rmdir("switch/new");rmdir("switch/example");rmdir("switch/allnrostore");rmdir("switch");free(f);assert(!chdir("/"));assert(!rmdir(dir));
    puts("File browser path, scan, protected mutation, no-overwrite and copy checks passed");
}
