#define _POSIX_C_SOURCE 200809L
#include "favorites.h"
#include "safe_update.h"
#include "web_guard.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static const char* hash="0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
static void write_file(const char* p,const char* contents) {FILE* f=fopen(p,"wb");assert(f);assert(fputs(contents,f)>=0);assert(!fclose(f));}
static bool verify(const char* p,const char* expected) {char b[100];FILE* f=fopen(p,"rb");if(!f)return false;bool ok=fgets(b,sizeof b,f)&&!strcmp(b,expected);fclose(f);return ok;}
int main(void) {
    char dir[]="/tmp/v510-XXXXXX";assert(mkdtemp(dir));assert(!chdir(dir));
    Favorites* f=calloc(1,sizeof *f);assert(f);
    assert(favorites_load(f,"favorites"));assert(favorites_toggle(f,"favorites","homebrew"));
    assert(favorites_has(f,"homebrew"));assert(favorites_toggle(f,"favorites","second"));
    assert(!favorites_toggle(f,"missing/favorites","bad"));assert(f->count==2);
    memset(f,0,sizeof *f);assert(favorites_load(f,"favorites"));assert(f->count==2);
    assert(favorites_toggle(f,"favorites","homebrew"));assert(!favorites_has(f,"homebrew"));
    write_file("broken","unfinished");assert(!favorites_load(f,"broken"));assert(f->count==1);
    assert(!favorites_toggle(f,"favorites","bad\nname"));
    assert(update_sha_valid(hash));assert(!update_sha_valid("short"));
    assert(update_url_allowed("https://github.com/theeteempire/allnrostore/releases/download/v5.2.0/allnrostore.nro"));
    assert(update_url_allowed("https://github.com/theeteempire/allnrostore/releases/download/v5.0.7/allnrostore-v5.0.7.nro"));
    assert(!update_url_allowed("https://github.com/theeteempire/allnrostore/releases/download/v5.2.0-RC1/allnrostore.nro"));
    assert(!update_url_allowed("https://github.com/theeteempire/allnrostore/releases/download/v5.2.0/allnrostore-v5.3.0.nro"));
    assert(!update_url_allowed("https://evil.invalid/allnrostore.nro"));
    assert(!update_url_allowed("https://github.com/theeteempire/allnrostore/releases/download/v5/other.nro"));
    write_file("target","old");write_file("tmp","bad");assert(update_swap("target","tmp","backup",hash,verify)==-1);assert(verify("target","old"));
    write_file("tmp",hash);assert(update_swap("target","tmp","backup",hash,verify)==0);assert(verify("target",hash));assert(verify("backup","old"));
    write_file("tmp",hash);assert(update_swap("target","tmp","backup",hash,verify)==-3);assert(verify("backup","old"));
    assert(web_request_allowed("GET / HTTP/1.1\r\nHost: 192.168.1.3:7777\r\n\r\n",7777));
    assert(web_request_allowed("POST /api/mkdir HTTP/1.1\r\nHost: 192.168.1.3:7777\r\nOrigin: http://192.168.1.3:7777\r\nSec-Fetch-Site: same-origin\r\n\r\n",7777));
    assert(!web_request_allowed("GET / HTTP/1.1\r\nHost: evil.invalid:7777\r\n\r\n",7777));
    assert(!web_request_allowed("POST / HTTP/1.1\r\nHost: 192.168.1.3:7777\r\nOrigin: https://evil.invalid\r\n\r\n",7777));
    assert(!web_request_allowed("GET / HTTP/1.1\r\nHost: 192.168.1.3:7777\r\nSec-Fetch-Site: cross-site\r\n\r\n",7777));
    assert(!web_request_allowed("GET / HTTP/1.1\r\nHost: 192.168.1.3:7777\r\nHost: 192.168.1.4:7777\r\n\r\n",7777));
    assert(!web_request_allowed("GET / HTTP/1.1\r\nHost: 192.168.1.3:80\r\n\r\n",7777));
    char header[64];
    assert(web_header_value("GET / HTTP/1.1\r\nCookie: abc\r\n\r\nCookie: body", "cookie", header, sizeof header)==1 && !strcmp(header,"abc"));
    assert(web_header_value("GET / HTTP/1.1\r\nCookie: abc\r\nCookie: def\r\n\r\n", "cookie", header, sizeof header)==-1);
    assert(web_cookie_matches("other=abc; allnro_session=123456; x=y","123456"));
    assert(!web_cookie_matches("allnro_session=bad; allnro_session=123456","123456"));
    assert(!web_cookie_matches("fake_allnro_session=123456","123456"));
    assert(!web_secret_equal("ABC","abc"));
    assert(favorites_save(f,"queue"));memset(f,0,sizeof *f);
    assert(favorites_load(f,"queue")&&f->count==1&&favorites_has(f,"second"));
    assert(favorites_save(f,"missing/queue")==false);assert(favorites_has(f,"second"));
    memset(f,0,sizeof *f);assert(favorites_save(f,"queue"));assert(favorites_load(f,"queue")&&f->count==0);
    unlink("queue");
    free(f);unlink("favorites");unlink("broken");unlink("target");unlink("backup");unlink("tmp");assert(!chdir("/"));assert(!rmdir(dir));
    puts("v5.1 favorites, update transaction, web origin tests passed");
}
