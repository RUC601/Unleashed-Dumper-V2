#include "dumper.hpp"
#include "json.hpp"
#include <windows.h>
#include <capstone/capstone.h>
#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace ud {
namespace {
std::string canonical_region(std::string region) {
    std::transform(region.begin(), region.end(), region.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    if (region == "NE" || region == "NETEASE") return "CN";
    if (region == "BZ" || region == "US" || region == "EU") return "WORLD";
    if (region == "KR") return "NEXON"; // Historical product profile name, not a version-service row.
    return region;
}
struct Pattern {
    std::vector<int> bytes;
    Bytes anchor;
    size_t anchor_offset{};
    explicit Pattern(const std::string& text, size_t min_fixed = 4) {
        std::istringstream in(text);
        std::string token;
        size_t start{};
        Bytes run;
        auto finish = [&] {
            if (run.size() > anchor.size()) { anchor = run; anchor_offset = start; }
            run.clear();
        };
        while (in >> token) {
            if (token == "?" || token == "??") { bytes.push_back(-1); finish(); continue; }
            unsigned byte{};
            const auto parsed = std::from_chars(token.data(), token.data() + token.size(), byte, 16);
            if (token.size() != 2 || parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size() || byte > 255)
                throw std::runtime_error("扫描规则含无效特征字节");
            if (run.empty()) start = bytes.size();
            run.push_back(static_cast<uint8_t>(byte)); bytes.push_back(static_cast<int>(byte));
        }
        finish();
        if (bytes.size() < min_fixed || bytes.size() > 16384 || anchor.size() < 2 ||
            static_cast<size_t>(std::count_if(bytes.begin(), bytes.end(), [](int b) { return b >= 0; })) < min_fixed)
            throw std::runtime_error("扫描规则缺少足够的固定字节");
    }
};
struct Hits {
    std::vector<uint64_t> rvas;
    size_t length{};
    bool capped{};
};

struct DataStringReferenceHits {
    std::vector<uint64_t> string_rvas;
    std::vector<uint64_t> reference_rvas;
};

uint64_t little_endian_u64(const uint8_t* bytes) {
    uint64_t value{};
    for (unsigned index = 0; index < 8; ++index)
        value |= uint64_t(bytes[index]) << (index * 8);
    return value;
}

std::string byte_text(std::span<const uint8_t> bytes) {
    std::ostringstream out;
    static constexpr char digits[] = "0123456789ABCDEF";
    for (size_t index = 0; index < bytes.size(); ++index) {
        if (index) out << ' ';
        out << digits[bytes[index] >> 4] << digits[bytes[index] & 15];
    }
    return out.str();
}

DataStringReferenceHits find_data_string_references(const Image& image, const std::string& text, std::stop_token stop, bool with_data_references = true) {
    DataStringReferenceHits hits;
    if (text.empty() || text.size() > 4096 || std::any_of(text.begin(), text.end(), [](unsigned char c) { return c == 0 || c > 127; }))
        throw std::runtime_error("String anchors require 1..4096 non-NUL ASCII bytes");
    Bytes needle(text.begin(), text.end());
    needle.push_back(0);
    for (const auto& section : image.sections) if (!(section.flags & IMAGE_SCN_MEM_EXECUTE)) {
        for (const auto span : section.valid) {
            const size_t end = static_cast<size_t>(span.offset) + span.size;
            if (needle.size() > span.size) continue;
            auto cursor = section.bytes.begin() + span.offset;
            const auto limit = section.bytes.begin() + end;
            while (cursor != limit) {
                if (stop.stop_requested()) return hits;
                auto found = std::search(cursor, limit, needle.begin(), needle.end());
                if (found == limit) break;
                hits.string_rvas.push_back(section.rva + static_cast<uint64_t>(found - section.bytes.begin()));
                cursor = found + 1;
                if (hits.string_rvas.size() > 16) return hits;
            }
        }
    }
    if (hits.string_rvas.size() != 1 || !with_data_references) return hits;
    if (image.preferred_base > UINT64_MAX - hits.string_rvas.front()) return hits;
    const auto target = image.preferred_base + hits.string_rvas.front();
    for (const auto& section : image.sections) if (!(section.flags & IMAGE_SCN_MEM_EXECUTE)) {
        for (const auto span : section.valid) {
            const size_t end = static_cast<size_t>(span.offset) + span.size;
            if (span.size < sizeof(uint64_t)) continue;
            for (size_t offset = span.offset; offset + sizeof(uint64_t) <= end; ++offset) {
                if (stop.stop_requested()) return hits;
                if (little_endian_u64(section.bytes.data() + offset) == target) {
                    hits.reference_rvas.push_back(section.rva + static_cast<uint64_t>(offset));
                    if (hits.reference_rvas.size() > 16) return hits;
                }
            }
        }
    }
    return hits;
}

bool data_sections_complete(const Image& image) {
    bool found = false;
    for (const auto& section : image.sections) if (!(section.flags & IMAGE_SCN_MEM_EXECUTE)) {
        const size_t expected = image.source_kind == "pe-file" ? section.bytes.size() : size_t(section.size);
        if (!expected) continue;
        found = true;
        if (section.valid_bytes() != expected) return false;
    }
    return found;
}

bool extract_data_string_reference(Field& field, const json::Value& spec, const Image& image, std::stop_token stop) {
    const auto text = json::text(spec, "string");
    const auto hits = find_data_string_references(image, text, stop);
    if (hits.string_rvas.empty()) {
        field.note = stop.stop_requested() ? "已取消；字符串特征未完成" : "未找到数据字符串特征";
        return false;
    }
    if (hits.string_rvas.size() != 1) {
        field.status = Status::Ambiguous;
        field.note = "数据字符串特征不唯一";
        return false;
    }
    if (hits.reference_rvas.empty()) {
        field.note = "未找到指向数据字符串的记录引用";
        return false;
    }
    if (hits.reference_rvas.size() != 1) {
        field.status = Status::Ambiguous;
        field.note = "指向数据字符串的记录引用不唯一";
        return false;
    }
    const auto reference = hits.reference_rvas.front();
    auto value = reference;
    auto address = reference;
    size_t record_size = 8;
    if (spec.HasMember("record_offset")) {
        const auto& offset = spec["record_offset"];
        const auto negative = offset.IsInt64() && offset.GetInt64() < 0;
        const auto magnitude = negative ? uint64_t(-(offset.GetInt64() + 1)) + 1 : json::number(offset);
        if ((negative && magnitude > reference) || (!negative && magnitude > UINT64_MAX - reference)) throw std::runtime_error("record_offset overflow");
        address = negative ? reference - magnitude : reference + magnitude;
        record_size = static_cast<size_t>(json::number(spec, "record_size", 8));
        if (record_size != 1 && record_size != 2 && record_size != 4 && record_size != 8) throw std::runtime_error("record_size must be 1, 2, 4 or 8");
        const auto bytes = image.at(address, record_size);
        if (bytes.size() != record_size || std::none_of(image.sections.begin(), image.sections.end(), [&](const Section& section) { return !(section.flags & IMAGE_SCN_MEM_EXECUTE) && section.contains(address, record_size); })) {
            field.status = Status::Unsupported; field.note = "记录偏移超出有效数据"; return false;
        }
        value = 0; for (size_t index = 0; index < bytes.size(); ++index) value |= uint64_t(bytes[index]) << (index * 8);
        if (json::flag(spec, "record_value_is_va")) {
            if (value < image.preferred_base || value - image.preferred_base >= image.image_size) throw std::runtime_error("Record pointer is outside the module");
            value -= image.preferred_base;
        }
    }
    field.value = value;
    const bool full_data = data_sections_complete(image) && !stop.stop_requested() && !image.cancelled;
    field.status = full_data ? Status::Located : Status::Candidate;
    field.note = full_data ? "数据区唯一字符串引用已定位；行为未验证" : "数据区局部字符串引用已命中；非执行节覆盖不完整，全局唯一性未确认";
    field.evidence.push_back({
        address,
        "data qword -> " + text,
        byte_text(image.at(address, record_size)),
        "data_string_ref:" + text});
    return true;
}
Hits find(const Image& image, const Pattern& pattern, std::stop_token stop) {
    Hits hits;
    hits.length = pattern.bytes.size();
    for (const auto& section : image.sections) if (section.flags & IMAGE_SCN_MEM_EXECUTE) for (auto span : section.valid) {
        const size_t end = static_cast<size_t>(span.offset) + span.size;
        for (size_t chunk = span.offset; chunk < end; chunk += 1024 * 1024) {
            if (stop.stop_requested()) return hits;
            const auto chunk_end = std::min(end, chunk + 1024 * 1024);
            const auto search_end = std::min(end, chunk_end + pattern.anchor.size() - 1);
            auto cursor = section.bytes.begin() + chunk;
            const auto limit = section.bytes.begin() + search_end;
            while (cursor != limit) {
                auto found = std::search(cursor, limit, pattern.anchor.begin(), pattern.anchor.end());
                if (found == limit) break;
                const size_t anchor_at = static_cast<size_t>(found - section.bytes.begin());
                if (anchor_at >= chunk_end) break;
                cursor = found + 1;
                if (anchor_at < pattern.anchor_offset) continue;
                const size_t candidate = anchor_at - pattern.anchor_offset;
                if (candidate < span.offset || candidate > end || pattern.bytes.size() > end - candidate) continue;
                bool matches = true;
                for (size_t i = 0; i < pattern.bytes.size(); ++i) if (pattern.bytes[i] >= 0 && section.bytes[candidate + i] != pattern.bytes[i]) { matches = false; break; }
                if (!matches) continue;
                if (hits.rvas.size() == 16) { hits.capped = true; return hits; }
                hits.rvas.push_back(uint64_t(section.rva) + candidate);
            }
        }
    }
    return hits;
}
Hits find_in_window(const Image& image, const Pattern& pattern, uint64_t range_start, uint64_t range_end, std::stop_token stop) {
    Hits hits;
    hits.length = pattern.bytes.size();
    if (range_start >= range_end || pattern.bytes.empty()) return hits;
    for (const auto& section : image.sections) if (section.flags & IMAGE_SCN_MEM_EXECUTE) {
        const uint64_t sec_start = section.rva;
        for (const auto span : section.valid) {
            const uint64_t span_start = sec_start + span.offset;
            const uint64_t span_end = span_start + span.size;
            const uint64_t lo = std::max(span_start, range_start);
            const uint64_t hi = std::min(span_end, range_end);
            if (lo >= hi || hi - lo < pattern.bytes.size()) continue;
            const size_t off_lo = static_cast<size_t>(lo - sec_start);
            const size_t off_hi = static_cast<size_t>(hi - sec_start);
            for (size_t pos = off_lo; pos + pattern.bytes.size() <= off_hi && !stop.stop_requested(); ++pos) {
                bool matches = true;
                for (size_t i = 0; i < pattern.bytes.size(); ++i)
                    if (pattern.bytes[i] >= 0 && section.bytes[pos + i] != pattern.bytes[i]) { matches = false; break; }
                if (!matches) continue;
                if (hits.rvas.size() == 64) { hits.capped = true; return hits; }
                hits.rvas.push_back(sec_start + pos);
            }
        }
    }
    return hits;
}

class Decoder {
    HMODULE dll_{};
    csh handle_{};
    decltype(&cs_open) open_{};
    decltype(&cs_option) option_{};
    decltype(&cs_disasm) disasm_{};
    decltype(&cs_free) free_{};
    decltype(&cs_close) close_{};
    decltype(&cs_reg_name) reg_name_{};
    template<class T> T symbol(const char* name) {
        auto pointer = GetProcAddress(dll_, name);
        if (!pointer) throw std::runtime_error(std::string("Capstone 缺少函数：") + name);
        return reinterpret_cast<T>(pointer);
    }
public:
    explicit Decoder(const fs::path& runtime) {
        std::error_code ec;
        const auto dll_path = fs::absolute(runtime / "capstone.dll", ec);
        dll_ = LoadLibraryExW((ec ? (runtime / "capstone.dll") : dll_path).c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!dll_) throw std::runtime_error("无法加载程序目录中的 Capstone 原生库");
        try {
            open_ = symbol<decltype(open_)>("cs_open"); option_ = symbol<decltype(option_)>("cs_option");
            disasm_ = symbol<decltype(disasm_)>("cs_disasm"); free_ = symbol<decltype(free_)>("cs_free"); close_ = symbol<decltype(close_)>("cs_close");
            reg_name_ = symbol<decltype(reg_name_)>("cs_reg_name");
            if (open_(CS_ARCH_X86, CS_MODE_64, &handle_) != CS_ERR_OK || option_(handle_, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK)
                throw std::runtime_error("Capstone 无法建立 x64 解码器");
        } catch (...) { if (handle_ && close_) close_(&handle_); FreeLibrary(dll_); dll_ = nullptr; throw; }
    }
    ~Decoder() { if (handle_) close_(&handle_); if (dll_) FreeLibrary(dll_); }
    std::string register_name(unsigned reg) const { const auto* name = reg_name_(handle_, reg); return name ? name : ""; }
    cs_insn one(const Image& image, uint64_t rva, size_t remaining, cs_detail& detail) {
        auto bytes = image.at(rva, std::min<size_t>(15, remaining));
        for (size_t size = std::min<size_t>(15, remaining); bytes.empty() && size > 1;) bytes = image.at(rva, --size);
        if (bytes.empty()) throw std::runtime_error("指令窗口未完整读取");
        cs_insn* decoded{};
        const auto count = disasm_(handle_, bytes.data(), bytes.size(), rva, 1, &decoded);
        if (!count || !decoded->detail) throw std::runtime_error("指令无法解码");
        auto instruction = *decoded;
        detail = *decoded->detail;
        free_(decoded, count);
        instruction.detail = &detail;
        return instruction;
    }
};

struct Instruction {
    cs_insn code{};
    cs_detail detail{};
};
const json::Value& no_filter() { static const json::Value value(rapidjson::kObjectType); return value; }

Evidence evidence(const cs_insn& instruction, const std::string& rule);
bool resolved(const Field& field) {
    return (field.status == Status::Located || field.status == Status::Candidate) && (field.value || !field.text.empty());
}
size_t bounded(const json::Value& spec, const char* key, size_t fallback, size_t maximum = 65536) {
    const auto value = json::number(spec, key, fallback);
    if (value > maximum) throw std::runtime_error(std::string("Extraction limit exceeded: ") + key);
    return static_cast<size_t>(value);
}
std::vector<Instruction> decode_range(const Image& image, Decoder& decoder, uint64_t start, size_t size, std::stop_token stop = {}) {
    std::vector<Instruction> result;
    if (start >= image.image_size || size > image.image_size - start) return result;
    uint64_t end = start;
    for (const auto& section : image.sections) if (section.flags & IMAGE_SCN_MEM_EXECUTE)
        for (const auto span : section.valid) {
            const auto first = uint64_t(section.rva) + span.offset, last = first + span.size;
            if (start >= first && start < last) end = std::min(start + size, last);
        }
    while (start < end && !stop.stop_requested()) {
        Instruction decoded;
        try { decoded.code = decoder.one(image, start, static_cast<size_t>(end - start), decoded.detail); }
        catch (const std::exception&) { break; }
        if (!decoded.code.size) break;
        decoded.code.detail = nullptr;
        start += decoded.code.size;
        result.push_back(decoded);
    }
    return result;
}
bool is_executable_code(const Image& image, uint64_t rva, size_t length = 1) {
    return std::any_of(image.sections.begin(), image.sections.end(), [&](const Section& section) {
        return (section.flags & IMAGE_SCN_MEM_EXECUTE) && section.contains(rva, length);
    });
}
std::optional<uint64_t> operand_capture(const Image& image, const Instruction& instruction, const std::string& mode, const json::Value& spec) {
    if (mode == "rva") return instruction.code.address;
    const auto& x = instruction.detail.x86;
    std::set<uint64_t> values;
    for (size_t index = 0; index < x.op_count; ++index) {
        if (spec.HasMember("operand") && !spec["operand"].IsString() && json::number(spec, "operand") != index) continue;
        const auto& op = x.operands[index];
        if (mode == "imm" && op.type == X86_OP_IMM) values.insert(static_cast<uint64_t>(op.imm));
        else if (mode == "mem" && op.type == X86_OP_MEM && op.mem.base != X86_REG_RIP && op.mem.disp >= 0) values.insert(static_cast<uint64_t>(op.mem.disp));
        else if (mode == "rip" && op.type == X86_OP_MEM && op.mem.base == X86_REG_RIP) {
            const auto target = static_cast<int64_t>(instruction.code.address + instruction.code.size) + op.mem.disp;
            if (target >= 0 && static_cast<uint64_t>(target) < image.image_size) values.insert(static_cast<uint64_t>(target));
        } else if (mode == "call_target" && (instruction.code.bytes[0] == 0xE8 || instruction.code.bytes[0] == 0xE9) && instruction.code.size == 5 && op.type == X86_OP_IMM) {
            if (op.imm >= 0 && is_executable_code(image, static_cast<uint64_t>(op.imm), 1)) values.insert(static_cast<uint64_t>(op.imm));
        }
    }
    if (values.size() == 1) return *values.begin();
    return std::nullopt;
}
bool instruction_matches(const Image& image, const Instruction& instruction, Decoder& decoder, const json::Value& spec) {
    if (spec.HasMember("mnemonic")) {
        const auto& mnemonic = spec["mnemonic"];
        bool match = mnemonic.IsString() && std::string(instruction.code.mnemonic) == mnemonic.GetString();
        if (mnemonic.IsArray()) for (const auto& item : mnemonic.GetArray())
            if (item.IsString() && std::string(instruction.code.mnemonic) == item.GetString()) match = true;
        if (!match) return false;
    }
    const auto& x = instruction.detail.x86;
    if (spec.HasMember("imm_size") && x.encoding.imm_size != json::number(spec, "imm_size")) return false;
    bool memory = !spec.HasMember("mem_disp") && !json::flag(spec, "non_stack_mem") && !json::flag(spec, "rip_mem") && !spec.HasMember("rip_target_in_section");
    bool immediate = !spec.HasMember("imm_value") && !spec.HasMember("imm_mask") && !spec.HasMember("imm_prefix");
    bool reg = !spec.HasMember("register");
    for (size_t index = 0; index < x.op_count; ++index) {
        if (spec.HasMember("operand") && !spec["operand"].IsString() && json::number(spec, "operand") != index) continue;
        const auto& op = x.operands[index];
        if (op.type == X86_OP_MEM) {
            bool okay = !spec.HasMember("mem_disp") || static_cast<uint64_t>(op.mem.disp) == json::number(spec, "mem_disp");
            if (json::flag(spec, "non_stack_mem")) okay = okay && op.mem.base != X86_REG_RSP && op.mem.base != X86_REG_RBP && op.mem.base != X86_REG_ESP && op.mem.base != X86_REG_EBP && op.mem.base != X86_REG_RIP;
            if (json::flag(spec, "rip_mem")) okay = okay && op.mem.base == X86_REG_RIP;
            if (spec.HasMember("rip_target_in_section")) {
                bool section_match = false;
                const auto target = static_cast<int64_t>(instruction.code.address + instruction.code.size) + op.mem.disp;
                for (const auto& section : image.sections) if (target >= 0 && section.contains(static_cast<uint64_t>(target), 1)) {
                    const auto& filter = spec["rip_target_in_section"];
                    section_match = (filter.IsBool() && filter.GetBool()) || (filter.IsString() && section.name == filter.GetString());
                }
                okay = okay && op.mem.base == X86_REG_RIP && section_match;
            }
            memory = memory || okay;
            if (spec.HasMember("register")) reg = reg || decoder.register_name(op.mem.base) == json::text(spec, "register") || decoder.register_name(op.mem.index) == json::text(spec, "register");
        } else if (op.type == X86_OP_IMM) {
            const auto value = static_cast<uint64_t>(op.imm);
            bool okay = !spec.HasMember("imm_value") || value == json::number(spec, "imm_value");
            if (spec.HasMember("imm_mask") || spec.HasMember("imm_prefix")) {
                if (!spec.HasMember("imm_prefix")) throw std::runtime_error("imm_mask requires imm_prefix");
                const auto mask = json::number(spec, "imm_mask", UINT64_MAX);
                okay = okay && (value & mask) == (json::number(spec, "imm_prefix") & mask);
            }
            immediate = immediate || okay;
        } else if (op.type == X86_OP_REG && spec.HasMember("register")) reg = reg || decoder.register_name(op.reg) == json::text(spec, "register");
    }
    return memory && immediate && reg;
}
struct Capture { uint64_t value{}; std::vector<Evidence> evidence; };
bool accept_captures(Field& field, const std::vector<Capture>& captures, bool distinct_matches = false) {
    std::set<uint64_t> values;
    for (const auto& capture : captures) values.insert(capture.value);
    if (captures.empty()) { field.note = "No instruction matched the extraction filters"; return false; }
    if (values.size() > 1 || (distinct_matches && captures.size() > 1)) {
        field.status = Status::Ambiguous; field.value.reset(); field.text.clear(); field.note = "Multiple independent instruction matches; none was selected"; return false;
    }
    field.value = captures.front().value;
    for (const auto& capture : captures) for (const auto& item : capture.evidence)
        if (field.evidence.size() < 256 && std::none_of(field.evidence.begin(), field.evidence.end(), [&](const Evidence& e) { return e.rva == item.rva && e.rule == item.rule; })) field.evidence.push_back(item);
    field.note = "Extracted from current instructions; live acceptance not executed";
    return true;
}
// Preceding windows must decode all the way to the known instruction boundary.
// This avoids choosing a single arbitrary byte alignment before a CALL or LEA.
std::vector<Instruction> around_anchor(const Image& image, Decoder& decoder, uint64_t anchor, size_t before, size_t after, std::stop_token stop) {
    std::map<uint64_t, Instruction> matches;
    const auto first = anchor >= before ? anchor - before : 0;
    for (auto start = first; start < anchor && !stop.stop_requested(); ++start) {
        const auto instructions = decode_range(image, decoder, start, static_cast<size_t>(anchor - start), stop);
        if (!instructions.empty() && instructions.back().code.address + instructions.back().code.size == anchor) matches.emplace(start, instructions.front());
    }
    if (anchor < image.image_size) for (const auto& instruction : decode_range(image, decoder, anchor, std::min<size_t>(after, image.image_size - anchor), stop)) matches.emplace(instruction.code.address, instruction);
    std::vector<Instruction> result;
    for (const auto& [rva, instruction] : matches) { (void)rva; result.push_back(instruction); }
    return result;
}
constexpr size_t kMaxDirectCallers = 512;
constexpr size_t kMaxStringCodeAnchors = 128;
struct CallerHits { std::vector<uint64_t> sites; bool capped{}; };
using CallerCache = std::map<uint64_t, CallerHits>;

std::optional<uint64_t> pdata_function_start(const Image& image, uint64_t rva) {
    for (const auto& section : image.sections) if (section.name == ".pdata" && section.valid_bytes() == section.size && section.size >= 12) {
        const size_t count = section.size / 12;
        size_t lo = 0, hi = count;
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2;
            uint32_t begin{}, end{};
            std::memcpy(&begin, section.bytes.data() + mid * 12, 4);
            std::memcpy(&end, section.bytes.data() + mid * 12 + 4, 4);
            if (rva < begin) hi = mid;
            else if (rva >= end) lo = mid + 1;
            else return rva + 5 <= end ? std::optional<uint64_t>(begin) : std::nullopt;
        }
    }
    return std::nullopt;
}
bool valid_call_boundary(const Image& image, Decoder& decoder, const Section& section, Span span, uint64_t rva, std::stop_token stop) {
    if (stop.stop_requested()) return false;
    cs_detail detail{};
    try {
        const auto ins = decoder.one(image, rva, 5, detail);
        if (ins.id != X86_INS_CALL || ins.size != 5) return false;
    } catch (const std::exception&) { return false; }
    auto check_from = [&](uint64_t start) -> int {
        uint64_t cursor = start;
        while (cursor < rva) {
            if (stop.stop_requested()) return 0;
            cs_detail step_detail{};
            cs_insn ins{};
            try { ins = decoder.one(image, cursor, static_cast<size_t>(rva + 15 - cursor), step_detail); }
            catch (const std::exception&) { return 0; }
            if (!ins.size) return 0;
            if (cursor + ins.size > rva) return -1;
            cursor += ins.size;
        }
        return !stop.stop_requested() && cursor == rva ? 1 : 0;
    };
    if (const auto fn_start = pdata_function_start(image, rva); fn_start && *fn_start <= rva && rva - *fn_start <= 65536) {
        const int verdict = check_from(*fn_start);
        if (verdict != 0) return verdict == 1;
    }
    // Without .pdata, synchronize only from the span start (when nearby) or from
    // >=10 consecutive 0xCC bytes (impossible inside any single x64 instruction
    // payload, so at least one 0xCC must execute as 1-byte int3 and resync).
    constexpr size_t kMaxSyncBack = 32768;
    constexpr size_t kMinPadRun = 10;
    const size_t offset = static_cast<size_t>(rva - section.rva);
    const size_t span_begin = span.offset;
    size_t sync = span_begin;
    if (offset > span_begin + kMaxSyncBack) {
        const size_t limit = offset - kMaxSyncBack;
        bool found_pad = false;
        size_t run = 0;
        for (size_t pos = offset; pos > limit; --pos) {
            if (section.bytes[pos - 1] == 0xCC) {
                if (++run >= kMinPadRun) {
                    sync = pos - 1 + run;
                    found_pad = true;
                    break;
                }
            } else run = 0;
        }
        if (!found_pad) return false;
    }
    while (sync < offset && section.bytes[sync] == 0xCC) ++sync;
    return check_from(uint64_t(section.rva) + sync) == 1;
}
const CallerHits& direct_callers(const Image& image, Decoder& decoder, uint64_t target, CallerCache& cache, std::stop_token stop) {
    const auto found = cache.find(target);
    if (found != cache.end()) return found->second;
    CallerHits result;
    if (!is_executable_code(image, target, 1)) return cache.emplace(target, std::move(result)).first->second;
    for (const auto& section : image.sections) if (section.flags & IMAGE_SCN_MEM_EXECUTE) for (const auto span : section.valid) {
        const auto end = size_t(span.offset) + span.size;
        for (size_t offset = span.offset; offset + 5 <= end; ++offset) {
            if ((offset & 0xFFFF) == 0 && stop.stop_requested()) return cache.emplace(target, std::move(result)).first->second;
            if (section.bytes[offset] != 0xE8) continue;
            int32_t displacement{}; std::memcpy(&displacement, section.bytes.data() + offset + 1, sizeof(displacement));
            const auto rva = uint64_t(section.rva) + offset;
            if (static_cast<int64_t>(rva + 5) + displacement != static_cast<int64_t>(target)) continue;
            if (!valid_call_boundary(image, decoder, section, span, rva, stop)) continue;
            if (result.sites.size() >= kMaxDirectCallers) { result.capped = true; return cache.emplace(target, std::move(result)).first->second; }
            result.sites.push_back(rva);
        }
    }
    return cache.emplace(target, std::move(result)).first->second;
}
bool extract_call_target(Field& field, const json::Value& spec, const Image& image, Decoder& decoder, uint64_t root, CallerCache& cache, std::stop_token stop) {
    const auto offset = bounded(spec, "offset", 0);
    if (root >= image.image_size || offset >= image.image_size - root) throw std::runtime_error("CALL window is outside the module");
    const auto start = root + offset;
    const auto size = spec.HasMember("offset") && !spec.HasMember("window_size") ? size_t(5) : bounded(spec, "window_size", 96);
    std::vector<Instruction> calls;
    for (const auto& instruction : decode_range(image, decoder, start, std::min<size_t>(size, image.image_size - start), stop)) {
        if (spec.HasMember("offset") && instruction.code.address != start) break;
        const bool is_direct_branch = (instruction.code.bytes[0] == 0xE8 || instruction.code.bytes[0] == 0xE9) && instruction.code.size == 5;
        if (is_direct_branch && instruction_matches(image, instruction, decoder, spec)) calls.push_back(instruction);
    }
    if (calls.empty()) { field.note = "No direct CALL/JMP matched"; return false; }
    size_t index{};
    if (spec.HasMember("call_index")) index = bounded(spec, "call_index", 0);
    else if (calls.size() != 1) { field.status = Status::Ambiguous; field.note = "Multiple CALL/JMP targets; specify call_index or offset"; return false; }
    if (index >= calls.size()) { field.note = "call_index is outside the matched calls"; return false; }
    const auto captured = operand_capture(image, calls[index], "call_target", spec);
    if (!captured || !is_executable_code(image, *captured, 1)) { field.status = Status::Unsupported; field.note = "CALL/JMP target is outside executable code"; return false; }
    const auto target = *captured;
    const auto& callers = direct_callers(image, decoder, target, cache, stop);
    const std::string count_label = std::to_string(callers.sites.size()) + (callers.capped ? "+" : "");
    field.evidence.push_back(evidence(calls[index].code, "call_target; direct_callers=" + count_label));
    if ((spec.HasMember("min_callers") && !callers.capped && callers.sites.size() < json::number(spec, "min_callers")) ||
        (spec.HasMember("max_callers") && (callers.capped || callers.sites.size() > json::number(spec, "max_callers")))) {
        field.status = Status::Unsupported; field.note = "Direct CALL topology count is outside the configured range"; return false;
    }
    field.value = target; field.note = "Direct CALL/JMP target; direct_callers=" + count_label; return true;
}
bool extract_caller(Field& field, const json::Value& spec, const Image& image, Decoder& decoder, uint64_t target, CallerCache& cache, std::stop_token stop) {
    const auto& callers = direct_callers(image, decoder, target, cache, stop);
    if (callers.capped) {
        field.status = Status::Ambiguous; field.value.reset(); field.text.clear();
        field.note = "Direct CALL caller count exceeded safety cap"; return false;
    }
    const auto before = bounded(spec, "window_before", 32, 1024), after = bounded(spec, "window_after", 32, 1024);
    const auto mode = json::text(spec, "capture", spec.HasMember("operand") && spec["operand"].IsString() ? json::text(spec, "operand") : "mem");
    const auto& filter = spec.HasMember("filter") ? json::get(spec, "filter") : spec;
    std::vector<Capture> captures;
    for (const auto site : callers.sites) {
        for (const auto& instruction : around_anchor(image, decoder, site, before, 5 + after, stop)) if (instruction_matches(image, instruction, decoder, filter))
            if (auto value = operand_capture(image, instruction, mode, filter)) {
                const auto key = "caller_extract; direct_callers=" + std::to_string(callers.sites.size());
                auto call = decode_range(image, decoder, site, 5, stop);
                Capture capture{*value, {evidence(instruction.code, key)}};
                if (!call.empty()) capture.evidence.push_back(evidence(call.front().code, key));
                captures.push_back(std::move(capture));
            }
        if (stop.stop_requested()) break;
    }
    const auto okay = accept_captures(field, captures);
    field.note += "; direct_callers=" + std::to_string(callers.sites.size()); return okay;
}
bool extract_string_code_ref(Field& field, const json::Value& spec, const Image& image, Decoder& decoder, std::stop_token stop) {
    std::vector<uint64_t> anchors;
    const auto text = json::text(spec, "string");
    std::optional<uint64_t> string_rva;
    if (!text.empty()) {
        const auto strings = find_data_string_references(image, text, stop, false).string_rvas;
        if (strings.size() != 1) { field.status = strings.empty() ? Status::Missing : Status::Ambiguous; field.note = "String anchor must be unique in non-executable sections"; return false; }
        string_rva = strings.front();
    } else if (!spec.HasMember("value_imm32")) throw std::runtime_error("string_code_ref requires string or value_imm32");
    for (const auto& section : image.sections) if (section.flags & IMAGE_SCN_MEM_EXECUTE) for (const auto span : section.valid) {
        const auto end = size_t(span.offset) + span.size;
        for (size_t offset = span.offset; offset < end; ++offset) {
            if ((offset & 0xFFFF) == 0 && stop.stop_requested()) return false;
            // Only decode plausible LEA prefixes or bytes containing the imm32 seed.
            const auto byte = section.bytes[offset];
            if (string_rva) {
                const auto prefix = byte >= 0x40 && byte <= 0x4F ? size_t(1) : size_t(0);
                if (offset + prefix + 2 > end || section.bytes[offset + prefix] != 0x8D || (section.bytes[offset + prefix + 1] & 0xC7) != 0x05) continue;
            }
            if (!string_rva) {
                if (offset + 4 > end) break;
                uint32_t literal{}; std::memcpy(&literal, section.bytes.data() + offset, 4);
                if (literal != json::number(spec, "value_imm32")) continue;
                for (size_t back = 1; back <= 11 && offset >= span.offset + back; ++back) {
                    const auto rva = uint64_t(section.rva) + offset - back;
                    auto decoded = decode_range(image, decoder, rva, std::min<size_t>(15, end - offset + back), stop);
                    if (!decoded.empty() && decoded.front().detail.x86.encoding.imm_size == 4 && rva + decoded.front().detail.x86.encoding.imm_offset == section.rva + offset) {
                        anchors.push_back(rva);
                        if (anchors.size() > kMaxStringCodeAnchors) { field.status = Status::Ambiguous; field.note = "Too many code references to constant anchor (safety cap exceeded)"; return false; }
                    }
                }
                continue;
            }
            const auto rva = uint64_t(section.rva) + offset;
            auto decoded = decode_range(image, decoder, rva, std::min<size_t>(15, end - offset), stop);
            if (decoded.empty() || decoded.front().code.id != X86_INS_LEA) continue;
            const auto value = operand_capture(image, decoded.front(), "rip", no_filter());
            if (value && *value == *string_rva) {
                anchors.push_back(rva);
                if (anchors.size() > kMaxStringCodeAnchors) { field.status = Status::Ambiguous; field.note = "Too many code references to string anchor (safety cap exceeded)"; return false; }
            }
        }
    }
    std::sort(anchors.begin(), anchors.end()); anchors.erase(std::unique(anchors.begin(), anchors.end()), anchors.end());
    // A REX prefix and its following opcode are the same LEA, not two anchors.
    const auto all_anchors = anchors;
    std::erase_if(anchors, [&](uint64_t rva) {
        const auto prefix = rva ? image.at(rva - 1, 1) : std::span<const uint8_t>{};
        return !prefix.empty() && std::binary_search(all_anchors.begin(), all_anchors.end(), rva - 1) && prefix[0] >= 0x40 && prefix[0] <= 0x4F;
    });
    const auto before = bounded(spec, "window_before", 0, 1024), after = bounded(spec, "window_after", 96, 1024);
    const auto mode = json::text(spec, "capture", spec.HasMember("operand") && spec["operand"].IsString() ? json::text(spec, "operand") : "rip");
    const auto& filter = spec.HasMember("filter") ? json::get(spec, "filter") : spec;
    std::vector<Capture> captures; size_t matching_anchors{};
    for (const auto anchor : anchors) {
        const auto initial_size = decode_range(image, decoder, anchor, 15, stop);
        if (initial_size.empty()) continue;
        bool matched = false;
        for (const auto& instruction : around_anchor(image, decoder, anchor, before, initial_size.front().code.size + after, stop)) {
            if (json::flag(spec, "exclude_anchor") && instruction.code.address == anchor) continue;
            if (instruction_matches(image, instruction, decoder, filter)) if (auto value = operand_capture(image, instruction, mode, filter)) {
                captures.push_back({*value, {evidence(initial_size.front().code, "string_code_ref:" + text), evidence(instruction.code, "string_code_ref extraction")}}); matched = true;
            }
        }
        if (matched) ++matching_anchors;
    }
    if (matching_anchors > 1) { field.status = Status::Ambiguous; field.note = "Multiple code references remain after instruction filters"; return false; }
    return accept_captures(field, captures);
}
bool same_register(Decoder& decoder, unsigned left, unsigned right) {
    auto family = [&](unsigned reg) {
        auto name = decoder.register_name(reg);
        for (const auto* group : {"rax eax ax al ah", "rbx ebx bx bl bh", "rcx ecx cx cl ch", "rdx edx dx dl dh", "rsi esi si sil", "rdi edi di dil", "rsp esp sp spl", "rbp ebp bp bpl"}) {
            std::istringstream names(group); std::string item; names >> item; const auto base = item;
            do { if (name == item) return base; } while (names >> item);
        }
        if (name.size() >= 2 && name[0] == 'r' && std::isdigit(static_cast<unsigned char>(name[1])) && (name.back() == 'd' || name.back() == 'w' || name.back() == 'b')) name.pop_back();
        return name;
    };
    return left && right && family(left) == family(right);
}
bool extract_vtable(Field& field, const json::Value& spec, const Image& image, Decoder& decoder, uint64_t root, std::stop_token stop) {
    if (root >= image.image_size) throw std::runtime_error("Constructor is outside the module");
    auto instructions = decode_range(image, decoder, root, std::min<size_t>(bounded(spec, "window_size", 0x180), image.image_size - root), stop);
    const auto returned = std::find_if(instructions.begin(), instructions.end(), [](const Instruction& instruction) { return instruction.code.id == X86_INS_RET; });
    if (returned != instructions.end()) instructions.erase(returned + 1, instructions.end());
    const auto gap = bounded(spec, "max_gap", 6, 64);
    std::vector<Capture> writes; std::optional<unsigned> object_base;
    for (size_t index = 0; index < instructions.size(); ++index) {
        const auto& lea = instructions[index]; const auto& x = lea.detail.x86;
        if (lea.code.id != X86_INS_LEA || x.op_count != 2 || x.operands[0].type != X86_OP_REG) continue;
        const auto target = operand_capture(image, lea, "rip", no_filter());
        if (!target || std::none_of(image.sections.begin(), image.sections.end(), [&](const Section& s) { return !(s.flags & IMAGE_SCN_MEM_EXECUTE) && s.contains(*target, 8); })) continue;
        const auto reg = x.operands[0].reg;
        for (size_t next = index + 1; next < instructions.size() && next <= index + gap + 1; ++next) {
            const auto& store = instructions[next]; const auto& y = store.detail.x86;
            if (store.code.id == X86_INS_MOV && y.op_count == 2 && y.operands[0].type == X86_OP_MEM && y.operands[1].type == X86_OP_REG && y.operands[1].reg == reg && y.operands[0].mem.disp >= 0 && static_cast<uint64_t>(y.operands[0].mem.disp) == json::number(spec, "this_offset", 0) && y.operands[0].mem.index == X86_REG_INVALID && y.operands[0].mem.base != X86_REG_INVALID && y.operands[0].mem.base != X86_REG_RIP && y.operands[0].mem.base != X86_REG_RSP && y.operands[0].mem.base != X86_REG_RBP && y.operands[0].size == 8) {
                if (object_base && !same_register(decoder, *object_base, y.operands[0].mem.base)) { field.status = Status::Ambiguous; field.note = "Vtable writes target different objects"; return false; }
                object_base = y.operands[0].mem.base;
                writes.push_back({*target, {evidence(lea.code, "vtable_write LEA"), evidence(store.code, "vtable_write [this]")}}); break;
            }
            bool clobbered = store.code.id == X86_INS_CALL || store.code.id == X86_INS_JMP || store.code.id == X86_INS_RET;
            for (size_t operand = 0; operand < y.op_count; ++operand) if (y.operands[operand].type == X86_OP_REG && (y.operands[operand].access & CS_AC_WRITE) && same_register(decoder, reg, y.operands[operand].reg)) clobbered = true;
            if (clobbered) break;
        }
    }
    if (writes.empty()) { field.note = "No LEA followed by a vtable write to [this]"; return false; }
    const auto which = json::text(spec, "which", "first");
    if (which != "first" && which != "last") throw std::runtime_error("vtable_write which must be first or last");
    if (spec.HasMember("delta_from_first") && (writes.size() < 2 || writes.back().value < writes.front().value || writes.back().value - writes.front().value != json::number(spec, "delta_from_first"))) {
        field.status = Status::Unsupported; field.note = "Base/final vtable write delta mismatch"; return false;
    }
    field.value = which == "last" ? writes.back().value : writes.front().value;
    field.evidence = writes.front().evidence;
    if (writes.size() > 1) field.evidence.insert(field.evidence.end(), writes.back().evidence.begin(), writes.back().evidence.end());
    field.note = "Vtable LEA and [this] stores verified in constructor order"; return true;
}
bool extract_semantic(Field& field, const json::Value& spec, const Image& image, Decoder& decoder, std::vector<uint64_t> roots, std::stop_token stop) {
    const auto& steps = json::array(spec, "steps");
    if (steps.Empty() || steps.Size() > 64) throw std::runtime_error("Semantic skeleton requires 1..64 steps");
    const auto window = bounded(spec, "window_size", 0x200);
    const bool seeded = roots.empty() && (spec.HasMember("seed_disp") || spec.HasMember("seed_imm64"));
    if (seeded) {
        const bool immediate = spec.HasMember("seed_imm64");
        const auto seed = json::number(spec, immediate ? "seed_imm64" : "seed_disp");
        Bytes needle(immediate ? 8 : 4); for (size_t byte = 0; byte < needle.size(); ++byte) needle[byte] = static_cast<uint8_t>(seed >> (byte * 8));
        for (const auto& section : image.sections) if (section.flags & IMAGE_SCN_MEM_EXECUTE) for (const auto span : section.valid) {
            auto cursor = section.bytes.begin() + span.offset; const auto end = cursor + span.size;
            while (cursor != end && !stop.stop_requested()) {
                const auto found = std::search(cursor, end, needle.begin(), needle.end()); if (found == end) break;
                const auto position = static_cast<size_t>(found - section.bytes.begin()); cursor = found + 1;
                for (size_t back = 1; back <= 14 && position >= span.offset + back; ++back) {
                    auto code = decode_range(image, decoder, section.rva + position - back, std::min<size_t>(15, span.offset + span.size - position + back), stop);
                    if (code.empty()) continue;
                    const auto& x = code.front().detail.x86;
                    if ((immediate && x.encoding.imm_offset == back && x.encoding.imm_size == 8) || (!immediate && x.encoding.disp_offset == back && x.encoding.disp_size == 4)) roots.push_back(code.front().code.address);
                }
            }
        }
    }
    std::sort(roots.begin(), roots.end()); roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
    if (roots.empty()) { field.note = "Semantic skeleton has no resolved anchor or seed"; return false; }
    const auto seed_sites = roots;
    if (seeded) {
        const auto before = bounded(spec, "window_before", 96, 4096);
        std::set<uint64_t> starts;
        for (const auto seed : seed_sites) {
            auto first = seed >= before ? seed - before : 0;
            for (auto start = first; start <= seed && !stop.stop_requested(); ++start) {
                auto prefix = decode_range(image, decoder, start, static_cast<size_t>(seed - start), stop);
                if (start != seed && (prefix.empty() || prefix.back().code.address + prefix.back().code.size != seed)) continue;
                auto initial = decode_range(image, decoder, start, std::min<size_t>(15, image.image_size - start), stop);
                if (!initial.empty() && instruction_matches(image, initial.front(), decoder, steps[0])) starts.insert(start);
            }
        }
        roots.assign(starts.begin(), starts.end());
        const auto candidates = roots;
        std::erase_if(roots, [&](uint64_t start) {
            if (!start || !std::binary_search(candidates.begin(), candidates.end(), start - 1)) return false;
            const auto prefix = image.at(start - 1, 1);
            if (prefix.empty() || !((prefix[0] >= 0x40 && prefix[0] <= 0x4F) || prefix[0] == 0x66 || prefix[0] == 0x67 || prefix[0] == 0xF2 || prefix[0] == 0xF3)) return false;
            const auto earlier = decode_range(image, decoder, start - 1, std::min<size_t>(15, image.image_size - start + 1), stop);
            const auto current = decode_range(image, decoder, start, std::min<size_t>(15, image.image_size - start), stop);
            return !earlier.empty() && !current.empty() && earlier.front().code.address + earlier.front().code.size == current.front().code.address + current.front().code.size;
        });
    }
    std::set<std::vector<uint64_t>> matched_paths; std::vector<Capture> captures;
    size_t attempts{};
    for (const auto root : roots) {
        if (root >= image.image_size || stop.stop_requested()) break;
        const auto instructions = decode_range(image, decoder, root, std::min<size_t>(bounded(spec, "decode_size", window), image.image_size - root), stop);
        std::vector<size_t> path;
        std::function<void(size_t, size_t)> match = [&](size_t step_index, size_t cursor) {
            if (stop.stop_requested() || matched_paths.size() > 1) return;
            if (++attempts > 1000000) throw std::runtime_error("Semantic skeleton search limit exceeded; narrow the anchor");
            if (step_index == steps.Size()) {
                if (seeded && std::none_of(path.begin(), path.end(), [&](size_t index) { return std::binary_search(seed_sites.begin(), seed_sites.end(), instructions[index].code.address); })) return;
                std::vector<uint64_t> addresses; for (const auto index : path) addresses.push_back(instructions[index].code.address);
                if (!matched_paths.insert(addresses).second) return;
                std::optional<size_t> capture_step;
                if (spec.HasMember("capture_step")) { capture_step = bounded(spec, "capture_step", 0, 63); if (*capture_step >= path.size()) throw std::runtime_error("capture_step is outside steps"); }
                else {
                    for (size_t index = 0; index < steps.Size(); ++index) if (json::text(steps[static_cast<rapidjson::SizeType>(index)], "bind_field") == field.id) capture_step = index;
                    if (!capture_step) for (size_t index = 0; index < steps.Size(); ++index) {
                        const auto& step = steps[static_cast<rapidjson::SizeType>(index)];
                        if (step.HasMember("capture") && !step.HasMember("bind_field")) {
                            if (capture_step) throw std::runtime_error("Multiple captures require capture_step or bind_field");
                            capture_step = index;
                        }
                    }
                }
                const auto index = capture_step.value_or(0); const auto& step = steps[static_cast<rapidjson::SizeType>(index)];
                const auto mode = json::text(spec, "capture", json::text(step, "capture", "rva"));
                auto value = operand_capture(image, instructions[path[index]], mode, step);
                if (!value) return;
                Capture capture{*value, {}};
                for (const auto address_index : path) capture.evidence.push_back(evidence(instructions[address_index].code, "semantic_skeleton:" + field.id));
                captures.push_back(std::move(capture)); return;
            }
            const auto& step = steps[static_cast<rapidjson::SizeType>(step_index)];
            const auto gap = step_index ? bounded(step, "max_gap", 6, 64) : size_t(0);
            for (size_t index = cursor; index < instructions.size() && index - cursor <= gap; ++index) if (instruction_matches(image, instructions[index], decoder, step)) {
                path.push_back(index); match(step_index + 1, index + 1); path.pop_back();
            }
        };
        for (size_t index = 0; index < instructions.size() && matched_paths.size() <= 1; ++index) {
            if (seeded && index != 0) break;
            match(0, index);
        }
        if (matched_paths.size() > 1) break;
    }
    if (matched_paths.size() > 1) { field.status = Status::Ambiguous; field.note = "Multiple semantic skeleton instruction paths; none was selected"; return false; }
    return accept_captures(field, captures, true);
}

Evidence evidence(const cs_insn& instruction, const std::string& rule) {
    Evidence result;
    result.rva = instruction.address; result.rule = rule;
    result.instruction = std::string(instruction.mnemonic) + " " + instruction.op_str;
    std::ostringstream bytes;
    static const char digits[] = "0123456789ABCDEF";
    for (size_t i = 0; i < instruction.size; ++i) { if (i) bytes << ' '; bytes << digits[instruction.bytes[i] >> 4] << digits[instruction.bytes[i] & 15]; }
    result.bytes = bytes.str();
    return result;
}

void extract(Field& field, const json::Value& spec, const Hits& hits, const Image& image, Decoder& decoder) {
    const auto mode = json::text(spec, "extract") == "referenced" ? json::text(spec, "operand") : json::text(spec, "extract");
    const auto rule = json::text(spec, "rule", "referenced:" + json::text(spec, "reference"));
    if (mode == "match") { field.value = hits.rvas[0]; return; }
    if (mode == "lut") {
        std::vector<uint8_t> table;
        const auto& offsets = json::get(spec, "instructions");
        if (!offsets.IsArray() || offsets.Size() % 4 || offsets.Size() > 256) throw std::runtime_error("替换表指令列表无效");
        for (const auto& offset : offsets.GetArray()) {
            const auto off = json::number(offset);
            if (off >= hits.length) throw std::runtime_error("替换表指令越界");
            cs_detail detail{};
            auto i = decoder.one(image, hits.rvas[0] + off, hits.length - static_cast<size_t>(off), detail);
            const auto& x = detail.x86;
            if (i.id != X86_INS_MOV || x.op_count != 2 || x.operands[0].type != X86_OP_MEM || x.operands[1].type != X86_OP_IMM || x.encoding.imm_size != 4)
                throw std::runtime_error("替换表初始化指令改变");
            const auto value = static_cast<uint32_t>(x.operands[1].imm);
            for (unsigned b = 0; b < 4; ++b) table.push_back(static_cast<uint8_t>(value >> (b * 8)));
            if (field.evidence.size() < 4) field.evidence.push_back(evidence(i, rule));
        }
        if (table.size() < 16 || table.size() % 16) throw std::runtime_error("替换表不完整");
        std::vector<uint8_t> sorted(table.begin(), table.begin() + 16);
        std::sort(sorted.begin(), sorted.end());
        for (size_t i = 0; i < sorted.size(); ++i) if (sorted[i] != i) throw std::runtime_error("替换表不是 4 位排列");
        for (size_t i = 16; i < table.size(); ++i) if (table[i] != table[i % 16]) throw std::runtime_error("各替换表初始化值不一致");
        field.text = "{";
        for (size_t i = 0; i < 16; ++i) { if (i) field.text += ", "; field.text += std::to_string(table[i]); }
        field.text += "}";
        return;
    }
    const auto offset = json::number(spec, "offset");
    if (offset >= hits.length) throw std::runtime_error("规则的提取指令越界");
    cs_detail detail{};
    auto i = decoder.one(image, hits.rvas[0] + offset, hits.length - static_cast<size_t>(offset), detail);
    const auto expected = json::text(spec, "mnemonic");
    if (!expected.empty() && expected != i.mnemonic) throw std::runtime_error("提取指令种类改变");
    const auto& x = detail.x86;
    std::vector<uint64_t> values;
    for (size_t o = 0; o < x.op_count; ++o) {
        const auto& op = x.operands[o];
        if (mode == "rip" && op.type == X86_OP_MEM && op.mem.base == X86_REG_RIP) {
            const auto target = static_cast<int64_t>(i.address + i.size) + op.mem.disp;
            if (target < 0 || static_cast<uint64_t>(target) >= image.image_size) throw std::runtime_error("相对引用超出当前模块");
            values.push_back(static_cast<uint64_t>(target));
        } else if (mode == "imm" && op.type == X86_OP_IMM) values.push_back(static_cast<uint64_t>(op.imm));
        else if (mode == "mem" && op.type == X86_OP_MEM && op.mem.base != X86_REG_RIP) {
            if (op.mem.disp < 0) throw std::runtime_error("结构成员偏移为负");
            values.push_back(static_cast<uint64_t>(op.mem.disp));
        }
    }
    if (values.size() != 1) throw std::runtime_error("提取操作数缺失或有歧义");
    field.value = values[0]; field.evidence.push_back(evidence(i, rule));
}
std::string substitute(const std::string& body, const Result& result, std::vector<std::string>& dependencies, Status& status) {
    std::string out;
    size_t at{};
    while (at < body.size()) {
        auto start = body.find("${", at);
        if (start == std::string::npos) { out += body.substr(at); break; }
        out += body.substr(at, start - at);
        const auto end = body.find('}', start + 2);
        if (end == std::string::npos) throw std::runtime_error("解码模板格式错误");
        const auto id = body.substr(start + 2, end - start - 2);
        const auto* field = result.field(id);
        dependencies.push_back(id);
        if (!field || (field->status != Status::Located && field->status != Status::Candidate) || (!field->value && field->text.empty())) {
            status = Status::Unsupported;
            return {};
        }
        if (field->status == Status::Candidate) status = Status::Candidate;
        out += result.value_text(*field);
        at = end + 1;
    }
    return out;
}
}

std::string status_text(Status s) {
    switch (s) {
    case Status::Located: return "已定位";
    case Status::Candidate: return "局部候选";
    case Status::Ambiguous: return "多个候选";
    case Status::Missing: return "未找到";
    default: return "未支持";
    }
}
std::string status_key(Status s) {
    switch (s) {
    case Status::Located: return "located";
    case Status::Candidate: return "candidate";
    case Status::Ambiguous: return "ambiguous";
    case Status::Missing: return "missing";
    default: return "unsupported";
    }
}
Status parse_status(const std::string& s) {
    if (s == "located") return Status::Located;
    if (s == "candidate") return Status::Candidate;
    if (s == "ambiguous") return Status::Ambiguous;
    if (s == "missing") return Status::Missing;
    if (s == "unsupported") return Status::Unsupported;
    throw std::runtime_error("保存结果中的字段状态无效");
}
std::string corroboration_key(CorroborationStatus status) {
    switch (status) {
    case CorroborationStatus::SingleSource: return "single_source";
    case CorroborationStatus::VerifiedStatic: return "verified_static";
    case CorroborationStatus::Conflict: return "conflict";
    case CorroborationStatus::MissingSecondary: return "missing_secondary";
    default: return "none";
    }
}
CorroborationStatus parse_corroboration(const std::string& key) {
    if (key == "single_source") return CorroborationStatus::SingleSource;
    if (key == "verified_static") return CorroborationStatus::VerifiedStatic;
    if (key == "conflict") return CorroborationStatus::Conflict;
    if (key == "missing_secondary") return CorroborationStatus::MissingSecondary;
    if (key == "none" || key.empty()) return CorroborationStatus::None;
    throw std::runtime_error("结果中的 corroboration 状态无效");
}
const Field* Result::field(const std::string& id) const {
    const auto it = std::find_if(fields.begin(), fields.end(), [&](const Field& f) { return f.id == id; });
    return it == fields.end() ? nullptr : &*it;
}
std::string Result::value_text(const Field& field) const { return field.value ? hex(*field.value) : field.text; }
size_t Result::located_count() const {
    return std::count_if(fields.begin(), fields.end(), [](const Field& f) { return !f.hidden && f.status == Status::Located; });
}
size_t Result::candidate_count() const {
    return std::count_if(fields.begin(), fields.end(), [](const Field& f) { return !f.hidden && f.status == Status::Candidate; });
}

Result scan(const Image& image, const fs::path& rules, const fs::path& runtime, const std::string& region, std::stop_token stop, const Progress& progress) {
    if (region != "CN" && region != "WORLD" && region != "NEXON") throw std::runtime_error("请选择 CN、World 或 Nexon");
    const auto hint = canonical_region(image.region_hint);
    if (!hint.empty() && hint != region)
        throw std::runtime_error("Capture region " + hint + " does not match selected region " + region);
    Result result;
    result.source_name = utf8(image.source.filename().wstring()); result.source_kind = image.source_kind;
    result.created_utc = utc_now(); result.version = image.version; result.version_source = image.version_source;
    result.timestamp = image.timestamp; result.image_size = image.image_size; result.notes = image.notes;
    for (const auto& section : image.sections) if (section.flags & IMAGE_SCN_MEM_EXECUTE) { result.code_total += section.size; result.code_valid += section.valid_bytes(); }
    auto catalog = json::load(rules);
    if (json::text(catalog, "schema") != "unleashed-dumper-rules/2") throw std::runtime_error("规则文件版本不匹配");
    // Recognized evidence can reject a known wrong line. Unknown/new builds
    // still reach extraction; this is not a timestamp-based version lock.
    if (catalog.HasMember("known_images")) {
        const auto& identities = json::array(catalog, "known_images");
        if (identities.Size() > 128) throw std::runtime_error("Too many known image identities");
        std::set<std::string> regions;
        for (const auto& identity : identities.GetArray())
            if (json::number(identity, "timestamp") == image.timestamp && json::number(identity, "image_size") == image.image_size) {
                const auto known = canonical_region(json::text(identity, "region"));
                if (known != "CN" && known != "WORLD" && known != "NEXON") throw std::runtime_error("Invalid known image region");
                regions.insert(known);
            }
        if (regions.size() == 1 && *regions.begin() != region)
            throw std::runtime_error("Known input region " + *regions.begin() + " does not match selected region " + region);
    }
    const auto& profiles = json::get(catalog, "profiles");
    if (!profiles.IsArray() || profiles.Empty() || profiles.Size() > 8) throw std::runtime_error("规则配置无效");
    const json::Value* selected = nullptr;
    for (const auto& candidate : profiles.GetArray()) if (json::text(candidate, "region") == region) {
        if (selected) throw std::runtime_error("同一地区存在重复规则配置");
        selected = &candidate;
    }
    if (!selected) {
        result.region = region; result.profile = "not connected";
        result.cancelled = stop.stop_requested() || image.cancelled;
        result.notes.push_back(region + " extraction methods not yet connected; no other region's rules were used");
        if (progress) progress(1.f, "当前线路的提取方法尚未接入");
        return result;
    }
    const auto& profile = *selected;
    result.region = json::text(profile, "region"); result.profile = json::text(profile, "name");
    Decoder decoder(runtime);
    std::map<std::string, Hits> matches;
    std::map<std::string, Pattern> compiled;
    const auto& pattern_rows = json::get(profile, "patterns");
    if (!pattern_rows.IsArray() || pattern_rows.Size() > 256) throw std::runtime_error("规则特征列表无效");
    size_t index{};
    for (const auto& row : pattern_rows.GetArray()) {
        if (stop.stop_requested() || image.cancelled) break;
        const auto id = json::text(row, "id");
        if (progress) progress(.2f + .5f * static_cast<float>(index) / std::max(1u, pattern_rows.Size()), "定位 " + json::text(row, "label", id));
        auto [pattern, inserted] = compiled.emplace(id, Pattern(json::text(row, "pattern")));
        if (!inserted) throw std::runtime_error("扫描规则名称重复");
        matches.emplace(id, find(image, pattern->second, stop));
        ++index;
    }
    // Associate repeated helper blocks with a unique method owner; never pick the first global hit.
    if (profile.HasMember("constraints") && !stop.stop_requested()) {
        const auto& constraints = json::array(profile, "constraints");
        const auto verifies = [&](const std::string& id, uint64_t rva) {
            const auto pattern = compiled.find(id);
            if (pattern == compiled.end()) return false;
            auto code = image.at(rva, pattern->second.bytes.size());
            if (code.empty()) return false;
            for (size_t i = 0; i < code.size(); ++i) if (pattern->second.bytes[i] >= 0 && code[i] != pattern->second.bytes[i]) return false;
            return true;
        };
        for (size_t pass = 0; pass <= constraints.Size(); ++pass) for (const auto& c : constraints.GetArray()) {
            auto a = matches.find(json::text(c, "left_rule")), b = matches.find(json::text(c, "right_rule"));
            if (a == matches.end() || b == matches.end()) continue;
            const auto distance = json::number(c, "distance");
            if (b->second.rvas.size() == 1 && !b->second.capped && b->second.rvas[0] >= distance) {
                const auto rva = b->second.rvas[0] - distance;
                if (verifies(a->first, rva)) { a->second.rvas = {rva}; a->second.capped = false; }
            }
            if (a->second.rvas.size() == 1 && !a->second.capped && distance < image.image_size && a->second.rvas[0] <= image.image_size - distance) {
                const auto rva = a->second.rvas[0] + distance;
                if (verifies(b->first, rva)) { b->second.rvas = {rva}; b->second.capped = false; }
            }
        }
    }
    const bool complete = image.code_complete() && !stop.stop_requested() && !image.cancelled;
    CallerCache callers;
    const auto& fields = json::get(profile, "fields");
    if (!fields.IsArray() || fields.Size() > 1024) throw std::runtime_error("规则字段列表无效");
    std::set<std::string> field_ids;
    for (const auto& spec : fields.GetArray()) {
        Field field;
        field.id = json::text(spec, "id"); field.name = json::text(spec, "name", field.id); field.group = json::text(spec, "group");
        if (field.id.empty() || !field_ids.insert(field.id).second) throw std::runtime_error("Empty or duplicate extraction field id");
        field.kind = json::text(spec, "kind"); field.consumer = json::text(spec, "consumer"); field.hidden = json::flag(spec, "hidden");
        field.anchor_layer = json::text(spec, "anchor_layer", json::text(spec, "anchor_source"));
        field.checklist_group = json::text(spec, "checklist_group");
        field.checklist_group = checklist_group(field);
        if (spec.HasMember("baseline")) field.previous = json::number(spec, "baseline");
        const auto mode = json::text(spec, "extract");
        if (field.anchor_layer.empty()) {
            if (mode == "data_string_ref" || mode == "string_code_ref") field.anchor_layer = "layer1:" + mode;
            else if (mode == "call_target" || mode == "caller_extract" || mode == "vtable_write" || mode == "referenced") field.anchor_layer = "layer2:" + mode;
            else if (mode == "semantic_skeleton") field.anchor_layer = "layer3:" + mode;
            else field.anchor_layer = mode.empty() ? "unconnected" : "pattern:" + json::text(spec, "rule", mode);
        }
        if (stop.stop_requested() || image.cancelled) {
            field.note = "Cancelled; extraction not executed";
        } else if (json::text(spec, "status") == "unsupported") {
            field.status = Status::Unsupported; field.note = json::text(spec, "note", "未支持的契约占位字段");
        } else if (mode == "data_string_ref") {
            try { extract_data_string_reference(field, spec, image, stop); } catch (const std::exception& error) { field.status = Status::Unsupported; field.note = error.what(); }
        } else if (mode == "string_code_ref") {
            try { extract_string_code_ref(field, spec, image, decoder, stop); } catch (const std::exception& error) { field.status = Status::Unsupported; field.note = error.what(); }
        } else if (mode == "call_target" || mode == "caller_extract" || mode == "vtable_write" || mode == "semantic_skeleton") {
            try {
                std::vector<uint64_t> roots;
                const auto* reference = result.field(json::text(spec, "reference"));
                if (spec.HasMember("reference")) {
                    if (!reference || !resolved(*reference) || !reference->value) {
                        field.status = reference && reference->status == Status::Ambiguous ? Status::Ambiguous : Status::Unsupported;
                        throw std::runtime_error("Reference anchor was not uniquely recovered");
                    }
                    roots.push_back(*reference->value);
                    if (mode == "semantic_skeleton" && spec.HasMember("pattern")) {
                        roots.clear();
                        const auto before = bounded(spec, "window_before", 0, 4096);
                        const auto after = bounded(spec, "window_size", 0x200, 4096);
                        const uint64_t start = *reference->value >= before ? *reference->value - before : 0;
                        const uint64_t end = std::min<uint64_t>(image.image_size, *reference->value + after);
                        const auto local = find_in_window(image, Pattern(json::text(spec, "pattern"), 2), start, end, stop);
                        if (local.capped) { field.status = Status::Ambiguous; throw std::runtime_error("Scoped local byte anchor search was capped"); }
                        roots = local.rvas;
                        if (roots.empty()) throw std::runtime_error("Local byte anchor was not found inside the referenced window");
                    } else if (mode == "semantic_skeleton" && spec.HasMember("rule")) {
                        roots.clear();
                        const auto found = matches.find(json::text(spec, "rule"));
                        const auto scope = bounded(spec, "window_size", 0x200);
                        if (found != matches.end()) {
                            if (found->second.capped) { field.status = Status::Ambiguous; throw std::runtime_error("Scoped semantic anchor search was capped"); }
                            for (const auto rva : found->second.rvas) if (rva >= *reference->value && rva - *reference->value < scope) roots.push_back(rva);
                        }
                        if (roots.empty()) throw std::runtime_error("Semantic byte anchor was not found inside the referenced window");
                    }
                } else if (spec.HasMember("rule")) {
                    const auto found = matches.find(json::text(spec, "rule"));
                    if (found == matches.end() || found->second.rvas.empty()) throw std::runtime_error("Pattern anchor was not found");
                    if (found->second.capped || (mode != "semantic_skeleton" && found->second.rvas.size() != 1)) {
                        field.status = Status::Ambiguous; throw std::runtime_error("Pattern anchor is ambiguous");
                    }
                    roots = found->second.rvas;
                }
                if (mode == "semantic_skeleton") extract_semantic(field, spec, image, decoder, roots, stop);
                else {
                    if (roots.size() != 1) throw std::runtime_error("Extraction requires one reference or rule anchor");
                    if (mode == "call_target") extract_call_target(field, spec, image, decoder, roots.front(), callers, stop);
                    else if (mode == "caller_extract") extract_caller(field, spec, image, decoder, roots.front(), callers, stop);
                    else extract_vtable(field, spec, image, decoder, roots.front(), stop);
                }
                if (field.value) field.status = complete && (!reference || reference->status == Status::Located) ? Status::Located : Status::Candidate;
            } catch (const std::exception& error) {
                if (field.status != Status::Ambiguous) field.status = Status::Unsupported;
                field.value.reset(); field.text.clear(); field.note = error.what();
            }
        } else if (mode == "difference") {
            const auto* a = result.field(json::text(spec, "left")), *b = result.field(json::text(spec, "right"));
            if (a && b && a->value && b->value && *a->value >= *b->value &&
                (a->status == Status::Located || a->status == Status::Candidate) && (b->status == Status::Located || b->status == Status::Candidate)) {
                field.value = *a->value - *b->value;
                field.status = a->status == Status::Located && b->status == Status::Located ? Status::Located : Status::Candidate;
                field.note = "由本次两个字段的相对位置计算";
                field.evidence = a->evidence;
            } else field.note = "所依赖的字段尚未定位";
        } else if (mode == "referenced") {
            const auto* reference = result.field(json::text(spec, "reference"));
            if (!reference || !reference->value || (reference->status != Status::Located && reference->status != Status::Candidate)) {
                field.status = Status::Unsupported;
                field.note = "Referenced helper target was not recovered";
            } else try {
                const auto operand = json::text(spec, "operand");
                if (operand != "imm" && operand != "rip" && operand != "mem") throw std::runtime_error("Unsupported referenced extraction operand");
                const Pattern pattern(json::text(spec, "pattern"));
                const auto target = *reference->value;
                if (target >= image.image_size || pattern.bytes.size() > image.image_size - target)
                    throw std::runtime_error("Referenced helper is outside the module");
                if (std::none_of(image.sections.begin(), image.sections.end(), [&](const Section& section) {
                    return (section.flags & IMAGE_SCN_MEM_EXECUTE) && section.contains(target, pattern.bytes.size());
                })) throw std::runtime_error("Referenced helper is not fully stored executable code");
                const auto bytes = image.at(target, pattern.bytes.size());
                if (bytes.empty()) throw std::runtime_error("Referenced helper window was not fully read");
                for (size_t i = 0; i < pattern.bytes.size(); ++i)
                    if (pattern.bytes[i] >= 0 && bytes[i] != pattern.bytes[i])
                        throw std::runtime_error("Referenced helper instructions changed");
                field.evidence = reference->evidence;
                extract(field, spec, Hits{{target}, pattern.bytes.size(), false}, image, decoder);
                field.status = complete && reference->status == Status::Located ? Status::Located : Status::Candidate;
                field.note = "Extracted from the referenced helper with instruction guards; behavior not tested";
            } catch (const std::exception& error) {
                field.status = Status::Unsupported; field.value.reset(); field.text.clear(); field.note = error.what();
            }
        } else {
            const auto it = matches.find(json::text(spec, "rule"));
            const Hits* selected_hits = it == matches.end() ? nullptr : &it->second;
            if (!selected_hits || selected_hits->rvas.empty()) {
                const auto configuredNote = json::text(spec, "note");
                field.note = configuredNote.empty()
                    ? (stop.stop_requested() || image.cancelled ? "已取消；该项未完成" : "当前字节中未找到该方法")
                    : configuredNote;
            }
            else if (selected_hits->rvas.size() > 1 || selected_hits->capped) { field.status = Status::Ambiguous; field.note = "找到多个代码窗口，未选择其中一个"; }
            else {
                try {
                    extract(field, spec, *selected_hits, image, decoder);
                    field.status = complete ? Status::Located : Status::Candidate;
                    field.note = complete ? "代码定位通过；未进行游戏行为验证" : "命中窗口完整；缺页或取消导致全局唯一性未确认";
                } catch (const std::exception& error) { field.status = Status::Unsupported; field.value.reset(); field.text.clear(); field.note = error.what(); }
            }
        }
        if (field.value && field.status == Status::Missing) field.status = Status::Located;
        if ((!complete || json::text(spec, "max_status") == "candidate" || json::flag(spec, "require_live_acceptance")) && field.status == Status::Located) field.status = Status::Candidate;
        result.fields.push_back(std::move(field));
    }
    if (profile.HasMember("constraints")) for (const auto& constraint : profile["constraints"].GetArray()) {
        const auto a = matches.find(json::text(constraint, "left_rule")), b = matches.find(json::text(constraint, "right_rule"));
        bool okay = a != matches.end() && b != matches.end() && a->second.rvas.size() == 1 && b->second.rvas.size() == 1 &&
            b->second.rvas[0] >= a->second.rvas[0] && b->second.rvas[0] - a->second.rvas[0] == json::number(constraint, "distance");
        if (!okay) for (auto& field : result.fields) if (field.id == json::text(constraint, "field")) {
            field.status = Status::Unsupported; field.value.reset(); field.text.clear(); field.note = "方法各代码段的相对位置不一致";
        }
    }
    struct CrossCheck { const json::Value* spec; std::string primary; };
    std::vector<CrossCheck> cross_checks;
    if (profile.HasMember("corroborations")) for (const auto& check : json::array(profile, "corroborations").GetArray()) cross_checks.push_back({&check, json::text(check, "field")});
    for (const auto& spec : fields.GetArray()) if (spec.HasMember("corroborate")) {
        const auto& check = json::get(spec, "corroborate");
        if (!check.IsObject()) throw std::runtime_error("corroborate must be an object");
        cross_checks.push_back({&check, json::text(spec, "id")});
    }
    auto mutable_field = [&](const std::string& id) -> Field* {
        const auto found = std::find_if(result.fields.begin(), result.fields.end(), [&](const Field& f) { return f.id == id; });
        return found == result.fields.end() ? nullptr : &*found;
    };
    auto secondaries = [&](const json::Value& check) {
        std::vector<std::string> ids;
        for (const auto* key : {"secondary", "secondaries"}) if (check.HasMember(key)) {
            const auto& value = check[key];
            if (value.IsString()) ids.emplace_back(value.GetString());
            else if (value.IsArray()) for (const auto& item : value.GetArray()) {
                if (!item.IsString()) throw std::runtime_error("Corroboration secondary must be a field id");
                ids.emplace_back(item.GetString());
            } else throw std::runtime_error("Invalid corroboration secondary list");
        }
        if (ids.empty()) throw std::runtime_error("Corroboration requires a secondary field");
        return ids;
    };
    auto agrees = [&](const Field& primary, const Field& secondary, const json::Value& check) {
        const auto relation = json::text(check, "relation", "equal");
        if (relation == "present") return true;
        if (!primary.value || !secondary.value) return relation == "equal" && !primary.text.empty() && primary.text == secondary.text;
        if (relation == "equal") return *primary.value == *secondary.value;
        const auto expected = json::number(check, "expected");
        if (relation == "delta") return *primary.value >= *secondary.value && *primary.value - *secondary.value == expected;
        if (relation == "sum") return *primary.value <= UINT64_MAX - *secondary.value && *primary.value + *secondary.value == expected;
        throw std::runtime_error("Unsupported corroboration relation");
    };
    auto conflict = [](Field& field, const std::string& reason) {
        field.status = Status::Ambiguous; field.value.reset(); field.text.clear();
        field.corroboration = CorroborationStatus::Conflict; field.note = reason + "; no baseline value was substituted";
    };
    // Invalidation propagates until stable so JSON order cannot restore an
    // earlier agreement after a secondary or its anchor has been rejected.
    for (size_t pass = 0; pass <= result.fields.size(); ++pass) {
        bool changed = false;
        for (const auto& check : cross_checks) {
            auto* primary = mutable_field(check.primary);
            if (!primary) throw std::runtime_error("Unknown corroboration primary: " + check.primary);
            const auto relation = json::text(*check.spec, "relation", "equal");
            if (relation != "equal" && relation != "delta" && relation != "sum" && relation != "present") throw std::runtime_error("Unsupported corroboration relation");
            for (const auto& id : secondaries(*check.spec)) {
                if (id == primary->id) throw std::runtime_error("Corroboration cannot use the primary as its secondary");
                auto* secondary = mutable_field(id);
                if (primary->status == Status::Ambiguous && secondary && resolved(*secondary) && relation != "present") {
                    conflict(*secondary, "Primary anchor is ambiguous: " + primary->id); changed = true;
                    continue;
                }
                if (!resolved(*primary)) continue;
                if (secondary && secondary->status == Status::Ambiguous) {
                    conflict(*primary, "Secondary anchor is ambiguous: " + id); changed = true;
                } else if (secondary && resolved(*secondary)) {
                    if (!agrees(*primary, *secondary, *check.spec)) {
                        conflict(*primary, "Cross-source relation failed: " + relation + " with " + id);
                        if (relation != "present") conflict(*secondary, "Cross-source relation failed: " + relation + " with " + primary->id);
                        changed = true;
                    }
                } else if (json::flag(*check.spec, "strict") && primary->status == Status::Located) {
                    primary->status = Status::Candidate; changed = true;
                }
            }
        }
        for (const auto& spec : fields.GetArray()) {
            auto* field = mutable_field(json::text(spec, "id"));
            if (!field || !resolved(*field)) continue;
            std::vector<std::string> dependencies;
            if (spec.HasMember("reference")) dependencies.push_back(json::text(spec, "reference"));
            if (json::text(spec, "extract") == "difference") { dependencies.push_back(json::text(spec, "left")); dependencies.push_back(json::text(spec, "right")); }
            for (const auto& id : dependencies) {
                const auto* parent = result.field(id);
                if (!parent || !resolved(*parent)) {
                    if (parent && parent->status == Status::Ambiguous) conflict(*field, "Extraction anchor is ambiguous: " + id);
                    else { field->status = Status::Unsupported; field->value.reset(); field->text.clear(); field->note = "Extraction anchor was rejected: " + id; }
                    changed = true; break;
                }
                if (parent->status == Status::Candidate && field->status == Status::Located) { field->status = Status::Candidate; changed = true; }
            }
        }
        if (!changed) break;
    }
    for (auto& field : result.fields) if (resolved(field)) {
        field.corroboration = CorroborationStatus::SingleSource;
        bool checked = false, missing = false;
        for (const auto& check : cross_checks) if (check.primary == field.id) {
            checked = true;
            for (const auto& id : secondaries(*check.spec)) {
                const auto* secondary = result.field(id);
                if (!secondary || !resolved(*secondary)) missing = true;
            }
        }
        if (checked) {
            field.corroboration = missing ? CorroborationStatus::MissingSecondary : CorroborationStatus::VerifiedStatic;
            if (missing) field.note += "; secondary evidence is missing or unsupported";
        }
    }
    for (const auto& spec : fields.GetArray()) if (spec.HasMember("semantic_note")) {
        auto* field = mutable_field(json::text(spec, "id"));
        if (!field || !resolved(*field)) continue;
        if (field->corroboration == CorroborationStatus::MissingSecondary || field->corroboration == CorroborationStatus::Conflict) continue;
        const auto semantic = json::text(spec, "semantic_note");
        if (!semantic.empty()) field->note = field->note.empty() ? semantic : (field->note + "; " + semantic);
    }
    const bool data_complete = data_sections_complete(image);
    for (auto& field : result.fields) {
        if ((!complete || stop.stop_requested() || image.cancelled) && field.status == Status::Located) field.status = Status::Candidate;
        field.tri_state.static_state = field.corroboration == CorroborationStatus::Conflict ? "conflict" :
            !resolved(field) ? status_key(field.status) : field.corroboration == CorroborationStatus::VerifiedStatic ? "verified_static" : "located_static";
        // A scan performs byte/instruction extraction. Live acceptance is never
        // inferred from a rule's label or from another region's evidence.
        const bool backing_complete = field.anchor_layer == "layer1:data_string_ref" ? data_complete : complete;
        field.tri_state.offline_state = resolved(field) ? (backing_complete && !stop.stop_requested() && !image.cancelled ? "verified_offline" : "partial_offline") : "not_verified";
        field.tri_state.live_state = "not_executed";
    }
    const auto& recipes = json::get(profile, "recipes");
    if (!recipes.IsArray() || recipes.Size() > 128) throw std::runtime_error("规则解码列表无效");
    for (const auto& spec : recipes.GetArray()) {
        Recipe recipe;
        recipe.id = json::text(spec, "id"); recipe.name = json::text(spec, "name", recipe.id); recipe.status = Status::Located;
        recipe.body = substitute(json::text(spec, "body"), result, recipe.dependencies, recipe.status);
        if (spec.HasMember("requires")) for (const auto& value : json::array(spec, "requires").GetArray()) {
            if (!value.IsString()) throw std::runtime_error("解码依赖名称无效");
            const std::string id = value.GetString();
            recipe.dependencies.push_back(id);
            const auto* field = result.field(id);
            if (!field || (field->status != Status::Located && field->status != Status::Candidate)) recipe.status = Status::Unsupported;
            else if (field->status == Status::Candidate && recipe.status == Status::Located) recipe.status = Status::Candidate;
        }
        if (spec.HasMember("checks")) for (const auto& check : json::array(spec, "checks").GetArray()) {
            if (check.HasMember("sum")) {
                uint64_t total{};
                bool valid = true;
                for (const auto& id : json::array(check, "sum").GetArray()) {
                    if (!id.IsString()) throw std::runtime_error("解码参数名称无效");
                    const auto* field = result.field(id.GetString());
                    if (!field || !field->value || *field->value > 64 || total > UINT64_MAX - *field->value) valid = false;
                    else total += *field->value;
                }
                if (!valid || total != json::number(check, "equals")) recipe.status = Status::Unsupported;
            }
            if (check.HasMember("same")) {
                std::optional<uint64_t> expected;
                for (const auto& id : json::array(check, "same").GetArray()) {
                    if (!id.IsString()) throw std::runtime_error("交叉引用名称无效");
                    const auto* field = result.field(id.GetString());
                    if (!field || !field->value) recipe.status = Status::Unsupported;
                    else if (expected && *expected != *field->value) recipe.status = Status::Unsupported;
                    else expected = field->value;
                }
            }
        }
        if ((!complete || stop.stop_requested() || image.cancelled || json::text(spec, "max_status") == "candidate" || json::flag(spec, "require_live_acceptance")) && recipe.status == Status::Located) recipe.status = Status::Candidate;
        if (json::text(spec, "status") == "unsupported") recipe.status = Status::Unsupported;
        if (recipe.status == Status::Unsupported) recipe.body.clear();
        recipe.note = recipe.body.empty() ? "依赖字段未完整定位，未输出旧公式" : "按本次指令参数展开；静态方法，行为未验证";
        result.recipes.push_back(std::move(recipe));
    }
    if (!stop.stop_requested() && !image.cancelled) {
        result.cmf = extract_cmf_crypto(image, stop);
    } else {
        result.cmf.note = "Cancelled during CMF crypto scan";
    }
    {
        const bool cmf_complete = complete && data_complete && !stop.stop_requested() && !image.cancelled;
        Field kt;
        kt.id = "cmf_keytable_rva";
        kt.name = "cmf_keytable_rva";
        kt.group = "CASC / Asset Crypto";
        kt.checklist_group = checklist_groups[12];
        kt.kind = "rva";
        kt.consumer = "UnleashedAssetSync / cmf_override.json (512-byte keytable)";
        kt.anchor_layer = "layer1:cmf_signedmod512";
        kt.note = result.cmf.note;
        if (result.cmf.valid) {
            kt.value = result.cmf.keytable_rva;
            kt.status = cmf_complete ? Status::Located : Status::Candidate;
            kt.corroboration = CorroborationStatus::VerifiedStatic;
            kt.tri_state = {"verified_static", cmf_complete ? "verified_offline" : "partial_offline", "not_executed"};
            for (size_t i = 0; i < 4; ++i) {
                kt.evidence.push_back({result.cmf.lea_rvas[i], "lea r?, [rip+disp32] -> keytable", "", "SignedMod512_hit_" + std::to_string(i)});
            }
        } else {
            kt.status = result.cmf.hit_count > 4 ? Status::Ambiguous : Status::Missing;
            kt.corroboration = CorroborationStatus::None;
            kt.tri_state = {status_key(kt.status), "not_verified", "not_executed"};
        }
        result.fields.push_back(std::move(kt));

        for (size_t i = 0; i < 4; ++i) {
            Field an;
            an.id = "cmf_anchor_" + std::to_string(i);
            an.name = an.id;
            an.group = "CASC / Asset Crypto";
            an.checklist_group = checklist_groups[12];
            an.kind = "rva";
            an.consumer = "UnleashedAssetSync / TRG & CMF Key/IV anchor";
            an.anchor_layer = "layer1:cmf_signedmod512";
            an.note = result.cmf.valid ? "SignedMod(512) loop anchor" : result.cmf.note;
            if (result.cmf.valid) {
                an.value = result.cmf.anchor_rvas[i];
                an.status = cmf_complete ? Status::Located : Status::Candidate;
                an.corroboration = CorroborationStatus::VerifiedStatic;
                an.tri_state = {"verified_static", cmf_complete ? "verified_offline" : "partial_offline", "not_executed"};
                an.evidence.push_back({result.cmf.anchor_rvas[i], "SignedMod(kidx, 512)", "", "cmf_signedmod512"});
            } else {
                an.status = Status::Missing;
                an.tri_state = {"missing", "not_verified", "not_executed"};
            }
            result.fields.push_back(std::move(an));
        }
    }
    result.cancelled = stop.stop_requested() || image.cancelled;
    if (profile.HasMember("unresolved")) for (const auto& note : json::array(profile, "unresolved").GetArray()) {
        if (!note.IsString()) throw std::runtime_error("未解决项格式无效");
        result.notes.emplace_back(note.GetString());
    }
    if (!result.code_total) result.notes.push_back("输入不包含可执行节");
    else if (!result.code_valid) result.notes.push_back("可执行节没有有效字节");
    if (!complete && result.code_valid) result.notes.push_back("代码覆盖不完整；局部命中不等于全局唯一");
    if (result.located_count() == 0 && complete) result.notes.push_back("当前输入未匹配已支持的方法，未回填任何旧值");
    if (progress) progress(1.f, result.cancelled ? "已取消，保留部分结果" : "扫描完成");
    return result;
}
}
