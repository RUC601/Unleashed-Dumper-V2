#include "dumper.hpp"
#include "asset_sync.hpp"
#include <windows.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
std::vector<std::string> passed;

void check(bool value, const std::string& label) {
    if (!value) throw std::runtime_error("CHECK FAILED: " + label);
    passed.push_back(label);
}

const ud::Field& field_of(const ud::Result& result, const std::string& id) {
    const auto* field = result.field(id);
    if (!field) throw std::runtime_error("Missing field definition: " + id);
    return *field;
}

uint64_t value_of(const ud::Result& result, const std::string& id) {
    const auto& field = field_of(result, id);
    if (!field.value) throw std::runtime_error("Missing extracted value: " + id);
    return *field.value;
}

const ud::Recipe& recipe_of(const ud::Result& result, const std::string& id) {
    const auto it = std::find_if(result.recipes.begin(), result.recipes.end(),
        [&](const ud::Recipe& r) { return r.id == id; });
    if (it == result.recipes.end()) throw std::runtime_error("Missing recipe: " + id);
    return *it;
}

ud::Bytes& section_bytes(ud::Image& image, uint64_t address, size_t size, size_t& offset) {
    for (auto& section : image.sections) if (section.contains(address, size)) {
        offset = static_cast<size_t>(address - section.rva);
        return section.bytes;
    }
    throw std::runtime_error("Mutation outside stored bytes");
}

void write_rip(ud::Image& image, const ud::Evidence& ev, uint32_t target) {
    size_t offset{};
    const bool c7 = ev.bytes.starts_with("C7 05");
    const size_t length = c7 ? 10 : ev.bytes.starts_with("89 0D") ? 6 : 7;
    auto& bytes = section_bytes(image, ev.rva, length, offset);
    const auto displacement = static_cast<int32_t>(
        static_cast<int64_t>(target) - static_cast<int64_t>(ev.rva + length));
    std::memcpy(bytes.data() + offset + (c7 ? 2 : length - 4), &displacement, 4);
}

bool has_cjk(const std::string& s) {
    const auto w = ud::wide(s);
    return std::any_of(w.begin(), w.end(), [](wchar_t c) { return c >= 0x4e00 && c <= 0x9fff; });
}

bool mentions_visibility_array(const std::string& s) {
    std::string lower = s;
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower.find("visibility-array") != std::string::npos ||
           lower.find("visibility_array") != std::string::npos;
}

uint64_t component(const ud::Result& r, uint64_t input, uint8_t a, uint8_t b) {
    const auto* table = r.field("component_lut");
    if (!table) throw std::runtime_error("No extracted lookup table");
    std::string text = table->text;
    for (auto& c : text) if (c == '{' || c == '}' || c == ',') c = ' ';
    std::istringstream stream(text);
    unsigned lut[16]{};
    for (auto& digit : lut) if (!(stream >> digit)) throw std::runtime_error("Bad extracted lookup table");
    auto substitute = [&](uint64_t x) {
        uint64_t y{};
        for (unsigned n = 0; n < 64; n += 4) y |= uint64_t(lut[(x >> n) & 15]) << n;
        return y;
    };
    auto v = std::rotr((input + value_of(r, "comp_add1")) ^ a, static_cast<int>(value_of(r, "comp_ror1"))) ^ value_of(r, "comp_xor1");
    v = std::rotr(substitute(v) + value_of(r, "comp_add2"), static_cast<int>(value_of(r, "comp_ror2"))) ^ b ^ value_of(r, "comp_xor2");
    v = std::rotr(substitute(v) - value_of(r, "comp_sub"), static_cast<int>(value_of(r, "comp_ror3")));
    v = (v + value_of(r, "comp_add3")) ^ value_of(r, "comp_xor3");
    return std::rotr(v, static_cast<int>(value_of(r, "comp_ror4"))) ^ value_of(r, "comp_xor4");
}

void write_rel32(ud::Bytes& bytes, size_t at, uint32_t from_rva, uint32_t to_rva, uint32_t insn_len) {
    const auto disp = static_cast<int32_t>(static_cast<int64_t>(to_rva) - static_cast<int64_t>(from_rva + insn_len));
    std::memcpy(bytes.data() + at, &disp, sizeof(disp));
}

void verify_server_profile(const std::string& region, const ud::Result& r, const ud::fs::path& temp_dir) {
    const bool is_world = region == "WORLD";
    const bool is_cn = region == "CN";
    const bool is_nexon = region == "NEXON";

    // Zero ambiguous fields across all 3 real 155284 PE dumps
    check(std::none_of(r.fields.begin(), r.fields.end(),
        [](const ud::Field& f) { return f.status == ud::Status::Ambiguous; }),
        region + "_zero_ambiguous_fields");

    // World 3584-byte gap honesty
    const auto hpp = ud::reference_header(r);
    if (is_world) {
        check(r.code_total - r.code_valid == 3584, "WORLD_3584_missing_code_bytes");
        check(r.located_count() == 0, "WORLD_zero_located_under_gap");
        check(hpp.find("inline constexpr") == std::string::npos, "WORLD_header_exports_zero_constants");
    } else {
        check(r.code_valid == r.code_total && r.code_total > 0, region + "_code_complete");
        check(r.located_count() >= 50, region + "_located_count_populated");
        check(field_of(r, "game_resolution_width_rva").status == ud::Status::Located &&
              field_of(r, "game_resolution_height_rva").status == ud::Status::Located,
              region + "_game_resolution_data_string_ref_located");
    }

    // UniCore raycast 7 groups
    check(value_of(r, "ray_entry_rva") == (is_cn ? 0x10222E0ULL : is_world ? 0xD0E030ULL : 0x100C5E0ULL), region + "_ray_entry_rva");
    check(value_of(r, "ray_context_resolve_rva") == (is_cn ? 0x11AC910ULL : is_world ? 0xDFE6A0ULL : 0x1196C10ULL), region + "_ray_context_resolve_rva");
    check(value_of(r, "ray_core_rva") == (is_cn ? 0x1020970ULL : is_world ? 0xD0D220ULL : 0x100AC70ULL), region + "_ray_core_rva");
    check(value_of(r, "ray_cast_out_hit_normal_offset") == 0x10 &&
          value_of(r, "ray_cast_out_flags_offset") == 0x28 &&
          value_of(r, "ray_cast_out_fraction_offset") == 0x30 &&
          value_of(r, "ray_cast_out_entity_offset") == 0x3C, region + "_ray_cast_out_offsets");

    check(value_of(r, "client_game_rva") == (is_cn ? 0x4DD4B00ULL : is_world ? 0x3BB20A0ULL : 0x409B580ULL), region + "_client_game_rva");
    check(field_of(r, "client_game_rva").corroboration == ud::CorroborationStatus::VerifiedStatic, region + "_client_game_verified_static");

    const auto base_vt = value_of(r, "ray_context_base_vtable_rva");
    const auto final_vt = value_of(r, "ray_context_vtable_rva");
    check(final_vt - base_vt == 0x278, region + "_ray_context_vtable_delta_0x278");
    check(final_vt == (is_cn ? 0x35933C0ULL : is_world ? 0x2FB25F0ULL : 0x357DA58ULL), region + "_ray_context_vtable_rva");
    check(field_of(r, "ray_context_vtable_rva").corroboration == ud::CorroborationStatus::VerifiedStatic, region + "_ray_context_vtable_verified_static");

    check(value_of(r, "ray_scene_sub60_vtable_rva") == (is_cn ? 0x359E1D0ULL : is_world ? 0x2FBE260ULL : 0x3588260ULL), region + "_ray_scene_sub60_vtable_rva");

    if (is_cn) {
        check(value_of(r, "ray_aux_callback_rva") == 0xFDCBF0ULL &&
              field_of(r, "ray_aux_callback_rva").status == ud::Status::Located &&
              field_of(r, "ray_aux_callback_rva").corroboration == ud::CorroborationStatus::VerifiedStatic, "CN_ray_aux_callback_rva");
    } else {
        const uint64_t expected_cb = is_world ? 0xCEE600ULL : 0xFC6EE0ULL;
        const auto& cb = field_of(r, "ray_aux_callback_rva");
        check(cb.status == ud::Status::Candidate && cb.value == expected_cb &&
              cb.corroboration == ud::CorroborationStatus::VerifiedStatic, region + "_ray_aux_callback_static_candidate");
        check(hpp.find(" " + cb.name + " =") == std::string::npos, region + "_ray_aux_callback_not_in_header");
    }
    check(hpp.find("rayAuxCallbackBodyGuard") == std::string::npos, region + "_ray_aux_callback_body_guard_not_in_header");

    check(value_of(r, "ray_mask") == 0x0690000000000017ULL &&
          value_of(r, "ray_world_mask") == 0x0690000000000017ULL &&
          value_of(r, "ray_object_fallback_mask") == 0x0690000000000002ULL, region + "_ray_masks");
    check(field_of(r, "ray_mask").note.find("preset hash key") != std::string::npos &&
          field_of(r, "ray_barrier_mask").note.find("preset hash key") != std::string::npos, region + "_ray_mask_preset_hash_note");
    check(field_of(r, "ray_barrier_mask").status == ud::Status::Unsupported &&
          !field_of(r, "ray_barrier_mask").value.has_value(), region + "_ray_barrier_mask_unsupported");

    // Dynamic DecodeGameAdmin & DecodeRaySceneSub60 recipe substitution (no placeholder text!)
    const auto& ga_recipe = recipe_of(r, "decode_game_admin");
    const auto& rs_recipe = recipe_of(r, "decode_ray_scene_sub60");
    const auto& sk_recipe = recipe_of(r, "read_skill_container");
    check(ga_recipe.status == ud::Status::Candidate && !ga_recipe.body.empty(), region + "_decode_game_admin_candidate");
    check(rs_recipe.status == ud::Status::Candidate && !rs_recipe.body.empty(), region + "_decode_ray_scene_sub60_candidate");
    check(sk_recipe.status == ud::Status::Candidate && !sk_recipe.body.empty(), region + "_read_skill_container_candidate");
    if (is_cn || is_nexon) {
        check(ga_recipe.body.find("0x5026DD063BC2B35F") != std::string::npos, region + "_decode_game_admin_expanded");
        check(rs_recipe.body.find("0x1E3575AB0556DA32") != std::string::npos &&
              rs_recipe.body.find("0x6EAE2B9069511EFC") != std::string::npos &&
              rs_recipe.body.find("extracted") == std::string::npos, region + "_decode_ray_scene_sub60_expanded");
    } else {
        check(ga_recipe.body.find("0xBC4ECC99AD9EC98D") != std::string::npos, "WORLD_decode_game_admin_expanded");
        check(rs_recipe.body.find("0x6F711D30A7FE2D51") != std::string::npos &&
              rs_recipe.body.find("0x72DA6B151FEEA273") != std::string::npos &&
              rs_recipe.body.find("0xE61D2BCBEA47262B") != std::string::npos &&
              rs_recipe.body.find("inverse relation") == std::string::npos, "WORLD_decode_ray_scene_sub60_expanded");
    }

    // GOSU / 2026-11-29 Skill / Ammo / Reload: all verified static candidates strictly Candidate & absent from offsets.generated.hpp
    check(value_of(r, "fn_skill_struct_rva") == (is_cn ? 0x27522A0ULL : is_world ? 0x21828D0ULL : 0x2740A00ULL), region + "_fn_skill_struct_rva");
    check(value_of(r, "skill_struct_check_rva") == (is_cn ? 0x2747950ULL : is_world ? 0x2177F80ULL : 0x27360B0ULL), region + "_skill_struct_check_rva");
    check(value_of(r, "skill_value_selector_rva") == (is_cn ? 0x2756210ULL : is_world ? 0x2186840ULL : 0x2744970ULL), region + "_skill_value_selector_rva");
    check(value_of(r, "skill_value_eval_helper_rva") == (is_cn ? 0x2756500ULL : is_world ? 0x2186B30ULL : 0x2744C60ULL), region + "_skill_value_eval_helper_rva");
    check(value_of(r, "skill_float_table_lookup_rva") == (is_cn ? 0xC2C530ULL : is_world ? 0xA60BF0ULL : 0xC21F10ULL), region + "_skill_float_table_lookup_rva");
    for (const auto& [id, expected] : std::initializer_list<std::pair<const char*, uint64_t>>{
             {"skill_container_default_offset", 0x4A0},
             {"skill_container_indexed_offset", 0xC8},
             {"skill_subtable_entries_offset", 0x2A0},
             {"skill_subtable_count_offset", 0x2A8},
             {"skill_bucket_mask", 0xF},
             {"skill_bucket_shift", 5},
             {"skill_entry_stride", 0x10},
             {"skill_entry_active_offset", 0x48},
             {"skill_entry_payload_offset", 0x50},
             {"skill_entry_cached_value_offset", 0x60},
             {"skill_float_table_offset", 0x1928},
             {"skill_float_table_entries_offset", 0x10},
             {"skill_float_table_count_offset", 0x18},
             {"skill_float_table_stride_shift", 7},
             {"input_action_state_offset", 0x121C},
             {"input_action_aux_offset", is_world ? 0x1220ULL : 0xE40ULL},
         }) {
        const auto& fld = field_of(r, id);
        check(fld.status == ud::Status::Candidate && fld.value == expected, region + "_" + id);
        check(hpp.find(" " + fld.name + " =") == std::string::npos, region + "_" + id + "_not_in_header");
    }
    check(field_of(r, "skill_entry_active_offset").corroboration == ud::CorroborationStatus::VerifiedStatic &&
          field_of(r, "skill_entry_payload_offset").corroboration == ud::CorroborationStatus::VerifiedStatic &&
          field_of(r, "skill_entry_cached_value_offset").corroboration == ud::CorroborationStatus::VerifiedStatic &&
          field_of(r, "skill_float_table_offset").corroboration == ud::CorroborationStatus::VerifiedStatic &&
          field_of(r, "skill_float_table_lookup_rva").corroboration == ud::CorroborationStatus::VerifiedStatic,
          region + "_ammo_addendum_corroborated");
    check(sk_recipe.body.find("0x60") != std::string::npos &&
          sk_recipe.body.find("0x1928") != std::string::npos &&
          sk_recipe.body.find("(0xD, 0x35)") != std::string::npos, region + "_read_skill_container_addendum_expanded");
    for (const auto* fn_id : {"fn_skill_struct_rva", "skill_struct_check_rva", "skill_value_selector_rva", "skill_value_eval_helper_rva", "skill_float_table_lookup_rva"}) {
        const auto& fld = field_of(r, fn_id);
        check(fld.status == ud::Status::Candidate, region + "_" + fn_id + "_candidate");
        check(hpp.find(" " + fld.name + " =") == std::string::npos, region + "_" + fn_id + "_not_in_header");
    }
    // Universal invariant: NO field in "skill / ammo / reload" (including hidden helpers) may ever be Located or exported to header.
    for (const auto& fld : r.fields) {
        if (fld.group == "skill / ammo / reload") {
            check(fld.status != ud::Status::Located && hpp.find(" " + fld.name + " =") == std::string::npos,
                  region + "_skill_group_never_exported_" + fld.id);
        }
    }

    // Legacy GOSU fields strictly Unsupported
    for (const auto* id : {"input_reload_limit_offset", "input_ability_limit_offset", "ammo_skill_pair_id"}) {
        const auto& fld = field_of(r, id);
        check(fld.status == ud::Status::Unsupported && !fld.value.has_value(), region + "_" + id + "_unsupported");
    }

    // Track 2 Domino Static Collision: all fields strictly Candidate, corroborated where dual-source, ZERO leakage into offsets.generated.hpp
    const uint64_t expected_dm_world_raycast = is_cn ? 0x3312500ULL : is_world ? 0x2CF2E90ULL : 0x32FD960ULL;
    const uint64_t expected_dm_world_table = is_cn ? 0x550CFC0ULL : is_world ? 0x42DC880ULL : 0x47D2110ULL;
    const uint64_t expected_dm_world_xor = is_world ? 0x4E01613B45953AD2ULL : 0xBEF1EFCE75B0D004ULL;
    const uint64_t expected_dm_world_add = is_world ? 0xAA7D5553A434DA08ULL : 0x5C9626401B39A7EFULL;
    const uint64_t expected_dm_bp_raycast = is_cn ? 0x330B510ULL : is_world ? 0x2CEBEA0ULL : 0x32F6970ULL;
    const uint64_t expected_dm_shape_dispatch = is_cn ? 0x3306E00ULL : is_world ? 0x2CE7790ULL : 0x32F2260ULL;
    const uint64_t expected_dm_trimesh_wrap = is_cn ? 0x32FCDD0ULL : is_world ? 0x2CDD760ULL : 0x32E8230ULL;
    const uint64_t expected_dm_trimesh_core = is_cn ? 0x32FCDF0ULL : is_world ? 0x2CDD780ULL : 0x32E8250ULL;
    for (const auto& [id, expected] : std::initializer_list<std::pair<const char*, uint64_t>>{
             {"dm_world_raycast_rva", expected_dm_world_raycast},
             {"dm_world_table_rva", expected_dm_world_table},
             {"dm_world_xor", expected_dm_world_xor},
             {"dm_world_add", expected_dm_world_add},
             {"dm_world_index_offset", 0x31F8},
             {"dm_world_broadphase_offset", 0x1B0},
             {"dm_broadphase_raycast_rva", expected_dm_bp_raycast},
             {"dm_world_fixtures_offset", 0x2B8},
             {"dm_shape_dispatch_rva", expected_dm_shape_dispatch},
             {"dm_world_trimesh_array_offset", 0x318},
             {"dm_world_polytope_array_offset", 0x300},
             {"dm_world_capsule_array_offset", 0x2E8},
             {"dm_world_sphere_array_offset", 0x2D0},
             {"dm_trimesh_raycast_wrapper_rva", expected_dm_trimesh_wrap},
             {"dm_trimesh_raycast_rva", expected_dm_trimesh_core},
             {"dm_trimesh_bvh_nodes_offset", 0x20},
             {"dm_trimesh_bvh_mask_offset", 0x1C},
             {"dm_trimesh_triangles_offset", 0x30},
             {"dm_trimesh_tri_mask_offset", 0x1C},
             {"dm_trimesh_vertices_offset", 0x28},
         }) {
        const auto& fld = field_of(r, id);
        check(fld.status == ud::Status::Candidate && fld.value == expected, region + "_" + id);
        check(hpp.find(" " + fld.name + " =") == std::string::npos, region + "_" + id + "_not_in_header");
    }
    for (const auto* corr_id : {
             "dm_world_raycast_rva", "dm_world_table_rva", "dm_world_xor", "dm_world_add",
             "dm_shape_dispatch_rva", "dm_trimesh_raycast_wrapper_rva", "dm_trimesh_raycast_rva",
             "dm_trimesh_bvh_mask_offset"}) {
        const auto& fld = field_of(r, corr_id);
        check(fld.corroboration == ud::CorroborationStatus::VerifiedStatic &&
              fld.tri_state.static_state == "verified_static" &&
              fld.tri_state.live_state == "not_executed",
              region + "_" + corr_id + "_verified_static");
    }
    for (const auto& fld : r.fields) {
        if (fld.group == "domino static collision") {
            check(fld.status != ud::Status::Located && hpp.find(" " + fld.name + " =") == std::string::npos,
                  region + "_domino_group_never_exported_" + fld.id);
        }
    }
    const auto& dm_recipe = recipe_of(r, "decode_domino_world");
    check(dm_recipe.status == ud::Status::Candidate &&
          dm_recipe.body.find(ud::hex(expected_dm_world_table)) != std::string::npos &&
          dm_recipe.body.find(ud::hex(expected_dm_world_xor)) != std::string::npos &&
          dm_recipe.body.find(ud::hex(expected_dm_world_add)) != std::string::npos &&
          dm_recipe.body.find("0x318") != std::string::npos &&
          dm_recipe.body.find("0x1C") != std::string::npos,
          region + "_decode_domino_world_expanded");

    // Transparent reconciliation output & zero CJK in English (both UN_UPDATE.md and forum.txt) & zero visibility-array
    const auto en_md = ud::engineering_text(r, ud::Language::English);
    const auto zh_md = ud::engineering_text(r, ud::Language::Chinese);
    const auto forum = ud::forum_text(r);
    check(!has_cjk(en_md) && en_md.find("\\u") == std::string::npos, region + "_english_zero_cjk");
    check(!has_cjk(forum) && forum.find("\\u") == std::string::npos, region + "_forum_zero_cjk");
    for (const auto* group : ud::checklist_groups) {
        check(en_md.find(group) != std::string::npos && zh_md.find(group) != std::string::npos,
              region + "_checklist_group_" + std::string(group));
    }
    check(!mentions_visibility_array(en_md) && !mentions_visibility_array(zh_md) &&
          !mentions_visibility_array(ud::forum_text(r)) && !mentions_visibility_array(hpp),
          region + "_zero_visibility_array");

    // Round-trip result.json into temp_dir (never touching runtime!)
    const auto text = ud::result_json(r);
    const auto saved_json = temp_dir / (region + "-roundtrip.json");
    {
        std::ofstream out(saved_json, std::ios::binary);
        out << text;
    }
    check(ud::result_json(ud::load_result(saved_json)) == text, region + "_result_json_roundtrip");
}

