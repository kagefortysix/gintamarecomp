// SPDX-FileCopyrightText: Copyright 2026 gintamarecomp contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

struct Ps4PkgInfo {
    bool valid = false;
    bool is_fpkg = false;
    std::string content_id;
    std::string title_id;
    std::string title;
    std::string app_ver;
    std::string category; // "gd" = Base Game, "gp" = Update Patch, "ac" = DLC
    uint64_t pkg_size = 0;
    uint64_t pfs_offset = 0;
    uint64_t pfs_size = 0;
};

struct Ps4PkgProgress {
    std::atomic<uint64_t> done_bytes{0};
    std::atomic<uint64_t> total_bytes{0};
    std::atomic<uint32_t> files_done{0};
    std::atomic<uint32_t> files_total{0};
    std::atomic<bool> cancel_requested{false};
    std::mutex mu;
    std::string current_file;

    void SetCurrentFile(const std::string& f) {
        std::scoped_lock lock(mu);
        current_file = f;
    }

    std::string CurrentFile() {
        std::scoped_lock lock(mu);
        return current_file;
    }
};

// Inspect a PS4 .pkg file header and param.sfo without extracting.
Ps4PkgInfo InspectPs4Pkg(const std::filesystem::path& pkg_path, std::string& err);

// Extract a zero-passcode PS4 fPKG (base game or update patch) into dest_dir.
// Uses only standard zero-passcode SHA-256 / HMAC-SHA256 / AES-128-XTS derivation (no Sony retail keys).
bool InstallPs4Pkg(const std::filesystem::path& pkg_path, const std::filesystem::path& dest_dir,
                   Ps4PkgProgress& progress, std::string& err,
                   const std::string& passcode = "00000000000000000000000000000000");
