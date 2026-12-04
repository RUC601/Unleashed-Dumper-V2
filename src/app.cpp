#include "app.hpp"
#include "json.hpp"
#include <windows.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>
#include <algorithm>
#include <fstream>

namespace ud {
App::App(fs::path runtime) : runtime_(std::move(runtime)) {
    state_.output = runtime_ / "output";
    state_.ow_client_dir = detect_default_ow_dir();
    state_.un_assets_dir = detect_default_un_assets_dir(runtime_);

    const auto settings = runtime_ / "settings.json";
    std::error_code ec;
    if (fs::exists(settings, ec)) {
        try {
            const auto doc = json::load(settings);
            const auto parsed_lang = json::nullable_text(doc, "language") == "en" ? Language::English : Language::Chinese;
            const auto parsed_acrylic = json::flag(doc, "glass_acrylic", true);
            int parsed_preset = 1;
            if (doc.HasMember("glass_preset") && doc["glass_preset"].IsInt()) {
                parsed_preset = std::clamp(doc["glass_preset"].GetInt(), 0, 3);
            }
            state_.language = parsed_lang;
            state_.glass_acrylic = parsed_acrylic;
            state_.glass_preset = parsed_preset;

            const auto saved_ow = json::nullable_text(doc, "ow_client_dir");
            if (!saved_ow.empty()) state_.ow_client_dir = wide(saved_ow);
            const auto saved_assets = json::nullable_text(doc, "un_assets_dir");
            if (!saved_assets.empty()) state_.un_assets_dir = wide(saved_assets);
            const auto saved_cmf = json::nullable_text(doc, "cmf_override_path");
            if (!saved_cmf.empty()) state_.cmf_override_path = wide(saved_cmf);
            const auto saved_kr = json::nullable_text(doc, "extra_keyring_path");
            if (!saved_kr.empty()) state_.extra_keyring_path = wide(saved_kr);
        } catch (const std::exception&) {
            state_.message = "Settings could not be read; using defaults";
        }
    }
}

void App::save_settings_locked() {
    const auto target = runtime_ / "settings.json";
    auto tmp = target;
    tmp += L".tmp." + std::to_wstring(GetCurrentProcessId());

    rapidjson::StringBuffer buf;
    rapidjson::PrettyWriter<rapidjson::StringBuffer> w(buf);
    auto put_str = [&](const char* k, const std::string& v) {
        w.Key(k);
        w.String(v.data(), static_cast<rapidjson::SizeType>(v.size()));
    };
    w.StartObject();
    put_str("language", state_.language == Language::English ? "en" : "zh");
    w.Key("glass_acrylic"); w.Bool(state_.glass_acrylic);
    w.Key("glass_preset"); w.Int(state_.glass_preset);
    put_str("ow_client_dir", utf8(state_.ow_client_dir.wstring()));
    put_str("un_assets_dir", utf8(state_.un_assets_dir.wstring()));
    put_str("cmf_override_path", utf8(state_.cmf_override_path.wstring()));
    put_str("extra_keyring_path", utf8(state_.extra_keyring_path.wstring()));
    w.EndObject();

    {
        std::ofstream settings(tmp, std::ios::binary | std::ios::trunc);
        settings.write(buf.GetString(), static_cast<std::streamsize>(buf.GetSize()));
        settings.put('\n');
        if (!settings) {
            settings.close();
            std::error_code ignored; fs::remove(tmp, ignored);
            state_.error = true; state_.message = "Settings changed for this session; settings.json could not be saved";
            return;
        }
    }
    if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code ignored; fs::remove(tmp, ignored);
        state_.error = true; state_.message = "Settings changed for this session; settings.json could not be saved";
    }
}

