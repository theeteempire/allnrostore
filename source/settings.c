// SPDX-License-Identifier: MIT
#include "settings.h"

#define JSMN_STRICT
#define JSMN_STATIC
#include "jsmn.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SETTINGS_MAX 8192
/* Every managed install lives under /switch so hbMenu and the store always see
 * the same file. Old builds saved to /brewstore/apps, which hbMenu cannot see. */
#define DEFAULT_INSTALL_PATH "sdmc:/switch"
#define LEGACY_INSTALL_PATH "sdmc:/brewstore/apps"
#define LEGACY_INSTALL_PATH_2 "sdmc:/brewstore"
#define LEGACY_BREWSTORE_PATH "sdmc:/switch/brewstore/apps"

static int fail(char* err, size_t err_size, const char* message) {
    if (err && err_size)
        snprintf(err, err_size, "%s", message);
    return -1;
}

int settings_valid_path(const char* path) {
    if (!path)
        return 0;
    /* Managed installs must stay under /switch so hbMenu can always see them. */
    const int switch_root = strncmp(path, "sdmc:/switch", 12) == 0 &&
                            (!path[12] || path[12] == '/');
    if (!switch_root)
        return 0;
    if (strstr(path, "..") || strchr(path, '\\'))
        return 0;
    for (const char* p = path + 5; *p; p++) {
        if (*p == ':')
            return 0;
    }
    return 1;
}

int settings_valid_proxy(const char* proxy) {
    if (!proxy || !proxy[0])
        return 1;
    if (strncmp(proxy, "https://", 8) != 0)
        return 0;
    return !strchr(proxy, '"') && !strchr(proxy, '\\') &&
           !strchr(proxy, ' ') && !strchr(proxy, '\n') && !strchr(proxy, '\r');
}

static void write_json_string(FILE* file, const char* value) {
    fputc('"', file);
    if (value) {
        for (const unsigned char* p = (const unsigned char*)value; *p; p++) {
            switch (*p) {
                case '"': fputs("\\\"", file); break;
                case '\\': fputs("\\\\", file); break;
                case '\b': fputs("\\b", file); break;
                case '\f': fputs("\\f", file); break;
                case '\n': fputs("\\n", file); break;
                case '\r': fputs("\\r", file); break;
                case '\t': fputs("\\t", file); break;
                default:
                    if (*p < 0x20)
                        fprintf(file, "\\u%04x", (unsigned)*p);
                    else
                        fputc((int)*p, file);
                    break;
            }
        }
    }
    fputc('"', file);
}

int settings_save(const char* path, const AppSettings* settings, char* err, size_t err_size) {
    char temporary[320];
    snprintf(temporary, sizeof(temporary), "%s.tmp", path);
    FILE* file = fopen(temporary, "wb");
    if (!file)
        return fail(err, err_size, "cannot create settings.json");
    fprintf(file, "{\n  \"defaultInstallPath\": ");
    write_json_string(file, settings->default_install_path);
    fprintf(file, ",\n  \"downloadProxy\": ");
    write_json_string(file, settings->download_proxy);
    fprintf(file,
            ",\n  \"buttonTheme\": %d,\n  \"listView\": %d,\n"
            "  \"ignoreShaMismatch\": %d,\n  \"animations\": %d,\n"
            "  \"lastPackage\": ",
            settings->button_theme, settings->list_view ? 1 : 0,
            settings->ignore_sha ? 1 : 0, settings->animations ? 1 : 0);
    write_json_string(file, settings->last_package);
    fprintf(file,
            ",\n  \"lastCategory\": %d,\n  \"lastFilter\": %d,\n"
            "  \"lastSort\": %d,\n  \"lastSortReverse\": %d,\n"
            "  \"lastSelection\": %d,\n  \"lastScrollPage\": %d\n}\n",
            settings->last_category, settings->last_filter, settings->last_sort,
            settings->last_sort_reverse ? 1 : 0, settings->last_selection,
            settings->last_scroll_page);
    if (fclose(file) != 0) {
        remove(temporary);
        return fail(err, err_size, "cannot write settings.json");
    }
    remove(path);
    if (rename(temporary, path) != 0) {
        remove(temporary);
        return fail(err, err_size, "cannot replace settings.json");
    }
    return 0;
}

