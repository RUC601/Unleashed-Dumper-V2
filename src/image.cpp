#include "dumper.hpp"
#include "json.hpp"
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>

namespace ud {
namespace {
template<class T> T integer(std::span<const uint8_t> data, size_t offset) {
    if (offset > data.size() || sizeof(T) > data.size() - offset) throw std::runtime_error("PE 文件头或数据范围不完整");
    T value;
    std::memcpy(&value, data.data() + offset, sizeof(value));
    return value;
}
void load_spans(Section& section, const json::Value& rows) {
    if (!rows.IsArray()) throw std::runtime_error("采集有效范围应为数组");
    uint64_t previous{};
    for (const auto& row : rows.GetArray()) {
        if (!row.IsArray() || row.Size() != 2) throw std::runtime_error("采集有效范围格式错误");
        auto begin = json::number(row[0]), size = json::number(row[1]);
        if (!size || begin < previous || begin > section.size || size > section.size - begin)
            throw std::runtime_error("采集有效范围重叠或越界");
        // Adjacent successful reads form one continuous byte range. Keeping a
        // boundary here would make a signature crossing it appear missing.
        if (!section.valid.empty() && begin == previous)
            section.valid.back().size += static_cast<uint32_t>(size);
        else section.valid.push_back({static_cast<uint32_t>(begin), static_cast<uint32_t>(size)});
        previous = begin + size;
    }
}
}

std::string utf8(const std::wstring& value) {
    if (value.empty()) return {};
    auto size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (!size) throw std::runtime_error("文本编码无效");
    std::string result(size, 0);
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
    return result;
}
std::wstring wide(const std::string& value) {
    if (value.empty()) return {};
    auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (!size) throw std::runtime_error("文本不是有效 UTF-8");
    std::wstring result(size, 0);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), size);
    return result;
}
fs::path executable_dir() {
    std::vector<wchar_t> path(32768);
    auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length == path.size()) throw std::runtime_error("无法定位程序目录");
    return fs::path(std::wstring(path.data(), length)).parent_path();
}
Bytes read_file(const fs::path& path, size_t limit) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) throw std::runtime_error("无法打开文件：" + utf8(path.filename().wstring()));
    const auto length = file.tellg();
    if (length < 0 || static_cast<uint64_t>(length) > limit) throw std::runtime_error("文件大小超出读取范围");
    Bytes bytes(static_cast<size_t>(length));
    file.seekg(0);
    if (!bytes.empty() && !file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        throw std::runtime_error("文件未完整读取");
    return bytes;
}
std::string sha256(std::span<const uint8_t> bytes) {
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) throw std::runtime_error("无法建立 SHA-256 校验");
    uint8_t digest[32]{};
    auto code = BCryptHash(algorithm, nullptr, 0, const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()), digest, sizeof(digest));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (code < 0) throw std::runtime_error("文件校验失败");
    std::ostringstream out;
    for (auto b : digest) out << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(b);
    return out.str();
}
std::string hex(uint64_t value) {
    std::ostringstream out;
    out << "0x" << std::uppercase << std::hex << value;
    return out.str();
}
std::string utc_now() {
    SYSTEMTIME value{};
    GetSystemTime(&value);
    char text[32];
    snprintf(text, sizeof(text), "%04u-%02u-%02uT%02u:%02u:%02uZ", value.wYear, value.wMonth, value.wDay, value.wHour, value.wMinute, value.wSecond);
    return text;
}

