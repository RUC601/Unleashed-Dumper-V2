#include "dumper.hpp"
#include <windows.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <set>
#include <stdexcept>

namespace ud {
namespace {
// Verified 4/4 unique sequence across World/CN/Nexon 154905, 155284 & CN 155905 unpacked PE dumps:
//   and ecx, 0x800001FF; jge +10; dec ecx; or ecx, 0xFFFFFE00; inc ecx;
//   lea eax, [rcx+0x200]; test ecx, ecx; [optional scheduled lea r?, [rip+disp32]]; cmovs ecx, eax
// Emitted by MSVC for SignedMod(kidx, 512) inside Tank TRG/CMF Key() & IV().
constexpr std::array<uint8_t, 26> kSignedMod512Prefix{
    0x81, 0xE1, 0xFF, 0x01, 0x00, 0x80, 0x7D, 0x0A,
    0xFF, 0xC9, 0x81, 0xC9, 0x00, 0xFE, 0xFF, 0xFF,
    0xFF, 0xC1, 0x8D, 0x81, 0x00, 0x02, 0x00, 0x00,
    0x85, 0xC9
};
constexpr std::array<uint8_t, 3> kSignedMod512Cmovs{0x0F, 0x48, 0xC8};
constexpr size_t kMaxCmovsGap = 16;

std::string to_hex_upper(std::span<const uint8_t> bytes) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (uint8_t b : bytes) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

bool is_non_exec_rdata_table(const Image& image, uint64_t rva, size_t len) {
    for (const auto& sec : image.sections) {
        if (sec.flags & IMAGE_SCN_MEM_EXECUTE) continue;
        if (sec.contains(rva, len)) return true;
    }
    return false;
}
} // namespace

uint32_t parse_build_number(const std::string& version) {
    if (version.empty()) return 0;
    size_t pos = version.find_last_of(".-_");
    std::string tail = pos == std::string::npos ? version : version.substr(pos + 1);
    std::string digits;
    for (unsigned char c : tail) {
        if (std::isdigit(c)) digits.push_back(static_cast<char>(c));
    }
    if (digits.empty()) {
        // Fallback: scan for last 5-7 digit run in the entire string
        std::string run;
        for (unsigned char c : version) {
            if (std::isdigit(c)) {
                run.push_back(static_cast<char>(c));
            } else {
                if (run.size() >= 5 && run.size() <= 7) digits = run;
                run.clear();
            }
        }
        if (run.size() >= 5 && run.size() <= 7) digits = run;
    }
    if (digits.empty() || digits.size() > 9) return 0;
    try {
        return static_cast<uint32_t>(std::stoul(digits));
    } catch (...) {
        return 0;
    }
}

CmfCryptoExtract extract_cmf_crypto(const Image& image, std::stop_token stop) {
    CmfCryptoExtract out;
    out.build_version = parse_build_number(image.version);

    struct Match {
        uint64_t anchor_rva{};
        uint64_t lea_rva{};
        uint64_t target_rva{};
    };
    std::vector<Match> matches;

    for (const auto& sec : image.sections) {
        if (!(sec.flags & IMAGE_SCN_MEM_EXECUTE)) continue;
        for (const auto span : sec.valid) {
            if (span.size < kSignedMod512Prefix.size() + kSignedMod512Cmovs.size()) continue;
            const auto begin = sec.bytes.begin() + span.offset;
            const auto end = begin + span.size;
            const size_t span_end = static_cast<size_t>(span.offset) + span.size;
            auto cursor = begin;
            auto try_lea_at = [&](size_t pos, uint64_t& lea_rva, uint64_t& target_rva) -> bool {
                if (pos + 7 > span_end) return false;
                const uint8_t b0 = sec.bytes[pos];
                const uint8_t b1 = sec.bytes[pos + 1];
                const uint8_t b2 = sec.bytes[pos + 2];
                if ((b0 == 0x48 || b0 == 0x4C) && b1 == 0x8D && (b2 & 0xC7) == 0x05) {
                    int32_t disp{};
                    std::memcpy(&disp, sec.bytes.data() + pos + 3, sizeof(disp));
                    const uint64_t ins_rva = sec.rva + pos;
                    const int64_t target_signed = static_cast<int64_t>(ins_rva + 7) + disp;
                    if (target_signed > 0 && is_non_exec_rdata_table(image, static_cast<uint64_t>(target_signed), 512)) {
                        lea_rva = ins_rva;
                        target_rva = static_cast<uint64_t>(target_signed);
                        return true;
                    }
                }
                return false;
            };
            while (cursor != end) {
                if (stop.stop_requested()) {
                    out.note = "Cancelled during CMF crypto scan";
                    return out;
                }
                auto found = std::search(cursor, end, kSignedMod512Prefix.begin(), kSignedMod512Prefix.end());
                if (found == end) break;
                const size_t sec_off = static_cast<size_t>(found - sec.bytes.begin());
                const size_t after_prefix = sec_off + kSignedMod512Prefix.size();
                if (after_prefix + kSignedMod512Cmovs.size() > span_end) break;

                // Confirm cmovs ecx, eax follows within kMaxCmovsGap bytes (MSVC may schedule lea r?, [rip+disp32] in between).
                const size_t cmovs_search_end = std::min(span_end - kSignedMod512Cmovs.size(), after_prefix + kMaxCmovsGap);
                size_t cmovs_off = span_end;
                for (size_t p = after_prefix; p <= cmovs_search_end; ++p) {
                    if (std::memcmp(sec.bytes.data() + p, kSignedMod512Cmovs.data(), kSignedMod512Cmovs.size()) == 0) {
                        cmovs_off = p;
                        break;
                    }
                }
                if (cmovs_off == span_end) {
                    cursor = found + 1;
                    continue;
                }

                const uint64_t anchor_rva = sec.rva + sec_off;
                uint64_t found_lea = 0;
                uint64_t found_target = 0;

                // 1) Check scheduled RIP-relative LEA inside the gap between test ecx, ecx and cmovs ecx, eax.
                for (size_t p = after_prefix; p + 7 <= cmovs_off; ++p) {
                    if (try_lea_at(p, found_lea, found_target)) break;
                }
                // 2) Otherwise walk backward [-256, -7] inside the same valid span for RIP-relative LEA into .rdata.
                if (found_target == 0) {
                    const size_t min_off = sec_off > span.offset + 256 ? sec_off - 256 : span.offset;
                    for (size_t back = 7; sec_off >= min_off + back; ++back) {
                        if (try_lea_at(sec_off - back, found_lea, found_target)) break;
                    }
                }

                if (found_target != 0) {
                    matches.push_back({anchor_rva, found_lea, found_target});
                }
                cursor = found + 1;
                if (matches.size() > 16) break;
            }
        }
    }

    out.hit_count = matches.size();
    if (matches.empty()) {
        out.note = "No SignedMod(512) CMF/TRG crypto anchor found in executable sections";
        return out;
    }

    std::set<uint64_t> unique_tables;
    for (const auto& m : matches) unique_tables.insert(m.target_rva);
    if (unique_tables.size() != 1) {
        out.note = "Ambiguous CMF/TRG keytable candidates (" + std::to_string(unique_tables.size()) + " distinct targets)";
        return out;
    }
    if (matches.size() != 4) {
        out.note = "Expected 4 CMF/TRG SignedMod(512) anchors, found " + std::to_string(matches.size());
        return out;
    }

    const uint64_t table_rva = *unique_tables.begin();
    const auto table_bytes = image.at(table_rva, 512);
    if (table_bytes.size() != 512) {
        out.note = "CMF keytable RVA " + hex(table_rva) + " does not have 512 readable bytes";
        return out;
    }

    out.valid = true;
    out.keytable_rva = table_rva;
    out.keytable_hex = to_hex_upper(table_bytes);
    for (size_t i = 0; i < 4; ++i) {
        out.anchor_rvas[i] = matches[i].anchor_rva;
        out.lea_rvas[i] = matches[i].lea_rva;
    }
    out.note = "4/4 SignedMod(512) anchors converged on 512-byte .rdata keytable";
    return out;
}

std::string cmf_override_json(const CmfCryptoExtract& cmf, uint32_t build_version_override) {
    rapidjson::StringBuffer buf;
    rapidjson::PrettyWriter<rapidjson::StringBuffer> w(buf);
    const uint32_t build = build_version_override ? build_version_override : cmf.build_version;
    w.StartObject();
    w.Key("schema"); w.String("unleashed-cmf-override/1");
    w.Key("build_version"); w.Uint(build);
    w.Key("formula_preset"); w.String("auto");
    w.Key("keytable_rva"); w.String(hex(cmf.keytable_rva).c_str());
    w.Key("anchor_rvas");
    w.StartArray();
    for (uint64_t rva : cmf.anchor_rvas) w.String(hex(rva).c_str());
    w.EndArray();
    w.Key("lea_rvas");
    w.StartArray();
    for (uint64_t rva : cmf.lea_rvas) w.String(hex(rva).c_str());
    w.EndArray();
    w.Key("keytable_hex"); w.String(cmf.keytable_hex.c_str());
    w.Key("manifest_keys"); w.StartArray(); w.EndArray();
    w.EndObject();
    return std::string(buf.GetString(), buf.GetSize()) + "\n";
}

fs::path save_cmf_override(const CmfCryptoExtract& cmf, const fs::path& dir, uint32_t build_version_override) {
    if (!cmf.valid || cmf.keytable_hex.size() != 1024) {
        throw std::runtime_error("CMF 密钥表未定位，无法导出 cmf_override.json");
    }
    fs::create_directories(dir);
    const fs::path target = dir / "cmf_override.json";
    fs::path tmp = target;
    tmp += L".tmp." + std::to_wstring(GetCurrentProcessId());
    const std::string payload = cmf_override_json(cmf, build_version_override);
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        if (!out) {
            out.close();
            std::error_code ignored; fs::remove(tmp, ignored);
            throw std::runtime_error("无法写入 cmf_override.json");
        }
    }
    if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code ignored; fs::remove(tmp, ignored);
        throw std::runtime_error("无法原子替换 cmf_override.json");
    }
    return target;
}
} // namespace ud
