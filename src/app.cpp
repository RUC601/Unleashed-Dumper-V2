#include "app.hpp"
#include "json.hpp"
#include <windows.h>
#include <fstream>

namespace ud {
App::App(fs::path runtime) : runtime_(std::move(runtime)) {
    state_.output = runtime_ / "output";
    const auto settings=runtime_/"settings.json";
    if(fs::exists(settings)) {
        try {
            const auto doc = json::load(settings);
            const auto parsed_lang = json::text(doc,"language")=="en"?Language::English:Language::Chinese;
            const auto parsed_acrylic = json::flag(doc,"glass_acrylic",true);
            int parsed_preset = 1;
            if (doc.HasMember("glass_preset") && doc["glass_preset"].IsInt()) {
                parsed_preset = std::clamp(doc["glass_preset"].GetInt(), 0, 3);
            }
            state_.language = parsed_lang;
            state_.glass_acrylic = parsed_acrylic;
            state_.glass_preset = parsed_preset;
        }
        catch(const std::exception&) { state_.message="Settings could not be read; using defaults"; }
    }
}
void App::save_settings_locked() {
    const auto target = runtime_ / "settings.json";
    auto tmp = target;
    tmp += L".tmp." + std::to_wstring(GetCurrentProcessId());
    {
        std::ofstream settings(tmp, std::ios::binary | std::ios::trunc);
        settings << "{\"language\":\"" << (state_.language==Language::English?"en":"zh")
                 << "\",\"glass_acrylic\":" << (state_.glass_acrylic?"true":"false")
                 << ",\"glass_preset\":" << state_.glass_preset << "}\n";
        if (!settings) {
            settings.close();
            std::error_code ignored; fs::remove(tmp, ignored);
            state_.error=true; state_.message="Settings changed for this session; settings.json could not be saved";
            return;
        }
    }
    if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code ignored; fs::remove(tmp, ignored);
        state_.error=true; state_.message="Settings changed for this session; settings.json could not be saved";
    }
}
void App::set_language(Language language) {
    std::scoped_lock lock(mutex_); state_.language=language;
    save_settings_locked();
}
void App::set_glass_acrylic(bool enabled) {
    std::scoped_lock lock(mutex_); state_.glass_acrylic=enabled;
    save_settings_locked();
}
void App::set_glass_preset(int preset, bool persist) {
    std::scoped_lock lock(mutex_);
    state_.glass_preset = std::clamp(preset, 0, 3);
    if (persist) save_settings_locked();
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
        if (!fs::exists(file))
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
                state_.input_name = utf8(file.filename().wstring()); input_.clear(); device_selected_ = false;
            }
            return;
        }
        // Selecting an offline source relinquishes the hardware session. Keeping
        // it alive here would block a second tool while this app only reads files.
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
            if (fs::exists(cov_path)) {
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
        std::scoped_lock lock(mutex_);
        for (size_t i = 0; i < state_.versions.candidates.size(); ++i) {
            if (state_.versions.candidates[i].region == region && state_.versions.entered[i].empty())
                state_.versions.entered[i] = folder_ver;
        }
        state_.saved = summary.pe_path.parent_path();
        state_.progress = 1.f;
        state_.message = "PE 镜像已导出：" + utf8(summary.pe_path.filename().wstring()) +
            (summary.code_complete ? "（代码完整）" : "（含缺页，详见 coverage.json）");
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

}