bool Section::contains(uint64_t address, size_t length) const {
    if (address < rva || address - rva > bytes.size() || length > bytes.size() - static_cast<size_t>(address - rva)) return false;
    const auto offset = address - rva;
    return std::any_of(valid.begin(), valid.end(), [&](Span span) {
        return offset >= span.offset && offset <= uint64_t(span.offset) + span.size && length <= uint64_t(span.offset) + span.size - offset;
    });
}
size_t Section::valid_bytes() const {
    if (valid.empty() || !size) return 0;
    std::vector<Span> sorted = valid;
    std::sort(sorted.begin(), sorted.end(), [](Span a, Span b) { return a.offset < b.offset; });
    size_t total{};
    uint32_t cursor{};
    for (const auto span : sorted) {
        if (span.offset >= size || !span.size) continue;
        const uint32_t begin = std::max(span.offset, cursor);
        const uint32_t end = std::min<uint32_t>(size, span.offset + std::min<uint32_t>(span.size, size - span.offset));
        if (end > begin) {
            total += end - begin;
            cursor = end;
        }
    }
    return total;
}
std::span<const uint8_t> Image::at(uint64_t rva, size_t length) const {
    for (const auto& section : sections)
        if (section.contains(rva, length)) return {section.bytes.data() + static_cast<size_t>(rva - section.rva), length};
    return {};
}
bool Image::code_complete() const {
    bool found = false;
    for (const auto& section : sections) if (section.flags & IMAGE_SCN_MEM_EXECUTE) {
        found = true;
        if (section.valid_bytes() != section.size) return false;
    }
    return found;
}
Image Image::header(std::span<const uint8_t> bytes) {
    if (integer<uint16_t>(bytes, 0) != IMAGE_DOS_SIGNATURE) throw std::runtime_error("请选择 x64 PE Dump、采集目录或保存的结果");
    const auto pe = integer<uint32_t>(bytes, 60);
    if (pe < 64 || pe > 65536 || integer<uint32_t>(bytes, pe) != IMAGE_NT_SIGNATURE) throw std::runtime_error("PE 文件头无效");
    if (integer<uint16_t>(bytes, pe + 4) != IMAGE_FILE_MACHINE_AMD64 || integer<uint16_t>(bytes, pe + 24) != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        throw std::runtime_error("当前支持 Windows x64 PE");
    const auto count = integer<uint16_t>(bytes, pe + 6), optional_size = integer<uint16_t>(bytes, pe + 20);
    if (!count || count > 96 || optional_size < 240) throw std::runtime_error("PE 节表无效");
    Image image;
    image.timestamp = integer<uint32_t>(bytes, pe + 8);
    image.preferred_base = integer<uint64_t>(bytes, pe + 24 + 24);
    image.image_size = integer<uint32_t>(bytes, pe + 24 + 56);
    image.header_size = integer<uint32_t>(bytes, pe + 24 + 60);
    if (image.image_size < 4096 || image.image_size > 512 * 1024 * 1024 || image.header_size > image.image_size)
        throw std::runtime_error("PE 映像大小无效或超出 512 MiB");
    const size_t header_copy = std::min<size_t>(bytes.size(), image.header_size ? image.header_size : 4096);
    image.header_bytes.assign(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(header_copy));
    uint64_t allocated{};
    for (size_t i = 0; i < count; ++i) {
        const size_t offset = pe + 24 + optional_size + i * 40;
        if (offset > bytes.size() || 40 > bytes.size() - offset) throw std::runtime_error("PE 节表未完整读取");
        Section section;
        auto name = reinterpret_cast<const char*>(bytes.data() + offset);
        section.name.assign(name, strnlen(name, 8));
        section.rva = integer<uint32_t>(bytes, offset + 12);
        section.raw_size = integer<uint32_t>(bytes, offset + 16);
        section.raw_offset = integer<uint32_t>(bytes, offset + 20);
        section.size = integer<uint32_t>(bytes, offset + 8);
        if (!section.size) section.size = section.raw_size;
        section.flags = integer<uint32_t>(bytes, offset + 36);
        if (section.rva > image.image_size || section.size > image.image_size - section.rva || (section.size && section.rva < image.header_size))
            throw std::runtime_error("PE 节范围超出映像");
        allocated += section.size;
        if (allocated > 512 * 1024 * 1024) throw std::runtime_error("PE 节大小总和超出范围");
        image.sections.push_back(std::move(section));
    }
    for (size_t i = 0; i < image.sections.size(); ++i) for (size_t j = 0; j < i; ++j) {
        const auto& a = image.sections[i]; const auto& b = image.sections[j];
        if (a.size && b.size && a.rva < uint64_t(b.rva) + b.size && b.rva < uint64_t(a.rva) + a.size)
            throw std::runtime_error("PE 节范围重叠");
    }
    return image;
}

void Image::read_version() {
    // Read only stored, valid resource bytes; a profile label is not an observed version.
    std::set<std::string> versions;
    for (const auto& section : sections) if (!(section.flags & IMAGE_SCN_MEM_EXECUTE) && section.name != ".rsrc") for (const auto span : section.valid) {
        const size_t end = static_cast<size_t>(span.offset) + span.size;
        for (size_t offset = span.offset; offset < end; ++offset) {
            if (section.bytes[offset] < '0' || section.bytes[offset] > '9' ||
                (offset > span.offset && ((section.bytes[offset - 1] >= '0' && section.bytes[offset - 1] <= '9') || section.bytes[offset - 1] == '.'))) continue;
            size_t at = offset;
            unsigned components{}, last{};
            bool valid = true;
            while (components < 5 && valid) {
                const auto start = at;
                unsigned value{};
                while (at < end && section.bytes[at] >= '0' && section.bytes[at] <= '9' && at - start < 7) value = value * 10 + section.bytes[at++] - '0';
                if (at == start || (components == 0 && at - start > 2)) valid = false;
                last = value;
                ++components;
                if (components < 5 && valid) { if (at == end || section.bytes[at++] != '.') valid = false; }
            }
            const auto suffix = at;
            while (at < end && at - suffix < 4 && section.bytes[at] >= 'A' && section.bytes[at] <= 'Z') ++at;
            if (valid && components == 5 && last >= 10000 && at < end && section.bytes[at] == 0)
                versions.emplace(reinterpret_cast<const char*>(section.bytes.data() + offset), at - offset);
            if (at > offset) offset = at - 1;
        }
    }
    if (versions.size() == 1) { version = *versions.begin(); version_source = "module version string"; return; }
    if (versions.size() > 1) notes.push_back("multiple module version strings; release version unresolved");
    static const uint8_t key[]{'V',0,'S',0,'_',0,'V',0,'E',0,'R',0,'S',0,'I',0,'O',0,'N',0,'_',0,'I',0,'N',0,'F',0,'O',0,0,0};
    for (const auto& section : sections) if (section.name == ".rsrc") for (const auto span : section.valid) {
        auto begin = section.bytes.begin() + span.offset, end = begin + span.size;
        for (auto pos = std::search(begin, end, std::begin(key), std::end(key)); pos != end; pos = std::search(pos + 1, end, std::begin(key), std::end(key))) {
            const auto start = static_cast<size_t>(pos - section.bytes.begin()) + sizeof(key);
            for (size_t off = start; off + 52 <= uint64_t(span.offset) + span.size && off <= start + 16; ++off) {
                if (integer<uint32_t>(section.bytes, off) != 0xFEEF04BD) continue;
                const auto ms = integer<uint32_t>(section.bytes, off + 8), ls = integer<uint32_t>(section.bytes, off + 12);
                version = std::to_string(ms >> 16) + "." + std::to_string(ms & 65535) + "." + std::to_string(ls >> 16) + "." + std::to_string(ls & 65535);
                version_source = "PE FileVersion";
                return;
            }
        }
    }
}

Image Image::load(const fs::path& input, std::stop_token stop, const Progress& progress) {
    std::error_code ec;
    auto path = fs::is_directory(input, ec) ? input / "report.json" : input;
    Image image;
    if (path.extension() == L".json") {
        auto report = json::load(path);
        auto directory = path.parent_path();
        auto header_bytes = read_file(directory / "header.bin", 65536);
        if (sha256(header_bytes) != json::text(json::get(report, "module"), "header_sha256"))
            throw std::runtime_error("采集文件头与报告不匹配");
        image = header(header_bytes);
        const auto status = json::text(report, "status");
        if (!json::flag(report, "identity_stable") || (status != "CAPTURED" && status != "CAPTURED_WITH_GAPS"))
            throw std::runtime_error("请选择已完成且目标身份稳定的代码采集");
        image.source_kind = "captured-image";
        image.region_hint = json::text(report, "region_requested");
        std::set<uint32_t> loaded_sections;
        for (const auto& saved : json::array(json::get(report, "capture"), "sections").GetArray()) {
            if (stop.stop_requested()) { image.cancelled = true; break; }
            const auto name = json::text(saved, "name");
            auto section = std::find_if(image.sections.begin(), image.sections.end(), [&](const Section& s) { return s.name == name; });
            if (section == image.sections.end() || json::number(saved, "rva") != section->rva || json::number(saved, "size") != section->size)
                throw std::runtime_error("采集节与 PE 文件头不匹配");
            if (!loaded_sections.insert(section->rva).second)
                throw std::runtime_error("Capture report contains a duplicate section: " + name);
            const auto file = wide(json::text(saved, "file"));
            if (file.empty() || fs::path(file).filename() != fs::path(file)) throw std::runtime_error("采集节文件名无效");
            section->bytes = read_file(directory / file);
            if (section->bytes.size() != section->size || sha256(section->bytes) != json::text(saved, "sha256_with_gap_placeholders"))
                throw std::runtime_error("采集节长度或摘要不匹配：" + name);
            load_spans(*section, json::get(saved, "valid_spans"));
            if (progress) progress(.12f, "读取采集 " + name);
        }
    } else {
        if (progress) progress(.03f, "读取 PE Dump");
        auto file = read_file(path);
        image = header(file);
        image.source_kind = "pe-file";
        for (auto& section : image.sections) {
            if (stop.stop_requested()) { image.cancelled = true; break; }
            const auto size = std::min(section.size, section.raw_size);
            if (!size) continue;
            if (section.raw_offset > file.size() || size > file.size() - section.raw_offset) throw std::runtime_error("PE 节文件数据被截断：" + section.name);
            section.bytes.assign(file.begin() + section.raw_offset, file.begin() + section.raw_offset + size);
            section.valid.push_back({0, size});
        }
        // If a companion coverage manifest from save_pe_dump exists, verify its identity
        // (including SHA-256) and honor its missing_spans fail-closed so zero-filled
        // unreadable DMA pages are never promoted to valid bytes on reload.
        auto coverage_path = path;
        coverage_path.replace_extension(L".coverage.json");
        if (fs::exists(coverage_path, ec)) {
            const auto cov = json::load(coverage_path);
            if (json::text(cov, "schema") != "unleashed-dumper-pe-coverage/1")
                throw std::runtime_error("伴随覆盖清单 schema 不受支持：" + utf8(coverage_path.filename().wstring()));
            if (json::number(cov, "timestamp") != image.timestamp ||
                json::number(cov, "image_size") != image.image_size ||
                json::text(cov, "pe_file") != utf8(path.filename().wstring()) ||
                json::text(cov, "sha256") != sha256(file))
                throw std::runtime_error("伴随覆盖清单与 PE 文件不匹配，已拒绝加载以防忽略缺页：" + utf8(coverage_path.filename().wstring()));
            if (image.region_hint.empty()) {
                const auto cov_region = json::text(cov, "region");
                if (cov_region == "CN" || cov_region == "WORLD" || cov_region == "NEXON") image.region_hint = cov_region;
            }
            for (const auto& entry : json::array(cov, "sections").GetArray()) {
                const auto rva = json::number(entry, "rva");
                auto sec = std::find_if(image.sections.begin(), image.sections.end(),
                                        [&](const Section& s) { return s.rva == rva && s.name == json::text(entry, "name"); });
                if (sec == image.sections.end() || !entry.HasMember("missing_spans")) continue;
                std::vector<Span> missing;
                for (const auto& row : json::array(entry, "missing_spans").GetArray()) {
                    if (!row.IsArray() || row.Size() != 2)
                        throw std::runtime_error("伴随覆盖清单缺页范围格式错误");
                    const auto off = static_cast<uint32_t>(std::min<uint64_t>(json::number(row[0]), sec->bytes.size()));
                    const auto len = static_cast<uint32_t>(std::min<uint64_t>(json::number(row[1]), sec->bytes.size() - off));
                    if (len) missing.push_back({off, len});
                }
                if (missing.empty()) continue;
                std::sort(missing.begin(), missing.end(), [](Span a, Span b) { return a.offset < b.offset; });
                sec->valid.clear();
                uint32_t cursor = 0;
                const uint32_t limit = static_cast<uint32_t>(sec->bytes.size());
                for (const auto gap : missing) {
                    if (gap.offset > cursor) sec->valid.push_back({cursor, gap.offset - cursor});
                    cursor = std::max(cursor, gap.offset + gap.size);
                }
                if (cursor < limit) sec->valid.push_back({cursor, limit - cursor});
            }
        }
    }
    image.source = fs::absolute(path, ec);
    if (ec) image.source = path;
    image.read_version();
    return image;
}

namespace {
void write_atomic(const fs::path& path, std::span<const uint8_t> bytes) {
    if (!path.parent_path().empty()) fs::create_directories(path.parent_path());
    static std::atomic<uint64_t> seq{0};
    const auto suffix = L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(++seq);
    auto tmp = path;
    tmp += suffix;
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) throw std::runtime_error("无法创建输出文件：" + utf8(path.filename().wstring()));
        if (!bytes.empty() && !out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
            out.close();
            std::error_code ignored;
            fs::remove(tmp, ignored);
            throw std::runtime_error("写入文件失败：" + utf8(path.filename().wstring()));
        }
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code ignored;
        fs::remove(tmp, ignored);
        throw std::runtime_error("原子替换目标文件失败：" + utf8(path.filename().wstring()));
    }
}