void App::set_language(Language language) {
    std::scoped_lock lock(mutex_); state_.language = language;
    save_settings_locked();
}
void App::set_glass_acrylic(bool enabled, bool persist) {
    std::scoped_lock lock(mutex_); state_.glass_acrylic = enabled;
    if (persist) save_settings_locked();
}
void App::set_glass_preset(int preset, bool persist) {
    std::scoped_lock lock(mutex_);
    state_.glass_preset = std::clamp(preset, 0, 3);
    if (persist) save_settings_locked();
}
void App::set_workspace(int workspace) {
    std::scoped_lock lock(mutex_);
    state_.active_workspace = std::clamp(workspace, 0, 1);
}
void App::set_ow_client_dir(const fs::path& dir) {
    std::scoped_lock lock(mutex_);
    if (!state_.busy) {
        state_.ow_client_dir = dir;
        save_settings_locked();
    }
}
void App::set_un_assets_dir(const fs::path& dir) {
    std::scoped_lock lock(mutex_);
    if (!state_.busy) {
        state_.un_assets_dir = dir;
        save_settings_locked();
    }
}
void App::set_cmf_override_path(const fs::path& file) {
    std::scoped_lock lock(mutex_);
    if (!state_.busy) {
        state_.cmf_override_path = file;
        save_settings_locked();
    }
}
void App::set_extra_keyring_path(const fs::path& file) {
    std::scoped_lock lock(mutex_);
    if (!state_.busy) {
        state_.extra_keyring_path = file;
        save_settings_locked();
    }
}

