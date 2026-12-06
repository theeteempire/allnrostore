// SPDX-License-Identifier: MIT
// Small pure string/path helpers shared by the store.
//
// These used to live as file-static functions inside main.c, which made them
// impossible to unit test. They have no dependency on the Switch SDK, so the
// CI host job compiles this file directly with the system compiler.
#pragma once

#include <stdbool.h>
#include <stddef.h>

/// Case-insensitive suffix test.
bool ends_with_ci(const char* text, const char* suffix);

/// Case-insensitive equality that treats empty strings as distinct.
bool path_equal_ci(const char* left, const char* right);

/// Replaces anything outside [A-Za-z0-9._-] with '-', trims trailing
/// separators, and falls back to "app" when nothing is left.
void sanitize_name_component(const char* in, char* out, size_t out_size);

/// Cuts a string at the first CR/LF.
void trim_newline(char* text);

/// Removes redundant leading 'v' prefixes so "vv1.2.0" and "V1.2.0" both
/// normalize to "1.2.0". Leaves non-version text ("version") untouched.
void normalize_version(const char* in, char* out, size_t out_size);

/// Extracts a plain asset file name from a URL, rejecting query strings and
/// characters that cannot be written to FAT/exFAT safely.
bool url_asset_name(const char* url, char* out, size_t out_size);

/// Formats a release age ("released 3 h ago"). `now` is passed explicitly so
/// the function is deterministic in tests.
void format_age_at(unsigned long long published, unsigned long long now,
                   char* out, size_t out_size);