std::string sanitize_stem(std::string value) {
    if (value.empty()) return "Overwatch.exe";
    for (char& c : value) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 32 || c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            c = '_';
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '.')) value.pop_back();
    return value.empty() ? "Overwatch.exe" : value;
}

std::vector<Span> compute_missing_spans(const Section& section) {
    std::vector<Span> missing;
    uint32_t cursor = 0;
    auto spans = section.valid;
    std::sort(spans.begin(), spans.end(), [](Span a, Span b) { return a.offset < b.offset; });
    for (const auto span : spans) {
        const uint32_t clamped_off = std::min(span.offset, section.size);
        const uint32_t clamped_end = std::min<uint32_t>(section.size, clamped_off + std::min(span.size, section.size - clamped_off));
        if (clamped_off > cursor) missing.push_back({cursor, clamped_off - cursor});
        cursor = std::max(cursor, clamped_end);
    }
    if (cursor < section.size) missing.push_back({cursor, section.size - cursor});
    return missing;
}
} // namespace

std::string local_date_ymd() {
    SYSTEMTIME value{};
    GetLocalTime(&value);
    char text[16];
    snprintf(text, sizeof(text), "%04u%02u%02u", value.wYear, value.wMonth, value.wDay);
    return text;
}

std::string archive_version_folder(const std::string& region, const std::string& version) {
    std::string clean = version;
    for (char& c : clean) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-' && c != '_') c = '_';
    }
    while (!clean.empty() && (clean.back() == '.' || clean.back() == ' ')) clean.pop_back();
    if (clean.empty() || clean == "unknown") {
        return region.empty() ? "unknown" : (region + "-unknown");
    }
    auto ends_with_ci = [](const std::string& s, std::string_view suffix) {
        if (s.size() < suffix.size()) return false;
        for (size_t i = 0; i < suffix.size(); ++i) {
            if (std::toupper(static_cast<unsigned char>(s[s.size() - suffix.size() + i])) !=
                std::toupper(static_cast<unsigned char>(suffix[i])))
                return false;
        }
        return true;
    };
    const bool ends_with_digit = std::isdigit(static_cast<unsigned char>(clean.back())) != 0;
    if (region == "CN" && ends_with_digit && !ends_with_ci(clean, "N")) clean += "N";
    else if (region == "NEXON" && ends_with_digit && !ends_with_ci(clean, "KB")) clean += "KB";
    return clean;
}

