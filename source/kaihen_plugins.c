// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#include "kaihen_plugins.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Local mkdir/copy/remove helpers keep this module free of zip/minizip
 * dependencies so it builds identically on the host and on the console. */
static int plugins_mkdirs(const char* path) {
    char copy[1024];
    if (!path || strlen(path) >= sizeof(copy))
        return -1;
    strcpy(copy, path);
    for (char* slash = copy + 1; *slash; slash++) {
        if (*slash != '/')
            continue;
        *slash = '\0';
        if (strcmp(copy, "sdmc:") != 0 && mkdir(copy, 0777) != 0 && errno != EEXIST)
            return -1;
        *slash = '/';
    }
    if (mkdir(copy, 0777) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

static int plugins_copy_file(const char* source, const char* destination) {
    FILE* in = fopen(source, "rb");
    if (!in)
        return -1;
    FILE* out = fopen(destination, "wb");
    if (!out) {
        fclose(in);
        return -1;
    }
    unsigned char buffer[8192];
    size_t read_bytes;
    int ok = 1;
    while ((read_bytes = fread(buffer, 1, sizeof(buffer), in)) > 0) {
        if (fwrite(buffer, 1, read_bytes, out) != read_bytes) {
            ok = 0;
            break;
        }
    }
    fclose(in);
    if (fclose(out) != 0)
        ok = 0;
    return ok ? 0 : -1;
}

static int plugins_remove_tree(const char* path) {
    struct stat st;
    if (lstat(path, &st) != 0)
        return errno == ENOENT ? 0 : -1;
    if (!S_ISDIR(st.st_mode))
        return unlink(path);
    DIR* dir = opendir(path);
    if (!dir)
        return -1;
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;
        char child[1024];
        snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (plugins_remove_tree(child) != 0) {
            closedir(dir);
            return -1;
        }
    }
    closedir(dir);
    return rmdir(path);
}

static bool ends_with_ci_local(const char* text, const char* suffix) {
    if (!text || !suffix)
        return false;
    const size_t length = strlen(text);
    const size_t wanted = strlen(suffix);
    return wanted <= length && strcasecmp(text + length - wanted, suffix) == 0;
}

static bool contains_ci(const char* haystack, const char* needle) {
    if (!haystack || !needle || !needle[0])
        return false;
    const size_t need = strlen(needle);
    for (const char* p = haystack; *p; p++) {
        size_t i = 0;
        while (i < need && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == need)
            return true;
    }
    return false;
}

bool kaihen_plugin_name_valid(const char* name) {
    if (!name || !name[0])
        return false;
    const size_t length = strlen(name);
    if (length > 48)
        return false;
    if (!isalnum((unsigned char)name[0]))
        return false;
    for (const char* p = name; *p; p++) {
        const unsigned char c = (unsigned char)*p;
        if (!(islower(c) || isdigit(c) || c == '-' || c == '_'))
            return false;
    }
    return true;
}

bool kaihen_plugin_package_ok(const char* asset, const char* download_url,
                              const char* description, const char* sha256,
                              const char* member) {
    if (!asset || !asset[0] || !download_url || !sha256 || strlen(sha256) != 64)
        return false;
    if (strncmp(download_url, "https://", 8) != 0)
        return false;
    if (contains_ci(download_url, "atmosphere/") || contains_ci(asset, "atmosphere/"))
        return false;
    if (member && member[0]) {
        if (strstr(member, "..") || strchr(member, '\\') || member[0] == '/' || strchr(member, ':'))
            return false;
        if (!ends_with_ci_local(member, ".nso"))
            return false;
        if (ends_with_ci_local(member, ".elf"))
            return false;
    } else if (!ends_with_ci_local(asset, ".nso")) {
        return false;
    }
    if (ends_with_ci_local(asset, ".elf"))
        return false;
    if (description && (contains_ci(description, "switch 1 only") ||
                        contains_ci(description, "switch1 only")))
        return false;
    return true;
}

int kaihen_toolbox_parse(const char* text, KaihenToolbox* out) {
    if (!text || !out)
        return -1;
    out->auto_start = true;
    out->requires_reboot = false;
    out->load_priority = 100;
    const char* p;
    if ((p = strstr(text, "auto_start")) != NULL) {
        const char* colon = strchr(p, ':');
        if (colon) {
            colon++;
            while (*colon && isspace((unsigned char)*colon))
                colon++;
            if (strncmp(colon, "false", 5) == 0 || strncmp(colon, "False", 5) == 0)
                out->auto_start = false;
            else if (strncmp(colon, "true", 4) == 0 || strncmp(colon, "True", 4) == 0)
                out->auto_start = true;
        }
    }
    if ((p = strstr(text, "requires_reboot")) != NULL) {
        const char* colon = strchr(p, ':');
        if (colon) {
            colon++;
            while (*colon && isspace((unsigned char)*colon))
                colon++;
            if (strncmp(colon, "true", 4) == 0 || strncmp(colon, "True", 4) == 0)
                out->requires_reboot = true;
            else if (strncmp(colon, "false", 5) == 0 || strncmp(colon, "False", 5) == 0)
                out->requires_reboot = false;
        }
    }
    if ((p = strstr(text, "load_priority")) != NULL) {
        const char* colon = strchr(p, ':');
        if (colon)
            out->load_priority = atoi(colon + 1);
    }
    return 0;
}

int kaihen_toolbox_format(const KaihenToolbox* toolbox, char* out, size_t out_size) {
    if (!toolbox || !out || !out_size)
        return -1;
    const int written = snprintf(out, out_size,
                                 "{\"auto_start\": %s, \"requires_reboot\": %s, \"load_priority\": %d}\n",
                                 toolbox->auto_start ? "true" : "false",
                                 toolbox->requires_reboot ? "true" : "false",
                                 toolbox->load_priority);
    return (written > 0 && (size_t)written < out_size) ? 0 : -1;
}

static int read_small_file(const char* path, char* out, size_t out_size) {
    FILE* file = fopen(path, "rb");
    if (!file)
        return -1;
    const size_t read_bytes = fread(out, 1, out_size - 1, file);
    fclose(file);
    out[read_bytes] = '\0';
    return 0;
}

int kaihen_toolbox_read(const char* path, KaihenToolbox* out) {
    char text[1024];
    if (read_small_file(path, text, sizeof(text)) != 0)
        return -1;
    return kaihen_toolbox_parse(text, out);
}

int kaihen_toolbox_write(const char* path, const KaihenToolbox* toolbox) {
    char text[256];
    if (kaihen_toolbox_format(toolbox, text, sizeof(text)) != 0)
        return -1;
    FILE* file = fopen(path, "wb");
    if (!file)
        return -1;
    const size_t length = strlen(text);
    const int ok = fwrite(text, 1, length, file) == length;
    fclose(file);
    return ok ? 0 : -1;
}

int kaihen_toolbox_write_default(const char* path) {
    const KaihenToolbox toolbox = {true, false, 100};
    return kaihen_toolbox_write(path, &toolbox);
}

int kaihen_toolbox_set_auto_start(const char* path, bool enabled) {
    KaihenToolbox toolbox = {true, false, 100};
    kaihen_toolbox_read(path, &toolbox);
    toolbox.auto_start = enabled;
    return kaihen_toolbox_write(path, &toolbox);
}

int kaihen_plugin_status_for(const char* name, char* out, size_t out_size) {
    if (!name || !out || !out_size)
        return -1;
    out[0] = '\0';
    FILE* file = fopen(KAIHEN_PLUGIN_STATUS_PATH, "rb");
    if (!file)
        return -1;
    char line[512];
    const size_t name_length = strlen(name);
    while (fgets(line, sizeof(line), file)) {
        /* Skip leading whitespace. */
        char* p = line;
        while (*p && isspace((unsigned char)*p))
            p++;
        if (strncasecmp(p, name, name_length) != 0)
            continue;
        p += name_length;
        while (*p && isspace((unsigned char)*p))
            p++;
        if (*p != ':')
            continue;
        p++;
        while (*p && isspace((unsigned char)*p))
            p++;
        char* end = p + strlen(p);
        while (end > p && isspace((unsigned char)end[-1]))
            *--end = '\0';
        snprintf(out, out_size, "%s", p);
        fclose(file);
        return 0;
    }
    fclose(file);
    return -1;
}

int kaihen_plugin_paths(const char* name, char* dir, size_t dir_size,
                        char* nso, size_t nso_size,
                        char* toolbox, size_t toolbox_size) {
    if (!kaihen_plugin_name_valid(name))
        return -1;
    const int d = snprintf(dir, dir_size, "%s/%s", KAIHEN_PLUGINS_ROOT, name);
    const int n = snprintf(nso, nso_size, "%s/%s/%s.nso", KAIHEN_PLUGINS_ROOT, name, name);
    const int t = snprintf(toolbox, toolbox_size, "%s/%s/toolbox.json",
                           KAIHEN_PLUGINS_ROOT, name);
    if (d <= 0 || (size_t)d >= dir_size || n <= 0 || (size_t)n >= nso_size ||
        t <= 0 || (size_t)t >= toolbox_size)
        return -1;
    return 0;
}

static int join_path(char* out, size_t out_size, const char* left, const char* right) {
    const size_t left_length = strlen(left);
    const size_t right_length = strlen(right);
    if (left_length + 1 + right_length + 1 > out_size)
        return -1;
    memcpy(out, left, left_length);
    out[left_length] = '/';
    memcpy(out + left_length + 1, right, right_length + 1);
    return 0;
}

static bool is_dir_path(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static int copy_file_to(const char* source, const char* destination) {
    return plugins_copy_file(source, destination);
}

/* Recursively copies src into dst (dst is created). Returns files copied. */
static int copy_tree_into(const char* src, const char* dst, FILE* manifest,
                          KaihenSha256Fn sha256_fn, const char* rel_prefix) {
    DIR* dir = opendir(src);
    if (!dir)
        return -1;
    if (plugins_mkdirs(dst) != 0) {
        closedir(dir);
        return -1;
    }
    int copied = 0;
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;
        char s[640], d[640], rel[512];
        if (join_path(s, sizeof(s), src, entry->d_name) != 0 ||
            join_path(d, sizeof(d), dst, entry->d_name) != 0) {
            closedir(dir);
            return -1;
        }
        if (rel_prefix && rel_prefix[0]) {
            if (join_path(rel, sizeof(rel), rel_prefix, entry->d_name) != 0) {
                closedir(dir);
                return -1;
            }
        } else {
            const size_t rel_length = strlen(entry->d_name);
            if (rel_length + 1 > sizeof(rel)) {
                closedir(dir);
                return -1;
            }
            memcpy(rel, entry->d_name, rel_length + 1);
        }
        if (is_dir_path(s)) {
            const int sub = copy_tree_into(s, d, manifest, sha256_fn, rel);
            if (sub < 0) {
                closedir(dir);
                return -1;
            }
            copied += sub;
        } else {
            struct stat st;
            if (stat(s, &st) != 0)
                continue;
            if (copy_file_to(s, d) != 0) {
                closedir(dir);
                return -1;
            }
            if (manifest) {
                char hash[65] = "-";
                if (sha256_fn)
                    sha256_fn(s, hash);
                fprintf(manifest, "%s  %lld  %s\n", hash, (long long)st.st_size, rel);
            }
            copied++;
        }
    }
    closedir(dir);
    return copied;
}

int kaihen_plugins_scan(KaihenPluginInfo* out, int max, KaihenSha256Fn sha256_fn) {
    if (!out || max <= 0)
        return -1;
    memset(out, 0, sizeof(*out) * (size_t)max);
    DIR* dir = opendir(KAIHEN_PLUGINS_ROOT);
    if (!dir)
        return 0;
    int count = 0;
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL && count < max) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;
        if (ends_with_ci_local(entry->d_name, ".nso"))
            continue; /* loose file: kaiHEN migrates it; never touch it here */
        char subdir[512];
        snprintf(subdir, sizeof(subdir), "%s/%s", KAIHEN_PLUGINS_ROOT, entry->d_name);
        if (!is_dir_path(subdir))
            continue;
        KaihenPluginInfo* info = &out[count];
        const size_t name_length = strlen(entry->d_name);
        if (name_length == 0 || name_length >= sizeof(info->name))
            continue;
        memcpy(info->name, entry->d_name, name_length + 1);
        if (kaihen_plugin_paths(info->name, info->dir, sizeof(info->dir),
                                info->nso_path, sizeof(info->nso_path),
                                info->toolbox_path, sizeof(info->toolbox_path)) != 0)
            continue;
        struct stat st;
        if (stat(info->nso_path, &st) != 0) {
            /* Case-insensitive fallback for <name>.nso inside the folder. */
            DIR* sub = opendir(subdir);
            bool found = false;
            if (sub) {
                struct dirent* se;
                while ((se = readdir(sub)) != NULL) {
                    if (ends_with_ci_local(se->d_name, ".nso")) {
                        if (join_path(info->nso_path, sizeof(info->nso_path), subdir, se->d_name) == 0)
                            found = true;
                        break;
                    }
                }
                closedir(sub);
            }
            if (!found)
                continue;
        }
        KaihenToolbox toolbox = {true, false, 100};
        info->has_toolbox = kaihen_toolbox_read(info->toolbox_path, &toolbox) == 0;
        info->auto_start = toolbox.auto_start;
        info->requires_reboot = toolbox.requires_reboot;
        info->load_priority = toolbox.load_priority;
        kaihen_plugin_status_for(info->name, info->status, sizeof(info->status));
        if (sha256_fn)
            sha256_fn(info->nso_path, info->sha256);
        count++;
    }
    closedir(dir);
    return count;
}

