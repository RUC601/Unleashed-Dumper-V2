#include "asset_sync.hpp"
#include "json.hpp"
#include <windows.h>
#include <algorithm>
#include <array>
#include <fstream>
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
    std::string stderr_text;
};

std::string trim_stderr_snippet(const std::string& raw) {
    if (raw.empty()) return {};
    size_t start = 0;
    while (start < raw.size() && (raw[start] == ' ' || raw[start] == '\t' || raw[start] == '\r' || raw[start] == '\n')) ++start;
    size_t end = raw.size();
    while (end > start && (raw[end - 1] == ' ' || raw[end - 1] == '\t' || raw[end - 1] == '\r' || raw[end - 1] == '\n')) --end;
    if (end <= start) return {};
    std::string s = raw.substr(start, std::min<size_t>(end - start, 320));
    for (char& c : s) {
        if (c == '\r' || c == '\n') c = ' ';
    }
    return s;
}

struct UniqueHandle {
    HANDLE h{};
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE handle) : h(handle) {}
    ~UniqueHandle() { reset(); }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    void reset(HANDLE next = nullptr) {
        if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
        h = next;
    }
    HANDLE get() const { return h; }
    explicit operator bool() const { return h != nullptr && h != INVALID_HANDLE_VALUE; }
};

SubprocessResult run_subprocess(
    const fs::path& exe,
    const std::vector<std::wstring>& args,
    std::stop_token stop,
    const std::function<void(const std::string&)>& on_stdout_line) {
    std::error_code ec;
    if (!fs::is_regular_file(exe, ec)) {
        throw std::runtime_error("找不到静态资产提取器：" + utf8(exe.wstring()));
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE raw_stdout_read = nullptr, raw_stdout_write = nullptr;
    if (!CreatePipe(&raw_stdout_read, &raw_stdout_write, &sa, 0)) {
        throw std::runtime_error("无法创建子进程输出管道");
    }
    UniqueHandle stdout_read(raw_stdout_read), stdout_write(raw_stdout_write);
    SetHandleInformation(stdout_read.get(), HANDLE_FLAG_INHERIT, 0);

    HANDLE raw_stderr_read = nullptr, raw_stderr_write = nullptr;
    if (!CreatePipe(&raw_stderr_read, &raw_stderr_write, &sa, 0)) {
        throw std::runtime_error("无法创建子进程错误管道");
    }
    UniqueHandle stderr_read(raw_stderr_read), stderr_write(raw_stderr_write);
    SetHandleInformation(stderr_read.get(), HANDLE_FLAG_INHERIT, 0);

    UniqueHandle job(CreateJobObjectW(nullptr, nullptr));
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = stdout_write.get();
    si.hStdError = stderr_write.get();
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

    stdout_write.reset();
    stderr_write.reset();
    if (!ok) {
        throw std::runtime_error("无法启动 UnleashedAssetSync.exe (Windows error " + std::to_string(GetLastError()) + ")");
    }

    UniqueHandle proc(pi.hProcess);
    UniqueHandle thread(pi.hThread);
    if (job) AssignProcessToJobObject(job.get(), proc.get());
    ResumeThread(thread.get());
    thread.reset();

    struct TerminateOnUnwind {
        HANDLE process{};
        bool armed{true};
        ~TerminateOnUnwind() {
            if (armed && process) {
                TerminateProcess(process, 1);
                WaitForSingleObject(process, 2000);
            }
        }
    } unwind_guard{proc.get()};

    SubprocessResult res;
    std::string pending;
    std::array<char, 4096> buf{};

    auto drain_stdout = [&]() -> bool {
        DWORD avail = 0;
        if (!PeekNamedPipe(stdout_read.get(), nullptr, 0, nullptr, &avail, nullptr) || avail == 0) return false;
        DWORD got = 0;
        const DWORD want = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
        if (!ReadFile(stdout_read.get(), buf.data(), want, &got, nullptr) || got == 0) return false;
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
        return true;
    };

    auto drain_stderr = [&]() -> bool {
        DWORD avail = 0;
        if (!PeekNamedPipe(stderr_read.get(), nullptr, 0, nullptr, &avail, nullptr) || avail == 0) return false;
        DWORD got = 0;
        const DWORD want = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
        if (!ReadFile(stderr_read.get(), buf.data(), want, &got, nullptr) || got == 0) return false;
        // Cap retained stderr to 64 KiB so verbose library logs never exhaust memory.
        if (res.stderr_text.size() < 65536) {
            const size_t keep = std::min<size_t>(got, 65536 - res.stderr_text.size());
            res.stderr_text.append(buf.data(), keep);
        }
        return true;
    };

    while (true) {
        if (stop.stop_requested()) {
            res.cancelled = true;
            TerminateProcess(proc.get(), 1);
            break;
        }
        const bool did_out = drain_stdout();
        const bool did_err = drain_stderr();
        if (did_out || did_err) continue;

        const DWORD wait_rc = WaitForSingleObject(proc.get(), 35);
        if (wait_rc == WAIT_OBJECT_0) {
            // Drain any remaining bytes after process exit
            while (drain_stdout() || drain_stderr()) {}
            if (on_stdout_line && !pending.empty()) {
                if (pending.back() == '\r') pending.pop_back();
                if (!pending.empty()) on_stdout_line(pending);
            }
            break;
        }
    }

    WaitForSingleObject(proc.get(), 2000);
    GetExitCodeProcess(proc.get(), &res.exit_code);
    unwind_guard.armed = false;
    return res;
}

bool is_valid_ow_dir(const fs::path& dir) {
    std::error_code ec;
    return !dir.empty() && fs::is_directory(dir, ec) &&
        (fs::exists(dir / L"data", ec) || fs::exists(dir / L"_retail_", ec));
}

bool is_existing_file(const fs::path& file) {
    std::error_code ec;
    return !file.empty() && fs::exists(file, ec) && !fs::is_directory(file, ec);
}

std::wstring read_reg_string(HKEY root, const wchar_t* subkey, const wchar_t* value_name) {
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegGetValueW(root, subkey, value_name, RRF_RT_REG_SZ, &type, nullptr, &bytes) != ERROR_SUCCESS || bytes < sizeof(wchar_t)) {
        return {};
    }
    std::wstring out(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(root, subkey, value_name, RRF_RT_REG_SZ, &type, out.data(), &bytes) != ERROR_SUCCESS) {
        return {};
    }
    while (!out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

void collect_steam_library_ow_dirs(std::vector<fs::path>& out) {
    const std::wstring steam_path = read_reg_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath");
    const std::wstring steam_user = steam_path.empty() ? read_reg_string(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath") : steam_path;
    if (steam_user.empty()) return;

    const fs::path steam_root(steam_user);
    out.push_back(steam_root / L"steamapps" / L"common" / L"Overwatch");

    const fs::path vdf = steam_root / L"steamapps" / L"libraryfolders.vdf";
    std::error_code ec;
    if (!fs::is_regular_file(vdf, ec)) return;
    std::ifstream in(vdf, std::ios::binary);
    std::string line;
    size_t lines = 0;
    while (std::getline(in, line) && ++lines < 4096) {
        const size_t key_pos = line.find("\"path\"");
        if (key_pos == std::string::npos) continue;
        const size_t q1 = line.find('"', key_pos + 6);
        if (q1 == std::string::npos) continue;
        const size_t q2 = line.find('"', q1 + 1);
        if (q2 == std::string::npos || q2 <= q1 + 1) continue;
        std::string raw = line.substr(q1 + 1, q2 - q1 - 1);
        std::string unescaped;
        unescaped.reserve(raw.size());
        for (size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] == '\\' && i + 1 < raw.size() && raw[i + 1] == '\\') {
                unescaped.push_back('\\');
                ++i;
            } else {
                unescaped.push_back(raw[i]);
            }
        }
        try {
            out.push_back(fs::path(wide(unescaped)) / L"steamapps" / L"common" / L"Overwatch");
        } catch (...) {}
    }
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
    std::vector<fs::path> candidates;
    // 1. Battle.net Overwatch install location in Windows Registry
    for (const wchar_t* key : {
             L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Overwatch",
             L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Overwatch",
         }) {
        const auto dir = read_reg_string(HKEY_LOCAL_MACHINE, key, L"InstallLocation");
        if (!dir.empty()) candidates.emplace_back(dir);
    }
    // 2. Steam libraries (registry + libraryfolders.vdf)
    collect_steam_library_ow_dirs(candidates);
    // 3. Common fallback locations across drives
    for (const wchar_t* fallback : {
             L"C:\\Program Files (x86)\\Overwatch",
             L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Overwatch",
             L"D:\\SteamLibrary\\steamapps\\common\\Overwatch",
             L"E:\\SteamLibrary\\steamapps\\common\\Overwatch",
             L"D:\\Overwatch",
         }) {
        candidates.emplace_back(fallback);
    }
    for (const auto& c : candidates) {
        if (is_valid_ow_dir(c)) return c;
    }
    return {};
}

fs::path detect_default_un_assets_dir(const fs::path& runtime) {
    // Optionally detect a sibling un-dma-v3/v2 assets directory if present; otherwise default to local output\un-assets.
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
    r.ow_dir = json::nullable_text(d, "ow_dir");
    r.assets_dir = json::nullable_text(d, "assets_dir");
    r.client_version = json::nullable_text(d, "client_version");
    r.build_version = static_cast<uint32_t>(json::number(d, "build_version", 0));
    r.region = json::nullable_text(d, "region");
    r.crypto_status = json::nullable_text(d, "crypto_status", "error");
    r.extra_keyring_count = static_cast<int>(json::number(d, "extra_keyring_count", 0));
    r.error = json::nullable_text(d, "error");
    r.hero_total = static_cast<int>(json::number(d, "hero_total", 0));
    r.hero_new_count = static_cast<int>(json::number(d, "hero_new_count", 0));
    r.map_total = static_cast<int>(json::number(d, "map_total", 0));
    r.map_new_count = static_cast<int>(json::number(d, "map_new_count", 0));

    if (d.HasMember("heroes") && d["heroes"].IsArray()) {
        for (const auto& h : d["heroes"].GetArray()) {
            if (!h.IsObject()) continue;
            AssetHeroRow row;
            row.hero_id_hex = json::nullable_text(h, "hero_id_hex");
            row.hero_low_hex = json::nullable_text(h, "hero_low_hex");
            row.guid = json::nullable_text(h, "guid");
            row.name = json::nullable_text(h, "name");
            row.zh_name = json::nullable_text(h, "zh_name");
            row.slug = json::nullable_text(h, "slug");
            row.role = json::nullable_text(h, "role");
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
            row.hex_id = json::nullable_text(m, "hex_id");
            row.map_index = static_cast<uint32_t>(json::number(m, "map_index", 0));
            row.name = json::nullable_text(m, "name");
            row.mode = json::nullable_text(m, "mode");
            row.tri_filename = json::nullable_text(m, "tri_filename");
            row.exists = json::flag(m, "exists", false);
            row.is_new = json::flag(m, "is_new", false);
            r.maps.push_back(std::move(row));
        }
    }

    return r;
}

bool parse_asset_progress_line(const std::string& line, AssetProgressEvent& out) {
    try {
        rapidjson::Document d;
        d.Parse(line.data(), line.size());
        if (d.HasParseError() || !d.IsObject()) return false;

        out = {};
        out.type = json::nullable_text(d, "event");
        if (out.type.empty()) return false;

        if (out.type == "progress") {
            out.done = static_cast<int>(json::number(d, "done", 0));
            out.total = static_cast<int>(json::number(d, "total", 1));
            out.stage = json::nullable_text(d, "stage");
            out.item = json::nullable_text(d, "item");
            return true;
        }

        if (out.type == "done") {
            out.summary.ok = json::flag(d, "ok", false);
            out.summary.client_version = json::nullable_text(d, "client_version");
            out.summary.build_version = static_cast<uint32_t>(json::number(d, "build_version", 0));
            out.summary.crypto_status = json::nullable_text(d, "crypto_status");
            out.summary.error = json::nullable_text(d, "error");
            out.summary.assets_dir = wide(json::nullable_text(d, "assets_dir"));
            out.summary.scaffold_dir = wide(json::nullable_text(d, "scaffold_dir"));
            out.summary.scaffold_hpp = wide(json::nullable_text(d, "scaffold_hpp"));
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
            out.error = json::nullable_text(d, "error");
            return true;
        }

        return false;
    } catch (const std::exception&) {
        out = {};
        return false;
    }
}

AssetScanReport run_asset_scan(
    const fs::path& runtime,
    const fs::path& ow_dir,
    const fs::path& assets_dir,
    const fs::path& cmf_override_path,
    const fs::path& extra_keyring_path,
    std::stop_token stop,
    const Progress& progress) {
    std::error_code ec;
    if (ow_dir.empty() || !fs::is_directory(ow_dir, ec)) {
        throw std::runtime_error("Overwatch 客户端目录无效或不存在");
    }
    if (!cmf_override_path.empty() && !is_existing_file(cmf_override_path)) {
        throw std::runtime_error("CMF 覆盖文件不存在：" + utf8(cmf_override_path.wstring()));
    }
    if (!extra_keyring_path.empty() && !is_existing_file(extra_keyring_path)) {
        throw std::runtime_error("额外 Keyring 文件不存在：" + utf8(extra_keyring_path.wstring()));
    }
    const fs::path exe = find_asset_sync_exe(runtime);
    if (progress) progress(0.15f, "正在读取本地 CASC 清单与差异…");

    std::vector<std::wstring> args{
        L"scan",
        L"--ow-dir", ow_dir.wstring(),
    };
    if (!assets_dir.empty()) {
        args.push_back(L"--assets-dir");
        args.push_back(assets_dir.wstring());
    }
    if (!cmf_override_path.empty()) {
        args.push_back(L"--cmf-override");
        args.push_back(cmf_override_path.wstring());
    }
    if (!extra_keyring_path.empty()) {
        args.push_back(L"--extra-keyring");
        args.push_back(extra_keyring_path.wstring());
    }

    const auto sub = run_subprocess(exe, args, stop, nullptr);
    if (sub.cancelled) {
        throw std::runtime_error("资产扫描已取消");
    }
    if (sub.stdout_text.empty()) {
        const auto err = trim_stderr_snippet(sub.stderr_text);
        throw std::runtime_error("UnleashedAssetSync 未返回输出（exit=" + std::to_string(sub.exit_code) +
            (err.empty() ? "）" : ("）：" + err)));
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
    std::error_code ec;
    if (request.ow_dir.empty() || !fs::is_directory(request.ow_dir, ec)) {
        throw std::runtime_error("Overwatch 客户端目录无效或不存在");
    }
    if (request.assets_dir.empty()) {
        throw std::runtime_error("目标 UN assets 目录不能为空");
    }
    if (!request.cmf_override_path.empty() && !is_existing_file(request.cmf_override_path)) {
        throw std::runtime_error("CMF 覆盖文件不存在：" + utf8(request.cmf_override_path.wstring()));
    }
    if (!request.extra_keyring_path.empty() && !is_existing_file(request.extra_keyring_path)) {
        throw std::runtime_error("额外 Keyring 文件不存在：" + utf8(request.extra_keyring_path.wstring()));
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
    if (!request.cmf_override_path.empty()) {
        args.push_back(L"--cmf-override");
        args.push_back(request.cmf_override_path.wstring());
    }
    if (!request.extra_keyring_path.empty()) {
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
        const auto err = !last_err.empty() ? last_err : trim_stderr_snippet(sub.stderr_text);
        throw std::runtime_error(!err.empty() ? err : ("资产提取异常中止 (exit=" + std::to_string(sub.exit_code) + ")"));
    }
    if (!final_summary.ok) {
        throw std::runtime_error(!final_summary.error.empty() ? final_summary.error : "资产提取失败");
    }
    if (progress) progress(1.f, "资产提取完成");
    return final_summary;
}

} // namespace ud