fs::path allocate_pe_dump_dir(const fs::path& root, const std::string& region, const std::string& version,
                              const std::string& ymd) {
    const std::string date = ymd.empty() ? local_date_ymd() : ymd;
    const std::string ver_folder = archive_version_folder(region, version);
    const fs::path day_dir = root / wide(date);
    fs::create_directories(day_dir);
    auto has_pe_dump = [](const fs::path& dir) {
        std::error_code dir_ec;
        if (!fs::exists(dir, dir_ec) || !fs::is_directory(dir, dir_ec)) return false;
        for (const auto& entry : fs::directory_iterator(dir, dir_ec)) {
            std::error_code entry_ec;
            if (!entry.is_regular_file(entry_ec)) continue;
            const auto name = utf8(entry.path().filename().wstring());
            if (name.size() > 16 && name.ends_with("_x64_memdump.exe")) return true;
        }
        return false;
    };
    for (unsigned index = 1; index < 1000; ++index) {
        char suffix[16]{};
        if (index > 1) snprintf(suffix, sizeof(suffix), "_%02u", index);
        const fs::path candidate = day_dir / wide(ver_folder + suffix);
        if (!has_pe_dump(candidate)) {
            fs::create_directories(candidate);
            return candidate;
        }
    }
    throw std::runtime_error("无法建立新的 PE 导出目录");
}

