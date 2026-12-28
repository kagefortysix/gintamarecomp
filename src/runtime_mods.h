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

#ifdef __cplusplus
}
#endif
