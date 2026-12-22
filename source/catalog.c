// SPDX-License-Identifier: MIT
#include "catalog.h"

#include "json_util.h"
#include "kaihen_plugins.h"
#include "path_safe.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define CATALOG_MAX_BYTES (1024 * 1024)
#define CATALOG_NAME_MAX 63
#define CATALOG_TITLE_MAX 95
#define CATALOG_AUTHOR_MAX 63
#define CATALOG_DESC_MAX 511
#define CATALOG_ICON_MAX 511
#define CATALOG_URL_MAX 511
#define CATALOG_VERSION_MAX 31
#define CATALOG_RELEASE_TAG_MAX 63
#define CATALOG_ASSET_MAX 127
#define CATALOG_DL_MAX 1023
#define CATALOG_TARGET_MAX 255
#define CATALOG_MARKER_MAX 511
#define CATALOG_STRIP_MAX 127
#define CATALOG_CATEGORY_MAX 31
#define CATALOG_INSTALL_MAX 511
#define CATALOG_MEMBER_MAX 255
#define CATALOG_VARIANT_MAX 63

static int fail(char* err, size_t err_size, const char* message) {
    if (err && err_size)
        snprintf(err, err_size, "%s", message);
    return -1;
}

static int plain_asset(const char* name);

static bool ends_with_ci(const char* text, const char* suffix) {
    const size_t length = strlen(text);
    const size_t wanted = strlen(suffix);
    return wanted <= length && strcasecmp(text + length - wanted, suffix) == 0;
}

static int get_strict(const char* json, const jsmntok_t* tokens, int count, int object,
                      const char* key, char* out, size_t out_size) {
    /* json_object_get uses the truncating decoder; use a strict lookup below. */
    if (object < 0 || object >= count || tokens[object].type != JSMN_OBJECT)
        return -1;
    int pos = object + 1;
    for (int pair = 0; pair < tokens[object].size && pos < count; pair++) {
        const int value = pos + 1;
        char name[64];
        if (json_token_string(json, &tokens[pos], name, sizeof(name)) == 0 &&
            strcmp(name, key) == 0 && value < count)
            return json_token_string_strict(json, &tokens[value], out, out_size);
        pos = json_token_skip(tokens, value, count);
    }
    return -1;
}

static int get_optional(const char* json, const jsmntok_t* tokens, int count,
                        int object, const char* key, char* out, size_t out_size) {
    out[0] = '\0';
    if (!json_object_has(json, tokens, count, object, key))
        return 0;
    return get_strict(json, tokens, count, object, key, out, out_size);
}

static int get_unsigned(const char* json, const jsmntok_t* tokens, int count,
                        int object, const char* key, unsigned long long* out,
                        bool* known) {
    char text[32];
    if (!json_object_has(json, tokens, count, object, key))
        return 0;
    if (get_strict(json, tokens, count, object, key, text, sizeof(text)) != 0 ||
        !text[0] || strspn(text, "0123456789") != strlen(text))
        return -1;
    char* end = NULL;
    const unsigned long long value = strtoull(text, &end, 10);
    if (!end || *end)
        return -1;
    *out = value;
    *known = true;
    return 0;
}

static int valid_category(const char* category) {
    static const char* const categories[] = {
        "system", "emulator", "media", "network", "ports", "other"
    };
    for (size_t i = 0; i < sizeof(categories) / sizeof(categories[0]); i++) {
        if (strcasecmp(category, categories[i]) == 0)
            return 1;
    }
    return 0;
}

static int safe_name(const char* name) {
    if (!name[0] || strlen(name) > CATALOG_NAME_MAX)
        return 0;
    if (!isalnum((unsigned char)name[0]))
        return 0;
    for (const char* p = name; *p; p++)
        if (!(isalnum((unsigned char)*p) || *p == '-' || *p == '_' || *p == '.'))
            return 0;
    return 1;
}

static int safe_relative(const char* path) {
    return path_safe_relative(path) ? 1 : 0;
}