PeDumpSummary save_pe_dump(const Image& image, const fs::path& output_dir, const std::string& base_name,
                           const std::string& region, const std::string& archive_version) {
    if (image.header_bytes.size() < sizeof(IMAGE_DOS_HEADER) || image.image_size < 4096 || image.image_size > 512 * 1024 * 1024)
        throw std::runtime_error("缺少完整 PE 文件头，无法导出内存镜像");
    if (integer<uint16_t>(image.header_bytes, 0) != IMAGE_DOS_SIGNATURE)
        throw std::runtime_error("PE DOS 文件头无效");
    const auto pe = integer<uint32_t>(image.header_bytes, 60);
    if (pe < 64 || pe > 65536 || integer<uint32_t>(image.header_bytes, pe) != IMAGE_NT_SIGNATURE)
        throw std::runtime_error("PE NT 文件头无效");
    if (integer<uint16_t>(image.header_bytes, pe + 4) != IMAGE_FILE_MACHINE_AMD64 ||
        integer<uint16_t>(image.header_bytes, pe + 24) != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        throw std::runtime_error("仅支持导出 Windows x64 PE 镜像");
    const auto section_count = integer<uint16_t>(image.header_bytes, pe + 6);
    const auto optional_size = integer<uint16_t>(image.header_bytes, pe + 20);
    if (!section_count || section_count > 96 || optional_size < 240)
        throw std::runtime_error("PE 节表无效");
    const size_t section_table_end = size_t(pe) + 24 + optional_size + size_t(section_count) * 40;
    if (section_table_end > image.header_bytes.size() || section_table_end > image.image_size)
        throw std::runtime_error("PE 节表超出文件头长度");

    Bytes buffer(image.image_size, 0);
    size_t max_hdr = image.header_size ? image.header_size : image.header_bytes.size();
    for (const auto& section : image.sections)
        if (section.size && section.rva < max_hdr) max_hdr = section.rva;
    if (max_hdr < section_table_end)
        throw std::runtime_error("PE 节偏移覆盖了 PE 文件头或节表");
    const size_t hdr_len = std::min<size_t>({image.header_bytes.size(), buffer.size(), max_hdr});
    std::memcpy(buffer.data(), image.header_bytes.data(), hdr_len);

    // Copy only validated spans into memory-layout offsets (RVA == raw file offset).
    PeDumpSummary summary;
    summary.code_complete = image.code_complete();
    for (const auto& section : image.sections) {
        summary.total_bytes += section.size;
        const size_t merged_valid = section.valid_bytes();
        summary.valid_bytes += merged_valid;
        if (section.flags & IMAGE_SCN_MEM_EXECUTE) {
            summary.code_total += section.size;
            summary.code_valid += merged_valid;
        }
        const size_t src_limit = std::min<size_t>(section.bytes.size(), section.size);
        for (const auto span : section.valid) {
            if (span.offset >= src_limit || section.rva >= buffer.size()) continue;
            const size_t max_src = std::min<size_t>(span.size, src_limit - span.offset);
            const size_t dst_off = size_t(section.rva) + span.offset;
            if (dst_off >= buffer.size()) continue;
            const size_t copy_len = std::min<size_t>(max_src, buffer.size() - dst_off);
            if (copy_len) std::memcpy(buffer.data() + dst_off, section.bytes.data() + span.offset, copy_len);
        }
    }
    summary.missing_bytes = summary.total_bytes > summary.valid_bytes ? summary.total_bytes - summary.valid_bytes : 0;

    // Rewrite PE optional & section headers for memory-layout IDA/offline analysis.
    const uint32_t size_of_image = image.image_size;
    const uint32_t zero_checksum = 0;
    uint32_t file_align = integer<uint32_t>(buffer, pe + 24 + 36);
    if (file_align < 0x200 || file_align > 0x10000 || (file_align & (file_align - 1)) != 0) file_align = 0x200;
    std::memcpy(buffer.data() + pe + 24 + 56, &size_of_image, sizeof(size_of_image));
    std::memcpy(buffer.data() + pe + 24 + 64, &zero_checksum, sizeof(zero_checksum));
    for (size_t i = 0; i < section_count; ++i) {
        const size_t off = size_t(pe) + 24 + optional_size + i * 40;
        const uint32_t vsize = integer<uint32_t>(buffer, off + 8);
        const uint32_t va = integer<uint32_t>(buffer, off + 12);
        const uint32_t old_raw_size = integer<uint32_t>(buffer, off + 16);
        uint32_t next_bound = image.image_size;
        for (size_t j = 0; j < section_count; ++j) {
            if (j == i) continue;
            const uint32_t other_va = integer<uint32_t>(buffer, size_t(pe) + 24 + optional_size + j * 40 + 12);
            if (other_va > va && other_va < next_bound) next_bound = other_va;
        }
        uint64_t desired = std::max(old_raw_size, vsize);
        if (desired) desired = (desired + file_align - 1) & ~uint64_t(file_align - 1);
        uint32_t new_raw_size = 0;
        if (va < next_bound) new_raw_size = static_cast<uint32_t>(std::min<uint64_t>(desired, next_bound - va));
        const uint32_t new_raw_ptr = va < image.image_size ? va : 0;
        std::memcpy(buffer.data() + off + 16, &new_raw_size, sizeof(new_raw_size));
        std::memcpy(buffer.data() + off + 20, &new_raw_ptr, sizeof(new_raw_ptr));
    }

    summary.sha256 = sha256(buffer);
    const std::string default_ver = !archive_version.empty() ? archive_version : image.version;
    const std::string stem = sanitize_stem(base_name.empty() ? (default_ver.empty() ? "Overwatch.exe" : "Overwatch_" + default_ver) : base_name);
    summary.pe_path = output_dir / wide(stem + "_x64_memdump.exe");
    summary.coverage_path = output_dir / wide(stem + "_x64_memdump.coverage.json");
    write_atomic(summary.pe_path, buffer);

    rapidjson::StringBuffer sb;
    rapidjson::PrettyWriter<rapidjson::StringBuffer> w(sb);
    w.StartObject();
    w.Key("schema"); w.String("unleashed-dumper-pe-coverage/1");
    w.Key("created_utc"); w.String(utc_now().c_str());
    if (!region.empty()) { w.Key("region"); w.String(region.c_str()); }
    if (!archive_version.empty()) { w.Key("archive_version"); w.String(archive_version.c_str()); }
    w.Key("pe_file"); w.String(utf8(summary.pe_path.filename().wstring()).c_str());
    w.Key("sha256"); w.String(summary.sha256.c_str());
    w.Key("source_kind"); w.String(image.source_kind.c_str());
    w.Key("version"); w.String(image.version.c_str());
    w.Key("version_source"); w.String(image.version_source.c_str());
    w.Key("timestamp"); w.Uint(image.timestamp);
    w.Key("image_size"); w.Uint(image.image_size);
    w.Key("preferred_base"); w.Uint64(image.preferred_base);
    w.Key("runtime_image_base"); w.Uint64(image.image_base);
    w.Key("cancelled"); w.Bool(image.cancelled);
    w.Key("code_complete"); w.Bool(summary.code_complete);
    w.Key("code_valid"); w.Uint64(summary.code_valid);
    w.Key("code_total"); w.Uint64(summary.code_total);
    w.Key("missing_code_bytes"); w.Uint64(summary.code_total > summary.code_valid ? summary.code_total - summary.code_valid : 0);
    w.Key("total_section_bytes"); w.Uint64(summary.total_bytes);
    w.Key("valid_section_bytes"); w.Uint64(summary.valid_bytes);
    w.Key("missing_section_bytes"); w.Uint64(summary.missing_bytes);
    w.Key("sections"); w.StartArray();
    for (const auto& section : image.sections) {
        w.StartObject();
        w.Key("name"); w.String(section.name.c_str());
        w.Key("rva"); w.Uint(section.rva);
        w.Key("size"); w.Uint(section.size);
        w.Key("executable"); w.Bool((section.flags & IMAGE_SCN_MEM_EXECUTE) != 0);
        w.Key("valid_bytes"); w.Uint64(section.valid_bytes());
        const auto missing = compute_missing_spans(section);
        w.Key("missing_spans"); w.StartArray();
        for (const auto span : missing) { w.StartArray(); w.Uint(span.offset); w.Uint(span.size); w.EndArray(); }
        w.EndArray();
        w.EndObject();
    }
    w.EndArray();
    w.EndObject();
    const std::string cov = std::string(sb.GetString(), sb.GetSize()) + "\n";
    write_atomic(summary.coverage_path, {reinterpret_cast<const uint8_t*>(cov.data()), cov.size()});
    return summary;
}
}
