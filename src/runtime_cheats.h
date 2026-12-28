// SPDX-FileCopyrightText: Copyright 2026 gintamarecomp contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t address;
    uint64_t size;
    unsigned flags; /* bit 4 = R, bit 2 = W, bit 1 = X */
} RuntimeCheatSegment;

typedef struct {
    char id[48];
    char name[96];
    char description[160];
    int is_custom;
    int is_mod_bundled;
    int available;
    int enabled;
    uint64_t patch_offset;
} RuntimeCheatInfo;

/* Shared deterministic persistence ID generator for custom GoldHEN .shn / .json entries.
 * Incorporates normalized source filename, per-file entry index, and full entry name so
 * identical names in different files or colliding sanitized slugs never share a key. */
static inline void runtime_cheats_format_custom_id(const char *prefix, const char *filename,
                                                   int file_entry_idx, const char *name,
                                                   char *out, size_t out_sz) {
    uint32_t h = 2166136261u;
    if (filename) {
        for (const unsigned char *p = (const unsigned char *)filename; *p; ++p) {
            unsigned char c = (*p >= 'A' && *p <= 'Z') ? (unsigned char)(*p + 32) : *p;
            h ^= c;
            h *= 16777619u;
        }
    }
    h ^= 0x1fu;
    h *= 16777619u;
    unsigned int idx_u = (unsigned int)file_entry_idx;
    for (int b = 0; b < 4; ++b) {
        h ^= (idx_u >> (b * 8)) & 0xffu;
        h *= 16777619u;
    }
    h ^= 0x1fu;
    h *= 16777619u;
    if (name) {
        for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
            h ^= *p;
            h *= 16777619u;
        }
    }

    char slug[28];
    size_t j = 0;
    if (name) {
        for (size_t i = 0; name[i] && j + 1 < sizeof(slug); ++i) {
            unsigned char c = (unsigned char)name[i];
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
                slug[j++] = (char)((c >= 'A' && c <= 'Z') ? (c + 32) : c);
            } else if (j > 0 && slug[j - 1] != '_') {
                slug[j++] = '_';
            }
        }
    }
    while (j > 0 && slug[j - 1] == '_') --j;
    slug[j] = '\0';

    if (j == 0) {
        snprintf(out, out_sz, "%s_%08x_%d", prefix ? prefix : "c", h, file_entry_idx);
    } else {
        snprintf(out, out_sz, "%s_%08x_%s", prefix ? prefix : "c", h, slug);
    }
}

void runtime_cheats_init(unsigned char *image, size_t image_size, size_t text_size,
                         const RuntimeCheatSegment *segments, size_t segment_count,
                         unsigned char *cave_base, size_t cave_size,
                         const char *title_id, const char *app_ver, const char *user_dir);

const char *runtime_cheats_title_id(void);
const char *runtime_cheats_app_ver(void);

int runtime_cheats_count(void);
int runtime_cheats_get(int index, RuntimeCheatInfo *out);
int runtime_cheats_set_enabled(int index, int enable);

int runtime_cheats_builtin_count(void);
int runtime_cheats_builtin_info(int index, RuntimeCheatInfo *out);

#ifdef __cplusplus
}
#endif
