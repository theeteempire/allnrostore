#ifndef FILE_BROWSER_H
#define FILE_BROWSER_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define FB_MAX 1024
#define FB_PATH 768
typedef struct { char name[256]; uint64_t size; bool dir; } FbEntry;
typedef struct { char relative[FB_PATH]; FbEntry entries[FB_MAX]; size_t count; bool truncated; } FileBrowser;
bool fb_component(const char*);
bool fb_join(char*,size_t,const char*,const char*);
bool fb_writable(const char*);
int fb_scan(FileBrowser*,const char*);
int fb_enter(FileBrowser*,const char*,size_t);
int fb_parent(FileBrowser*,const char*);
int fb_mkdir(const FileBrowser*,const char*,const char*);
int fb_rename(const FileBrowser*,const char*,size_t,const char*);
int fb_copy(const FileBrowser*,const char*,size_t,const char*);
#endif
