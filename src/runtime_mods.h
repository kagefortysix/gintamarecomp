// SPDX-FileCopyrightText: Copyright 2026 gintamarecomp contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize the per-Title-ID virtual loose-file mod overlay from <user_dir>/mods/<title_id>/.
 * Automatically registers the O(1) file resolver with runtime_file.c. */
void runtime_mods_init(const char *user_dir, const char *title_id);

/* Resolve a relative /app0/ asset path (case-insensitive) against active mods in priority order.
 * Returns 1 and writes the host path to out on match, 0 if unmodded, or -1 if matched but
 * the host path does not fit in out_size (caller should return ENAMETOOLONG). */
int runtime_mods_resolve(const char *rel_path, char *out, size_t out_size);

int runtime_mods_active_count(void);
size_t runtime_mods_file_count(void);

/* Query active mod metadata by index (0 .. runtime_mods_active_count() - 1).
 * Any output buffer may be NULL. Returns 1 on success, 0 if index is out of range. */
int runtime_mods_active_info(int index, char *name_out, size_t name_sz,
                             char *dir_out, size_t dir_sz,
                             char *root_out, size_t root_sz);

#ifdef __cplusplus
}
#endif
