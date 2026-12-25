#ifndef WEB_GUARD_H
#define WEB_GUARD_H
#include <stdbool.h>
#include <stdint.h>
/* Browser-origin / DNS-rebinding defense, not client authentication. */
bool web_request_allowed(const char* headers, uint16_t port);
#endif