void verify_synthetic_4layers(const ud::fs::path& runtime, const ud::fs::path& temp_dir) {
    // 1. Layer 1: string_code_ref (unique passes; duplicate -> Ambiguous)
    {
        const auto rules_path = temp_dir / "layer1-string-code-ref.json";
        std::ofstream(rules_path) << R"({
          "schema": "unleashed-dumper-rules/2",
          "profiles": [{
            "region": "CN",
            "name": "layer1 synthetic",
            "patterns": [],
            "fields": [{
              "id": "cfg_target",
              "name": "CfgTarget",
              "group": "layer1",
              "extract": "string_code_ref",
              "string": "UniqueRayAnchorKey",
              "window_before": 0,
              "window_after": 16,
              "exclude_anchor": true,
              "mnemonic": "mov",
              "capture": "rip"
            }],
            "recipes": []
          }]
        })";
        ud::Image img;
        img.image_size = 0x4000;
        img.preferred_base = 0x140000000ULL;
        ud::Section text;
        text.name = ".text"; text.rva = 0x1000; text.size = 0x100; text.flags = 0x20000000;
        text.bytes.assign(text.size, 0xCC); text.valid = {{0, text.size}};
        ud::Section rdata;
        rdata.name = ".rdata"; rdata.rva = 0x2000; rdata.size = 0x100; rdata.flags = 0x40000000;
        rdata.bytes.assign(rdata.size, 0); rdata.valid = {{0, rdata.size}};
        const std::string key = "UniqueRayAnchorKey";
        std::memcpy(rdata.bytes.data() + 0x10, key.data(), key.size() + 1); // RVA 0x2010

        // At 0x1000: lea rcx, [rip + disp -> 0x2010] (48 8D 0D disp32)
        // At 0x1007: mov rax, [rip + disp -> 0x2080] (48 8B 05 disp32)
        text.bytes[0] = 0x48; text.bytes[1] = 0x8D; text.bytes[2] = 0x0D;
        write_rel32(text.bytes, 3, 0x1000, 0x2010, 7);
        text.bytes[7] = 0x48; text.bytes[8] = 0x8B; text.bytes[9] = 0x05;
        write_rel32(text.bytes, 10, 0x1007, 0x2080, 7);
        img.sections.push_back(text);
        img.sections.push_back(rdata);

        const auto ok_res = ud::scan(img, rules_path, runtime, "CN");
        check(field_of(ok_res, "cfg_target").status == ud::Status::Located &&
              value_of(ok_res, "cfg_target") == 0x2080, "layer1_string_code_ref_unique");

        // Duplicate LEA+MOV at 0x1040 -> must become Ambiguous with no value
        auto dup = img;
        dup.sections[0].bytes[0x40] = 0x48; dup.sections[0].bytes[0x41] = 0x8D; dup.sections[0].bytes[0x42] = 0x0D;
        write_rel32(dup.sections[0].bytes, 0x43, 0x1040, 0x2010, 7);
        dup.sections[0].bytes[0x47] = 0x48; dup.sections[0].bytes[0x48] = 0x8B; dup.sections[0].bytes[0x49] = 0x05;
        write_rel32(dup.sections[0].bytes, 0x4A, 0x1047, 0x2090, 7);
        const auto amb_res = ud::scan(dup, rules_path, runtime, "CN");
        check(field_of(amb_res, "cfg_target").status == ud::Status::Ambiguous &&
              !field_of(amb_res, "cfg_target").value.has_value(), "layer1_string_code_ref_duplicate_ambiguous");
    }

    // 2. Layer 2: call_target (caller count bounds), caller_extract (unique & disagreeing), vtable_write (delta pass & mismatch)
    {
        const auto rules_path = temp_dir / "layer2-call-vtable.json";
        std::ofstream(rules_path) << R"({
          "schema": "unleashed-dumper-rules/2",
          "profiles": [{
            "region": "CN",
            "name": "layer2 synthetic",
            "patterns": [
              {"id": "entry", "pattern": "48 83 EC 28 E8 ?? ?? ?? ?? 48 83 C4 28 C3"},
              {"id": "ctor",  "pattern": "48 89 4C 24 08 48 8D 05 ?? ?? ?? ?? 48 89 01"}
            ],
            "fields": [
              {"id": "entry_rva", "name": "EntryRva", "group": "layer2", "rule": "entry", "extract": "match"},
              {"id": "callee_ok", "name": "CalleeOk", "group": "layer2", "reference": "entry_rva", "extract": "call_target", "window_size": 14, "min_callers": 2, "max_callers": 2},
              {"id": "callee_oob", "name": "CalleeOob", "group": "layer2", "reference": "entry_rva", "extract": "call_target", "window_size": 14, "min_callers": 5, "max_callers": 10},
              {"id": "caller_disp", "name": "CallerDisp", "group": "layer2", "reference": "callee_ok", "extract": "caller_extract", "window_before": 16, "window_after": 16, "mnemonic": "mov", "non_stack_mem": true, "capture": "mem"},
              {"id": "ctor_rva", "name": "CtorRva", "group": "layer2", "rule": "ctor", "extract": "match"},
              {"id": "vt_final", "name": "VtFinal", "group": "layer2", "reference": "ctor_rva", "extract": "vtable_write", "which": "last", "delta_from_first": "0x278"}
            ],
            "recipes": []
          }]
        })";
        ud::Image img;
        img.image_size = 0x5000;
        ud::Section text;
        text.name = ".text"; text.rva = 0x1000; text.size = 0x200; text.flags = 0x20000000;
        text.bytes.assign(text.size, 0xCC); text.valid = {{0, text.size}};
        ud::Section rdata;
        rdata.name = ".rdata"; rdata.rva = 0x2000; rdata.size = 0x1000; rdata.flags = 0x40000000;
        rdata.bytes.assign(rdata.size, 0); rdata.valid = {{0, rdata.size}};

        // Entry at 0x1000 calling callee at 0x1080
        const uint8_t entry_code[]{0x48, 0x83, 0xEC, 0x28, 0xE8, 0, 0, 0, 0, 0x48, 0x83, 0xC4, 0x28, 0xC3};
        std::memcpy(text.bytes.data() + 0x00, entry_code, sizeof(entry_code));
        write_rel32(text.bytes, 0x05, 0x1004, 0x1080, 5);

        // Caller 2 at 0x1020: mov rax, [rdi + 0x48] (48 8B 47 48); call 0x1080; ret
        const uint8_t caller2[]{0x48, 0x8B, 0x47, 0x48, 0xE8, 0, 0, 0, 0, 0xC3};
        std::memcpy(text.bytes.data() + 0x20, caller2, sizeof(caller2));
        write_rel32(text.bytes, 0x25, 0x1024, 0x1080, 5);

        // Callee at 0x1080: ret
        text.bytes[0x80] = 0xC3;

        // Ctor at 0x1100: mov [rsp+8], rcx; lea rax, [rip->0x2100]; mov [rcx], rax; lea rax, [rip->0x2378]; mov [rcx], rax; ret
        const uint8_t ctor_head[]{0x48, 0x89, 0x4C, 0x24, 0x08, 0x48, 0x8D, 0x05, 0, 0, 0, 0, 0x48, 0x89, 0x01,
                                  0x48, 0x8D, 0x05, 0, 0, 0, 0, 0x48, 0x89, 0x01, 0xC3};
        std::memcpy(text.bytes.data() + 0x100, ctor_head, sizeof(ctor_head));
        write_rel32(text.bytes, 0x108, 0x1105, 0x2100, 7);
        write_rel32(text.bytes, 0x112, 0x110F, 0x2378, 7);

        img.sections.push_back(text);
        img.sections.push_back(rdata);

        const auto res = ud::scan(img, rules_path, runtime, "CN");
        check(value_of(res, "callee_ok") == 0x1080 && field_of(res, "callee_ok").status == ud::Status::Located, "layer2_call_target_in_bounds");
        check(field_of(res, "callee_oob").status == ud::Status::Unsupported && !field_of(res, "callee_oob").value.has_value(), "layer2_call_target_out_of_bounds_rejected");
        check(value_of(res, "caller_disp") == 0x48, "layer2_caller_extract_unique");
        check(value_of(res, "vt_final") == 0x2378 && field_of(res, "vt_final").status == ud::Status::Located, "layer2_vtable_write_delta_0x278_pass");

        // Mutate vtable final target from 0x2378 to 0x2380 (delta 0x280 != 0x278) -> must be Unsupported
        auto bad_vt = img;
        write_rel32(bad_vt.sections[0].bytes, 0x112, 0x110F, 0x2380, 7);
        const auto bad_vt_res = ud::scan(bad_vt, rules_path, runtime, "CN");
        check(field_of(bad_vt_res, "vt_final").status == ud::Status::Unsupported && !field_of(bad_vt_res, "vt_final").value.has_value(), "layer2_vtable_write_bad_delta_rejected");

        // Add disagreeing mov [rdi + 0x50] in entry caller (0x1000) -> caller_extract must be Ambiguous
        auto bad_caller = img;
        // Put mov rax, [rdi + 0x50] right after call in caller 2 (0x1029)
        bad_caller.sections[0].bytes[0x29] = 0x48;
        bad_caller.sections[0].bytes[0x2A] = 0x8B;
        bad_caller.sections[0].bytes[0x2B] = 0x47;
        bad_caller.sections[0].bytes[0x2C] = 0x50;
        bad_caller.sections[0].bytes[0x2D] = 0xC3;
        const auto bad_caller_res = ud::scan(bad_caller, rules_path, runtime, "CN");
        check(field_of(bad_caller_res, "caller_disp").status == ud::Status::Ambiguous && !field_of(bad_caller_res, "caller_disp").value.has_value(), "layer2_caller_extract_conflict_ambiguous");

        // Non-executable call_target (CALL targeting .rdata at 0x2000) -> rejected!
        auto non_exec_call = img;
        write_rel32(non_exec_call.sections[0].bytes, 0x05, 0x1004, 0x2000, 5);
        const auto non_exec_res = ud::scan(non_exec_call, rules_path, runtime, "CN");
        check(!field_of(non_exec_res, "callee_ok").value.has_value() &&
              field_of(non_exec_res, "callee_ok").status != ud::Status::Located,
              "layer2_non_executable_call_target_rejected");

        // Two-CALL ordinal preservation: CALL #0 invalid (.rdata) + CALL #1 valid (.text) -> call_index:0 MUST reject (not shift CALL #1)!
        {
            const auto rules_2call = temp_dir / "layer2-two-call-ordinal.json";
            std::ofstream(rules_2call) << R"({
              "schema": "unleashed-dumper-rules/2",
              "profiles": [{
                "region": "CN",
                "name": "two-call ordinal",
                "patterns": [{"id": "two_calls", "pattern": "48 83 EC 28 E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 83 C4 28 C3"}],
                "fields": [
                  {"id": "wrap", "name": "Wrap", "group": "layer2", "rule": "two_calls", "extract": "match"},
                  {"id": "first_call", "name": "FirstCall", "group": "layer2", "reference": "wrap", "extract": "call_target", "call_index": 0, "window_size": 24},
                  {"id": "second_call", "name": "SecondCall", "group": "layer2", "reference": "wrap", "extract": "call_target", "call_index": 1, "window_size": 24}
                ],
                "recipes": []
              }]
            })";
            ud::Image two_img = img;
            const uint8_t seq[]{0x48, 0x83, 0xEC, 0x28, 0xE8, 0,0,0,0, 0xE8, 0,0,0,0, 0x48, 0x83, 0xC4, 0x28, 0xC3};
            std::memcpy(two_img.sections[0].bytes.data() + 0x140, seq, sizeof(seq));
            write_rel32(two_img.sections[0].bytes, 0x145, 0x1144, 0x2000, 5); // CALL #0 -> .rdata (invalid!)
            write_rel32(two_img.sections[0].bytes, 0x14A, 0x1149, 0x1080, 5); // CALL #1 -> .text (valid)
            const auto two_res = ud::scan(two_img, rules_2call, runtime, "CN");
            check(field_of(two_res, "first_call").status == ud::Status::Unsupported && !field_of(two_res, "first_call").value.has_value(),
                  "layer2_call_index0_invalid_does_not_shift_to_call1");
            check(value_of(two_res, "second_call") == 0x1080, "layer2_call_index1_remains_valid");
        }

        // Embedded 0xE8 inside movabs rax, imm64 whose trailing 4 bytes point to 0x1080 -> must NOT be counted as a 3rd caller!
        auto embedded_e8 = img;
        // At 0x1050 (after 0xCC padding): 48 B8 <00 00 E8 disp32 00> (10 bytes, 0xE8 sits at 0x1054)
        embedded_e8.sections[0].bytes[0x50] = 0x48;
        embedded_e8.sections[0].bytes[0x51] = 0xB8;
        embedded_e8.sections[0].bytes[0x52] = 0x00;
        embedded_e8.sections[0].bytes[0x53] = 0x00;
        embedded_e8.sections[0].bytes[0x54] = 0xE8;
        write_rel32(embedded_e8.sections[0].bytes, 0x55, 0x1054, 0x1080, 5);
        embedded_e8.sections[0].bytes[0x59] = 0x00;
        embedded_e8.sections[0].bytes[0x5A] = 0xC3;
        const auto embedded_res = ud::scan(embedded_e8, rules_path, runtime, "CN");
        check(value_of(embedded_res, "callee_ok") == 0x1080 &&
              field_of(embedded_res, "callee_ok").status == ud::Status::Located,
              "layer2_embedded_e8_byte_not_counted_as_caller");

        // Embedded CC CC followed by E8 inside one 10-byte movabs (48 B8 00 CC CC E8 rel32 00) -> must NOT fake a sync point!
        {
            auto cc_imm = img;
            cc_imm.sections[0].bytes[0x50] = 0x48;
            cc_imm.sections[0].bytes[0x51] = 0xB8;
            cc_imm.sections[0].bytes[0x52] = 0x00;
            cc_imm.sections[0].bytes[0x53] = 0xCC;
            cc_imm.sections[0].bytes[0x54] = 0xCC;
            cc_imm.sections[0].bytes[0x55] = 0xE8;
            write_rel32(cc_imm.sections[0].bytes, 0x56, 0x1055, 0x1080, 5);
            cc_imm.sections[0].bytes[0x5A] = 0xC3;
            const auto cc_imm_res = ud::scan(cc_imm, rules_path, runtime, "CN");
            check(value_of(cc_imm_res, "callee_ok") == 0x1080 &&
                  field_of(cc_imm_res, "callee_ok").status == ud::Status::Located,
                  "layer2_cc_cc_inside_immediate_not_false_boundary");
        }

        // Dense no-padding embedded 0xE8 (>32768 bytes from span start with zero 0xCC padding) -> fail-closed (NOT counted!)
        {
            auto dense = img;
            dense.sections[0].size = 0xA000;
            dense.sections[0].bytes.resize(0xA000, 0x90);
            dense.sections[0].valid = {{0, 0xA000}};
            dense.image_size = 0xD000;
            std::fill(dense.sections[0].bytes.begin() + 0x120, dense.sections[0].bytes.begin() + 0x8400, uint8_t{0x90});
            dense.sections[0].bytes[0x8400] = 0x48;
            dense.sections[0].bytes[0x8401] = 0xB8;
            dense.sections[0].bytes[0x8402] = 0x00;
            dense.sections[0].bytes[0x8403] = 0x00;
            dense.sections[0].bytes[0x8404] = 0xE8;
            write_rel32(dense.sections[0].bytes, 0x8405, 0x9404, 0x1080, 5);
            dense.sections[0].bytes[0x8409] = 0x00;
            const auto dense_res = ud::scan(dense, rules_path, runtime, "CN");
            check(value_of(dense_res, "callee_ok") == 0x1080 &&
                  field_of(dense_res, "callee_ok").status == ud::Status::Located,
                  "layer2_dense_no_padding_embedded_e8_rejected");
        }

        // Failed fallback decode before a candidate 0xE8 (invalid 64-bit opcode 0x06 PUSH ES) -> fail-closed (NOT counted!)
        {
            auto bad_dec = img;
            // At 0x1050 (after 0xCC padding): 0x06 (invalid in x64) followed by E8 disp32 -> 0x1080
            bad_dec.sections[0].bytes[0x50] = 0x06;
            bad_dec.sections[0].bytes[0x51] = 0xE8;
            write_rel32(bad_dec.sections[0].bytes, 0x52, 0x1051, 0x1080, 5);
            const auto bad_dec_res = ud::scan(bad_dec, rules_path, runtime, "CN");
            check(value_of(bad_dec_res, "callee_ok") == 0x1080 &&
                  field_of(bad_dec_res, "callee_ok").status == ud::Status::Located,
                  "layer2_failed_fallback_decode_rejected");
        }

        // Cancellation during caller scan -> cancelled result with 0 located fields
        {
            std::stop_source stop;
            stop.request_stop();
            const auto cancelled = ud::scan(img, rules_path, runtime, "CN", stop.get_token());
            check(cancelled.cancelled && cancelled.located_count() == 0,
                  "layer2_cancelled_caller_scan_not_located");
        }
    }

    // 3. Layer 1/2 safety caps (string_code_ref >128 anchors, caller_extract >512 callers)
    {
        const auto rules_path = temp_dir / "layer12-caps.json";
        std::ofstream(rules_path) << R"({
          "schema": "unleashed-dumper-rules/2",
          "profiles": [{
            "region": "CN",
            "name": "cap synthetic",
            "patterns": [{"id": "entry", "pattern": "48 83 EC 28 E8 ?? ?? ?? ?? 48 83 C4 28 C3"}],
            "fields": [
              {"id": "many_str", "name": "ManyStr", "group": "caps", "extract": "string_code_ref", "string": "SpamAnchorKey", "window_before": 0, "window_after": 8, "mnemonic": "lea", "capture": "rip"},
              {"id": "entry_rva", "name": "EntryRva", "group": "caps", "rule": "entry", "extract": "match"},
              {"id": "hot_callee", "name": "HotCallee", "group": "caps", "reference": "entry_rva", "extract": "call_target", "window_size": 14, "max_callers": 600},
              {"id": "hot_caller", "name": "HotCaller", "group": "caps", "reference": "entry_rva", "extract": "call_target", "window_size": 14},
              {"id": "hot_extract", "name": "HotExtract", "group": "caps", "reference": "hot_caller", "extract": "caller_extract", "mnemonic": "mov", "non_stack_mem": true, "capture": "mem"}
            ],
            "recipes": []
          }]
        })";
        ud::Image img;
        img.image_size = 0x6000;
        img.preferred_base = 0x140000000ULL;
        ud::Section text;
        text.name = ".text"; text.rva = 0x1000; text.size = 0x3000; text.flags = 0x20000000;
        text.bytes.assign(text.size, 0xCC); text.valid = {{0, text.size}};
        ud::Section rdata;
        rdata.name = ".rdata"; rdata.rva = 0x4000; rdata.size = 0x100; rdata.flags = 0x40000000;
        rdata.bytes.assign(rdata.size, 0); rdata.valid = {{0, rdata.size}};
        const std::string key = "SpamAnchorKey";
        std::memcpy(rdata.bytes.data() + 0x10, key.data(), key.size() + 1); // 0x4010

        // 140 LEAs to 0x4010
        for (size_t i = 0; i < 140; ++i) {
            const size_t pos = 0x100 + i * 8;
            text.bytes[pos] = 0x48; text.bytes[pos + 1] = 0x8D; text.bytes[pos + 2] = 0x0D;
            write_rel32(text.bytes, pos + 3, static_cast<uint32_t>(0x1000 + pos), 0x4010, 7);
        }
        // Entry at 0x1000 calling callee at 0x2F00 + 520 more direct CALLs to 0x2F00
        const uint8_t entry_code[]{0x48, 0x83, 0xEC, 0x28, 0xE8, 0, 0, 0, 0, 0x48, 0x83, 0xC4, 0x28, 0xC3};
        std::memcpy(text.bytes.data(), entry_code, sizeof(entry_code));
        write_rel32(text.bytes, 5, 0x1004, 0x2F00, 5);
        text.bytes[0x1F00] = 0xC3; // 0x2F00
        for (size_t i = 0; i < 520; ++i) {
            const size_t pos = 0x700 + i * 6;
            text.bytes[pos] = 0xE8;
            write_rel32(text.bytes, pos + 1, static_cast<uint32_t>(0x1000 + pos), 0x2F00, 5);
            text.bytes[pos + 5] = 0xC3;
        }
        img.sections.push_back(text);
        img.sections.push_back(rdata);

        const auto res = ud::scan(img, rules_path, runtime, "CN");
        check(field_of(res, "many_str").status == ud::Status::Ambiguous && !field_of(res, "many_str").value.has_value(), "layer1_string_code_ref_cap_ambiguous");
        check(field_of(res, "hot_callee").status == ud::Status::Unsupported && !field_of(res, "hot_callee").value.has_value(), "layer2_call_target_capped_max_callers_rejected");
        check(field_of(res, "hot_extract").status == ud::Status::Ambiguous && !field_of(res, "hot_extract").value.has_value(), "layer2_caller_extract_cap_ambiguous");
    }

    // 4. Layer 4 symmetric corroboration invalidation (delta, sum, and ambiguous primary)
    {
        const auto rules_path = temp_dir / "layer4-symmetric.json";
        std::ofstream(rules_path) << R"({
          "schema": "unleashed-dumper-rules/2",
          "profiles": [{
            "region": "CN",
            "name": "corroboration synthetic",
            "patterns": [
              {"id": "p1", "pattern": "48 C7 C0 ?? ?? ?? ?? 90 C3"},
              {"id": "p2", "pattern": "48 C7 C1 ?? ?? ?? ?? 90 C3"},
              {"id": "p3", "pattern": "48 C7 C2 ?? ?? ?? ?? 90 C3"},
              {"id": "p4", "pattern": "48 C7 C3 ?? ?? ?? ?? 90 C3"}
            ],
            "fields": [
              {"id": "d_pri", "name": "DeltaPri", "group": "corr", "rule": "p1", "offset": 0, "extract": "imm", "mnemonic": "mov"},
              {"id": "d_sec", "name": "DeltaSec", "group": "corr", "rule": "p2", "offset": 0, "extract": "imm", "mnemonic": "mov"},
              {"id": "s_pri", "name": "SumPri", "group": "corr", "rule": "p3", "offset": 0, "extract": "imm", "mnemonic": "mov"},
              {"id": "s_sec", "name": "SumSec", "group": "corr", "rule": "p4", "offset": 0, "extract": "imm", "mnemonic": "mov"}
            ],
            "corroborations": [
              {"field": "d_pri", "secondary": "d_sec", "relation": "delta", "expected": "0x278"},
              {"field": "s_pri", "secondary": "s_sec", "relation": "sum", "expected": 64}
            ],
            "recipes": []
          }]
        })";
        ud::Image img;
        img.image_size = 0x2000;
        ud::Section text;
        text.name = ".text"; text.rva = 0x1000; text.size = 0x100; text.flags = 0x20000000;
        text.bytes.assign(text.size, 0xCC); text.valid = {{0, text.size}};
        auto emit_mov = [&](size_t at, uint8_t reg_modrm, uint32_t imm) {
            text.bytes[at] = 0x48; text.bytes[at + 1] = 0xC7; text.bytes[at + 2] = reg_modrm;
            std::memcpy(text.bytes.data() + at + 3, &imm, 4);
            text.bytes[at + 7] = 0x90; text.bytes[at + 8] = 0xC3;
        };
        emit_mov(0x00, 0xC0, 0x1278); // d_pri
        emit_mov(0x10, 0xC1, 0x1000); // d_sec (delta == 0x278)
        emit_mov(0x20, 0xC2, 20);     // s_pri
        emit_mov(0x30, 0xC3, 44);     // s_sec (sum == 64)
        img.sections.push_back(text);

        const auto ok_res = ud::scan(img, rules_path, runtime, "CN");
        check(field_of(ok_res, "d_pri").corroboration == ud::CorroborationStatus::VerifiedStatic &&
              field_of(ok_res, "s_pri").corroboration == ud::CorroborationStatus::VerifiedStatic,
              "layer4_delta_and_sum_verified_static");

        // Break BOTH delta (0x1278 - 0x1004 != 0x278) and sum (20 + 45 != 64) -> ALL FOUR must become Ambiguous/Conflict!
        auto bad = img;
        uint32_t bad_d = 0x1004, bad_s = 45;
        std::memcpy(bad.sections[0].bytes.data() + 0x13, &bad_d, 4);
        std::memcpy(bad.sections[0].bytes.data() + 0x33, &bad_s, 4);
        const auto bad_res = ud::scan(bad, rules_path, runtime, "CN");
        for (const auto* id : {"d_pri", "d_sec", "s_pri", "s_sec"}) {
            const auto& fld = field_of(bad_res, id);
            check(fld.status == ud::Status::Ambiguous && fld.corroboration == ud::CorroborationStatus::Conflict && !fld.value.has_value(),
                  std::string("layer4_symmetric_conflict_") + id);
        }
        check(ud::reference_header(bad_res).find("inline constexpr") == std::string::npos, "layer4_symmetric_conflict_zero_header_exports");
    }

    // 5. Layer 1 data_string_ref error & overflow paths
    {
        const auto rules_path = temp_dir / "layer1-data-string-errors.json";
        std::ofstream(rules_path) << R"({
          "schema": "unleashed-dumper-rules/2",
          "profiles": [{
            "region": "CN",
            "name": "data_string_ref error paths",
            "patterns": [],
            "fields": [
              {"id": "dup_str", "name": "DupStr", "group": "dsr", "extract": "data_string_ref", "string": "DuplicateKey"},
              {"id": "dup_ptr", "name": "DupPtr", "group": "dsr", "extract": "data_string_ref", "string": "UniqueKeyTwoPtrs"},
              {"id": "oob_off", "name": "OobOff", "group": "dsr", "extract": "data_string_ref", "string": "GoodKey", "record_offset": 4096, "record_size": 8},
              {"id": "underflow_off", "name": "UnderflowOff", "group": "dsr", "extract": "data_string_ref", "string": "GoodKey", "record_offset": -999999, "record_size": 8}
            ],
            "recipes": []
          }]
        })";
        ud::Image img;
        img.image_size = 0x3000;
        img.preferred_base = 0x140000000ULL;
        ud::Section text;
        text.name = ".text"; text.rva = 0x1000; text.size = 0x40; text.flags = 0x20000000;
        text.bytes.assign(text.size, 0xCC); text.valid = {{0, text.size}};
        ud::Section rdata;
        rdata.name = ".rdata"; rdata.rva = 0x2000; rdata.size = 0x200; rdata.flags = 0x40000000;
        rdata.bytes.assign(rdata.size, 0); rdata.valid = {{0, rdata.size}};
        auto put_str = [&](size_t off, const char* s) { std::memcpy(rdata.bytes.data() + off, s, std::strlen(s) + 1); };
        auto put_va = [&](size_t off, uint64_t rva) { const uint64_t va = img.preferred_base + rva; std::memcpy(rdata.bytes.data() + off, &va, 8); };
        put_str(0x00, "DuplicateKey");
        put_str(0x20, "DuplicateKey");
        put_str(0x40, "UniqueKeyTwoPtrs");
        put_va(0x80, 0x2040);
        put_va(0x88, 0x2040);
        put_str(0xA0, "GoodKey");
        put_va(0xC0, 0x20A0);
        img.sections.push_back(text);
        img.sections.push_back(rdata);

        const auto res = ud::scan(img, rules_path, runtime, "CN");
        check(field_of(res, "dup_str").status == ud::Status::Ambiguous && !field_of(res, "dup_str").value.has_value(), "layer1_dsr_dup_string_ambiguous");
        check(field_of(res, "dup_ptr").status == ud::Status::Ambiguous && !field_of(res, "dup_ptr").value.has_value(), "layer1_dsr_dup_ptr_ambiguous");
        check(field_of(res, "oob_off").status == ud::Status::Unsupported && !field_of(res, "oob_off").value.has_value(), "layer1_dsr_oob_offset_unsupported");
        check(field_of(res, "underflow_off").status == ud::Status::Unsupported && !field_of(res, "underflow_off").value.has_value(), "layer1_dsr_underflow_offset_unsupported");

        // Gapped .rdata hiding the second pointer of UniqueKeyTwoPtrs -> MUST downgrade to Candidate AND partial_offline (never Located / verified_offline)!
        auto gapped_rdata = img;
        gapped_rdata.sections[1].valid = {{0, 0x88}, {0x90, 0x200 - 0x90}}; // omit 0x88..0x90 where 2nd ptr lives
        const auto gap_res = ud::scan(gapped_rdata, rules_path, runtime, "CN");
        check(field_of(gap_res, "dup_ptr").status == ud::Status::Candidate &&
              field_of(gap_res, "dup_ptr").tri_state.offline_state == "partial_offline" &&
              value_of(gap_res, "dup_ptr") == 0x2080,
              "layer1_dsr_gapped_data_downgrades_to_candidate_and_partial_offline");

        // Cancelled image skips extraction cleanly and propagates cancelled=true
        auto cancelled_img = img;
        cancelled_img.cancelled = true;
        const auto canc_res = ud::scan(cancelled_img, rules_path, runtime, "CN");
        check(field_of(canc_res, "dup_ptr").status == ud::Status::Missing &&
              field_of(canc_res, "dup_ptr").tri_state.offline_state == "not_verified" &&
              canc_res.cancelled, "cancelled_image_flag_propagates");
    }
}

