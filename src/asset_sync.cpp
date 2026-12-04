#include "asset_sync.hpp"
#include "json.hpp"
#include <windows.h>
#include <algorithm>
#include <array>
#include <sstream>
#include <stdexcept>

namespace ud {
namespace {

std::wstring quote_arg(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    if (arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            if (backslashes) { out.append(backslashes, L'\\'); backslashes = 0; }
            out.push_back(c);
        }
    }
    if (backslashes) out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

std::wstring build_cmdline(const fs::path& exe, const std::vector<std::wstring>& args) {
    std::wstring cmd = quote_arg(exe.wstring());
    for (const auto& a : args) {
        cmd.push_back(L' ');
        cmd += quote_arg(a);
    }
    return cmd;
}

struct SubprocessResult {
    DWORD exit_code{1};
    bool cancelled{};
    std::string stdout_text;
};

SubprocessResult run_subprocess(
    const fs::path& exe,
    const std::vector<std::wstring>& args,
    std::stop_token stop,
    const std::function<void(const std::string&)>& on_stdout_line) {
    if (!fs::exists(exe)) {
        throw std::runtime_error("找不到静态资产提取器：" + utf8(exe.wstring()));
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE stdout_read = nullptr, stdout_write = nullptr;
    if (!CreatePipe(&stdout_read, &stdout_write, &sa, 0)) {
        throw std::runtime_error("无法创建子进程输出管道");
    }
    SetHandleInformation(stdout_read, HANDLE_FLAG_INHERIT, 0);

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = stdout_write;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi{};
    std::wstring cmd = build_cmdline(exe, args);
    const std::wstring workdir = exe.parent_path().wstring();
    const BOOL ok = CreateProcessW(
        exe.c_str(),
        cmd.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED,
        nullptr,
        workdir.empty() ? nullptr : workdir.c_str(),
        &si,
        &pi);

    CloseHandle(stdout_write);
    if (!ok) {
        CloseHandle(stdout_read);
        if (job) CloseHandle(job);
        throw std::runtime_error("无法启动 UnleashedAssetSync.exe (Windows error " + std::to_string(GetLastError()) + ")");
    }

    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    SubprocessResult res;
    std::string pending;
    std::array<char, 4096> buf{};

    while (true) {
        if (stop.stop_requested()) {
            res.cancelled = true;
            TerminateProcess(pi.hProcess, 1);
            break;
        }
        DWORD avail = 0;
        if (PeekNamedPipe(stdout_read, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            DWORD got = 0;
            const DWORD want = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
            if (ReadFile(stdout_read, buf.data(), want, &got, nullptr) && got > 0) {
                res.stdout_text.append(buf.data(), got);
                if (on_stdout_line) {
                    pending.append(buf.data(), got);
                    size_t nl = std::string::npos;
                    while ((nl = pending.find('\n')) != std::string::npos) {
                        std::string line = pending.substr(0, nl);
                        if (!line.empty() && line.back() == '\r') line.pop_back();
                        pending.erase(0, nl + 1);
                        if (!line.empty()) on_stdout_line(line);
                    }
                }
            }
            continue;
        }
        const DWORD wait_rc = WaitForSingleObject(pi.hProcess, 35);
        if (wait_rc == WAIT_OBJECT_0) {
            // Drain any remaining bytes after process exit
            while (PeekNamedPipe(stdout_read, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                DWORD got = 0;
                const DWORD want = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
                if (!ReadFile(stdout_read, buf.data(), want, &got, nullptr) || got == 0) break;
                res.stdout_text.append(buf.data(), got);
                if (on_stdout_line) {
                    pending.append(buf.data(), got);
                    size_t nl = std::string::npos;
                    while ((nl = pending.find('\n')) != std::string::npos) {
                        std::string line = pending.substr(0, nl);
                        if (!line.empty() && line.back() == '\r') line.pop_back();
                        pending.erase(0, nl + 1);
                        if (!line.empty()) on_stdout_line(line);
                    }
                }
            }
            if (on_stdout_line && !pending.empty()) {
                if (pending.back() == '\r') pending.pop_back();
                if (!pending.empty()) on_stdout_line(pending);
            }
            break;
        }
    }

    WaitForSingleObject(pi.hProcess, 2000);
    GetExitCodeProcess(pi.hProcess, &res.exit_code);
    CloseHandle(pi.hProcess);
    CloseHandle(stdout_read);
    if (job) CloseHandle(job);
    return res;
}

} // namespace

fs::path find_asset_sync_exe(const fs::path& runtime) {
    const std::array<fs::path, 4> candidates{{
        runtime / L"tools" / L"asset-sync" / L"UnleashedAssetSync.exe",
        runtime / L"UnleashedAssetSync.exe",
        runtime.parent_path() / L"tools" / L"asset-sync" / L"UnleashedAssetSync.exe",
        runtime.parent_path() / L"asset_sync" / L"bin" / L"Release" / L"net10.0" / L"win-x64" / L"publish" / L"UnleashedAssetSync.exe",
    }};
    for (const auto& c : candidates) {
        std::error_code ec;
        if (!c.empty() && fs::is_regular_file(c, ec)) return c;
    }
    return candidates[0];
}

fs::path detect_default_ow_dir() {
    const std::array<fs::path, 5> candidates{{
        L"E:\\SteamLibrary\\steamapps\\common\\Overwatch",
        L"D:\\SteamLibrary\\steamapps\\common\\Overwatch",
        L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Overwatch",
        L"C:\\Program Files (x86)\\Overwatch",
        L"D:\\Overwatch",
    }};
    for (const auto& c : candidates) {
        std::error_code ec;
        if (fs::is_directory(c, ec) && (fs::exists(c / L"data", ec) || fs::exists(c / L"_retail_", ec))) {
            return c;
        }
    }
    return {};
}

fs::path detect_default_un_assets_dir(const fs::path& runtime) {
    // Walk up from Dumper V2 runtime to see if sibling 01_PRODUCTS/un-dma-v3/assets exists
    fs::path cur = runtime;
    for (int depth = 0; depth < 6 && !cur.empty(); ++depth) {
        const fs::path v3 = cur / L"un-dma-v3" / L"assets";
        std::error_code ec;
        if (fs::is_directory(v3, ec)) return v3;
        const fs::path v2 = cur / L"un-dma-v2" / L"assets";
        if (fs::is_directory(v2, ec)) return v2;
        if (cur == cur.parent_path()) break;
        cur = cur.parent_path();
    }
    return runtime / L"output" / L"un-assets";
}

AssetScanReport parse_asset_scan_json(const std::string& json_text) {
    rapidjson::Document d;
    d.Parse(json_text.data(), json_text.size());
    if (d.HasParseError() || !d.IsObject()) {
        throw std::runtime_error("资产扫描返回的 JSON 格式无效");
    }

    AssetScanReport r;
    r.ok = json::flag(d, "ok", false);
    r.ow_dir = json::text(d, "ow_dir");
    r.assets_dir = json::text(d, "assets_dir");
    r.client_version = json::text(d, "client_version");
    r.build_version = static_cast<uint32_t>(json::number(d, "build_version", 0));
    r.region = json::text(d, "region");
    r.crypto_status = json::text(d, "crypto_status", "error");
    r.extra_keyring_count = static_cast<int>(json::number(d, "extra_keyring_count", 0));
    r.error = json::text(d, "error");
    r.hero_total = static_cast<int>(json::number(d, "hero_total", 0));
    r.hero_new_count = static_cast<int>(json::number(d, "hero_new_count", 0));
    r.map_total = static_cast<int>(json::number(d, "map_total", 0));
    r.map_new_count = static_cast<int>(json::number(d, "map_new_count", 0));

    if (d.HasMember("heroes") && d["heroes"].IsArray()) {
        for (const auto& h : d["heroes"].GetArray()) {
            if (!h.IsObject()) continue;
            AssetHeroRow row;
            row.hero_id_hex = json::text(h, "hero_id_hex");
            row.hero_low_hex = json::text(h, "hero_low_hex");
            row.guid = json::text(h, "guid");
            row.name = json::text(h, "name");
            row.zh_name = json::text(h, "zh_name");
            row.slug = json::text(h, "slug");
            row.role = json::text(h, "role");
            row.has_avatar = json::flag(h, "has_avatar", false);
            row.has_overlay = json::flag(h, "has_overlay", false);
            row.ability_total = static_cast<int>(json::number(h, "ability_total", 0));
            row.ability_missing = static_cast<int>(json::number(h, "ability_missing", 0));
            row.is_new = json::flag(h, "is_new", false);
            r.heroes.push_back(std::move(row));
        }
    }

    if (d.HasMember("maps") && d["maps"].IsArray()) {
        for (const auto& m : d["maps"].GetArray()) {
            if (!m.IsObject()) continue;
            AssetMapRow row;
            row.hex_id = json::text(m, "hex_id");
            row.map_index = static_cast<uint32_t>(json::number(m, "map_index", 0));
            row.name = json::text(m, "name");
            row.mode = json::text(m, "mode");
            row.tri_filename = json::text(m, "tri_filename");
            row.exists = json::flag(m, "exists", false);
            row.is_new = json::flag(m, "is_new", false);
            r.maps.push_back(std::move(row));
        }
    }

    return r;
}

bool parse_asset_progress_line(const std::string& line, AssetProgressEvent& out) {
    rapidjson::Document d;
    d.Parse(line.data(), line.size());
    if (d.HasParseError() || !d.IsObject()) return false;

    out = {};
    out.type = json::text(d, "event");
    if (out.type.empty()) return false;

    if (out.type == "progress") {
        out.done = static_cast<int>(json::number(d, "done", 0));
        out.total = static_cast<int>(json::number(d, "total", 1));
        out.stage = json::text(d, "stage");
        out.item = json::text(d, "item");
        return true;
    }

    if (out.type == "done") {
        out.summary.ok = json::flag(d, "ok", false);
        out.summary.client_version = json::text(d, "client_version");
        out.summary.build_version = static_cast<uint32_t>(json::number(d, "build_version", 0));
        out.summary.crypto_status = json::text(d, "crypto_status");
        out.summary.error = json::text(d, "error");
        out.summary.assets_dir = wide(json::text(d, "assets_dir"));
        out.summary.scaffold_dir = wide(json::text(d, "scaffold_dir"));
        out.summary.scaffold_hpp = wide(json::text(d, "scaffold_hpp"));
        out.summary.heroes_processed = static_cast<int>(json::number(d, "heroes_processed", 0));
        out.summary.maps_processed = static_cast<int>(json::number(d, "maps_processed", 0));
        out.summary.maps_written = static_cast<int>(json::number(d, "maps_written", 0));
        if (d.HasMember("hero_results") && d["hero_results"].IsArray()) {
            for (const auto& hr : d["hero_results"].GetArray()) {
                if (hr.IsObject() && hr.HasMember("warnings") && hr["warnings"].IsArray()) {
                    for (const auto& w : hr["warnings"].GetArray()) {
                        if (w.IsString()) out.summary.warnings.emplace_back(w.GetString(), w.GetStringLength());
                    }
                }
            }
        }
        if (d.HasMember("map_results") && d["map_results"].IsArray()) {
            for (const auto& mr : d["map_results"].GetArray()) {
                if (mr.IsObject() && mr.HasMember("warning") && mr["warning"].IsString()) {
                    out.summary.warnings.emplace_back(mr["warning"].GetString(), mr["warning"].GetStringLength());
                }
            }
        }
        return true;
    }

    if (out.type == "error") {
        out.error = json::text(d, "error");
        return true;
    }

    return false;
}

AssetScanReport run_asset_scan(
    const fs::path& runtime,
    const fs::path& ow_dir,
    const fs::path& assets_dir,
    const fs::path& cmf_override_path,
    const fs::path& extra_keyring_path,
    std::stop_token stop,
    const Progress& progress) {
    if (ow_dir.empty() || !fs::exists(ow_dir)) {
        throw std::runtime_error("Overwatch 客户端目录无效或不存在");
    }
    const fs::path exe = find_asset_sync_exe(runtime);
    if (progress) progress(0.15f, "正在读取本地 CASC 清单与差异…");

    std::vector<std::wstring> args{
        L"scan",
        L"--ow-dir", ow_dir.wstring(),
        L"--assets-dir", assets_dir.wstring(),
    };
    if (!cmf_override_path.empty() && fs::exists(cmf_override_path)) {
        args.push_back(L"--cmf-override");
        args.push_back(cmf_override_path.wstring());
    }
    if (!extra_keyring_path.empty() && fs::exists(extra_keyring_path)) {
        args.push_back(L"--extra-keyring");
        args.push_back(extra_keyring_path.wstring());
    }

    const auto sub = run_subprocess(exe, args, stop, nullptr);
    if (sub.cancelled) {
        throw std::runtime_error("资产扫描已取消");
    }
    if (sub.stdout_text.empty()) {
        throw std::runtime_error("UnleashedAssetSync 未返回输出（exit=" + std::to_string(sub.exit_code) + "）");
    }
    auto report = parse_asset_scan_json(sub.stdout_text);
    if (progress) progress(1.f, report.ok ? "资产差异扫描完成" : ("扫描受阻：" + report.crypto_status));
    return report;
}

AssetSyncSummary run_asset_sync(
    const fs::path& runtime,
    const AssetSyncRequest& request,
    std::stop_token stop,
    const Progress& progress) {
    if (request.ow_dir.empty() || !fs::exists(request.ow_dir)) {
        throw std::runtime_error("Overwatch 客户端目录无效或不存在");
    }
    if (request.assets_dir.empty()) {
        throw std::runtime_error("目标 UN assets 目录不能为空");
    }
    const fs::path exe = find_asset_sync_exe(runtime);

    std::vector<std::wstring> args{
        L"sync",
        L"--ow-dir", request.ow_dir.wstring(),
        L"--assets-dir", request.assets_dir.wstring(),
        L"--heroes", wide(request.heroes_filter),
        L"--maps", wide(request.maps_filter),
        L"--jsonl-progress",
    };
    if (!request.scaffold_dir.empty()) {
        args.push_back(L"--scaffold-dir");
        args.push_back(request.scaffold_dir.wstring());
    }
    if (!request.cmf_override_path.empty() && fs::exists(request.cmf_override_path)) {
        args.push_back(L"--cmf-override");
        args.push_back(request.cmf_override_path.wstring());
    }
    if (!request.extra_keyring_path.empty() && fs::exists(request.extra_keyring_path)) {
        args.push_back(L"--extra-keyring");
        args.push_back(request.extra_keyring_path.wstring());
    }
    if (request.overwrite) args.push_back(L"--overwrite");
    if (request.force_override) args.push_back(L"--force-override");

    AssetSyncSummary final_summary;
    bool got_done = false;
    std::string last_err;

    const auto sub = run_subprocess(exe, args, stop, [&](const std::string& line) {
        AssetProgressEvent ev;
        if (!parse_asset_progress_line(line, ev)) return;
        if (ev.type == "progress") {
            const float ratio = ev.total > 0 ? std::clamp(static_cast<float>(ev.done) / static_cast<float>(ev.total), 0.02f, 0.98f) : 0.1f;
            if (progress) progress(ratio, "[" + ev.stage + "] " + ev.item);
        } else if (ev.type == "done") {
            final_summary = std::move(ev.summary);
            got_done = true;
        } else if (ev.type == "error") {
            last_err = ev.error;
        }
    });

    if (sub.cancelled) {
        throw std::runtime_error("资产提取已取消");
    }
    if (!got_done) {
        throw std::runtime_error(!last_err.empty() ? last_err : ("资产提取异常中止 (exit=" + std::to_string(sub.exit_code) + ")"));
    }
    if (!final_summary.ok) {
        throw std::runtime_error(!final_summary.error.empty() ? final_summary.error : "资产提取失败");
    }
    if (progress) progress(1.f, "资产提取完成");
    return final_summary;
}

} // namespace ud
