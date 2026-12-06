// SPDX-License-Identifier: MIT
#include "text_util.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

bool ends_with_ci(const char* text, const char* suffix) {
    if (!text || !suffix)
        return false;
    const size_t text_length = strlen(text);
    const size_t suffix_length = strlen(suffix);
    return suffix_length <= text_length &&
           strcasecmp(text + text_length - suffix_length, suffix) == 0;
}

bool path_equal_ci(const char* left, const char* right) {
    if (!left || !right)
        return false;
    return left[0] && right[0] && strcasecmp(left, right) == 0;
}

void sanitize_name_component(const char* in, char* out, size_t out_size) {
    if (!out || out_size == 0)
        return;
    out[0] = '\0';
    if (!in)
        in = "";
    size_t j = 0;
    for (size_t i = 0; in[i] && j + 1 < out_size; i++) {
        unsigned char c = (unsigned char)in[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') {
            out[j++] = (char)c;
        } else if (j && out[j - 1] != '-') {
            out[j++] = '-';
        }
    }
    while (j > 0 && (out[j - 1] == '-' || out[j - 1] == '.'))
        j--;
    out[j] = '\0';
    if (!out[0])
        snprintf(out, out_size, "app");
}

void trim_newline(char* text) {
    if (!text)
        return;
    text[strcspn(text, "\r\n")] = '\0';
}

void normalize_version(const char* in, char* out, size_t out_size) {
    if (!out || out_size == 0)
        return;
    out[0] = '\0';
    if (!in)
        return;
    while (*in == ' ' || *in == '\t')
        in++;
    const char* digits = in;
    while (*digits == 'v' || *digits == 'V')
        digits++;
    if (isdigit((unsigned char)*digits))
        in = digits;
    size_t length = strlen(in);
    while (length > 0 && (in[length - 1] == ' ' || in[length - 1] == '\t' ||
                          in[length - 1] == '\r' || in[length - 1] == '\n'))
        length--;
    if (length >= out_size)
        length = out_size - 1;
    memcpy(out, in, length);
    out[length] = '\0';
}

bool url_asset_name(const char* url, char* out, size_t out_size) {
    if (!url || !out || out_size == 0)
        return false;
    const char* slash = strrchr(url, '/');
    if (!slash || !slash[1])
        return false;
    const char* end = strchr(slash + 1, '?');
    const size_t length = end ? (size_t)(end - slash - 1) : strlen(slash + 1);
    if (!length || length >= out_size)
        return false;
    for (size_t i = 0; i < length; i++) {
        const char c = slash[1 + i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_'))
            return false;
    }
    memcpy(out, slash + 1, length);
    out[length] = '\0';
    /* Never let "." / ".." through: the name is used to build an SD path. */
    if (strcmp(out, ".") == 0 || strcmp(out, "..") == 0) {
        out[0] = '\0';
        return false;
    }
    return true;
}

void format_age_at(unsigned long long published, unsigned long long now,
                   char* out, size_t out_size) {
    if (!out || out_size == 0)
        return;
    if (!published) {
        snprintf(out, out_size, "released unknown");
        return;
    }
    const unsigned long long age = now > published ? now - published : 0;
    if (age < 3600) {
        snprintf(out, out_size, "released %llu min ago", age / 60);
    } else if (age < 86400) {
        snprintf(out, out_size, "released %llu h ago", age / 3600);
    } else {
        snprintf(out, out_size, "released %llu days ago", age / 86400);
    }
}
