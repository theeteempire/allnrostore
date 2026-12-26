#ifndef SAFE_UPDATE_H
#define SAFE_UPDATE_H
#include <stdbool.h>
bool update_sha_valid(const char*);
bool update_url_allowed(const char*);
typedef bool (*UpdateVerify)(const char*, const char*);
/* Returns 0 on success; preserves previous file in rollback on success. */
int update_swap(const char* target,const char* staged,const char* rollback,const char* hash,UpdateVerify verify);
#endif