static int parse_int_token(const char* text, const jsmntok_t* token, int* out) {
    char number[32];
    const size_t length = (size_t)(token->end - token->start);
    if (!length || length >= sizeof(number))
        return -1;
    memcpy(number, text + token->start, length);
    number[length] = '\0';
    *out = atoi(number);
    return 0;
}

static int parse_string_token(const char* text, const jsmntok_t* token,
                              char* out, size_t out_size) {
    const char* source = text + token->start;
    const char* end = text + token->end;
    size_t used = 0;
    while (source < end) {
        unsigned char value = (unsigned char)*source++;
        if (value == '\\') {
            if (source >= end)
                return -1;
            const unsigned char escape = (unsigned char)*source++;
            switch (escape) {
                case '"': value = '"'; break;
                case '\\': value = '\\'; break;
                case '/': value = '/'; break;
                case 'b': value = '\b'; break;
                case 'f': value = '\f'; break;
                case 'n': value = '\n'; break;
                case 'r': value = '\r'; break;
                case 't': value = '\t'; break;
                case 'u': {
                    if (end - source < 4)
                        return -1;
                    unsigned code = 0;
                    for (int i = 0; i < 4; i++) {
                        const unsigned char digit = (unsigned char)*source++;
                        code <<= 4;
                        if (digit >= '0' && digit <= '9')
                            code |= (unsigned)(digit - '0');
                        else if (digit >= 'a' && digit <= 'f')
                            code |= (unsigned)(digit - 'a' + 10);
                        else if (digit >= 'A' && digit <= 'F')
                            code |= (unsigned)(digit - 'A' + 10);
                        else
                            return -1;
                    }
                    if (code > 0x7f)
                        value = '?';
                    else
                        value = (unsigned char)code;
                    break;
                }
                default: return -1;
            }
        }
        if (used + 1 >= out_size)
            return -1;
        out[used++] = (char)value;
    }
    out[used] = '\0';
    return 0;
}

