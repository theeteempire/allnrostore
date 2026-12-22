// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>

#define KAIHEN_PLUGINS_ROOT "sdmc:/kaihen/plugins"
#define KAIHEN_PLUGIN_STATUS_PATH "sdmc:/kaihen/plugin-status.txt"
#define KAIHEN_PLUGIN_BACKUP_ROOT "sdmc:/allnrostore/plugin-backups"
#define KAIHEN_PLUGIN_MAX 64

typedef bool (*KaihenSha256Fn)(const char* path, char out[65]);

typedef struct {
    char name[64];
    char dir[512];
    char nso_path[512];
    char toolbox_path[512];
    bool has_toolbox;
    bool auto_start;
    bool requires_reboot;
    int load_priority;
    char status[160];
    char sha256[65];
} KaihenPluginInfo;

typedef struct {
    bool auto_start;
    bool requires_reboot;
    int load_priority;
} KaihenToolbox;

/* Plugin folder/file name: 1-48 chars, lowercase-safe [a-z0-9_-], no dots. */
bool kaihen_plugin_name_valid(const char* name);

/* Strict gate for catalog entries (rule 1/2): must be a Switch 2 kaiHEN
 * .nso (or a zip carrying exactly that member), https, with a SHA-256.
 * Rejects .elf, atmosphere/ paths and "Switch 1 only" descriptions. */
bool kaihen_plugin_package_ok(const char* asset, const char* download_url,
                              const char* description, const char* sha256,
                              const char* member);

int kaihen_toolbox_parse(const char* text, KaihenToolbox* out);
int kaihen_toolbox_format(const KaihenToolbox* toolbox, char* out, size_t out_size);
int kaihen_toolbox_read(const char* path, KaihenToolbox* out);
int kaihen_toolbox_write(const char* path, const KaihenToolbox* toolbox);
int kaihen_toolbox_write_default(const char* path);
int kaihen_toolbox_set_auto_start(const char* path, bool enabled);

/* Reads /kaihen/plugin-status.txt; returns 0 and fills out when a line for
 * `name` ("<name>: <status>") is found. */
int kaihen_plugin_status_for(const char* name, char* out, size_t out_size);

/* Builds the canonical paths for a plugin folder. */
int kaihen_plugin_paths(const char* name, char* dir, size_t dir_size,
                        char* nso, size_t nso_size,
                        char* toolbox, size_t toolbox_size);

/* Scans KAIHEN_PLUGINS_ROOT subfolders that contain <name>.nso. Loose
 * <name>.nso files directly in the root are left alone (kaiHEN moves them). */
int kaihen_plugins_scan(KaihenPluginInfo* out, int max, KaihenSha256Fn sha256_fn);

/* Copies the whole plugins root into a timestamped backup folder with a
 * manifest.txt ("<sha256>  <size>  <relative path>"). */
int kaihen_plugins_backup(char* backup_dir, size_t backup_dir_size,
                          KaihenSha256Fn sha256_fn);

/* Restores a backup made above: clears only KAIHEN_PLUGINS_ROOT, then copies
 * the backup back. Refuses backup dirs outside KAIHEN_PLUGIN_BACKUP_ROOT. */
int kaihen_plugins_restore(const char* backup_dir);