static int valid_target(const char* target) {
    static const char switch_prefix[] = "sdmc:/switch/";
    static const char iz2s_prefix[] = "sdmc:/iz2s/";
    if (strcmp(target, "sdmc:/") == 0 || strcmp(target, "sdmc:/switch") == 0)
        return 1;
    if (strlen(target) > CATALOG_TARGET_MAX || strstr(target, "..") || strchr(target, '\\'))
        return 0;
    if (strncmp(target, switch_prefix, sizeof(switch_prefix) - 1) == 0)
        return safe_relative(target + sizeof(switch_prefix) - 1);
    if (strncmp(target, iz2s_prefix, sizeof(iz2s_prefix) - 1) == 0)
        return safe_relative(target + sizeof(iz2s_prefix) - 1);
    return 0;
}

static int valid_install_path(const char* path) {
    if (!path[0] || strlen(path) > CATALOG_INSTALL_MAX)
        return 0;
    if (!strchr(path, '/'))
        return plain_asset(path);
    if (strncmp(path, "sdmc:/", 6) != 0 || strstr(path, "..") || strchr(path, '\\'))
        return 0;
    if (strcmp(path, "sdmc:/hbmenu.nro") == 0)
        return 0;
    return ends_with_ci(path, ".nro") ? 1 : 0;
}

static int valid_member(const char* member) {
    if (!member[0] || strlen(member) > CATALOG_MEMBER_MAX)
        return 0;
    if (member[0] == '/' || strstr(member, "..") || strchr(member, '\\') ||
        strchr(member, ':'))
        return 0;
    return (ends_with_ci(member, ".nro") || ends_with_ci(member, ".nso")) ? 1 : 0;
}

static int valid_plugin_target(const char* target, const char* plugin_name) {
    char expected[320];
    if (!kaihen_plugin_name_valid(plugin_name))
        return 0;
    snprintf(expected, sizeof(expected), "%s/%s", KAIHEN_PLUGINS_ROOT, plugin_name);
    return strcasecmp(target, expected) == 0;
}

static int valid_variant(const char* variant) {
    if (!variant[0] || strlen(variant) > CATALOG_VARIANT_MAX)
        return 0;
    if (!isalnum((unsigned char)variant[0]))
        return 0;
    for (const char* p = variant; *p; p++)
        if (!(isalnum((unsigned char)*p) || *p == '-' || *p == '_' || *p == '.'))
            return 0;
    return 1;
}

static void canonical_url_key(const char* url, char* out, size_t out_size) {
    size_t used = 0;
    for (const char* p = url; *p && used + 1 < out_size; p++)
        out[used++] = (char)tolower((unsigned char)*p);
    out[used] = '\0';
    while (used && out[used - 1] == '/')
        out[--used] = '\0';
    if (used > 4 && strcmp(out + used - 4, ".git") == 0)
        out[used - 4] = '\0';
}

static void identity_key(const char* left, const char* variant, char* out, size_t out_size) {
    char normalized[512];
    canonical_url_key(left, normalized, sizeof(normalized));
    snprintf(out, out_size, "%s|%s", normalized, variant ? variant : "");
}

static void package_install_path(const HbPackage* package, char* out, size_t out_size) {
    out[0] = '\0';
    if (package->alias[0]) {
        snprintf(out, out_size, "%s", package->alias);
        return;
    }
    if (package->install_as[0]) {
        if (package->install_as[0] == 's') {
            snprintf(out, out_size, "%s", package->install_as);
            return;
        }
        const char* target = package->target[0] ? package->target : "sdmc:/switch";
        snprintf(out, out_size, "%s/%s", target, package->install_as);
        return;
    }
    const char* source = package->member[0] ? package->member : package->asset;
    if (!source[0])
        return;
    const char* base = strrchr(source, '/');
    base = base ? base + 1 : source;
    if (!ends_with_ci(base, ".nro"))
        return;
    const char* target = package->target[0] ? package->target : "sdmc:/switch";
    if (strcmp(target, "sdmc:/") == 0)
        snprintf(out, out_size, "sdmc:/%s", base);
    else
        snprintf(out, out_size, "%s/%s", target, base);
}

