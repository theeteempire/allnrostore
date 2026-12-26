// SPDX-License-Identifier: MIT
// Host-side unit tests for source/version.c (no Switch SDK required).
#include "version.h"

#include <stdio.h>

static int failures;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);  \
            failures++;                                                      \
        }                                                                    \
    } while (0)

/* Returns 1 when newer, 0 when equal/older. */
#define NEWER(candidate, installed) (version_is_newer(candidate, installed) == 1)
#define NOT_NEWER(candidate, installed) (version_is_newer(candidate, installed) == 0)

static void test_basic(void) {
    CHECK(NEWER("2.15.0", "2.14.0"));
    CHECK(NEWER("2.15", "2.14"));
    CHECK(NOT_NEWER("2.14", "2.15"));
    CHECK(NOT_NEWER("2.15", "2.15"));
    CHECK(NOT_NEWER("2.15", "V2.15"));
    CHECK(NEWER("v2.16", "2.15"));
    CHECK(NEWER("1.2.10", "1.2.9"));
    CHECK(NOT_NEWER("1.2.9", "1.2.10"));
}

static void test_prerelease(void) {
    CHECK(NEWER("3.0.0-alpha.1", "2.15"));
    CHECK(NOT_NEWER("2.15", "3.0.0-alpha.1"));
    CHECK(NEWER("1.0.0", "1.0.0-beta"));
    CHECK(NOT_NEWER("1.0.0-beta", "1.0.0"));
    CHECK(NEWER("1.0.0-beta.2", "1.0.0-beta.1"));
}

static void test_floating_and_garbage(void) {
    CHECK(NOT_NEWER("latest", "1.0"));
    CHECK(NOT_NEWER("1.0", "latest"));
    CHECK(NOT_NEWER(NULL, "1.0"));
    CHECK(NOT_NEWER("1.0", NULL));
    CHECK(NOT_NEWER("", "1.0"));
    CHECK(NOT_NEWER("not-a-version", "1.0"));
}

static void test_real_world_tags(void) {
    CHECK(NEWER("2126.2-kaizhar3", "2126.1-kaizhar3"));
    CHECK(NEWER("0.0.38", "0.0.36"));
    CHECK(NOT_NEWER("0.0.36", "0.0.38"));
    CHECK(NEWER("1.0.5-Ounce", "1.0.4-Ounce"));
}

int main(void) {
    test_basic();
    test_prerelease();
    test_floating_and_garbage();
    test_real_world_tags();

    if (failures) {
        fprintf(stderr, "version: %d failure(s)\n", failures);
        return 1;
    }
    printf("version: all tests passed\n");
    return 0;
}
