#ifndef WEB_GUARD_H
#define WEB_GUARD_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
/* Browser-origin / DNS-rebinding defense, not client authentication. */
bool web_request_allowed(const char* headers, uint16_t port);
/* Reads a single exact request header, excluding body. 1 present, 0 absent, -1 malformed/duplicate. */
int web_header_value(const char*,const char*,char*,size_t);
bool web_secret_equal(const char*,const char*);
bool web_cookie_matches(const char*,const char*);
#endif