static int valid_sha(const char* sha) {
    if (strlen(sha) != 64)
        return 0;
    for (const char* p = sha; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f')))
            return 0;
    return 1;
}

static int plain_asset(const char* name) {
    if (!name[0] || strlen(name) > CATALOG_ASSET_MAX)
        return 0;
    if (strchr(name, '/') || strchr(name, '\\') || strchr(name, ':') || strstr(name, ".."))
        return 0;
    return 1;
}

static int parse_entry(const char* json, const jsmntok_t* tokens, int count, int object,
                       HbPackage* pkg, char* err, size_t err_size) {
    memset(pkg, 0, sizeof(*pkg));
    pkg->shortcut = true;
    strcpy(pkg->branch, "main");
    if (get_strict(json, tokens, count, object, "name", pkg->name, sizeof(pkg->name)) != 0 ||
        !safe_name(pkg->name))
        return fail(err, err_size, "invalid name");
    if (json_object_get_bool(json, tokens, count, object, "local_only", &pkg->local_only) != 0)
        pkg->local_only = false;
    if (json_object_get_bool(json, tokens, count, object, "protected", &pkg->protected_entry) != 0)
        pkg->protected_entry = false;
    if (get_optional(json, tokens, count, object, "title", pkg->title, sizeof(pkg->title)) != 0)
        strcpy(pkg->title, pkg->name);
    if (get_optional(json, tokens, count, object, "author", pkg->author, sizeof(pkg->author)) != 0)
        strcpy(pkg->author, "Unknown");
    if (get_optional(json, tokens, count, object, "description", pkg->description, sizeof(pkg->description)) != 0 ||
        get_optional(json, tokens, count, object, "icon", pkg->icon, sizeof(pkg->icon)) != 0 ||
        get_optional(json, tokens, count, object, "version", pkg->version, sizeof(pkg->version)) != 0 ||
        get_optional(json, tokens, count, object, "stripPrefix", pkg->strip_prefix, sizeof(pkg->strip_prefix)) != 0 ||
        get_optional(json, tokens, count, object, "marker", pkg->marker, sizeof(pkg->marker)) != 0 ||
        get_optional(json, tokens, count, object, "install_as", pkg->install_as, sizeof(pkg->install_as)) != 0 ||
        get_optional(json, tokens, count, object, "alias", pkg->alias, sizeof(pkg->alias)) != 0 ||
        get_optional(json, tokens, count, object, "member", pkg->member, sizeof(pkg->member)) != 0 ||
        get_optional(json, tokens, count, object, "variant", pkg->variant, sizeof(pkg->variant)) != 0 ||
        get_optional(json, tokens, count, object, "archive_sha256", pkg->archive_sha256,
                     sizeof(pkg->archive_sha256)) != 0 ||
        get_optional(json, tokens, count, object, "source", pkg->source, sizeof(pkg->source)) != 0 ||
        get_optional(json, tokens, count, object, "kind", pkg->kind, sizeof(pkg->kind)) != 0 ||
        get_optional(json, tokens, count, object, "plugin_name", pkg->plugin_name,
                     sizeof(pkg->plugin_name)) != 0 ||
        get_optional(json, tokens, count, object, "category", pkg->category, sizeof(pkg->category)) != 0)
        return fail(err, err_size, "field is too long");
    if (!pkg->kind[0] && json_object_has(json, tokens, count, object, "type"))
        (void)get_optional(json, tokens, count, object, "type", pkg->kind, sizeof(pkg->kind));
    pkg->kaihen_plugin = strcasecmp(pkg->kind, "kaihen-plugin") == 0 ||
                         strcasecmp(pkg->kind, "kaihen_plugin") == 0;
    if (pkg->kaihen_plugin) {
        if (!pkg->plugin_name[0])
            snprintf(pkg->plugin_name, sizeof(pkg->plugin_name), "%s", pkg->name);
        if (!kaihen_plugin_name_valid(pkg->plugin_name))
            return fail(err, err_size, "invalid kaihen plugin name");
    }
    if (!pkg->category[0])
        strcpy(pkg->category, "other");
    if (!valid_category(pkg->category))
        return fail(err, err_size, "invalid category");
    if (get_strict(json, tokens, count, object, "url", pkg->url, sizeof(pkg->url)) != 0 ||
        get_strict(json, tokens, count, object, "sha256", pkg->sha256, sizeof(pkg->sha256)) != 0)
        return fail(err, err_size, "required field is missing or too long");
    if (!pkg->local_only &&
        (get_strict(json, tokens, count, object, "release_tag", pkg->release_tag,
                    sizeof(pkg->release_tag)) != 0 ||
         get_strict(json, tokens, count, object, "asset", pkg->asset, sizeof(pkg->asset)) != 0 ||
         get_strict(json, tokens, count, object, "download_url", pkg->download_url,
                    sizeof(pkg->download_url)) != 0))
        return fail(err, err_size, "required field is missing or too long");
    char target[CATALOG_TARGET_MAX + 1];
    const int has_target = json_object_has(json, tokens, count, object, "target");
    if (has_target) {
        if (get_strict(json, tokens, count, object, "target", target, sizeof(target)) != 0)
            return fail(err, err_size, "target is too long");
        snprintf(pkg->target, sizeof(pkg->target), "%s", target);
        pkg->target_explicit = true;
    }
    if (!pkg->name[0] || !pkg->url[0] || !valid_sha(pkg->sha256))
        return fail(err, err_size, "missing required field");
    if (!pkg->local_only &&
        (!pkg->asset[0] || !pkg->download_url[0] || !pkg->release_tag[0]))
        return fail(err, err_size, "missing required field");
    if (strncmp(pkg->url, "https://", 8) != 0 ||
        (!pkg->local_only && strncmp(pkg->download_url, "https://", 8) != 0))
        return fail(err, err_size, "URL is not https");
    if (pkg->icon[0] && strncmp(pkg->icon, "https://", 8) != 0)
        return fail(err, err_size, "icon is not https");
    if (!pkg->local_only && !plain_asset(pkg->asset))
        return fail(err, err_size, "invalid asset");
    if (pkg->kaihen_plugin) {
        if (!has_target)
            snprintf(pkg->target, sizeof(pkg->target), "%s/%s",
                     KAIHEN_PLUGINS_ROOT, pkg->plugin_name);
        if (!valid_plugin_target(pkg->target, pkg->plugin_name))
            return fail(err, err_size, "invalid kaihen plugin target");
        pkg->target_explicit = true;
        if (!pkg->local_only &&
            !kaihen_plugin_package_ok(pkg->asset, pkg->download_url, pkg->description,
                                      pkg->sha256, pkg->member))
            return fail(err, err_size, "kaihen plugin must be a Switch 2 .nso with SHA-256");
        if (!pkg->local_only && !pkg->member[0] && !ends_with_ci(pkg->asset, ".nso"))
            return fail(err, err_size, "kaihen plugin needs an .nso member or asset");
    } else if (has_target && !valid_target(pkg->target)) {
        return fail(err, err_size, "invalid target");
    }
    if (pkg->install_as[0] && !valid_install_path(pkg->install_as))
        return fail(err, err_size, "invalid install_as");
    if (pkg->alias[0] &&
        (strncmp(pkg->alias, "sdmc:/", 6) != 0 || !ends_with_ci(pkg->alias, ".nro") ||
         strstr(pkg->alias, "..") || strchr(pkg->alias, '\\')))
        return fail(err, err_size, "invalid alias");
    if (pkg->member[0] && !valid_member(pkg->member))
        return fail(err, err_size, "invalid member");
    if (pkg->variant[0] && !valid_variant(pkg->variant))
        return fail(err, err_size, "invalid variant");
    if (pkg->member[0] && !pkg->archive_sha256[0])
        return fail(err, err_size, "member needs archive_sha256");
    if (pkg->archive_sha256[0] && !valid_sha(pkg->archive_sha256))
        return fail(err, err_size, "invalid archive_sha256");
    if (pkg->local_only)
        pkg->download_url[0] = '\0';
    if (pkg->marker[0] &&
        (strncmp(pkg->marker, "sdmc:/", 6) != 0 || pkg->marker[6] == '\0' ||
         strstr(pkg->marker, "..") || strchr(pkg->marker, '\\')))
        return fail(err, err_size, "invalid marker");
    if (pkg->strip_prefix[0]) {
        char* start = pkg->strip_prefix;
        while (*start == '/')
            start++;
        memmove(pkg->strip_prefix, start, strlen(start) + 1);
        size_t length = strlen(pkg->strip_prefix);
        while (length && pkg->strip_prefix[length - 1] == '/')
            pkg->strip_prefix[--length] = '\0';
        if (!safe_relative(pkg->strip_prefix))
            return fail(err, err_size, "invalid stripPrefix");
        if (length + 1 >= sizeof(pkg->strip_prefix))
            return fail(err, err_size, "invalid stripPrefix");
        pkg->strip_prefix[length] = '/';
        pkg->strip_prefix[length + 1] = '\0';
    }
    if (strlen(pkg->title) > CATALOG_TITLE_MAX || strlen(pkg->author) > CATALOG_AUTHOR_MAX ||
        strlen(pkg->description) > CATALOG_DESC_MAX || strlen(pkg->icon) > CATALOG_ICON_MAX ||
        strlen(pkg->url) > CATALOG_URL_MAX || strlen(pkg->version) > CATALOG_VERSION_MAX ||
        strlen(pkg->release_tag) > CATALOG_RELEASE_TAG_MAX ||
        strlen(pkg->download_url) > CATALOG_DL_MAX || strlen(pkg->target) > CATALOG_TARGET_MAX ||
        strlen(pkg->marker) > CATALOG_MARKER_MAX || strlen(pkg->strip_prefix) > CATALOG_STRIP_MAX ||
        strlen(pkg->install_as) > CATALOG_INSTALL_MAX || strlen(pkg->alias) > CATALOG_INSTALL_MAX ||
        strlen(pkg->member) > CATALOG_MEMBER_MAX || strlen(pkg->variant) > CATALOG_VARIANT_MAX ||
        strlen(pkg->source) >= sizeof(pkg->source) ||
        strlen(pkg->category) > CATALOG_CATEGORY_MAX)
        return fail(err, err_size, "field too long");

    char text[32] = "";
    if (json_object_has(json, tokens, count, object, "size")) {
        if (get_strict(json, tokens, count, object, "size", text, sizeof(text)) != 0)
            return fail(err, err_size, "invalid size");
        char* end = NULL;
        const unsigned long long size = strtoull(text, &end, 10);
        if (!text[0] || text[0] == '-' || !end || *end)
            return fail(err, err_size, "invalid size");
        pkg->size = size;
        pkg->size_known = true;
    }
    unsigned long long activity = 0;
    if (get_unsigned(json, tokens, count, object, "downloads", &pkg->downloads,
                     &pkg->downloads_known) != 0 ||
        get_unsigned(json, tokens, count, object, "stars", &pkg->stars,
                     &pkg->stars_known) != 0 ||
        get_unsigned(json, tokens, count, object, "activity_score", &activity,
                     &pkg->activity_known) != 0)
        return fail(err, err_size, "invalid metrics");
    if (activity > 100)
        return fail(err, err_size, "activity_score is out of range");
    pkg->activity_score = (unsigned int)activity;
    text[0] = '\0';
    if (json_object_has(json, tokens, count, object, "published")) {
        if (get_strict(json, tokens, count, object, "published", text, sizeof(text)) != 0 ||
            strlen(text) > 23 || text[0] == '-' ||
            strspn(text, "0123456789") != strlen(text))
            return fail(err, err_size, "invalid published value");
        snprintf(pkg->published, sizeof(pkg->published), "%.23s", text);
    }
    bool shortcut = true;
    if (json_object_get_bool(json, tokens, count, object, "shortcut", &shortcut) == 0)
        pkg->shortcut = shortcut;
    return 0;
}

int catalog_load(const char* path, HbPackageList* out, CatalogStats* stats,
                 char* err, size_t err_size) {
    if (stats)
        memset(stats, 0, sizeof(*stats));
    FILE* file = fopen(path, "rb");
    if (!file)
        return fail(err, err_size, "cannot open catalogue");
    char* text = malloc(CATALOG_MAX_BYTES + 1);
    if (!text) {
        fclose(file);
        return fail(err, err_size, "out of memory");
    }
    const size_t length = fread(text, 1, CATALOG_MAX_BYTES, file);
    fclose(file);
    if (length == 0 || length >= CATALOG_MAX_BYTES) {
        free(text);
        return fail(err, err_size, "catalogue is empty or too large");
    }
    text[length] = '\0';

    jsmn_parser parser;
    jsmn_init(&parser);
    const int needed = jsmn_parse(&parser, text, length, NULL, 0);
    if (needed <= 0) {
        free(text);
        return -2;
    }
    jsmntok_t* tokens = malloc(sizeof(*tokens) * (size_t)needed);
    if (!tokens) {
        free(text);
        return fail(err, err_size, "out of memory");
    }
    jsmn_init(&parser);
    const int count = jsmn_parse(&parser, text, length, tokens, (unsigned)needed);
    if (count != needed || tokens[0].type != JSMN_OBJECT) {
        free(tokens);
        free(text);
        return fail(err, err_size, "invalid catalogue JSON");
    }
    char schema[16];
    if (get_strict(text, tokens, count, 0, "schema_version", schema, sizeof(schema)) != 0) {
        free(tokens);
        free(text);
        return -2;
    }
    if (strcmp(schema, "1") != 0) {
        free(tokens);
        free(text);
        return fail(err, err_size, "unsupported catalogue schema");
    }
    const int packages = json_array_get(text, tokens, count, 0, "packages");
    if (packages < 0) {
        free(tokens);
        free(text);
        return fail(err, err_size, "missing packages array");
    }
    char count_text[32];
    if (json_object_has(text, tokens, count, 0, "count")) {
        if (get_strict(text, tokens, count, 0, "count", count_text, sizeof(count_text)) != 0)
            { free(tokens); free(text); return fail(err, err_size, "invalid count"); }
        char* end = NULL;
        const long declared = strtol(count_text, &end, 10);
        if (!count_text[0] || !end || *end || declared != tokens[packages].size) {
            free(tokens);
            free(text);
            return fail(err, err_size, "catalogue count mismatch");
        }
    }

    char identity_a[1024];
    char identity_b[1024];
    char pkg_url_key[1024];
    char pkg_dl_key[1024];
    char path_a[512];
    char path_b[512];
    /* Identity keys are memoized per accepted package: with hundreds of
     * entries the pairwise dedupe below previously recomputed the same
     * normalized keys (and the current package keys) for every pair. */
    const int entry_count = tokens[packages].size;
    char (*url_keys)[1024] = calloc((size_t)entry_count, sizeof(*url_keys));
    char (*dl_keys)[1024] = calloc((size_t)entry_count, sizeof(*dl_keys));
    char (*path_keys)[512] = calloc((size_t)entry_count, sizeof(*path_keys));
    unsigned char* key_flags = calloc((size_t)entry_count, sizeof(*key_flags));
    if (!url_keys || !dl_keys || !path_keys || !key_flags) {
        free(url_keys);
        free(dl_keys);
        free(path_keys);
        free(key_flags);
        url_keys = NULL;
        dl_keys = NULL;
        path_keys = NULL;
        key_flags = NULL;
    }
    int pos = packages + 1;
    for (int index = 0; index < tokens[packages].size; index++) {
        const int object = pos;
        pos = json_token_skip(tokens, object, count);
        if (object >= count || tokens[object].type != JSMN_OBJECT) {
            if (stats) stats->skipped++;
            continue;
        }
        HbPackage pkg;
        char entry_error[128] = "";
        if (parse_entry(text, tokens, count, object, &pkg, entry_error,
                        sizeof(entry_error)) != 0) {
            if (stats) stats->skipped++;
            continue;
        }
        bool duplicate = false;
        package_install_path(&pkg, path_a, sizeof(path_a));
        identity_key(pkg.url, pkg.variant, pkg_url_key, sizeof(pkg_url_key));
        identity_key(pkg.download_url, pkg.variant, pkg_dl_key, sizeof(pkg_dl_key));
        for (int i = 0; i < out->count; i++) {
            const HbPackage* other = &out->items[i];
            if (strcasecmp(other->name, pkg.name) == 0 ||
                strcasecmp(other->title, pkg.title) == 0)
                { duplicate = true; break; }
            const char* other_url_key;
            if (url_keys) {
                if (!(key_flags[i] & 1)) {
                    identity_key(other->url, other->variant, url_keys[i], sizeof(url_keys[i]));
                    key_flags[i] |= 1;
                }
                other_url_key = url_keys[i];
            } else {
                identity_key(other->url, other->variant, identity_a, sizeof(identity_a));
                other_url_key = identity_a;
            }
            if (strcasecmp(other_url_key, pkg_url_key) == 0)
                { duplicate = true; break; }
            if (other->download_url[0]) {
                const char* other_dl_key;
                if (dl_keys) {
                    if (!(key_flags[i] & 2)) {
                        identity_key(other->download_url, other->variant, dl_keys[i], sizeof(dl_keys[i]));
                        key_flags[i] |= 2;
                    }
                    other_dl_key = dl_keys[i];
                } else {
                    identity_key(other->download_url, other->variant, identity_a, sizeof(identity_a));
                    other_dl_key = identity_a;
                }
                if (strcasecmp(other_dl_key, pkg_dl_key) == 0)
                    { duplicate = true; break; }
            }
            /* Validated SHAs are 64 lowercase hex chars, so the identity key
             * ("sha|variant") compares equal iff sha and variant both match. */
            if (strcasecmp(other->sha256, pkg.sha256) == 0 &&
                strcasecmp(other->variant, pkg.variant) == 0)
                { duplicate = true; break; }
            if (other->archive_sha256[0] && pkg.archive_sha256[0]) {
                identity_key(other->archive_sha256, other->variant, identity_a,
                             sizeof(identity_a));
                identity_key(pkg.archive_sha256, pkg.variant, identity_b,
                             sizeof(identity_b));
                if (strcasecmp(identity_a, identity_b) == 0)
                    { duplicate = true; break; }
            }
            const char* other_path;
            if (path_keys) {
                if (!(key_flags[i] & 4)) {
                    package_install_path(other, path_keys[i], sizeof(path_keys[i]));
                    key_flags[i] |= 4;
                }
                other_path = path_keys[i];
            } else {
                package_install_path(other, path_b, sizeof(path_b));
                other_path = path_b;
            }
            if (path_a[0] && strcasecmp(other_path, path_a) == 0)
                { duplicate = true; break; }
        }
        if (duplicate || hb_list_push(out, &pkg) != 0) {
            if (stats) stats->skipped++;
            continue;
        }
        if (stats) stats->packages++;
    }
    free(url_keys);
    free(dl_keys);
    free(path_keys);
    free(key_flags);
    free(tokens);
    free(text);
    return 0;
}
