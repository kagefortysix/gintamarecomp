// SPDX-FileCopyrightText: Copyright 2026 gintamarecomp contributors
// SPDX-License-Identifier: GPL-2.0-or-later
// Gintama Rumble / Gintama Ranbu (Tamsoft / Bandai Namco):
//   CUSA08201 = Japan (銀魂乱舞 AV EDITION)
//   CUSA08278 = Asia (English)
//   CUSA08279 = Asia (Chinese / Korean / English)
// Runs on the generic GPU/runtime paths first; game-specific AOB hooks (FPS, aspect ratio,
// input, mod overrides) will live here so a single binary supports CUSA08201, CUSA08278, and CUSA08279.
#include "game_profile.h"

namespace Game {
namespace {
constexpr const char* Serials[] = {"CUSA08201", "CUSA08278", "CUSA08279"};
} // namespace

extern const Profile GintamaProfile = {
    .name = "Gintama Rumble",
    .serials = Serials,
    .install_hooks = nullptr,
    .dynamic_writers = {},
    .buffer_copy_shader = 0,
    .camera_aspect = false,
    .host_only_allocations = 0,
};

} // namespace Game
