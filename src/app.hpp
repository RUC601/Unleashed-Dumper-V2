#pragma once
#include "dumper.hpp"
#include "asset_sync.hpp"
#include <mutex>
#include <thread>

namespace ud {
struct ViewState {
    bool busy{}, connected{}, can_scan{}, error{};
    bool glass_acrylic{true};
    int glass_preset{1};
    int active_workspace{0}; // 0 = Offsets, 1 = Asset Sync
    Language language{Language::Chinese};
    float progress{};
    std::string message{"请选择线路，打开 PE 或连接 DMA"}, input_name;
    VersionSelection versions;
    fs::path output, saved;
    std::shared_ptr<const Result> result;

    // Static Asset Sync workspace state
    fs::path ow_client_dir;
    fs::path un_assets_dir;
    fs::path cmf_override_path;
    fs::path extra_keyring_path;
    fs::path last_scaffold_dir;
    fs::path last_scaffold_hpp;
    std::shared_ptr<const AssetScanReport> asset_report;
    std::shared_ptr<const AssetSyncSummary> asset_summary;
};
class App {
public:
    explicit App(fs::path runtime);
    ~App();
    ViewState view() const;
    void open(const fs::path& file, bool scan_immediately = false);
    void connect();
    void disconnect();
    void run();
    void dump_pe(const fs::path& parent = {});
    void cancel();
    void save(const fs::path& parent);
    void fetch_version();
    void select_line(int index);
    void set_version(const std::string& version);
    void set_output(const fs::path& output);
    void set_language(Language language);
    void set_glass_acrylic(bool enabled, bool persist = true);
    void set_glass_preset(int preset, bool persist = true);

    // Asset Sync workspace actions
    void set_workspace(int workspace);
    void set_ow_client_dir(const fs::path& dir);
    void set_un_assets_dir(const fs::path& dir);
    void set_cmf_override_path(const fs::path& file);
    void set_extra_keyring_path(const fs::path& file);
    void scan_assets();
    void sync_assets(AssetSyncRequest request);
    void export_cmf_override_from_result();
private:
    void save_settings_locked();
    void task(const std::string& message, std::function<void(std::stop_token)> work);
    void progress(float value, const std::string& message);
    void finish(Result result, const std::string& version, const fs::path& output);
    mutable std::mutex mutex_;
    ViewState state_;
    fs::path runtime_, input_;
    bool device_selected_{};
    std::shared_ptr<DmaSession> dma_;
    std::jthread worker_;
};
void initialize_theme(float scale);
void draw_ui(App& app, void* window);
void load_ui_assets(void* device, const fs::path& runtime);
void release_ui_assets();
}
