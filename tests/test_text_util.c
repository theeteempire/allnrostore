// SPDX-License-Identifier: MIT
// Host-side unit tests for source/text_util.c (no Switch SDK required).
#include "text_util.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);  \
            failures++;                                                      \
        }                                                                    \
    } while (0)

#define CHECK_STR(actual, expected)                                          \
    do {                                                                     \
        const char* a_ = (actual);                                           \
        const char* e_ = (expected);                                         \
        if (strcmp(a_, e_) != 0) {                                           \
            fprintf(stderr, "FAIL %s:%d  expected \"%s\" got \"%s\"\n",      \
                    __FILE__, __LINE__, e_, a_);                             \
            failures++;                                                      \
        }                                                                    \
    } while (0)

static void test_suffix(void) {
    CHECK(ends_with_ci("game.nro", ".NRO"));
    CHECK(!ends_with_ci("game.nro", ".zip"));
    CHECK(!ends_with_ci("nro", ".nro"));
    CHECK(!ends_with_ci(NULL, ".nro"));
}

static void test_paths(void) {
    CHECK(path_equal_ci("sdmc:/switch/a.nro", "SDMC:/SWITCH/A.NRO"));
    CHECK(!path_equal_ci("", ""));
    CHECK(!path_equal_ci("a", "b"));
    CHECK(!path_equal_ci(NULL, "a"));
}

static void test_sanitize(void) {
    char buf[64];
    sanitize_name_component("Kai Menu/Music!?", buf, sizeof(buf));
    CHECK_STR(buf, "Kai-Menu-Music");
    sanitize_name_component("///", buf, sizeof(buf));
    CHECK_STR(buf, "app");
    sanitize_name_component("a.b-c_d", buf, sizeof(buf));
    CHECK_STR(buf, "a.b-c_d");
    sanitize_name_component("nx2-brerun.", buf, sizeof(buf));
    CHECK_STR(buf, "nx2-brerun");
}

static void test_trim(void) {
    char buf[64];
    strcpy(buf, "1.2.3\r\nrest");
    trim_newline(buf);
    CHECK_STR(buf, "1.2.3");
    strcpy(buf, "no-newline");
    trim_newline(buf);
    CHECK_STR(buf, "no-newline");
}

static void test_normalize_version(void) {
    char buf[64];
    normalize_version("vv1.2.0", buf, sizeof(buf));
    CHECK_STR(buf, "1.2.0");
    normalize_version("V2.0", buf, sizeof(buf));
    CHECK_STR(buf, "2.0");
    normalize_version("  v1.0  ", buf, sizeof(buf));
    CHECK_STR(buf, "1.0");
    normalize_version("version", buf, sizeof(buf));
    CHECK_STR(buf, "version");
    normalize_version("", buf, sizeof(buf));
    CHECK_STR(buf, "");
    normalize_version(NULL, buf, sizeof(buf));
    CHECK_STR(buf, "");
    /* Truncation must stay NUL terminated. */
    normalize_version("123456789", buf, 5);
    CHECK_STR(buf, "1234");
}

static void test_url_asset(void) {
    char buf[128];
    CHECK(url_asset_name("https://x/y/app.nro", buf, sizeof(buf)));
    CHECK_STR(buf, "app.nro");
    CHECK(url_asset_name("https://x/y/app.nro?token=1", buf, sizeof(buf)));
    CHECK_STR(buf, "app.nro");
    CHECK(!url_asset_name("https://x/y/app nro", buf, sizeof(buf)));
    CHECK(!url_asset_name("https://x/y/", buf, sizeof(buf)));
    CHECK(!url_asset_name("https://x/y/..", buf, sizeof(buf)));
    CHECK(!url_asset_name(NULL, buf, sizeof(buf)));
}

static void test_age(void) {
    char buf[64];
    format_age_at(1000, 1000 + 59, buf, sizeof(buf));
    CHECK_STR(buf, "released 0 min ago");
    format_age_at(1000, 1000 + 3600ULL * 3, buf, sizeof(buf));
    CHECK_STR(buf, "released 3 h ago");
    format_age_at(1000, 1000 + 86400ULL * 2, buf, sizeof(buf));
    CHECK_STR(buf, "released 2 days ago");
    format_age_at(0, 1000, buf, sizeof(buf));
    CHECK_STR(buf, "released unknown");
    format_age_at(2000, 1000, buf, sizeof(buf));
    CHECK_STR(buf, "released 0 min ago");
}

int main(void) {
    test_suffix();
    test_paths();
    test_sanitize();
    test_trim();
    test_normalize_version();
    test_url_asset();
    test_age();

    if (failures) {
        fprintf(stderr, "text_util: %d failure(s)\n", failures);
        return 1;
    }
    printf("text_util: all tests passed\n");
    return 0;
}