int kaihen_plugins_backup(char* backup_dir, size_t backup_dir_size,
                          KaihenSha256Fn sha256_fn) {
    if (!backup_dir || !backup_dir_size)
        return -1;
    plugins_mkdirs(KAIHEN_PLUGIN_BACKUP_ROOT);
    const unsigned long long stamp = (unsigned long long)time(NULL);
    int written = snprintf(backup_dir, backup_dir_size, "%s/%llu",
                           KAIHEN_PLUGIN_BACKUP_ROOT, stamp);
    if (written <= 0 || (size_t)written >= backup_dir_size)
        return -1;
    /* Back-to-back installs within one second (update-all) must not merge. */
    for (int suffix = 1; access(backup_dir, F_OK) == 0; suffix++) {
        written = snprintf(backup_dir, backup_dir_size, "%s/%llu-%d",
                           KAIHEN_PLUGIN_BACKUP_ROOT, stamp, suffix);
        if (written <= 0 || (size_t)written >= backup_dir_size)
            return -1;
    }
    if (access(KAIHEN_PLUGINS_ROOT, F_OK) != 0) {
        /* Nothing installed yet: an empty backup records that fact. */
        if (plugins_mkdirs(backup_dir) != 0)
            return -1;
        char manifest_path[640];
        snprintf(manifest_path, sizeof(manifest_path), "%s/manifest.txt", backup_dir);
        FILE* manifest = fopen(manifest_path, "wb");
        if (manifest) {
            fprintf(manifest, "# empty: %s did not exist\n", KAIHEN_PLUGINS_ROOT);
            fclose(manifest);
        }
        return 0;
    }
    char manifest_path[640];
    snprintf(manifest_path, sizeof(manifest_path), "%s/manifest.txt", backup_dir);
    FILE* manifest = fopen(manifest_path, "wb");
    const int copied = copy_tree_into(KAIHEN_PLUGINS_ROOT, backup_dir, manifest, sha256_fn, "");
    if (manifest)
        fclose(manifest);
    if (copied < 0)
        return -1;
    return 0;
}

int kaihen_plugins_restore(const char* backup_dir) {
    if (!backup_dir || strncmp(backup_dir, KAIHEN_PLUGIN_BACKUP_ROOT, strlen(KAIHEN_PLUGIN_BACKUP_ROOT)) != 0)
        return -1;
    if (strstr(backup_dir, ".."))
        return -1;
    if (plugins_remove_tree(KAIHEN_PLUGINS_ROOT) != 0)
        return -1;
    if (access(backup_dir, F_OK) != 0)
        return plugins_mkdirs(KAIHEN_PLUGINS_ROOT);
    const int copied = copy_tree_into(backup_dir, KAIHEN_PLUGINS_ROOT, NULL, NULL, "");
    remove(KAIHEN_PLUGINS_ROOT "/manifest.txt");
    return copied >= 0 ? 0 : -1;
}
