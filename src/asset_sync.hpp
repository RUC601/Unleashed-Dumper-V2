#pragma once
#include "dumper.hpp"
#include <string>
#include <vector>

namespace ud {

struct AssetHeroRow {
    std::string hero_id_hex;
    std::string hero_low_hex;
    std::string guid;
    std::string name;
    std::string zh_name;
    std::string slug;
    std::string role;
    bool has_avatar{};
    bool has_overlay{};
    int ability_total{};
    int ability_missing{};
    bool is_new{};
};

struct AssetMapRow {
    std::string hex_id;
    uint32_t map_index{};
    std::string name;
    std::string mode;
    std::string tri_filename;
    bool exists{};
    bool is_new{};
};

struct AssetScanReport {
    bool ok{};
    std::string ow_dir;
    std::string assets_dir;
    std::string client_version;
    uint32_t build_version{};
    std::string region;
    std::string crypto_status; // "built-in" | "override" | "unsupported-build" | "invalid-client" | "error"
    int extra_keyring_count{};
    std::string error;
    int hero_total{};
    int hero_new_count{};
    int map_total{};
    int map_new_count{};
    std::vector<AssetHeroRow> heroes;
    std::vector<AssetMapRow> maps;
};

struct AssetSyncRequest {
    fs::path ow_dir;
    fs::path assets_dir;
    fs::path cmf_override_path;
    fs::path extra_keyring_path;
    fs::path scaffold_dir;
    std::string heroes_filter{"none"}; // "new" | "all" | "none" | "ana,doctrine"
    std::string maps_filter{"none"};   // "new" | "all" | "none" | "0688,00D4"
    bool overwrite{};
    bool force_override{};
};

struct AssetSyncSummary {
    bool ok{};
    std::string client_version;
    uint32_t build_version{};
    std::string crypto_status;
    std::string error;
    fs::path assets_dir;
    fs::path scaffold_dir;
    fs::path scaffold_hpp;
    int heroes_processed{};
    int maps_processed{};
    int maps_written{};
    std::vector<std::string> warnings;
};

struct AssetProgressEvent {
    std::string type; // "progress" | "done" | "error"
    int done{};
    int total{};
    std::string stage;
    std::string item;
    std::string error;
    AssetSyncSummary summary;
};

fs::path find_asset_sync_exe(const fs::path& runtime);
fs::path detect_default_ow_dir();
fs::path detect_default_un_assets_dir(const fs::path& runtime);

AssetScanReport parse_asset_scan_json(const std::string& json_text);
bool parse_asset_progress_line(const std::string& line, AssetProgressEvent& out);

AssetScanReport run_asset_scan(
    const fs::path& runtime,
    const fs::path& ow_dir,
    const fs::path& assets_dir,
    const fs::path& cmf_override_path,
    const fs::path& extra_keyring_path,
    std::stop_token stop = {},
    const Progress& progress = {});

AssetSyncSummary run_asset_sync(
    const fs::path& runtime,
    const AssetSyncRequest& request,
    std::stop_token stop = {},
    const Progress& progress = {});

} // namespace ud