void verify_standalone_unit_checks(const ud::fs::path& runtime, const ud::fs::path& parent) {
    verify_synthetic_4layers(runtime, parent);

    // Build number parser
    check(ud::parse_build_number("2.25.1.0.155284N") == 155284 &&
          ud::parse_build_number("prometheus-2_25_1_0-154905") == 154905 &&
          ud::parse_build_number("2.25.1.0.155284KB") == 155284,
          "unit_parse_build_number_handles_all_formats");

    // AssetSync JSON & JSONL parsers (including nullable fields and type-mismatch resilience)
    const auto null_rep = ud::parse_asset_scan_json(R"({
        "ok": true, "ow_dir": "E:\\OW", "assets_dir": "",
        "client_version": "prometheus-2_25_1_0-154905", "build_version": 154905,
        "region": "DEV", "crypto_status": "built-in", "error": null,
        "hero_total": 1, "hero_new_count": 1, "map_total": 1, "map_new_count": 0,
        "heroes": [{"hero_id_hex":"0x02E000000000013B","hero_low_hex":"0x13B","guid":"00000000013B.075","name":"Ana","zh_name":null,"slug":"ana","role":"Support","has_avatar":false,"has_overlay":false,"ability_total":5,"ability_missing":5,"is_new":true}],
        "maps": [{"hex_id":"0688","map_index":1672,"name":"Practice Range","mode":"Practice Range","tri_filename":"0688_practice_range.tri","exists":true,"is_new":false}]
    })");
    check(null_rep.ok && null_rep.heroes.size() == 1 && null_rep.heroes[0].zh_name.empty() && null_rep.error.empty(),
          "unit_asset_sync_nullable_scan_json");

    ud::AssetProgressEvent ev;
    check(!ud::parse_asset_progress_line(R"json({"event":"progress","done":"bad","total":5})json", ev),
          "unit_asset_sync_malformed_progress_type_returns_false");
    check(!ud::parse_asset_progress_line(R"json({"event":"done","ok":"not_a_bool"})json", ev),
          "unit_asset_sync_malformed_done_type_returns_false");

    // English diagnostics: verify exact grammar, no dropped nouns, no fullwidth parens, no \u escapes.
    const auto en_scan = ud::diagnostic_text(ud::Language::English, "扫描完成：英雄 54（新增/缺项 3），地图 322（新增/缺项 1）");
    check(en_scan == "Scan complete: heroes 54 (new/missing 3), maps 322 (new/missing 1)",
          "unit_english_diag_scan_summary_complete");
    const auto en_no_out = ud::diagnostic_text(ud::Language::English, "UnleashedAssetSync 未返回输出（exit=1）：boom");
    check(en_no_out == "UnleashedAssetSync produced no output (exit=1): boom",
          "unit_english_diag_no_output_ascii_parens");
    const auto en_dma = ud::diagnostic_text(ud::Language::English, "DMA 已断开，请重新连接");
    check(en_dma == "DMA disconnected; reconnect and retry" && en_dma.find("\\u") == std::string::npos,
          "unit_english_diag_dma_disconnected_reconnect");
    check(ud::diagnostic_text(ud::Language::English, "已选择 CN，可修改版本后开始分析") ==
              "Selected CN; edit the version or start analysis",
          "unit_english_diag_select_line_no_shadow");
    check(ud::diagnostic_text(ud::Language::English, "资产差异扫描完成") == "Asset diff scan complete",
          "unit_english_diag_asset_scan_complete_no_shadow");

    // Missing user-configured CMF override / extra keyring paths must fail explicitly (never silently dropped).
    {
        const auto dummy_ow = parent / "unit-missing-override-ow";
        const auto dummy_assets = parent / "unit-missing-override-assets";
        ud::fs::create_directories(dummy_ow);
        ud::fs::create_directories(dummy_assets);
        const auto missing_cmf = parent / "does_not_exist_cmf.json";
        const auto missing_kr = parent / "does_not_exist_kr.txt";

        auto expect_throw_exact = [](auto&& fn, const std::string& expected_zh, const std::string& expected_en, const std::string& label) {
            bool threw = false;
            std::string msg;
            try {
                fn();
            } catch (const std::exception& ex) {
                threw = true;
                msg = ex.what();
            }
            const auto en = ud::diagnostic_text(ud::Language::English, msg);
            check(threw && msg == expected_zh && en == expected_en, label);
        };

        const auto missing_cmf_u8 = ud::utf8(missing_cmf.wstring());
        const auto dummy_ow_u8 = ud::utf8(dummy_ow.wstring());
        const auto missing_kr_u8 = ud::utf8(missing_kr.wstring());

        expect_throw_exact(
            [&] { (void)ud::run_asset_scan(runtime, dummy_ow, dummy_assets, missing_cmf, {}); },
            "CMF 覆盖文件不存在：" + missing_cmf_u8, "CMF override file not found: " + missing_cmf_u8,
            "unit_asset_scan_rejects_missing_cmf_override");
        expect_throw_exact(
            [&] { (void)ud::run_asset_scan(runtime, dummy_ow, dummy_assets, dummy_ow, {}); },
            "CMF 覆盖文件不存在：" + dummy_ow_u8, "CMF override file not found: " + dummy_ow_u8,
            "unit_asset_scan_rejects_directory_as_cmf_override");
        expect_throw_exact(
            [&] { (void)ud::run_asset_scan(runtime, dummy_ow, dummy_assets, {}, missing_kr); },
            "额外 Keyring 文件不存在：" + missing_kr_u8, "Extra keyring file not found: " + missing_kr_u8,
            "unit_asset_scan_rejects_missing_extra_keyring");

        ud::AssetSyncRequest req_cmf;
        req_cmf.ow_dir = dummy_ow;
        req_cmf.assets_dir = dummy_assets;
        req_cmf.cmf_override_path = missing_cmf;
        expect_throw_exact(
            [&] { (void)ud::run_asset_sync(runtime, req_cmf); },
            "CMF 覆盖文件不存在：" + missing_cmf_u8, "CMF override file not found: " + missing_cmf_u8,
            "unit_asset_sync_rejects_missing_cmf_override");

        ud::AssetSyncRequest req_kr;
        req_kr.ow_dir = dummy_ow;
        req_kr.assets_dir = dummy_assets;
        req_kr.extra_keyring_path = missing_kr;
        expect_throw_exact(
            [&] { (void)ud::run_asset_sync(runtime, req_kr); },
            "额外 Keyring 文件不存在：" + missing_kr_u8, "Extra keyring file not found: " + missing_kr_u8,
            "unit_asset_sync_rejects_missing_extra_keyring");

        expect_throw_exact(
            [&] { (void)ud::run_asset_scan(runtime, dummy_ow, dummy_assets, {}, dummy_ow); },
            "额外 Keyring 文件不存在：" + dummy_ow_u8, "Extra keyring file not found: " + dummy_ow_u8,
            "unit_asset_scan_rejects_directory_as_extra_keyring");

        const auto dummy_file = parent / "unit-not-a-dir.txt";
        { std::ofstream out(dummy_file, std::ios::binary | std::ios::trunc); out << "x"; }
        expect_throw_exact(
            [&] { (void)ud::run_asset_scan(runtime, dummy_file, dummy_assets, {}, {}); },
            "Overwatch 客户端目录无效或不存在", "Overwatch client directory is invalid or does not exist",
            "unit_asset_scan_rejects_file_as_ow_dir");
        ud::AssetSyncRequest req_file_ow;
        req_file_ow.ow_dir = dummy_file;
        req_file_ow.assets_dir = dummy_assets;
        expect_throw_exact(
            [&] { (void)ud::run_asset_sync(runtime, req_file_ow); },
            "Overwatch 客户端目录无效或不存在", "Overwatch client directory is invalid or does not exist",
            "unit_asset_sync_rejects_file_as_ow_dir");
    }
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc == 4 && std::wstring(argv[1]) == L"--unit") {
            const ud::fs::path runtime = argv[2];
            const ud::fs::path parent = argv[3];
            ud::fs::create_directories(parent);
            verify_standalone_unit_checks(runtime, parent);
            std::cout << "PASS " << passed.size() << " checks\n";
            return 0;
        }
        if (argc != 8) {
            throw std::runtime_error("usage: dumper_v2_tests --unit runtime temp_out_dir  OR  dumper_v2_tests runtime rules cn_dump world_dump nexon_dump cn_capture temp_out_dir");
        }
        const ud::fs::path runtime = argv[1];
        const ud::fs::path rules = argv[2];
        const ud::fs::path cn_dump = argv[3];
        const ud::fs::path world_dump = argv[4];
        const ud::fs::path nexon_dump = argv[5];
        const ud::fs::path cn_capture = argv[6];
        const ud::fs::path parent = argv[7];
        ud::fs::create_directories(parent);

        // 1. Real 3-server 155284 PE suites
        const auto cn_img = ud::Image::load(cn_dump);
        const auto cn_res = ud::scan(cn_img, rules, runtime, "CN");
        verify_server_profile("CN", cn_res, parent);

        const auto world_img = ud::Image::load(world_dump);
        const auto world_res = ud::scan(world_img, rules, runtime, "WORLD");
        verify_server_profile("WORLD", world_res, parent);

        const auto nexon_img = ud::Image::load(nexon_dump);
        const auto nexon_res = ud::scan(nexon_img, rules, runtime, "NEXON");
        verify_server_profile("NEXON", nexon_res, parent);

        // 2. Original core CN baseline & known-answer checks
        check(value_of(cn_res, "entity_root") == 0x4C71748, "real_dump_entity_root");
        check(value_of(cn_res, "entity_state") == 0x4C71730 && value_of(cn_res, "entity_lock") == 0x53BB920, "real_dump_registry_fields");
        check(value_of(cn_res, "component_key_a") == 0x4A9D525 && value_of(cn_res, "component_key_b") == 0x4A9DA31, "real_dump_key_sources");
        check(value_of(cn_res, "ent_comp_base") == 0x80 && value_of(cn_res, "ent_bitmap") == 0x110 && value_of(cn_res, "ent_index") == 0x130, "method_owner_disambiguates_layout");
        check(value_of(cn_res, "health_pool") == 0xD8 && value_of(cn_res, "armor_pool") == 0x258 && value_of(cn_res, "shield_pool") == 0x3D8, "real_dump_health_copy_layout");
        check(component(cn_res, 0x26F5D1F90B23D785ULL, 253, 57) == 0x26781BADA40ULL, "component_known_answer_1");
        check(component(cn_res, 0xFDF72CF90B2351B7ULL, 253, 57) == 0x23FFB1A46C0ULL, "component_known_answer_2");
        check(cn_res.version == "2.25.1.0.155284" && cn_res.version_source == "module version string", "observed_release_string_not_pe_file_version");

        // 3. Real capture parity (note: capture only covers .text, so data_string_ref fields may differ from full PE; compare all code-backed fields!)
        {
            const auto captured = ud::scan(ud::Image::load(cn_capture), rules, runtime, "CN");
            bool same = captured.fields.size() == cn_res.fields.size();
            for (const auto& f : cn_res.fields) {
                if (f.anchor_layer.find("data_string_ref") != std::string::npos || f.anchor_layer == "layer1:cmf_signedmod512") continue;
                const auto* other = captured.field(f.id);
                same = same && other && f.value == other->value && f.text == other->text && f.status == other->status;
            }
            check(same, "real_capture_and_pe_extract_same_code_values");
            const auto text = ud::forum_text(captured);
            check(captured.version_source != "PE FileVersion" || text.find("game version unknown") != std::string::npos, "pe_file_version_not_promoted_to_release");
        }

        // 4. Layer 3 semantic_skeleton real-PE mutations (constant mutation updates recipe; opcode mutation rejects without baseline reuse!)
        {
            auto mutated = cn_img;
            const auto& ga_sub = field_of(cn_res, "game_admin_sub");
            // Find the movabs instruction in evidence (second evidence entry corresponds to step 1: movabs rbp, K)
            const auto ev = std::find_if(ga_sub.evidence.begin(), ga_sub.evidence.end(),
                [](const ud::Evidence& e) { return e.instruction.starts_with("movabs "); });
            check(ev != ga_sub.evidence.end(), "game_admin_sub_has_movabs_evidence");
            size_t off{};
            auto& bytes = section_bytes(mutated, ev->rva, 10, off);
            const uint64_t new_key = 0x1122334455667788ULL;
            std::memcpy(bytes.data() + off + 2, &new_key, sizeof(new_key));
            const auto updated = ud::scan(mutated, rules, runtime, "CN");
            check(value_of(updated, "game_admin_sub") == new_key &&
                  recipe_of(updated, "decode_game_admin").body.find(ud::hex(new_key)) != std::string::npos,
                  "layer3_semantic_skeleton_constant_mutation_updates_recipe");

            // Now mutate the ror instruction inside DecodeGameAdmin to rol -> skeleton must reject without reusing baseline!
            auto broken_op = cn_img;
            const auto ror_ev = std::find_if(ga_sub.evidence.begin(), ga_sub.evidence.end(),
                [](const ud::Evidence& e) { return e.instruction.starts_with("ror "); });
            check(ror_ev != ga_sub.evidence.end(), "game_admin_has_ror_evidence");
            auto& ror_bytes = section_bytes(broken_op, ror_ev->rva, 4, off);
            check(ror_bytes.at(off + 1) == 0xC1 && ror_bytes.at(off + 2) == 0xC8, "game_admin_ror_encoding");
            ror_bytes[off + 2] = 0xC0; // ror -> rol
            const auto rejected = ud::scan(broken_op, rules, runtime, "CN");
            check(field_of(rejected, "game_admin_sub").status != ud::Status::Located &&
                  !field_of(rejected, "game_admin_sub").value.has_value() &&
                  recipe_of(rejected, "decode_game_admin").body.empty(),
                  "layer3_semantic_skeleton_opcode_mutation_rejected");
        }

        // 5. Layer 4 corroboration conflict injection -> BOTH fields Ambiguous + Conflict + empty value (zero baseline fallback!)
        {
            auto conflict_img = cn_img;
            const auto& secondary = field_of(cn_res, "client_game_secondary_rva");
            check(!secondary.evidence.empty(), "client_game_secondary_has_evidence");
            write_rip(conflict_img, secondary.evidence.at(0), static_cast<uint32_t>(*secondary.value + 0x1000));
            const auto res = ud::scan(conflict_img, rules, runtime, "CN");
            const auto& p = field_of(res, "client_game_rva");
            const auto& s = field_of(res, "client_game_secondary_rva");
            check(p.status == ud::Status::Ambiguous && p.corroboration == ud::CorroborationStatus::Conflict && !p.value.has_value(),
                  "layer4_corroboration_conflict_clears_primary_without_baseline");
            check(s.status == ud::Status::Ambiguous && s.corroboration == ud::CorroborationStatus::Conflict && !s.value.has_value(),
                  "layer4_corroboration_conflict_clears_secondary");
            check(ud::reference_header(res).find("clientGameRva") == std::string::npos,
                  "layer4_conflict_excluded_from_header");
        }

        // 5b. Track 2 Domino Static Collision orthogonal mutations (dynamic key update, corroboration conflict, opcode change, call-graph conflict)
        {
            // (a) Mutate dmWorldXor in BOTH primary and secondary -> dynamic extraction updates recipe with new XOR constant
            auto xor_both = cn_img;
            const auto& pri_xor = field_of(cn_res, "dm_world_xor");
            const auto& sec_xor = field_of(cn_res, "dm_world_xor_secondary");
            const auto pri_movabs = std::find_if(pri_xor.evidence.begin(), pri_xor.evidence.end(),
                [](const ud::Evidence& e) { return e.instruction.starts_with("movabs "); });
            const auto sec_movabs = std::find_if(sec_xor.evidence.begin(), sec_xor.evidence.end(),
                [](const ud::Evidence& e) { return e.instruction.starts_with("movabs "); });
            check(pri_movabs != pri_xor.evidence.end() && sec_movabs != sec_xor.evidence.end(), "domino_xor_movabs_evidence");
            const uint64_t new_xor = 0xCAFEBABE11223344ULL;
            size_t off{};
            auto& b1 = section_bytes(xor_both, pri_movabs->rva, 10, off);
            std::memcpy(b1.data() + off + 2, &new_xor, sizeof(new_xor));
            auto& b2 = section_bytes(xor_both, sec_movabs->rva, 10, off);
            std::memcpy(b2.data() + off + 2, &new_xor, sizeof(new_xor));
            const auto updated = ud::scan(xor_both, rules, runtime, "CN");
            check(value_of(updated, "dm_world_xor") == new_xor &&
                  field_of(updated, "dm_world_xor").status == ud::Status::Candidate &&
                  field_of(updated, "dm_world_xor").corroboration == ud::CorroborationStatus::VerifiedStatic &&
                  recipe_of(updated, "decode_domino_world").body.find(ud::hex(new_xor)) != std::string::npos,
                  "domino_xor_dual_mutation_updates_recipe");

            // (b) Mutate dmWorldXor in ONLY secondary -> Layer 4 corroboration conflict clears both & suppresses recipe (zero baseline fallback)
            auto xor_conflict = cn_img;
            auto& bc = section_bytes(xor_conflict, sec_movabs->rva, 10, off);
            std::memcpy(bc.data() + off + 2, &new_xor, sizeof(new_xor));
            const auto cres = ud::scan(xor_conflict, rules, runtime, "CN");
            check(field_of(cres, "dm_world_xor").status == ud::Status::Ambiguous &&
                  field_of(cres, "dm_world_xor").corroboration == ud::CorroborationStatus::Conflict &&
                  !field_of(cres, "dm_world_xor").value.has_value() &&
                  field_of(cres, "dm_world_xor_secondary").status == ud::Status::Ambiguous &&
                  !field_of(cres, "dm_world_xor_secondary").value.has_value() &&
                  recipe_of(cres, "decode_domino_world").status == ud::Status::Unsupported &&
                  recipe_of(cres, "decode_domino_world").body.empty(),
                  "domino_xor_corroboration_conflict_clears_without_baseline");

            // (c) Mutate add rdi, rax (48 03 F8 -> 48 2B F8 sub rdi, rax) inside dmWorld_RayCast -> skeleton fails closed
            auto bad_op = cn_img;
            const auto add_ev = std::find_if(pri_xor.evidence.begin(), pri_xor.evidence.end(),
                [](const ud::Evidence& e) { return e.instruction.starts_with("add "); });
            check(add_ev != pri_xor.evidence.end(), "domino_world_add_opcode_evidence");
            auto& op_bytes = section_bytes(bad_op, add_ev->rva, 3, off);
            check(op_bytes[off] == 0x48 && op_bytes[off + 1] == 0x03 && op_bytes[off + 2] == 0xF8, "domino_world_add_bytes");
            op_bytes[off + 1] = 0x2B; // add -> sub
            const auto op_res = ud::scan(bad_op, rules, runtime, "CN");
            check(!field_of(op_res, "dm_world_table_rva").value.has_value() &&
                  !field_of(op_res, "dm_world_xor").value.has_value() &&
                  !field_of(op_res, "dm_world_add").value.has_value() &&
                  recipe_of(op_res, "decode_domino_world").body.empty(),
                  "domino_world_opcode_mutation_fails_closed");

            // (d) Break dmBroadPhase_LeafCallback -> dmShape_Dispatch CALL target -> Layer 4 conflict cascades to dmShapeDispatchRva & dmWorldRayCastRva
            auto bad_cg = cn_img;
            const auto& cg_disp = field_of(cn_res, "dm_shape_dispatch_from_callgraph_rva");
            check(!cg_disp.evidence.empty(), "domino_callgraph_dispatch_evidence");
            const uint64_t call_rva = cg_disp.evidence.front().rva;
            auto& call_bytes = section_bytes(bad_cg, call_rva, 5, off);
            check(call_bytes[off] == 0xE8, "domino_callgraph_dispatch_call_byte");
            write_rel32(call_bytes, off + 1, static_cast<uint32_t>(call_rva), static_cast<uint32_t>(*cg_disp.value + 0x10), 5);
            const auto cg_res = ud::scan(bad_cg, rules, runtime, "CN");
            check(field_of(cg_res, "dm_shape_dispatch_rva").status == ud::Status::Ambiguous &&
                  field_of(cg_res, "dm_shape_dispatch_rva").corroboration == ud::CorroborationStatus::Conflict &&
                  !field_of(cg_res, "dm_shape_dispatch_rva").value.has_value() &&
                  field_of(cg_res, "dm_world_raycast_rva").status == ud::Status::Ambiguous &&
                  !field_of(cg_res, "dm_world_raycast_rva").value.has_value(),
                  "domino_callgraph_conflict_cascades_to_dispatch_and_world");
        }

        // 6. Synthetic Layer 1 & Layer 2 checks
        verify_synthetic_4layers(runtime, parent);

        // 7. Original core mutation regressions (from native_checks.cpp)
        {
            auto changed = cn_img;
            for (const auto& id : {"entity_state", "entity_capacity", "entity_root"}) {
                const auto& fld = field_of(cn_res, id);
                write_rip(changed, fld.evidence.at(0), static_cast<uint32_t>(*fld.value + 0x1000));
            }
            changed.timestamp ^= 1;
            const auto updated = ud::scan(changed, rules, runtime, "CN");
            check(value_of(updated, "entity_root") == value_of(cn_res, "entity_root") + 0x1000, "new_rip_target_replaces_old_primary_value");
            check(field_of(updated, "entity_root").status == ud::Status::Located && updated.timestamp != cn_res.timestamp, "new_pe_timestamp_does_not_block_scanning");
        }
        {
            auto changed = cn_img;
            const auto& constant = field_of(cn_res, "comp_add1");
            size_t off{};
            auto& bytes = section_bytes(changed, constant.evidence.at(0).rva, 10, off);
            const uint64_t updated_value = *constant.value + 0x1234;
            std::memcpy(bytes.data() + off + 2, &updated_value, 8);
            const auto updated = ud::scan(changed, rules, runtime, "CN");
            check(value_of(updated, "comp_add1") == updated_value &&
                  updated.recipes[0].body.find(ud::hex(updated_value)) != std::string::npos,
                  "changed_decoder_immediate_updates_formula");
        }
        {
            auto partial = cn_img;
            for (auto& section : partial.sections) if (section.flags & 0x20000000) section.valid = {{0, 64}, {65, section.size - 65}};
            const auto result = ud::scan(partial, rules, runtime, "CN");
            check(field_of(result, "entity_root").status == ud::Status::Candidate && value_of(result, "entity_root") == 0x4C71748, "unrelated_gap_retains_local_candidate");
            check(ud::forum_text(result).find("candidates (") != std::string::npos && result.located_count() == 0, "partial_values_separated_from_confirmed_values");
        }
        {
            auto broken = cn_img;
            const auto site = field_of(cn_res, "comp_add1").evidence.at(0).rva;
            for (auto& section : broken.sections) if (section.rva <= site && site < uint64_t(section.rva) + section.size) {
                const auto gap = static_cast<uint32_t>(site - section.rva + 5);
                section.valid = {{0, gap}, {gap + 1, section.size - gap - 1}};
            }
            const auto result = ud::scan(broken, rules, runtime, "CN");
            check(field_of(result, "comp_add1").status == ud::Status::Missing && !field_of(result, "comp_add1").value.has_value(), "pattern_never_bridges_missing_byte");
            check(result.recipes[0].body.empty(), "missing_dependency_never_reuses_old_formula");
        }
        {
            auto ambiguous = cn_img;
            const auto& fld = field_of(cn_res, "entity_root");
            const auto start = fld.evidence[0].rva - 0xBD;
            const auto bytes = cn_img.at(start, 212);
            ud::Section duplicate;
            duplicate.name = ".duplicate"; duplicate.rva = cn_img.image_size; duplicate.size = 212; duplicate.flags = 0x20000000;
            duplicate.bytes.assign(bytes.begin(), bytes.end()); duplicate.valid = {{0, 212}};
            ambiguous.image_size += 4096; ambiguous.sections.push_back(std::move(duplicate));
            const auto result = ud::scan(ambiguous, rules, runtime, "CN");
            check(field_of(result, "entity_root").status == ud::Status::Ambiguous && !field_of(result, "entity_root").value.has_value(), "ambiguous_global_rule_does_not_pick_first");
        }
        {
            std::stop_source stop;
            stop.request_stop();
            const auto cancelled = ud::scan(cn_img, rules, runtime, "CN", stop.get_token());
            check(cancelled.cancelled && cancelled.located_count() == 0, "cancelled_task_is_not_reported_as_validated");
        }
        {
            auto labelled = cn_img;
            labelled.region_hint = "WORLD";
            bool rejected = false;
            try { auto unused = ud::scan(labelled, rules, runtime, "CN"); (void)unused; }
            catch (const std::exception& e) { rejected = std::string(e.what()).find("does not match selected region") != std::string::npos; }
            check(rejected, "capture_region_conflict_rejected_before_extraction");
            labelled.region_hint = "NE";
            check(value_of(ud::scan(labelled, rules, runtime, "CN"), "entity_root") == value_of(cn_res, "entity_root"), "historical_cn_capture_alias_preserved");
        }
        {
            const auto context_missing = [](const ud::Result& result) {
                const auto& r = recipe_of(result, "decrypt_context_map");
                return r.status == ud::Status::Unsupported && r.body.empty();
            };
            auto inconsistent = cn_img;
            const auto& xor_d0 = field_of(cn_res, "map_parent_xor_d0");
            size_t off{};
            auto& xor_bytes = section_bytes(inconsistent, xor_d0.evidence[0].rva, 10, off);
            const uint64_t changed_xor = *xor_d0.value ^ 0x1000;
            std::memcpy(xor_bytes.data() + off + 2, &changed_xor, sizeof(changed_xor));
            const auto res = ud::scan(inconsistent, rules, runtime, "CN");
            check(value_of(res, "map_parent_xor_d0") == changed_xor && context_missing(res), "context_map_disagreement_suppresses_shared_formula");

            auto stride = cn_img;
            for (const auto* id : {"map_entry_stride", "map_entry_stride_d0", "map_entry_stride_d8"}) {
                const auto& fld = field_of(cn_res, id);
                auto& bytes = section_bytes(stride, fld.evidence.at(0).rva, 4, off);
                check(bytes.at(off + 3) == 0x10, std::string("stride_encoding_") + id);
                bytes[off + 3] = 0x20;
            }
            check(context_missing(ud::scan(stride, rules, runtime, "CN")), "context_map_changed_stride_rejected");

            auto branch = cn_img;
            const auto start = field_of(cn_res, "map_parent_offset").evidence.at(0).rva;
            auto& bytes = section_bytes(branch, start + 0xA7, 2, off);
            check(bytes.at(off) == 0x74, "context_map_branch_encoding");
            bytes[off + 1] ^= 1;
            check(context_missing(ud::scan(branch, rules, runtime, "CN")), "context_map_internal_branch_change_rejected");
        }
        {
            auto changed = cn_img;
            const auto& delta = field_of(cn_res, "outline_alpha_last_delta");
            size_t off{};
            auto& bytes = section_bytes(changed, delta.evidence.back().rva, 4, off);
            check(bytes.at(off + 3) == 0xEC, "alpha_delta_encoding");
            bytes[off + 3] = 0xE8;
            const auto result = ud::scan(changed, rules, runtime, "CN");
            const auto& recipe = recipe_of(result, "read_outline_alpha");
            check(value_of(result, "outline_alpha_last_delta") == uint64_t(0) - 24 &&
                  recipe.body.find("count * 20 + uint64(" + ud::hex(uint64_t(0) - 24) + ")") != std::string::npos,
                  "alpha_last_adjustment_updates_formula");
        }
        {
            const auto captured = ud::Image::load(cn_capture);
            const auto section = std::find_if(captured.sections.begin(), captured.sections.end(),
                [](const ud::Section& s) { return s.name == ".text"; });
            check(section != captured.sections.end() && section->valid.size() == 1 && section->valid.front().size == section->size, "complete_text_capture_present");
            const auto folder = parent / "segmented-capture";
            ud::fs::create_directories(folder);
            ud::fs::copy_file(cn_capture / "header.bin", folder / "header.bin", ud::fs::copy_options::overwrite_existing);
            if (!ud::fs::exists(folder / "text.bin")) {
                std::error_code ec;
                ud::fs::create_hard_link(cn_capture / "text.bin", folder / "text.bin", ec);
                if (ec) ud::fs::copy_file(cn_capture / "text.bin", folder / "text.bin");
            }
            const auto split = field_of(cn_res, "entity_root").evidence.at(0).rva - section->rva;
            std::ostringstream record;
            record << "{\"name\":\".text\",\"rva\":" << section->rva << ",\"size\":" << section->size
                   << ",\"file\":\"text.bin\",\"sha256_with_gap_placeholders\":\"" << ud::sha256(section->bytes)
                   << "\",\"valid_spans\":[[0," << split << "],[" << split << ',' << section->size - split << "]]}";
            auto write_report = [&](bool duplicate) {
                std::ofstream report(folder / "report.json");
                report << "{\"status\":\"CAPTURED\",\"identity_stable\":true,\"region_requested\":\"CN\",\"module\":{\"header_sha256\":\""
                       << ud::sha256(ud::read_file(folder / "header.bin")) << "\"},\"capture\":{\"sections\":[" << record.str();
                if (duplicate) report << ',' << record.str();
                report << "]}}";
            };
            write_report(false);
            const auto segmented = ud::scan(ud::Image::load(folder), rules, runtime, "CN");
            check(field_of(segmented, "entity_root").status == ud::Status::Located &&
                  value_of(segmented, "entity_root") == value_of(cn_res, "entity_root"),
                  "adjacent_valid_capture_spans_merged");
            write_report(true);
            bool rejected = false;
            try { auto unused = ud::Image::load(folder); (void)unused; }
            catch (const std::exception& e) { rejected = std::string(e.what()).find("duplicate section") != std::string::npos; }
            check(rejected, "duplicate_capture_section_rejected");
        }
        {
            const auto referenced_rules = parent / "referenced-helper-rules.json";
            std::ofstream(referenced_rules) << R"({"schema":"unleashed-dumper-rules/2","profiles":[{"region":"CN","name":"referenced helper regression","patterns":[{"id":"owner","pattern":"E8 ?? ?? ?? ?? 90 90 C3"}],"fields":[{"id":"target","name":"TARGET","rule":"owner","extract":"imm","offset":0,"mnemonic":"call"},{"id":"selector","name":"SELECTOR","extract":"referenced","reference":"target","pattern":"C6 01 ?? 48 8B C1 C3","offset":0,"operand":"imm","mnemonic":"mov"}],"recipes":[]}]})";
            ud::Image fixture;
            fixture.image_size = 0x2000;
            ud::Section text; text.name = ".text"; text.rva = 0x1000; text.size = 0x40; text.flags = 0x20000000;
            text.bytes.resize(text.size, 0xCC); text.valid = {{0, text.size}};
            const uint8_t owner[]{0xE8, 0x2B, 0, 0, 0, 0x90, 0x90, 0xC3};
            const uint8_t helper[]{0xC6, 0x01, 0x30, 0x48, 0x8B, 0xC1, 0xC3};
            std::copy(std::begin(owner), std::end(owner), text.bytes.begin());
            std::copy(std::begin(helper), std::end(helper), text.bytes.begin() + 0x20);
            std::copy(std::begin(helper), std::end(helper), text.bytes.begin() + 0x30);
            text.bytes[0x32] = 0x0A; fixture.sections.push_back(std::move(text));
            const auto extracted = ud::scan(fixture, referenced_rules, runtime, "CN");
            check(value_of(extracted, "target") == 0x1030 && value_of(extracted, "selector") == 0x0A, "referenced_helper_follows_call_target");
            auto changed = fixture; changed.sections[0].bytes[0x30] = 0xC7;
            const auto unsupported = ud::scan(changed, referenced_rules, runtime, "CN");
            check(field_of(unsupported, "selector").status == ud::Status::Unsupported && !field_of(unsupported, "selector").value.has_value(), "referenced_helper_opcode_change_rejected");
            auto missing = fixture; missing.sections[0].valid = {{0, 0x32}, {0x33, 0x0D}};
            const auto partial = ud::scan(missing, referenced_rules, runtime, "CN");
            check(field_of(partial, "selector").status == ud::Status::Unsupported && !field_of(partial, "selector").value.has_value(), "referenced_helper_missing_operand_rejected");
            auto gapped = fixture; gapped.sections[0].valid = {{0, 0x10}, {0x11, 0x2F}};
            const auto candidate = ud::scan(gapped, referenced_rules, runtime, "CN");
            check(field_of(candidate, "selector").status == ud::Status::Candidate && value_of(candidate, "selector") == 0x0A, "referenced_helper_preserves_candidate");
        }
        {
            auto file_version = cn_res;
            file_version.version = "2.25.1.24167"; file_version.version_source = "PE FileVersion"; file_version.archive_version.clear();
            file_version.archive_version = ud::result_version(file_version);
            check(file_version.archive_version == "unknown" && ud::forum_text(file_version).find("game version unknown") != std::string::npos, "file_version_not_release_version");

            const auto english = ud::engineering_text(cn_res, ud::Language::English);
            check(english.find("# UN update reference") != std::string::npos && !has_cjk(english), "english_reference_zero_cjk");
            const auto folder = ud::save_bundle(cn_res, parent, ud::Language::English);
            const auto saved = ud::read_file(folder / "UN_UPDATE.md");
            check(std::string(saved.begin(), saved.end()) == english, "english_preview_and_saved_identical");
            check(ud::diagnostic_text(ud::Language::English, "JSON 缺少字段：timestamp") == "Missing JSON field: timestamp", "english_error_keeps_identifier");
        }
        {
            const std::string header = "Region!STRING:0|BuildId!DEC:4|VersionsName!String:0\n";
            const std::string rows = "cn|155284|2.25.1.0.155284N\nus|155284|2.25.1.0.155284\neu|155284|2.25.1.0.155284\nkr|155284|2.25.1.0.155284\nnexon|155284|2.25.1.0.155284KB\n";
            const auto candidates = ud::parse_version_candidates(header + rows);
            check(candidates[0].variants.at(0).version == "2.25.1.0.155284N" &&
                  candidates[1].variants.at(0).version == "2.25.1.0.155284" &&
                  candidates[2].variants.at(0).version == "2.25.1.0.155284KB", "three_version_lines_independent");
            ud::VersionSelection choice; choice.candidates = candidates;
            check(choice.selected == -1 && choice.region().empty(), "fetch_does_not_autoselect_cn");
            bool explicit_line = false;
            try { auto unused = ud::scan(cn_img, rules, runtime, ""); (void)unused; } catch (const std::exception&) { explicit_line = true; }
            check(explicit_line, "scanner_requires_explicit_region");
            for (const auto* region : {"WORLD", "NEXON"}) {
                bool rejected = false;
                try { auto unused = ud::scan(cn_img, rules, runtime, region); (void)unused; }
                catch (const std::exception& e) { rejected = std::string(e.what()).find("does not match selected region") != std::string::npos; }
                check(rejected, std::string(region) + "_rejects_known_cn_input");
            }
        }
        {
            // Mixed capture header rejected
            const auto mixed = parent / "mixed-capture";
            ud::fs::create_directories(mixed);
            ud::fs::copy_file(cn_capture / "report.json", mixed / "report.json", ud::fs::copy_options::overwrite_existing);
            auto hdr = ud::read_file(cn_capture / "header.bin");
            hdr.at(64) ^= 1;
            {
                std::ofstream file(mixed / "header.bin", std::ios::binary);
                file.write(reinterpret_cast<const char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
            }
            bool rejected = false;
            try { auto unused = ud::Image::load(mixed); (void)unused; }
            catch (const std::exception& e) { rejected = std::string(e.what()).find("文件头与报告不匹配") != std::string::npos; }
            check(rejected, "mixed_capture_header_rejected");
        }
        {
            // Non-overwrite bundles, BBCode, malformed JSON, AND backward-compatible legacy v2 result.json load
            const auto first = ud::save_bundle(cn_res, parent);
            const auto second = ud::save_bundle(cn_res, parent);
            check(first != second && ud::fs::exists(first / "forum.txt") && ud::fs::exists(second / "result.json"), "exports_do_not_overwrite");
            const auto reopened = ud::load_result(first / "result.json");
            check(ud::result_json(reopened) == ud::result_json(cn_res), "saved_result_round_trip");
            check(ud::forum_text(cn_res, true).starts_with("[code]\n") && ud::forum_text(cn_res, true).ends_with("[/code]\n"), "bbcode_wrapper");

            const auto malformed = parent / "invalid-result.json";
            std::ofstream(malformed) << "{\"schema\":\"unleashed-dumper-result/2\",\"region\":\"CN\"}";
            bool bad_rejected = false;
            try { auto unused = ud::load_result(malformed); (void)unused; } catch (const std::exception&) { bad_rejected = true; }
            check(bad_rejected, "malformed_result_rejected");

            const auto legacy = parent / "legacy-v2-result.json";
            std::ofstream(legacy) << R"({
              "schema":"unleashed-dumper-result/2",
              "region":"CN",
              "profile":"legacy profile",
              "version":"2.25.1.0.155284",
              "version_source":"module version string",
              "archive_version":"2.25.1.0.155284N",
              "created_utc":"2026-11-16T00:00:00Z",
              "source_kind":"PE dump",
              "source_name":"legacy.exe",
              "timestamp":12345,
              "image_size":65536,
              "code_valid":4096,
              "code_total":4096,
              "cancelled":false,
              "fields":[{
                "id":"entity_root",
                "name":"Address_entity_base",
                "group":"entity layout",
                "kind":"rva",
                "consumer":"Offsets::EntityBase",
                "note":"ok",
                "text":"",
                "status":"located",
                "hidden":false,
                "value":1234,
                "previous":null,
                "evidence":[]
              }],
              "recipes":[],
              "notes":[]
            })";
            const auto legacy_loaded = ud::load_result(legacy);
            check(value_of(legacy_loaded, "entity_root") == 1234 &&
                  field_of(legacy_loaded, "entity_root").corroboration == ud::CorroborationStatus::None,
                  "legacy_v2_result_json_backward_compatible");
        }

        // 13. Native IDA-ready PE Dump export (complete round-trip + gapped coverage manifest + invalid header guard)
        {
            ud::Image gapped = cn_img;
            // Carve a 4096-byte gap inside .text and poison its raw bytes to prove save_pe_dump only copies valid spans.
            auto& text_sec = gapped.sections.front();
            check(text_sec.name == ".text" && text_sec.size > 0x4000, "pe_dump_cn_text_ready");
            std::fill(text_sec.bytes.begin() + 0x1000, text_sec.bytes.begin() + 0x2000, uint8_t{0xAA});
            text_sec.valid = {{0, 0x1000}, {0x2000, text_sec.size - 0x2000}};

            const auto dump_dir = parent / "pe-dump-test";
            const auto summary = ud::save_pe_dump(gapped, dump_dir, "CN_Gapped");
            check(ud::fs::exists(summary.pe_path) && ud::fs::exists(summary.coverage_path), "pe_dump_files_written");
            check(!summary.code_complete && summary.code_total - summary.code_valid == 0x1000, "pe_dump_tracks_exact_code_gap");

            const auto reloaded = ud::Image::load(summary.pe_path);
            check(reloaded.timestamp == cn_img.timestamp && reloaded.image_size == cn_img.image_size, "pe_dump_reloads_valid_x64_pe");
            check(reloaded.sections.front().raw_offset == reloaded.sections.front().rva, "pe_dump_memory_layout_raw_equals_va");
            // Verify poisoned gap bytes were NOT written (zeros in gap) while valid prefix/suffix match byte-for-byte.
            // Companion coverage.json is automatically honored by Image::load, so reloaded.code_complete() MUST be false!
            check(!reloaded.code_complete() && reloaded.sections.front().valid_bytes() == text_sec.size - 0x1000,
                  "pe_dump_reload_honors_coverage_json_gaps");
            check(reloaded.at(text_sec.rva + 0x1000, 16).empty(), "pe_dump_reload_gap_not_valid");
            // Also verify raw file on disk has zeros at the gap offset (no poisoned 0xAA bytes).
            const auto raw_disk = ud::read_file(summary.pe_path);
            const size_t raw_gap_off = size_t(text_sec.rva) + 0x1000;
            check(raw_gap_off + 16 <= raw_disk.size() &&
                  std::all_of(raw_disk.begin() + raw_gap_off, raw_disk.begin() + raw_gap_off + 16, [](uint8_t b) { return b == 0; }),
                  "pe_dump_unreadable_gap_zeroed_not_poisoned");
            const auto valid_bytes = reloaded.at(text_sec.rva + 0x2000, 64);
            const auto orig_bytes = cn_img.at(text_sec.rva + 0x2000, 64);
            check(valid_bytes.size() == 64 && std::equal(valid_bytes.begin(), valid_bytes.end(), orig_bytes.begin()),
                  "pe_dump_valid_code_matches_original");

            // Section::valid_bytes() must merge overlapping spans without double-counting.
            ud::Section overlap_sec;
            overlap_sec.size = 0x2000;
            overlap_sec.valid = {{0, 0x1000}, {0x800, 0x1000}, {0x400, 0x400}};
            check(overlap_sec.valid_bytes() == 0x1800, "section_valid_bytes_merges_overlaps");

            const auto cov_bytes = ud::read_file(summary.coverage_path);
            const std::string cov_text(cov_bytes.begin(), cov_bytes.end());
            check(cov_text.find("unleashed-dumper-pe-coverage/1") != std::string::npos &&
                  cov_text.find("\"missing_code_bytes\": 4096") != std::string::npos,
                  "pe_dump_coverage_json_honest");

            // Empty header_bytes must be rejected cleanly.
            ud::Image bad_img = gapped;
            bad_img.header_bytes.clear();
            bool rejected = false;
            try { auto unused = ud::save_pe_dump(bad_img, dump_dir, "Bad"); (void)unused; } catch (const std::exception&) { rejected = true; }
            check(rejected, "pe_dump_missing_header_rejected");

            // Companion coverage.json with mismatched SHA-256 or corrupted JSON must fail closed (never silently promote gaps).
            {
                const auto sha_dir = dump_dir / "sha-mismatch";
                const auto sum2 = ud::save_pe_dump(gapped, sha_dir, "CN_ShaCheck");
                auto cov_str = ud::read_file(sum2.coverage_path);
                std::string tampered(cov_str.begin(), cov_str.end());
                const auto pos = tampered.find(sum2.sha256);
                check(pos != std::string::npos, "pe_dump_coverage_contains_sha256");
                tampered[pos] = tampered[pos] == '0' ? '1' : '0';
                {
                    std::ofstream out(sum2.coverage_path, std::ios::binary | std::ios::trunc);
                    out.write(tampered.data(), static_cast<std::streamsize>(tampered.size()));
                }
                bool sha_rejected = false;
                try { auto unused = ud::Image::load(sum2.pe_path); (void)unused; } catch (const std::exception&) { sha_rejected = true; }
                check(sha_rejected, "pe_dump_reload_rejects_coverage_sha256_mismatch");

                {
                    std::ofstream out(sum2.coverage_path, std::ios::binary | std::ios::trunc);
                    out << "{truncated json";
                }
                bool corrupt_rejected = false;
                try { auto unused = ud::Image::load(sum2.pe_path); (void)unused; } catch (const std::exception&) { corrupt_rejected = true; }
                check(corrupt_rejected, "pe_dump_reload_rejects_corrupted_coverage_json");
            }

            // Cancelled image with complete .text must never locate fields or claim verified_offline.
            // Cancelled image must never reach verified_offline (including CMF crypto fields).
            {
                auto cancelled_pe = cn_img;
                cancelled_pe.cancelled = true;
                const auto cancelled_res = ud::scan(cancelled_pe, rules, runtime, "CN");
                check(cancelled_res.cancelled && cancelled_res.located_count() == 0 &&
                      !cancelled_res.cmf.valid &&
                      field_of(cancelled_res, "entity_root").tri_state.offline_state != "verified_offline" &&
                      field_of(cancelled_res, "cmf_keytable_rva").tri_state.offline_state != "verified_offline" &&
                      field_of(cancelled_res, "cmf_anchor_0").tri_state.offline_state != "verified_offline",
                      "cancelled_image_never_verified_offline");
            }

            // English diagnostic translations for newly added diagnostics must emit zero raw \u escapes.
            for (const auto* msg : {
                     "数据区局部字符串引用已命中；非执行节覆盖不完整，全局唯一性未确认",
                     "采集期间目标模块变化，本次结果未合并；重新连接后扫描",
                     "DMA Scatter 读取 .text",
                     "PE 镜像已导出：Overwatch.exe（含缺页，详见 coverage.json）",
                     "PE 镜像已导出：Overwatch.exe（已自动提取 cmf_override.json）",
                     "伴随覆盖清单与 PE 文件不匹配，已拒绝加载以防忽略缺页：test.coverage.json",
                     "找不到静态资产提取器：UnleashedAssetSync.exe",
                     "Overwatch 客户端目录无效或不存在",
                     "扫描本地 Overwatch 客户端资产差异…",
                     "正在提取静态资产…",
                     "客户端版本 155284 暂未内置 CMF 密钥，请先在偏移分析页加载当日 PE 导出 cmf_override.json",
                     "从当前 PE 分析结果导出 cmf_override.json…",
                     "已导出 CMF 密钥覆盖：cmf_override.json",
                     "CMF 密钥表未定位，无法导出 cmf_override.json",
                     "结果中的 cmf_crypto.keytable_hex 格式无效"
                 }) {
                const auto en = ud::diagnostic_text(ud::Language::English, msg);
                check(en.find("\\u") == std::string::npos && !has_cjk(en), std::string("english_diag_clean_") + en.substr(0, 24));
            }

            // Audit Track 1 negative mutations:
            // (a) Corrupting FnSkillValueSelect [rbx+0x60] -> [rdx+0x60] must reject skill_entry_cached_value_offset.
            {
                auto bad_reg = cn_img;
                size_t off{};
                auto& bytes = section_bytes(bad_reg, 0x2756270, 4, off);
                check(bytes[off] == 0x48 && bytes[off + 1] == 0x8D && bytes[off + 2] == 0x43 && bytes[off + 3] == 0x60, "cn_skill_value_60_bytes");
                bytes[off + 2] = 0x42; // [rbx+0x60] -> [rdx+0x60]
                const auto res_reg = ud::scan(bad_reg, rules, runtime, "CN");
                check(!field_of(res_reg, "skill_entry_cached_value_offset").value.has_value(),
                      "skill_value_selector_wrong_base_reg_rejected");
            }
            // (b) Corrupting CN ray_aux_callback leaf immediate FEFF -> FEFE must drop corroboration & omit verified semantic_note!
            {
                auto bad_cb = cn_img;
                size_t off{};
                auto& bytes = section_bytes(bad_cb, 0xFDCBF0, 10, off);
                check(bytes[off] == 0xB8 && bytes[off + 1] == 0xFF && bytes[off + 2] == 0xFE, "cn_aux_cb_bytes");
                bytes[off + 1] = 0xFE; // 0xFEFF -> 0xFEFE
                const auto res_cb = ud::scan(bad_cb, rules, runtime, "CN");
                const auto& cb_fld = field_of(res_cb, "ray_aux_callback_rva");
                check(cb_fld.status == ud::Status::Candidate &&
                      cb_fld.corroboration == ud::CorroborationStatus::MissingSecondary &&
                      cb_fld.note.find("Exact leaf callback") == std::string::npos,
                      "ray_aux_callback_corrupt_body_omits_verified_note");
            }
            // Structured archive path layout: output\<YYYYMMDD>\<version_with_region_suffix>\ + non-overwrite _02
            {
                check(ud::archive_version_folder("CN", "2.25.1.0.155284") == "2.25.1.0.155284N", "archive_folder_appends_cn_suffix");
                check(ud::archive_version_folder("CN", "2.25.1.0.155284N") == "2.25.1.0.155284N", "archive_folder_keeps_cn_suffix");
                check(ud::archive_version_folder("NEXON", "2.25.1.0.155284") == "2.25.1.0.155284KB", "archive_folder_appends_nexon_suffix");
                check(ud::archive_version_folder("WORLD", "2.25.1.0.155284") == "2.25.1.0.155284", "archive_folder_keeps_world_plain");

                const auto out_root = parent / "structured-output";
                const auto pe_dir1 = ud::allocate_pe_dump_dir(out_root, "CN", "2.25.1.0.155284N", "20261129");
                check(pe_dir1 == out_root / "20261129" / "2.25.1.0.155284N", "pe_dump_dir_date_and_version");
                const auto pe_sum1 = ud::save_pe_dump(gapped, pe_dir1, {}, "CN", "2.25.1.0.155284N");
                check(ud::utf8(pe_sum1.pe_path.filename().wstring()) == "Overwatch_2.25.1.0.155284N_x64_memdump.exe", "pe_dump_filename_carries_cn_version");
                const auto reloaded_region = ud::Image::load(pe_sum1.pe_path);
                check(reloaded_region.region_hint == "CN", "pe_dump_coverage_preserves_region_hint");

                const auto pe_dir2 = ud::allocate_pe_dump_dir(out_root, "CN", "2.25.1.0.155284N", "20261129");
                check(pe_dir2 == out_root / "20261129" / "2.25.1.0.155284N_02", "pe_dump_dir_increments_without_overwrite");

                const auto bundle_dir = ud::save_bundle(cn_res, out_root);
                check(bundle_dir.parent_path().filename() == ud::wide(ud::local_date_ymd()) &&
                      ud::utf8(bundle_dir.filename().wstring()).starts_with("2.25.1.0.155284N"),
                      "save_bundle_uses_date_and_version_folder");
                check(ud::fs::exists(bundle_dir / "cmf_override.json"), "save_bundle_emits_cmf_override_json");
            }
        }

        // 14. CMF/TRG Keytable extraction (3-region 155284) & AssetSync JSON/JSONL parsers
        {
            const std::string kExpectedPrefix = "1B3BBD21C44FDA8A26116E984060B92F";
            check(cn_res.cmf.valid && cn_res.cmf.keytable_rva == 0x483B160 &&
                  cn_res.cmf.keytable_hex.size() == 1024 && cn_res.cmf.keytable_hex.starts_with(kExpectedPrefix),
                  "cmf_crypto_cn_155284_exact_keytable");
            check(world_res.cmf.valid && world_res.cmf.keytable_rva == 0x3642F60 &&
                  world_res.cmf.keytable_hex == cn_res.cmf.keytable_hex,
                  "cmf_crypto_world_155284_exact_keytable");
            check(nexon_res.cmf.valid && nexon_res.cmf.keytable_rva == 0x3B09280 &&
                  nexon_res.cmf.keytable_hex == cn_res.cmf.keytable_hex,
                  "cmf_crypto_nexon_155284_exact_keytable");
            check(ud::parse_build_number("2.25.1.0.155284N") == 155284 &&
                  ud::parse_build_number("prometheus-2_25_1_0-154905") == 154905 &&
                  ud::parse_build_number("2.25.1.0.155284KB") == 155284,
                  "parse_build_number_handles_all_formats");

            const auto scan_rep = ud::parse_asset_scan_json(R"({
                "ok": true, "ow_dir": "E:\\OW", "assets_dir": "D:\\assets",
                "client_version": "prometheus-2_25_1_0-154905", "build_version": 154905,
                "region": "DEV", "crypto_status": "override", "hero_total": 1, "hero_new_count": 1,
                "map_total": 1, "map_new_count": 1,
                "heroes": [{"hero_id_hex":"0x02E0000000000570","hero_low_hex":"0x570","name":"Doctrine","zh_name":"血律","slug":"doctrine","role":"Support","has_avatar":false,"has_overlay":false,"ability_total":9,"ability_missing":9,"is_new":true}],
                "maps": [{"hex_id":"0688","map_index":1672,"name":"Practice Range","mode":"Practice Range","tri_filename":"0688_practice_range.tri","exists":false,"is_new":true}]
            })");
            check(scan_rep.ok && scan_rep.build_version == 154905 && scan_rep.crypto_status == "override" &&
                  scan_rep.heroes.size() == 1 && scan_rep.heroes[0].slug == "doctrine" &&
                  scan_rep.maps.size() == 1 && scan_rep.maps[0].hex_id == "0688",
                  "asset_sync_parse_scan_json");

            ud::AssetProgressEvent ev;
            check(ud::parse_asset_progress_line(R"json({"event":"progress","done":2,"total":5,"stage":"hero","item":"Ana (ana)"})json", ev) &&
                  ev.type == "progress" && ev.done == 2 && ev.total == 5 && ev.stage == "hero",
                  "asset_sync_parse_progress_jsonl");
            check(ud::parse_asset_progress_line(R"json({"event":"done","ok":true,"build_version":154905,"heroes_processed":2,"maps_processed":1,"maps_written":1,"scaffold_hpp":"D:\\a\\hero_scaffold.hpp"})json", ev) &&
                  ev.type == "done" && ev.summary.ok && ev.summary.heroes_processed == 2 && ev.summary.maps_written == 1,
                  "asset_sync_parse_done_jsonl");

            // Nullable JSON string fields emitted by C# (e.g. --no-zh / English-only client) must parse cleanly.
            const auto null_rep = ud::parse_asset_scan_json(R"({
                "ok": true, "ow_dir": "E:\\OW", "assets_dir": "",
                "client_version": "prometheus-2_25_1_0-154905", "build_version": 154905,
                "region": "DEV", "crypto_status": "built-in", "error": null,
                "hero_total": 1, "hero_new_count": 1, "map_total": 1, "map_new_count": 0,
                "heroes": [{"hero_id_hex":"0x02E000000000013B","hero_low_hex":"0x13B","guid":"00000000013B.075","name":"Ana","zh_name":null,"slug":"ana","role":"Support","has_avatar":false,"has_overlay":false,"ability_total":5,"ability_missing":5,"is_new":true}],
                "maps": [{"hex_id":"0688","map_index":1672,"name":"Practice Range","mode":"Practice Range","tri_filename":"0688_practice_range.tri","exists":true,"is_new":false}]
            })");
            check(null_rep.ok && null_rep.heroes.size() == 1 && null_rep.heroes[0].zh_name.empty() && null_rep.error.empty(),
                  "asset_sync_parse_scan_json_nullable_fields");

            check(ud::parse_asset_progress_line(R"json({"event":"done","ok":true,"build_version":154905,"error":null,"scaffold_dir":null,"scaffold_hpp":null,"heroes_processed":0,"maps_processed":1,"maps_written":1,"map_results":[{"hex_id":"0688","warning":null}]})json", ev) &&
                  ev.type == "done" && ev.summary.ok && ev.summary.scaffold_hpp.empty() && ev.summary.warnings.empty(),
                  "asset_sync_parse_done_jsonl_nullable_fields");
            check(!ud::parse_asset_progress_line(R"json({"event":"progress","done":"bad","total":5})json", ev) &&
                  !ud::parse_asset_progress_line(R"json({"event":"done","ok":"not_a_bool"})json", ev),
                  "asset_sync_parse_jsonl_type_mismatch_returns_false");

            check(ud::diagnostic_text(ud::Language::English, "扫描完成：英雄 54（新增/缺项 3），地图 322（新增/缺项 1）") ==
                      "Scan complete: heroes 54 (new/missing 3), maps 322 (new/missing 1)",
                  "english_diag_scan_summary_exact");
            check(ud::diagnostic_text(ud::Language::English, "UnleashedAssetSync 未返回输出（exit=1）：boom") ==
                      "UnleashedAssetSync produced no output (exit=1): boom",
                  "english_diag_subprocess_no_output_exact");
            check(ud::diagnostic_text(ud::Language::English, "DMA 已断开，请重新连接") ==
                      "DMA disconnected; reconnect and retry",
                  "english_diag_dma_disconnected_reconnect_exact");

            // load_result must reject malformed cmf_crypto payloads instead of marking cmf.valid = true.
            {
                const auto bad_cmf_path = parent / "bad-cmf-result.json";
                std::string bad_json = ud::result_json(cn_res);
                const auto pos = bad_json.find(kExpectedPrefix);
                check(pos != std::string::npos, "result_json_contains_cmf_keytable");
                bad_json.replace(pos, 16, "ZZZZ_NOT_HEX_123");
                {
                    std::ofstream out(bad_cmf_path, std::ios::binary | std::ios::trunc);
                    out << bad_json;
                }
                bool rejected = false;
                try { (void)ud::load_result(bad_cmf_path); } catch (const std::exception&) { rejected = true; }
                check(rejected, "load_result_rejects_malformed_cmf_keytable");
            }
        }

        std::cout << "PASS " << passed.size() << " checks\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
