// SPDX-License-Identifier: MIT
// Host-side unit tests for source/kaihen_plugins.c (no Switch SDK required).
#include "kaihen_plugins.h"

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

static const char* SHA = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

static void test_names(void) {
    CHECK(kaihen_plugin_name_valid("ftpd"));
    CHECK(kaihen_plugin_name_valid("webfm"));
    CHECK(!kaihen_plugin_name_valid(""));
    CHECK(!kaihen_plugin_name_valid("../evil"));
    CHECK(!kaihen_plugin_name_valid("ftpd.nso"));
    CHECK(!kaihen_plugin_name_valid("FTPD"));
    CHECK(!kaihen_plugin_name_valid("a b"));
    char long_name[64];
    memset(long_name, 'a', sizeof(long_name) - 1);
    long_name[sizeof(long_name) - 1] = '\0';
    CHECK(!kaihen_plugin_name_valid(long_name));
}

static void test_package_gate(void) {
    CHECK(kaihen_plugin_package_ok("ftpd.nso", "https://example.com/ftpd.nso", "kaiHEN plugin", SHA, ""));
    CHECK(kaihen_plugin_package_ok("plugin.zip", "https://example.com/p.zip", "kaiHEN plugin", SHA,
                                    "kaihen/plugins/ftpd.nso"));
    CHECK(!kaihen_plugin_package_ok("ftpd.elf", "https://example.com/ftpd.elf", "", SHA, ""));
    CHECK(!kaihen_plugin_package_ok("ftpd.zip", "https://example.com/atmosphere/plugins/ftpd.zip", "", SHA,
                                     "atmosphere/plugins/ftpd.nso"));
    CHECK(!kaihen_plugin_package_ok("ftpd.nso", "http://example.com/ftpd.nso", "", SHA, ""));
    CHECK(!kaihen_plugin_package_ok("ftpd.nso", "https://example.com/ftpd.nso", "Switch 1 only", SHA, ""));
    CHECK(!kaihen_plugin_package_ok("ftpd.nso", "https://example.com/ftpd.nso", "", "abc", ""));
    CHECK(!kaihen_plugin_package_ok("ftpd.zip", "https://example.com/p.zip", "", SHA, "kaihen/plugins/ftpd.elf"));
}

static void test_toolbox(void) {
    KaihenToolbox toolbox;
    CHECK(kaihen_toolbox_parse("{\"auto_start\": false, \"requires_reboot\": true, \"load_priority\": 42}",
                               &toolbox) == 0);
    CHECK(!toolbox.auto_start);
    CHECK(toolbox.requires_reboot);
    CHECK(toolbox.load_priority == 42);
    char text[256];
    CHECK(kaihen_toolbox_format(&(KaihenToolbox){true, false, 100}, text, sizeof(text)) == 0);
    CHECK(strcmp(text, "{\"auto_start\": true, \"requires_reboot\": false, \"load_priority\": 100}\n") == 0);
    const char* path = "test-toolbox.json";
    CHECK(kaihen_toolbox_write_default(path) == 0);
    CHECK(kaihen_toolbox_set_auto_start(path, false) == 0);
    CHECK(kaihen_toolbox_read(path, &toolbox) == 0);
    CHECK(!toolbox.auto_start);
    CHECK(toolbox.load_priority == 100);
    remove(path);
}

static void test_paths(void) {
    char dir[512], nso[512], toolbox[512];
    CHECK(kaihen_plugin_paths("ftpd", dir, sizeof(dir), nso, sizeof(nso),
                              toolbox, sizeof(toolbox)) == 0);
    CHECK(strcmp(dir, "sdmc:/kaihen/plugins/ftpd") == 0);
    CHECK(strcmp(nso, "sdmc:/kaihen/plugins/ftpd/ftpd.nso") == 0);
    CHECK(strcmp(toolbox, "sdmc:/kaihen/plugins/ftpd/toolbox.json") == 0);
    CHECK(kaihen_plugin_paths("../evil", dir, sizeof(dir), nso, sizeof(nso),
                              toolbox, sizeof(toolbox)) != 0);
}

int main(void) {
    test_names();
    test_package_gate();
    test_toolbox();
    test_paths();
    if (failures) {
        fprintf(stderr, "kaihen_plugins: %d failure(s)\n", failures);
        return 1;
    }
    printf("kaihen_plugins: all tests passed\n");
    return 0;
}