int settings_load(const char* path, AppSettings* settings, char* err, size_t err_size) {
    memset(settings, 0, sizeof(*settings));
    strcpy(settings->default_install_path, DEFAULT_INSTALL_PATH);
    settings->download_proxy[0] = '\0';
    settings->button_theme = DEFAULT_BUTTON_THEME;
    settings->list_view = 0;
    settings->ignore_sha = false;
    settings->animations = true;
    settings->last_package[0] = '\0';
    settings->last_category = 0;
    settings->last_filter = 0;
    settings->last_sort = 0;
    settings->last_sort_reverse = false;
    settings->last_selection = 0;
    settings->last_scroll_page = 0;

    FILE* file = fopen(path, "rb");
    if (!file) {
        if (errno == ENOENT)
            return settings_save(path, settings, err, err_size);
        return fail(err, err_size, "cannot open settings.json");
    }
    char text[SETTINGS_MAX + 1];
    const size_t length = fread(text, 1, SETTINGS_MAX, file);
    fclose(file);
    if (!length || length >= SETTINGS_MAX)
        return fail(err, err_size, "settings.json is empty or too large");
    text[length] = '\0';

    jsmntok_t tokens[256];
    jsmn_parser parser;
    jsmn_init(&parser);
    const int count = jsmn_parse(&parser, text, length, tokens, 256);
    if (count < 1 || tokens[0].type != JSMN_OBJECT)
        return fail(err, err_size, "settings.json is invalid");

    int position = 1;
    for (int pair = 0; pair < tokens[0].size && position + 1 < count; pair++) {
        const int key = position;
        const int value = position + 1;
        if (tokens[key].type == JSMN_STRING && tokens[value].type == JSMN_STRING &&
            (size_t)(tokens[key].end - tokens[key].start) == 18 &&
            memcmp(text + tokens[key].start, "defaultInstallPath", 18) == 0) {
            if (parse_string_token(text, &tokens[value], settings->default_install_path,
                                   sizeof(settings->default_install_path)) != 0)
                return fail(err, err_size, "defaultInstallPath is too long");
            size_t path_length = strlen(settings->default_install_path);
            while (path_length > 12 && settings->default_install_path[path_length - 1] == '/')
                settings->default_install_path[--path_length] = '\0';
            if (!settings_valid_path(settings->default_install_path) &&
                strcmp(settings->default_install_path, LEGACY_INSTALL_PATH) != 0 &&
                strcmp(settings->default_install_path, LEGACY_INSTALL_PATH_2) != 0 &&
                strcmp(settings->default_install_path, LEGACY_BREWSTORE_PATH) != 0)
                return fail(err, err_size, "defaultInstallPath must be under sdmc:/switch");
            position = value + 1;
            continue;
        }
        if (tokens[key].type == JSMN_STRING && tokens[value].type == JSMN_STRING &&
            (size_t)(tokens[key].end - tokens[key].start) == 13 &&
            memcmp(text + tokens[key].start, "downloadProxy", 13) == 0) {
            if (parse_string_token(text, &tokens[value], settings->download_proxy,
                                   sizeof(settings->download_proxy)) != 0)
                return fail(err, err_size, "downloadProxy is too long");
            if (!settings_valid_proxy(settings->download_proxy))
                return fail(err, err_size, "downloadProxy must be an https URL");
            position = value + 1;
            continue;
        }
        if (tokens[key].type == JSMN_STRING && tokens[value].type == JSMN_STRING &&
            (size_t)(tokens[key].end - tokens[key].start) == 11 &&
            memcmp(text + tokens[key].start, "lastPackage", 11) == 0) {
            if (parse_string_token(text, &tokens[value], settings->last_package,
                                   sizeof(settings->last_package)) != 0)
                return fail(err, err_size, "lastPackage is too long");
            position = value + 1;
            continue;
        }
        if (tokens[key].type == JSMN_STRING && tokens[value].type == JSMN_PRIMITIVE) {
            const size_t key_length = (size_t)(tokens[key].end - tokens[key].start);
            const char* key_text = text + tokens[key].start;
            int number = 0;
            if (parse_int_token(text, &tokens[value], &number) != 0)
                return fail(err, err_size, "settings value is invalid");
            if (key_length == 11 && memcmp(key_text, "buttonTheme", 11) == 0) {
                if (number >= 0 && number < BUTTON_THEME_COUNT)
                    settings->button_theme = number;
            } else if (key_length == 17 && memcmp(key_text, "ignoreShaMismatch", 17) == 0) {
                settings->ignore_sha = number != 0;
            } else if (key_length == 10 && memcmp(key_text, "animations", 10) == 0) {
                settings->animations = number != 0;
            } else if (key_length == 8 && memcmp(key_text, "listView", 8) == 0) {
                settings->list_view = number != 0;
            } else if (key_length == 12 && memcmp(key_text, "lastCategory", 12) == 0) {
                if (number >= 0 && number < 7)
                    settings->last_category = number;
            } else if (key_length == 10 && memcmp(key_text, "lastFilter", 10) == 0) {
                if (number >= 0 && number < 4)
                    settings->last_filter = number;
            } else if (key_length == 8 && memcmp(key_text, "lastSort", 8) == 0) {
                if (number >= 0 && number < 4)
                    settings->last_sort = number;
            } else if (key_length == 15 && memcmp(key_text, "lastSortReverse", 15) == 0) {
                settings->last_sort_reverse = number != 0;
            } else if (key_length == 13 && memcmp(key_text, "lastSelection", 13) == 0) {
                if (number >= 0 && number < 100000)
                    settings->last_selection = number;
            } else if (key_length == 14 && memcmp(key_text, "lastScrollPage", 14) == 0) {
                if (number >= 0 && number < 100000)
                    settings->last_scroll_page = number;
            }
            position = value + 1;
            continue;
        }
        position = value + 1;
    }
    if (strcmp(settings->default_install_path, LEGACY_INSTALL_PATH) == 0 ||
        strcmp(settings->default_install_path, LEGACY_INSTALL_PATH_2) == 0 ||
        strcmp(settings->default_install_path, LEGACY_BREWSTORE_PATH) == 0) {
        snprintf(settings->default_install_path, sizeof(settings->default_install_path),
                 "%s", DEFAULT_INSTALL_PATH);
        /* Persist the migration so the wrong legacy path never comes back. */
        settings_save(path, settings, err, err_size);
    }
    return 0;
}
