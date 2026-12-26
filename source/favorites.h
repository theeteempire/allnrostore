#ifndef FAVORITES_H
#define FAVORITES_H
#include <stdbool.h>
#define FAVORITES_MAX 1024
#define FAVORITES_NAME 64
typedef struct { unsigned count; char names[FAVORITES_MAX][FAVORITES_NAME]; } Favorites;
bool favorites_has(const Favorites*, const char*);
bool favorites_load(Favorites*, const char*);
bool favorites_save(const Favorites*, const char*);
bool favorites_toggle(Favorites*, const char*, const char*);
#endif