App::~App() {
    worker_.request_stop();
    if (worker_.joinable()) worker_.join();
    std::shared_ptr<DmaSession> old_dma;
    { std::scoped_lock lock(mutex_); old_dma = std::move(dma_); }
}
ViewState App::view() const { std::scoped_lock lock(mutex_); return state_; }
void App::progress(float value, const std::string& text) {
    std::scoped_lock lock(mutex_); state_.progress = value; state_.message = text;
}
void App::set_version(const std::string& version) {
    std::scoped_lock lock(mutex_);
    if (!state_.busy && state_.versions.selected >= 0) state_.versions.entered[state_.versions.selected] = version;
}
void App::select_line(int index) {
    std::scoped_lock lock(mutex_);
    if (!state_.busy && state_.versions.selected != index) {
        state_.versions.select(index); state_.result.reset(); state_.saved.clear();
        state_.message = "已选择 " + state_.versions.region() + "，可修改版本后开始分析";
    }
}
void App::set_output(const fs::path& output) {
    std::scoped_lock lock(mutex_); if (!state_.busy) state_.output = output;
}
void App::fetch_version() {
    task("获取 CN / World / Nexon 最新版本…", [this](std::stop_token stop) {
        auto candidates = latest_versions(stop);
        std::scoped_lock lock(mutex_);
        state_.versions.candidates = std::move(candidates);
        state_.message = "候选已更新，选择本次使用的线路；手填版本已保留";
    });
}
void App::finish(Result result, const std::string& version, const fs::path& output) {
    result.archive_version = version;
    result.archive_version = result_version(result);
    auto completed = std::make_shared<Result>(std::move(result));
    {
        std::scoped_lock lock(mutex_); state_.result = completed; state_.saved.clear();
        for (size_t i = 0; i < state_.versions.candidates.size(); ++i)
            if (state_.versions.candidates[i].region == completed->region && state_.versions.entered[i].empty()) state_.versions.entered[i] = completed->archive_version;
        state_.message = completed->cancelled ? "已取消，保留部分结果" : "分析完成，正在保存";
    }
    if (completed->cancelled) return;
    const auto saved = save_bundle(*completed, output, view().language);
    std::scoped_lock lock(mutex_); state_.saved = saved;
    std::error_code ec;
    if (completed->cmf.valid && fs::exists(saved / "cmf_override.json", ec)) {
        state_.cmf_override_path = saved / "cmf_override.json";
        save_settings_locked();
    }
    state_.message = completed->profile == "not connected" ? "本线路提取方法待接入，输入信息已按版本保存" : completed->located_count() ? "分析完成，已按版本保存到本地" : "分析完成，未找到已支持的字段；结果已保存";
}
void App::task(const std::string& message, std::function<void(std::stop_token)> work) {
    {
        std::scoped_lock lock(mutex_);
        if (state_.busy) return;
        state_.busy = true; state_.error = false; state_.progress = 0; state_.message = message;
    }
    worker_ = std::jthread([this, work = std::move(work)](std::stop_token stop) {
        try { work(stop); }
        catch (const std::exception& error) { std::scoped_lock lock(mutex_); state_.error = true; state_.message = error.what(); }
        std::scoped_lock lock(mutex_); state_.busy = false;
    });
}
void App::open(const fs::path& file, bool scan_immediately) {
    const auto current = view();
    if (current.busy) return;
    task("打开输入", [this, file, scan_immediately, region = current.versions.region(), version = current.versions.version(), output = current.output](std::stop_token stop) {
        std::error_code ec;
        if (!fs::exists(file, ec))
            throw std::runtime_error("无法打开文件：" + utf8(file.filename().wstring()));
        if (file.extension() == L".json" && json::text(json::load(file), "schema") == "unleashed-dumper-result/2") {
            auto result = std::make_shared<Result>(load_result(file));
            std::shared_ptr<DmaSession> old_dma;
            {
                std::scoped_lock lock(mutex_);
                old_dma = std::move(dma_);
                state_.connected = false;
                state_.result = result; state_.message = "已打开保存结果"; state_.can_scan = false;
                for (size_t i = 0; i < state_.versions.candidates.size(); ++i) if (state_.versions.candidates[i].region == result->region) {
                    state_.versions.select(static_cast<int>(i)); state_.versions.entered[i] = result_version(*result); break;
                }
                state_.saved = file.parent_path();
                if (fs::exists(state_.saved / "cmf_override.json", ec)) {
                    state_.cmf_override_path = state_.saved / "cmf_override.json";
                    save_settings_locked();
                }
                state_.input_name = utf8(file.filename().wstring()); input_.clear(); device_selected_ = false;
            }
            return;
        }
        {
            std::shared_ptr<DmaSession> old_dma;
            {
                std::scoped_lock lock(mutex_);
                old_dma = std::move(dma_);
                state_.connected = false; device_selected_ = false;
                state_.can_scan = false; input_.clear();
            }
        }
        const bool analyze = scan_immediately && !region.empty();
        std::string detected_region;
        std::string detected_version;
        if (!analyze && region.empty()) {
            auto cov_path = file;
            cov_path.replace_extension(L".coverage.json");
            if (fs::exists(cov_path, ec)) {
                try {
                    const auto cov = json::load(cov_path);
                    const auto r = json::text(cov, "region");
                    if (r == "CN" || r == "WORLD" || r == "NEXON") {
                        detected_region = r;
                        detected_version = json::text(cov, "archive_version");
                    }
                } catch (const std::exception&) {}
            }
        }
        if (analyze) {
            auto image = Image::load(file, stop, [this](float p, const std::string& t) { progress(p, t); });
            auto result = scan(image, runtime_ / "rules.json", runtime_, region, stop, [this](float p, const std::string& t) { progress(p, t); });
            finish(std::move(result), version, output);
        } else { std::scoped_lock lock(mutex_); state_.result.reset(); }
        std::scoped_lock lock(mutex_);
        input_ = file; device_selected_ = false; state_.input_name = utf8(file.filename().wstring()); state_.can_scan = true;
        if (!detected_region.empty() && state_.versions.selected < 0) {
            for (size_t i = 0; i < state_.versions.candidates.size(); ++i) {
                if (state_.versions.candidates[i].region == detected_region) {
                    state_.versions.select(static_cast<int>(i));
                    if (!detected_version.empty() && state_.versions.entered[i].empty())
                        state_.versions.entered[i] = detected_version;
                    break;
                }
            }
        }
        if (!analyze) {
            state_.saved.clear();
            state_.message = state_.versions.selected >= 0
                ? "已选择输入，可点击开始分析"
                : "已选择输入，请先在上方选择线路和版本后开始分析";
        }
    });
}
void App::connect() {
    task("连接 DMA，读取目标文件头", [this](std::stop_token stop) {
        auto device = std::make_shared<DmaSession>(runtime_);
        auto target = device->identify();
        if (stop.stop_requested()) { progress(0, "连接已取消"); return; }
        std::scoped_lock lock(mutex_);
        dma_ = std::move(device); device_selected_ = true; input_.clear();
        state_.connected = true; state_.can_scan = true; state_.input_name = "DMA · Overwatch.exe · PID " + std::to_string(target.pid);
        state_.result.reset(); state_.message = "DMA 已连接，点击开始扫描";
    });
}
void App::disconnect() {
    task("断开 DMA", [this](std::stop_token) {
        std::shared_ptr<DmaSession> old_dma;
        {
            std::scoped_lock lock(mutex_);
            old_dma = std::move(dma_);
            state_.connected = false;
            if (device_selected_) { device_selected_ = false; state_.can_scan = false; state_.input_name.clear(); }
            state_.message = "DMA 已断开";
        }
    });
}
void App::run() {
    const auto current = view();
    if (!current.can_scan || current.versions.selected < 0) return;
    task("开始分析", [this, region = current.versions.region(), version = current.versions.version(), output = current.output](std::stop_token stop) {
        std::shared_ptr<DmaSession> session;
        fs::path file_path;
        bool use_dma = false;
        {
            std::scoped_lock lock(mutex_);
            use_dma = device_selected_;
            session = dma_;
            file_path = input_;
        }
        const auto update = [this](float p, const std::string& t) { progress(p, t); };
        if (use_dma && !session) throw std::runtime_error("DMA 已断开，请重新连接");
        auto image = use_dma ? session->capture(stop, update) : Image::load(file_path, stop, update);
        finish(scan(image, runtime_ / "rules.json", runtime_, region, stop, update), version, output);
    });
}
void App::dump_pe(const fs::path& parent) {
    const auto current = view();
    if (current.busy || !current.connected) return;
    if (current.versions.selected < 0) {
        std::scoped_lock lock(mutex_);
        state_.error = true;
        state_.message = "请先在左侧选择线路（CN / World / Nexon）后再导出 PE 镜像";
        return;
    }
    const auto root_dir = parent.empty() ? current.output : parent;
    const auto region = current.versions.region();
    const auto entered_version = current.versions.version();
    task("DMA 采集并导出 IDA PE 镜像", [this, root_dir, region, entered_version](std::stop_token stop) {
        std::shared_ptr<DmaSession> session;
        {
            std::scoped_lock lock(mutex_);
            session = dma_;
        }
        if (!session) throw std::runtime_error("DMA 未连接，请先连接 DMA");
        const auto update = [this](float p, const std::string& t) { progress(std::min(0.85f, p * 4.5f), t); };
        auto image = session->capture(stop, update);
        if (stop.stop_requested() || image.cancelled) {
            progress(0.f, "PE 镜像采集已取消");
            return;
        }
        progress(0.90f, "正在重建内存布局 PE 与覆盖清单…");
        const std::string raw_ver = !entered_version.empty() ? entered_version : image.version;
        const std::string folder_ver = archive_version_folder(region, raw_ver);
        const fs::path target_dir = allocate_pe_dump_dir(root_dir, region, folder_ver);
        const auto summary = save_pe_dump(image, target_dir, {}, region, folder_ver);
        const auto cmf = extract_cmf_crypto(image, stop);
        fs::path cmf_path;
        if (cmf.valid) {
            cmf_path = save_cmf_override(cmf, target_dir, parse_build_number(folder_ver));
        }
        std::scoped_lock lock(mutex_);
        for (size_t i = 0; i < state_.versions.candidates.size(); ++i) {
            if (state_.versions.candidates[i].region == region && state_.versions.entered[i].empty())
                state_.versions.entered[i] = folder_ver;
        }
        if (!cmf_path.empty()) {
            state_.cmf_override_path = cmf_path;
            save_settings_locked();
        }
        state_.saved = summary.pe_path.parent_path();
        state_.progress = 1.f;
        state_.message = "PE 镜像已导出：" + utf8(summary.pe_path.filename().wstring()) +
            (cmf.valid ? "（已自动提取 cmf_override.json）" : (summary.code_complete ? "（代码完整）" : "（含缺页，详见 coverage.json）"));
    });
}
void App::cancel() { worker_.request_stop(); progress(view().progress, "正在取消，保留已取得的部分结果"); }
void App::save(const fs::path& parent) {
    const auto result = view().result;
    if (!result) return;
    task("保存结果", [this, result, parent](std::stop_token) {
        const auto directory = save_bundle(*result, parent, view().language);
        { std::scoped_lock lock(mutex_); state_.saved = directory; }
        progress(1.f, "已导出：" + utf8(directory.wstring()));
    });
}

