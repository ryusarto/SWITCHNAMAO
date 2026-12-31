#pragma once

#include <cstdint>
#include <functional>
#include <string>

struct SelfUpdateInfo {
    bool available = false;
    std::string latest_version;
    std::string download_url;
    uint64_t asset_size = 0;
};

using SelfUpdateProgressFn = std::function<void(uint64_t downloaded, uint64_t total)>;

// Checks GitHub Releases API (https://api.github.com/repos/<owner_repo>/releases/latest)
// for a newer version than current_version (e.g. "2.2.0") with a .nro asset.
bool checkGithubSelfUpdate(const std::string& owner_repo,
                           const std::string& current_version,
                           SelfUpdateInfo& out_info);

// Downloads the new .nro to <target_nro_path>.new and atomically replaces target_nro_path.
bool applyGithubSelfUpdate(const SelfUpdateInfo& info,
                           const std::string& target_nro_path,
                           SelfUpdateProgressFn progress,
                           std::string& error_out);
