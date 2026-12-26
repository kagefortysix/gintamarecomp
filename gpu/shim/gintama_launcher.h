// SPDX-FileCopyrightText: Copyright 2026 gintamarecomp contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GintamaLaunchConfig {
    char game_dir[1024];
    char user_dir[1024];
    char out_dir[1024];
    char config_path[1024];
    char boot_file[1024];
    char content_file[1024];
    int win_width;
    int win_height;
} GintamaLaunchConfig;

/* Shows the native SDL3 + Dear ImGui pre-launch settings UI.
 * Loads defaults from cfg (and cfg->config_path if present), lets the user edit
 * Game / Graphics / Controls / Audio settings, writes gintama.ini + applies BB_* env vars,
 * prepares boot-linked.bin if needed, and returns:
 *   1 = user clicked PLAY (cfg populated, ready to boot)
 *   0 = user closed the launcher / clicked Exit
 */
int gintama_launcher_run(GintamaLaunchConfig* cfg);

/* Loads saved settings from cfg->config_path and applies BB_* env vars without showing UI
 * (used when launching with --play / --no-launcher). */
void gintama_launcher_apply_saved(GintamaLaunchConfig* cfg);

#ifdef __cplusplus
}
#endif