void App::scan_assets() {
    const auto cur = view();
    if (cur.busy) return;
    task("扫描本地 Overwatch 客户端资产差异…", [this, ow = cur.ow_client_dir, assets = cur.un_assets_dir, cmf = cur.cmf_override_path, kr = cur.extra_keyring_path](std::stop_token stop) {
        auto report = std::make_shared<AssetScanReport>(run_asset_scan(
            runtime_, ow, assets, cmf, kr, stop, [this](float p, const std::string& t) { progress(p, t); }));
        std::scoped_lock lock(mutex_);
        state_.asset_report = report;
        state_.error = !report->ok;
        if (report->ok) {
            state_.message = "扫描完成：英雄 " + std::to_string(report->hero_total) + "（新增/缺项 " + std::to_string(report->hero_new_count) +
                "），地图 " + std::to_string(report->map_total) + "（新增/缺项 " + std::to_string(report->map_new_count) + "）";
        } else {
            state_.message = report->crypto_status == "unsupported-build"
                ? "客户端版本 " + std::to_string(report->build_version) + " 暂未内置 CMF 密钥，请先在偏移分析页加载当日 PE 导出 cmf_override.json"
                : (!report->error.empty() ? report->error : "资产扫描失败");
        }
    });
}

void App::sync_assets(AssetSyncRequest request) {
    const auto cur = view();
    if (cur.busy) return;
    if (request.ow_dir.empty()) request.ow_dir = cur.ow_client_dir;
    if (request.assets_dir.empty()) request.assets_dir = cur.un_assets_dir;
    if (request.cmf_override_path.empty()) request.cmf_override_path = cur.cmf_override_path;
    if (request.extra_keyring_path.empty()) request.extra_keyring_path = cur.extra_keyring_path;

    task("正在提取静态资产…", [this, request = std::move(request)](std::stop_token stop) {
        auto summary = std::make_shared<AssetSyncSummary>(run_asset_sync(
            runtime_, request, stop, [this](float p, const std::string& t) { progress(p, t); }));
        // Refresh diff report right after sync completes
        std::shared_ptr<AssetScanReport> refreshed;
        try {
            refreshed = std::make_shared<AssetScanReport>(run_asset_scan(
                runtime_, request.ow_dir, request.assets_dir, request.cmf_override_path, request.extra_keyring_path, stop));
        } catch (...) {}

        std::scoped_lock lock(mutex_);
        state_.asset_summary = summary;
        if (refreshed) state_.asset_report = refreshed;
        if (!summary->scaffold_dir.empty()) state_.last_scaffold_dir = summary->scaffold_dir;
        if (!summary->scaffold_hpp.empty()) state_.last_scaffold_hpp = summary->scaffold_hpp;
        state_.saved = request.assets_dir;
        state_.progress = 1.f;
        state_.message = "提取完成：英雄 " + std::to_string(summary->heroes_processed) +
            "，地图 " + std::to_string(summary->maps_written) + "/" + std::to_string(summary->maps_processed) +
            (summary->warnings.empty() ? "" : ("（警告 " + std::to_string(summary->warnings.size()) + " 条）"));
    });
}

void App::export_cmf_override_from_result() {
    const auto cur = view();
    if (cur.busy || !cur.result || !cur.result->cmf.valid) return;
    task("从当前 PE 分析结果导出 cmf_override.json…", [this, res = cur.result, out_root = cur.output, saved_dir = cur.saved, build_hint = cur.asset_report ? cur.asset_report->build_version : 0u](std::stop_token) {
        const uint32_t build = build_hint ? build_hint : parse_build_number(result_version(*res));
        const fs::path target_dir = !saved_dir.empty() ? saved_dir : (out_root / wide(local_date_ymd()));
        const fs::path file = save_cmf_override(res->cmf, target_dir, build);
        std::scoped_lock lock(mutex_);
        state_.cmf_override_path = file;
        save_settings_locked();
        state_.progress = 1.f;
        state_.message = "已导出 CMF 密钥覆盖：" + utf8(file.wstring());
    });
}

}
