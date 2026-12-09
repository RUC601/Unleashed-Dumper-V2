#include "app.hpp"
#include "ui_theme.hpp"
#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <d3d11.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace ud {
namespace {
using namespace theme;
float density = 1.f;
ImFont *regular{}, *bold{}, *mono{}, *brand_font{};
ID3D11ShaderResourceView* brand_logo{};
Language language = Language::Chinese;
std::unordered_map<ImGuiID, float> anim_hover;

struct ActivePalette {
    ImVec4 shell, header, sidebar, card, card_elevated, card_code, border, border_strong;
};

ActivePalette active_palette(const ViewState& state) {
    const auto& p = preset_at(state.glass_preset);
    if (!state.glass_acrylic) {
        return {
            shell_frosted,
            header_frosted,
            sidebar_frosted,
            ImVec4(base_card_rgb.x, base_card_rgb.y, base_card_rgb.z, 0.90f),
            ImVec4(base_elev_rgb.x, base_elev_rgb.y, base_elev_rgb.z, 0.94f),
            ImVec4(base_code_rgb.x, base_code_rgb.y, base_code_rgb.z, 0.92f),
            ImVec4(border_rgb.x, border_rgb.y, border_rgb.z, 0.14f),
            ImVec4(border_rgb.x, border_rgb.y, border_rgb.z, 0.22f),
        };
    }
    return {
        ImVec4(base_shell_rgb.x, base_shell_rgb.y, base_shell_rgb.z, p.shell_a),
        ImVec4(base_header_rgb.x, base_header_rgb.y, base_header_rgb.z, p.header_a),
        ImVec4(base_sidebar_rgb.x, base_sidebar_rgb.y, base_sidebar_rgb.z, p.sidebar_a),
        ImVec4(base_card_rgb.x, base_card_rgb.y, base_card_rgb.z, p.card_a),
        ImVec4(base_elev_rgb.x, base_elev_rgb.y, base_elev_rgb.z, p.card_elevated_a),
        ImVec4(base_code_rgb.x, base_code_rgb.y, base_code_rgb.z, p.code_a),
        ImVec4(border_rgb.x, border_rgb.y, border_rgb.z, p.border_a),
        ImVec4(border_rgb.x, border_rgb.y, border_rgb.z, p.border_strong_a),
    };
}

const char* tr(const char* zh, const char* en) { return local_text(language, zh, en); }
std::string diagnostic(const std::string& value) { return diagnostic_text(language, value); }

ImU32 col(const ImVec4& c, float alpha_mul = 1.f) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, std::clamp(c.w * alpha_mul, 0.f, 1.f)));
}
ImVec4 lerp_col(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}
float ease_step(float current, float target, float speed = 13.f) {
    const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.001f, 0.05f);
    return current + (target - current) * (1.f - std::exp(-dt * speed));
}
float animate_id(ImGuiID id, float target, float speed = 15.f) {
    float& v = anim_hover[id];
    v = ease_step(v, target, speed);
    return v;
}

const char* field_status(Status state) {
    switch (state) {
    case Status::Located: return tr("已定位", "Located");
    case Status::Candidate: return tr("局部候选", "Candidate");
    case Status::Ambiguous: return tr("多个候选", "Ambiguous");
    case Status::Missing: return tr("未找到", "Missing");
    default: return tr("未支持", "Unsupported");
    }
}
ImVec4 status_color(Status state) {
    switch (state) {
    case Status::Located: return emerald;
    case Status::Candidate: return amber;
    case Status::Ambiguous: return accent;
    case Status::Missing: return muted;
    default: return muted;
    }
}
ImVec4 corroboration_color(CorroborationStatus status) {
    switch (status) {
    case CorroborationStatus::VerifiedStatic: return emerald;
    case CorroborationStatus::Conflict: return accent;
    case CorroborationStatus::MissingSecondary: return amber;
    case CorroborationStatus::SingleSource: return text_soft;
    default: return muted;
    }
}

void draw_luminous_text(ImDrawList* draw, ImFont* font, float font_px, ImVec2 pos, const char* label, const ImVec4& tint = text,
                        float alpha_mul = 1.f, bool glow = true, const char* text_end = nullptr) {
    const float s = density;
    pos.x = std::round(pos.x);
    pos.y = std::round(pos.y);
    // Crisp dark micro-shadow + soft luminous white highlight bloom for high contrast over acrylic glass
    draw->AddText(font, font_px, ImVec2(pos.x, pos.y + 1.f * s), col(text_shadow, alpha_mul), label, text_end);
    if (glow) {
        const ImU32 g = col(ImVec4(tint.x, tint.y, tint.z, 0.16f), alpha_mul);
        draw->AddText(font, font_px, ImVec2(pos.x - 0.8f * s, pos.y), g, label, text_end);
        draw->AddText(font, font_px, ImVec2(pos.x + 0.8f * s, pos.y), g, label, text_end);
        draw->AddText(font, font_px, ImVec2(pos.x, pos.y - 0.8f * s), g, label, text_end);
        draw->AddText(font, font_px, ImVec2(pos.x, pos.y + 0.8f * s), g, label, text_end);
    }
    draw->AddText(font, font_px, pos, col(tint, alpha_mul), label, text_end);
}

// Optical vertical center inside [top, bottom] for Segoe UI + Microsoft YaHei merged font metrics
float center_text_y(float top, float bottom, float text_h) {
    return std::round(top + (bottom - top - text_h) * 0.5f - 0.5f * density);
}

void heading(const char* label, float size = 16.f, const ImVec4& tint = text, bool glow = true) {
    const float s = density;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 ts = bold->CalcTextSizeA(size * s, FLT_MAX, 0.f, label);
    draw_luminous_text(ImGui::GetWindowDrawList(), bold, size * s, pos, label, tint, ImGui::GetStyle().Alpha, glow);
    ImGui::Dummy(ts);
}
void hint(const std::string& label) {
    if (!label.empty() && (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible)))
        ImGui::SetTooltip("%s", label.c_str());
}

void add_rounded_gradient_v(ImDrawList* draw, ImVec2 a, ImVec2 b, ImU32 top_col, ImU32 bot_col, float rounding, ImDrawFlags flags = ImDrawFlags_RoundCornersAll) {
    const int v0 = draw->VtxBuffer.Size;
    draw->AddRectFilled(a, b, IM_COL32_WHITE, rounding, flags);
    const int v1 = draw->VtxBuffer.Size;
    const float h = std::max(1.f, b.y - a.y);
    const ImVec4 c0 = ImGui::ColorConvertU32ToFloat4(top_col);
    const ImVec4 c1 = ImGui::ColorConvertU32ToFloat4(bot_col);
    for (int i = v0; i < v1; ++i) {
        ImDrawVert& v = draw->VtxBuffer[i];
        const float t = std::clamp((v.pos.y - a.y) / h, 0.f, 1.f);
        const ImVec4 c = lerp_col(c0, c1, t);
        const ImVec4 orig = ImGui::ColorConvertU32ToFloat4(v.col);
        v.col = ImGui::ColorConvertFloat4ToU32(ImVec4(c.x * orig.x, c.y * orig.y, c.z * orig.z, c.w * orig.w));
    }
}

void add_radial_glow(ImDrawList* draw, ImVec2 center, float radius, const ImVec4& tint, float peak_alpha) {
    if (radius <= 1.f || peak_alpha <= 0.001f) return;
    constexpr int segs = 40;
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    const ImU32 c_center = col(tint, peak_alpha * 0.44f);
    const ImU32 c_mid = col(tint, peak_alpha * 0.12f);
    const ImU32 c_edge = col(tint, 0.f);
    const float r_mid = radius * 0.46f;
    draw->PrimReserve(segs * 9, 1 + segs * 2);
    const ImDrawIdx idx_center = static_cast<ImDrawIdx>(draw->_VtxCurrentIdx);
    draw->PrimWriteVtx(center, uv, c_center);
    const ImDrawIdx idx_mid = static_cast<ImDrawIdx>(draw->_VtxCurrentIdx);
    for (int i = 0; i < segs; ++i) {
        const float a = (6.283185307f * static_cast<float>(i)) / static_cast<float>(segs);
        draw->PrimWriteVtx(ImVec2(center.x + std::cos(a) * r_mid, center.y + std::sin(a) * r_mid), uv, c_mid);
    }
    const ImDrawIdx idx_outer = static_cast<ImDrawIdx>(draw->_VtxCurrentIdx);
    for (int i = 0; i < segs; ++i) {
        const float a = (6.283185307f * static_cast<float>(i)) / static_cast<float>(segs);
        draw->PrimWriteVtx(ImVec2(center.x + std::cos(a) * radius, center.y + std::sin(a) * radius), uv, c_edge);
    }
    for (int i = 0; i < segs; ++i) {
        const int next = (i + 1) % segs;
        draw->PrimWriteIdx(idx_center);
        draw->PrimWriteIdx(static_cast<ImDrawIdx>(idx_mid + i));
        draw->PrimWriteIdx(static_cast<ImDrawIdx>(idx_mid + next));
        draw->PrimWriteIdx(static_cast<ImDrawIdx>(idx_mid + i));
        draw->PrimWriteIdx(static_cast<ImDrawIdx>(idx_outer + i));
        draw->PrimWriteIdx(static_cast<ImDrawIdx>(idx_outer + next));
        draw->PrimWriteIdx(static_cast<ImDrawIdx>(idx_mid + i));
        draw->PrimWriteIdx(static_cast<ImDrawIdx>(idx_outer + next));
        draw->PrimWriteIdx(static_cast<ImDrawIdx>(idx_mid + next));
    }
}

void draw_glass_panel(ImDrawList* draw, ImVec2 a, ImVec2 b, float rounding, const ImVec4& fill, const ImVec4& stroke, bool sheen = true, ImDrawFlags flags = ImDrawFlags_RoundCornersAll) {
    const float s = density;
    draw->AddRect(ImVec2(a.x - 1.f * s, a.y), ImVec2(b.x + 1.f * s, b.y + 2.f * s), IM_COL32(0, 0, 0, 44), rounding + 1.f * s, flags, 2.f * s);
    draw->AddRectFilled(a, b, col(fill), rounding, flags);
    if (sheen) {
        add_rounded_gradient_v(draw, a, b, col(glass_sheen_top), col(glass_sheen_bot), rounding, flags);
        const float inset = std::min(rounding, (b.x - a.x) * 0.25f);
        if (b.x - a.x > inset * 2.f + 4.f)
            draw->AddLine(ImVec2(a.x + inset, a.y + 1.f), ImVec2(b.x - inset, a.y + 1.f), col(specular_top), 1.f);
    }
    draw->AddRect(a, b, col(stroke), rounding, flags, 1.f);
}

void draw_pill_badge(ImDrawList* draw, ImVec2 pos, const char* text_label, const ImVec4& tint, float font_px = 11.5f, float* out_width = nullptr, float max_width = 0.f) {
    const float s = density;
    const ImVec2 ts = bold->CalcTextSizeA(font_px * s, FLT_MAX, 0.f, text_label);
    const float pad_x = 9.f * s, h = std::round((font_px + 9.f) * s);
    const float dot_space = 10.f * s;
    float w = std::round(ts.x + pad_x * 2.f + dot_space);
    if (max_width > 0.f) w = std::min(w, max_width);
    const ImVec2 b(pos.x + w, pos.y + h);
    draw->PushClipRect(pos, b, true);
    draw->AddRectFilled(pos, b, col(tint, 0.14f), h * 0.5f);
    draw->AddRect(pos, b, col(tint, 0.44f), h * 0.5f, 0, 1.f);
    draw->AddCircleFilled(ImVec2(std::round(pos.x + pad_x + 2.5f * s), std::round(pos.y + h * 0.5f)), 2.6f * s, col(tint), 12);
    draw->AddText(bold, font_px * s, ImVec2(std::round(pos.x + pad_x + dot_space), center_text_y(pos.y, b.y, ts.y)), col(tint), text_label);
    draw->PopClipRect();
    if (out_width) *out_width = w;
}

const char* visible_text_end(const char* text_begin) {
    const char* p = text_begin;
    while (*p) {
        if (p[0] == '#' && p[1] == '#') return p;
        ++p;
    }
    return p;
}

enum class ButtonStyle { Neutral, OutlineAccent, OutlineGreen, Primary };

bool glass_button(const char* label, ImVec2 size, const ActivePalette& pal, ButtonStyle style = ButtonStyle::Neutral, bool fixed_width = false) {
    const float s = density;
    const char* visible_end = visible_text_end(label);
    const ImVec2 text_size = ImGui::CalcTextSize(label, visible_end);
    if (!fixed_width && size.x > 0.f) size.x = std::max(size.x, text_size.x + 22.f * s);
    if (size.x == 0.f) size.x = text_size.x + 24.f * s;
    if (size.y == 0.f) size.y = 34.f * s;

    const ImGuiID id = ImGui::GetID(label);
    const bool clicked = ImGui::InvisibleButton(label, size);
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const bool focused = ImGui::IsItemFocused();
    const float t = animate_id(id, held ? 1.f : hovered ? 0.80f : 0.f, 16.f);

    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    auto* draw = ImGui::GetWindowDrawList();
    const float r = 11.f * s;
    const float sa = ImGui::GetStyle().Alpha;

    if (style == ButtonStyle::Primary) {
        // Pure UN Crimson (#E41143 -> #A90A2E), crisp glass bevel, never pinkish
        const ImVec4 c_top = lerp_col(accent, accent_hover, t);
        const ImVec4 c_bot = lerp_col(accent_active, accent, held ? 0.1f : 0.35f * t);
        if (t > 0.02f && sa > 0.99f) {
            draw->AddRect(ImVec2(a.x - 1.5f * s, a.y - 1.5f * s), ImVec2(b.x + 1.5f * s, b.y + 1.5f * s),
                          col(accent, 0.24f * t * sa), r + 2.f * s, 0, 2.5f * s);
        }
        add_rounded_gradient_v(draw, a, b, col(c_top, sa), col(c_bot, sa), r);
        draw->AddLine(ImVec2(a.x + r, a.y + 1.f), ImVec2(b.x - r, a.y + 1.f), IM_COL32(255, 255, 255, static_cast<int>(58 * sa)), 1.f);
        draw->AddRect(a, b, col(ImVec4(accent_hover.x, accent_hover.y, accent_hover.z, (0.65f + 0.30f * t) * sa)), r, 0, 1.1f);
    } else if (style == ButtonStyle::OutlineAccent) {
        // UN crimson wireframe -> fills with UN accent emphasis on hover/press
        const ImVec4 base_bg(pal.card.x, pal.card.y, pal.card.z, pal.card.w * 0.72f);
        const ImVec4 hov_bg(accent.x, accent.y, accent.z, held ? 0.38f : 0.24f);
        const ImVec4 bg = lerp_col(base_bg, hov_bg, t);
        const ImVec4 brd = lerp_col(ImVec4(accent.x, accent.y, accent.z, 0.72f), ImVec4(accent_hover.x, accent_hover.y, accent_hover.z, 0.98f), t);
        draw->AddRectFilled(a, b, col(bg, sa), r);
        add_rounded_gradient_v(draw, a, b, IM_COL32(255, 255, 255, static_cast<int>((8 + 10 * t) * sa)), IM_COL32(0, 0, 0, static_cast<int>(12 * sa)), r);
        draw->AddRect(a, b, col(focused ? focus : brd, sa), r, 0, 1.25f);
    } else if (style == ButtonStyle::OutlineGreen) {
        // Connected / success green wireframe
        const ImVec4 base_bg(emerald.x, emerald.y, emerald.z, 0.08f);
        const ImVec4 hov_bg(emerald.x, emerald.y, emerald.z, held ? 0.26f : 0.18f);
        const ImVec4 bg = lerp_col(base_bg, hov_bg, t);
        const ImVec4 brd = lerp_col(ImVec4(emerald.x, emerald.y, emerald.z, 0.74f), ImVec4(emerald.x, emerald.y, emerald.z, 0.98f), t);
        draw->AddRectFilled(a, b, col(bg, sa), r);
        add_rounded_gradient_v(draw, a, b, IM_COL32(255, 255, 255, static_cast<int>(10 * sa)), IM_COL32(0, 0, 0, static_cast<int>(10 * sa)), r);
        draw->AddRect(a, b, col(brd, sa), r, 0, 1.25f);
    } else {
        // Cool monochrome charcoal glass wireframe, subtly picks up UN crimson rim on hover
        const ImVec4 base_bg(pal.card.x, pal.card.y, pal.card.z, std::max(0.22f, pal.card.w * 0.85f));
        const ImVec4 hov_bg(hover.x, hover.y, hover.z, 0.56f);
        const ImVec4 bg = lerp_col(base_bg, hov_bg, t);
        const ImVec4 brd = lerp_col(pal.border_strong, ImVec4(accent.x, accent.y, accent.z, 0.62f), t);
        draw->AddRectFilled(a, b, col(bg, sa), r);
        add_rounded_gradient_v(draw, a, b, IM_COL32(255, 255, 255, static_cast<int>((10 + 8 * t) * sa)), IM_COL32(0, 0, 0, static_cast<int>(12 * sa)), r);
        draw->AddLine(ImVec2(a.x + r, a.y + 1.f), ImVec2(b.x - r, a.y + 1.f), IM_COL32(255, 255, 255, static_cast<int>((18 + 16 * t) * sa)), 1.f);
        draw->AddRect(a, b, col(focused ? focus : brd, sa), r, 0, 1.f);
    }

    const ImVec4 label_col = style == ButtonStyle::Primary ? text
        : style == ButtonStyle::OutlineGreen ? lerp_col(emerald, text, 0.35f * t)
        : style == ButtonStyle::OutlineAccent ? text
        : lerp_col(text_soft, text, t);
    const ImVec2 tp(std::round(std::max(a.x + 8.f * s, a.x + (b.x - a.x - text_size.x) * 0.5f)),
                    center_text_y(a.y, b.y, text_size.y));
    draw->PushClipRect(ImVec2(a.x + 6.f * s, a.y), ImVec2(b.x - 6.f * s, b.y), true);
    draw_luminous_text(draw, ImGui::GetFont(), ImGui::GetFontSize(), tp, label, label_col, sa,
                       style == ButtonStyle::Primary || t > 0.25f, visible_end);
    draw->PopClipRect();
    return clicked;
}

bool segmented_two(const char* id, const char* left_label, const char* right_label, bool right_active, float width, float height, const ActivePalette& pal) {
    const float s = density;
    ImGui::PushID(id);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    const float r = height * 0.5f;
    draw->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), col(ImVec4(base_shell_rgb.x, base_shell_rgb.y, base_shell_rgb.z, std::max(0.30f, pal.card.w))), r);
    draw->AddRect(pos, ImVec2(pos.x + width, pos.y + height), col(pal.border_strong), r, 0, 1.f);

    static std::unordered_map<ImGuiID, float> slide_pos;
    const ImGuiID gid = ImGui::GetID("##seg_slide");
    float& slide = slide_pos[gid];
    slide = ease_step(slide, right_active ? 1.f : 0.f, 16.f);

    const float pad = 3.f * s;
    const float pill_w = (width - pad * 2.f) * 0.5f;
    const ImVec2 p0(pos.x + pad + slide * pill_w, pos.y + pad);
    const ImVec2 p1(p0.x + pill_w, pos.y + height - pad);
    add_rounded_gradient_v(draw, p0, p1, col(accent, 0.34f), col(accent_active, 0.28f), (height - pad * 2.f) * 0.5f);
    draw->AddRect(p0, p1, col(selected_border), (height - pad * 2.f) * 0.5f, 0, 1.f);

    bool toggled = false;
    ImGui::SetCursorScreenPos(pos);
    if (ImGui::InvisibleButton("##seg_left", ImVec2(width * 0.5f, height)) && right_active) toggled = true;
    ImGui::SetCursorScreenPos(ImVec2(pos.x + width * 0.5f, pos.y));
    if (ImGui::InvisibleButton("##seg_right", ImVec2(width * 0.5f, height)) && !right_active) toggled = true;

    const ImVec2 ls = ImGui::CalcTextSize(left_label);
    const ImVec2 rs = ImGui::CalcTextSize(right_label);
    const float left_cx = pos.x + pad + pill_w * 0.5f;
    const float right_cx = pos.x + pad + pill_w * 1.5f;
    draw_luminous_text(draw, ImGui::GetFont(), ImGui::GetFontSize(),
                       ImVec2(std::round(left_cx - ls.x * 0.5f), center_text_y(pos.y, pos.y + height, ls.y)),
                       left_label, lerp_col(text, muted, slide), 1.f, slide < 0.5f);
    draw_luminous_text(draw, ImGui::GetFont(), ImGui::GetFontSize(),
                       ImVec2(std::round(right_cx - rs.x * 0.5f), center_text_y(pos.y, pos.y + height, rs.y)),
                       right_label, lerp_col(muted, text, slide), 1.f, slide >= 0.5f);
    ImGui::PopID();
    return toggled;
}

struct CachedPathStat {
    double timestamp{};
    bool exists{};
    bool is_dir{};
};

CachedPathStat cached_path_stat(const fs::path& p) {
    if (p.empty()) return {};
    static std::unordered_map<std::wstring, CachedPathStat> cache;
    const double now = ImGui::GetTime();
    const std::wstring key = p.wstring();
    if (auto it = cache.find(key); it != cache.end() && (now - it->second.timestamp) < 0.5) {
        return it->second;
    }
    if (cache.size() >= 32) cache.clear();
    std::error_code ec;
    const bool exists = fs::exists(p, ec) && !ec;
    ec.clear();
    const bool is_dir = exists && fs::is_directory(p, ec) && !ec;
    const CachedPathStat st{now, exists, is_dir};
    cache[key] = st;
    return st;
}

bool cached_file_exists(const fs::path& p) {
    const auto st = cached_path_stat(p);
    return st.exists && !st.is_dir;
}

bool cached_dir_exists(const fs::path& p) {
    const auto st = cached_path_stat(p);
    return st.exists && st.is_dir;
}

fs::path preferred_output_dir(const ViewState& state, bool ensure_default_exists = false) {
    if (!state.saved.empty() && cached_dir_exists(state.saved)) return state.saved;
    if (ensure_default_exists && !state.output.empty()) {
        std::error_code ec;
        fs::create_directories(state.output, ec);
    }
    return state.output;
}

void open_in_explorer(HWND window, const fs::path& dir, bool ensure_exists = false) {
    if (dir.empty()) return;
    std::error_code ec;
    if (ensure_exists) fs::create_directories(dir, ec);
    if (!fs::exists(dir, ec)) return;
    ShellExecuteW(window, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void set_dialog_folder(IFileOpenDialog* dialog, const fs::path& dir) {
    if (!dialog || dir.empty()) return;
    std::error_code ec;
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) return;
    Microsoft::WRL::ComPtr<IShellItem> folder;
    if (SUCCEEDED(SHCreateItemFromParsingName(dir.c_str(), nullptr, IID_PPV_ARGS(&folder)))) {
        dialog->SetFolder(folder.Get());
    }
}

fs::path choose_filtered_file(HWND window, std::span<const COMDLG_FILTERSPEC> filters,
                              const std::string& title_utf8, const fs::path& initial_dir = {}) {
    Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return {};
    DWORD options{};
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
    if (!filters.empty()) {
        dialog->SetFileTypes(static_cast<UINT>(filters.size()), filters.data());
        dialog->SetFileTypeIndex(1);
    }
    dialog->SetTitle(wide(title_utf8).c_str());
    set_dialog_folder(dialog.Get(), initial_dir);
    fs::path path;
    if (SUCCEEDED(dialog->Show(window))) {
        Microsoft::WRL::ComPtr<IShellItem> item;
        if (SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR value{};
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &value))) {
                path = value;
                CoTaskMemFree(value);
            }
        }
    }
    return path;
}

fs::path choose_file(HWND window, const fs::path& initial_dir = {}) {
    static constexpr COMDLG_FILTERSPEC kFilters[]{
        {L"Dump / Capture / Result (*.exe;*.dll;*.bin;*.json)", L"*.exe;*.dll;*.bin;*.json"},
        {L"All files (*.*)", L"*.*"},
    };
    return choose_filtered_file(window, kFilters,
                                tr("载入 PE 镜像或保存结果", "Load PE Dump or saved result"), initial_dir);
}

fs::path choose_folder(HWND window, const char* title_override = nullptr, const fs::path& initial_dir = {}) {
    Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return {};
    DWORD options{};
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
    dialog->SetTitle(wide(title_override ? title_override : tr("选择保存位置", "Choose output folder")).c_str());
    set_dialog_folder(dialog.Get(), initial_dir);
    fs::path path;
    if (SUCCEEDED(dialog->Show(window))) {
        Microsoft::WRL::ComPtr<IShellItem> item;
        if (SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR value{};
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &value))) {
                path = value;
                CoTaskMemFree(value);
            }
        }
    }
    return path;
}

std::string to_lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

void chrome(App& app, const ViewState& state, const ActivePalette& pal, HWND window, ImVec2 size) {
    auto* draw = ImGui::GetWindowDrawList();
    const auto origin = ImGui::GetWindowPos();
    const float s = density, rail = sidebar_width * s, top = header_height * s, r = 18.f * s;
    const float now = static_cast<float>(ImGui::GetTime());

    // 1. Base translucent glass canvas
    draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), col(pal.shell), r);

    // 2. Subtle UN crimson ambient glow only (Stay Cool — zero multicolored blue/cyan orbs)
    const float breathe = 0.88f + 0.12f * std::sin(now * 1.1f);
    draw->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
    add_radial_glow(draw, ImVec2(origin.x + rail * 0.35f, origin.y + size.y * 0.10f), 200.f * s, accent, 0.16f * breathe);
    add_radial_glow(draw, ImVec2(origin.x + rail * 0.45f, origin.y + size.y * 0.94f), 190.f * s, accent, 0.13f * breathe);
    draw->PopClipRect();

    // 3. Layered translucent header & left glass sidebar
    draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + top), col(pal.header), r, ImDrawFlags_RoundCornersTop);
    draw->AddRectFilled(ImVec2(origin.x, origin.y + top), ImVec2(origin.x + rail, origin.y + size.y), col(pal.sidebar), r, ImDrawFlags_RoundCornersBottomLeft);
    draw->AddLine(ImVec2(origin.x + rail, origin.y + top), ImVec2(origin.x + rail, origin.y + size.y - 1.f), col(pal.border), 1.f);
    draw->AddLine(ImVec2(origin.x + 1.f, origin.y + top), ImVec2(origin.x + size.x - 1.f, origin.y + top), col(pal.border), 1.f);
    draw->AddLine(ImVec2(origin.x + r, origin.y + 1.f), ImVec2(origin.x + size.x - r, origin.y + 1.f), col(specular_top), 1.f);
    draw->AddRect(origin, ImVec2(origin.x + size.x - 1.f, origin.y + size.y - 1.f), col(pal.border_strong), r, 0, 1.f);

    // 4. Consistent UN family brand mark: clean logo + dual-tone bold "UN" (crimson) + "LEASHED" (luminous white)
    const float logo_sz = 42.f * s;
    const ImVec2 logo_a(origin.x + 22.f * s, std::round(origin.y + (top - logo_sz) * 0.5f));
    const ImVec2 logo_b(logo_a.x + logo_sz, logo_a.y + logo_sz);
    add_radial_glow(draw, ImVec2(logo_a.x + logo_sz * 0.5f, logo_a.y + logo_sz * 0.5f), 34.f * s, accent, 0.22f);
    if (brand_logo) {
        draw->AddImage(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(brand_logo)), logo_a, logo_b);
    }
    const float brand_px = 29.f * s;
    const ImVec2 un_sz = brand_font->CalcTextSizeA(brand_px, FLT_MAX, 0.f, "UN");
    const ImVec2 full_sz = brand_font->CalcTextSizeA(brand_px, FLT_MAX, 0.f, "UNLEASHED");
    const float brand_x = std::round(logo_b.x + 12.f * s);
    const float brand_y = std::round(origin.y + (top - full_sz.y) * 0.5f + 1.f * s);
    draw_luminous_text(draw, brand_font, brand_px, ImVec2(brand_x, brand_y), "UN", accent, 1.f, true);
    draw_luminous_text(draw, brand_font, brand_px, ImVec2(brand_x + un_sz.x, brand_y), "LEASHED", text, 1.f, true);

    // 5. Top bar glass switches (Workspace + Language + Glass Backdrop)
    const float switch_y = (header_height - header_switch_height) * 0.5f * s;
    ImGui::SetCursorPos(ImVec2(rail + header_ws_offset * s, switch_y));
    if (segmented_two("##ws_seg", tr("偏移分析", "Offsets"), tr("资产提取", "Assets"), state.active_workspace == 1, header_ws_width * s, header_switch_height * s, pal)) {
        app.set_workspace(state.active_workspace == 0 ? 1 : 0);
    }
    hint(tr("切换偏移分析工作台 / 本地静态资产提取器", "Switch between Offset Analysis and Local Static Asset Sync"));
    ImGui::SetCursorPos(ImVec2(rail + header_lang_offset * s, switch_y));
    if (segmented_two("##lang_seg", "中文", "English", language == Language::English, header_lang_width * s, header_switch_height * s, pal)) {
        app.set_language(language == Language::Chinese ? Language::English : Language::Chinese);
    }
    ImGui::SetCursorPos(ImVec2(rail + header_glass_offset * s, switch_y));
    if (segmented_two("##glass_seg", tr("亚克力", "Acrylic"), tr("磨砂暗", "Frosted"), !state.glass_acrylic, header_glass_width * s, header_switch_height * s, pal)) {
        app.set_glass_acrylic(!state.glass_acrylic);
    }
    hint(tr("切换通透亚克力毛玻璃 / 深色磨砂", "Toggle translucent Acrylic glass / deep frosted dark"));

    // 6. Custom Glass Window Controls (Minimize, Maximize/Restore, Close)
    const bool maximized = IsZoomed(window) != FALSE;
    const char* ctrl_ids[]{"##min_win", "##max_win", "##close_win"};
    const char* ctrl_tips[]{
        tr("最小化窗口", "Minimize window"),
        maximized ? tr("还原窗口", "Restore window") : tr("最大化窗口", "Maximize window"),
        tr("关闭窗口 · Alt+F4", "Close window · Alt+F4")
    };
    const float ctrl_y = (header_height - 32.f) * 0.5f * s;
    for (int i = 0; i < 3; ++i) {
        ImGui::SetCursorPos(ImVec2(size.x - (132.f - i * 40.f) * s, ctrl_y));
        const ImGuiID cid = ImGui::GetID(ctrl_ids[i]);
        const bool clicked = ImGui::InvisibleButton(ctrl_ids[i], ImVec2(32.f * s, 32.f * s));
        const bool hov = ImGui::IsItemHovered();
        const float ht = animate_id(cid, hov ? 1.f : 0.f, 18.f);
        hint(ctrl_tips[i]);
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        const ImVec2 c{(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
        const ImVec4 hover_bg = i == 2 ? ImVec4(accent.x, accent.y, accent.z, 0.88f * ht) : ImVec4(1.f, 1.f, 1.f, 0.11f * ht);
        if (ht > 0.01f) draw->AddRectFilled(a, b, col(hover_bg), 10.f * s);
        const ImU32 ic = col(i == 2 && ht > 0.3f ? ImVec4(1, 1, 1, 1) : lerp_col(text_soft, text, ht));
        if (i == 0) {
            draw->AddLine(ImVec2(c.x - 5.f * s, c.y), ImVec2(c.x + 5.f * s, c.y), ic, 1.5f * s);
        } else if (i == 1) {
            if (maximized) {
                draw->AddRect(ImVec2(c.x - 3.f * s, c.y - 5.f * s), ImVec2(c.x + 5.f * s, c.y + 3.f * s), ic, 2.f * s, 0, 1.4f * s);
                draw->AddRectFilled(ImVec2(c.x - 5.f * s, c.y - 3.f * s), ImVec2(c.x + 3.f * s, c.y + 5.f * s), col(pal.header), 2.f * s);
                draw->AddRect(ImVec2(c.x - 5.f * s, c.y - 3.f * s), ImVec2(c.x + 3.f * s, c.y + 5.f * s), ic, 2.f * s, 0, 1.4f * s);
            } else {
                draw->AddRect(ImVec2(c.x - 4.5f * s, c.y - 4.5f * s), ImVec2(c.x + 4.5f * s, c.y + 4.5f * s), ic, 2.f * s, 0, 1.4f * s);
            }
        } else {
            draw->AddLine(ImVec2(c.x - 4.5f * s, c.y - 4.5f * s), ImVec2(c.x + 4.5f * s, c.y + 4.5f * s), ic, 1.5f * s);
            draw->AddLine(ImVec2(c.x + 4.5f * s, c.y - 4.5f * s), ImVec2(c.x - 4.5f * s, c.y + 4.5f * s), ic, 1.5f * s);
        }
        if (clicked) {
            if (i == 0) ShowWindow(window, SW_MINIMIZE);
            else if (i == 1) ShowWindow(window, maximized ? SW_RESTORE : SW_MAXIMIZE);
            else PostMessageW(window, WM_CLOSE, 0, 0);
        }
    }
}

bool region_card(const char* name, const char* tag, const std::string& version, bool selected, int id, bool compact, const ActivePalette& pal) {
    const float s = density;
    ImGui::PushID(id);
    const float h = (compact ? 48.f : 56.f) * s;
    const ImGuiID gid = ImGui::GetID("##region_card");
    const bool clicked = ImGui::InvisibleButton("##region_card", ImVec2(-FLT_MIN, h));
    const bool hov = ImGui::IsItemHovered();
    const float ht = animate_id(gid, selected ? 1.f : hov ? 0.55f : 0.f, 15.f);

    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    auto* draw = ImGui::GetWindowDrawList();
    const float r = 12.f * s;

    const float sa = ImGui::GetStyle().Alpha;
    const ImVec4 fill = selected
        ? lerp_col(pal.card_elevated, selected_fill, 0.52f)
        : lerp_col(pal.card, pal.card_elevated, ht);
    const ImVec4 brd = selected ? selected_border : lerp_col(pal.border, pal.border_strong, ht);
    draw_glass_panel(draw, a, b, r, ImVec4(fill.x, fill.y, fill.z, fill.w * sa), ImVec4(brd.x, brd.y, brd.z, brd.w * sa), true);

    draw->PushClipRect(a, b, true);
    if (selected) {
        draw->AddRectFilled(ImVec2(a.x + 3.5f * s, a.y + 11.f * s), ImVec2(a.x + 6.5f * s, b.y - 11.f * s), col(accent, sa), 3.f * s);
        add_radial_glow(draw, ImVec2(a.x + 10.f * s, (a.y + b.y) * 0.5f), 26.f * s, accent, 0.24f * sa);
    }

    const float name_px = 15.5f * s, ver_px = 12.5f * s, line_gap = (compact ? 2.f : 4.f) * s;
    const ImVec2 name_sz = bold->CalcTextSizeA(name_px, FLT_MAX, 0.f, name);
    const ImVec2 ver_sz = mono->CalcTextSizeA(ver_px, FLT_MAX, 0.f, version.c_str());
    const float block_top = center_text_y(a.y, b.y, name_sz.y + line_gap + ver_sz.y);
    draw_luminous_text(draw, bold, name_px, ImVec2(a.x + 16.f * s, block_top), name, text, sa, selected || ht > 0.3f);

    const float tag_px = 10.5f * s;
    const ImVec2 tag_sz = bold->CalcTextSizeA(tag_px, FLT_MAX, 0.f, tag);
    const float tag_h = std::round(tag_sz.y + 6.f * s);
    const float tag_w = std::round(tag_sz.x + 14.f * s);
    const ImVec2 tag_box_a(b.x - tag_w - 10.f * s, std::round(block_top + (name_sz.y - tag_h) * 0.5f));
    const ImVec2 tag_box_b(tag_box_a.x + tag_w, tag_box_a.y + tag_h);
    draw->AddRectFilled(tag_box_a, tag_box_b, col(selected ? accent : border_rgb, (selected ? 0.28f : 0.11f) * sa), 6.f * s);
    draw->AddText(bold, tag_px, ImVec2(std::round(tag_box_a.x + (tag_w - tag_sz.x) * 0.5f), center_text_y(tag_box_a.y, tag_box_b.y, tag_sz.y)),
                  col(selected ? text : text_soft, sa), tag);

    draw->AddText(mono, ver_px, ImVec2(a.x + 16.f * s, std::round(block_top + name_sz.y + line_gap)), col(selected ? text : muted, sa), version.c_str());
    draw->PopClipRect();
    hint(std::string(tr("选择线路：", "Select region: ")) + name);
    ImGui::PopID();
    return clicked;
}

void sidebar_view(App& app, const ViewState& state, const ActivePalette& pal, HWND window, ImVec2 size) {
    const float s = density;
    const bool compact = size.y < 760.f * s;
    const float inner_w = (sidebar_width - 32.f) * s;

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.f * s, (compact ? 6.f : 8.f) * s));
    ImGui::SetCursorPos(ImVec2(16.f * s, (header_height + 16.f) * s));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##sidebar_scroll", ImVec2(inner_w, size.y - (header_height + 124.f) * s), ImGuiChildFlags_None);
    ImGui::BeginDisabled(state.busy);

    // Section 1: Region selector
    {
        const float row_h = 26.f * s;
        const ImVec2 row_pos = ImGui::GetCursorScreenPos();
        const ImVec2 title_sz = bold->CalcTextSizeA(14.5f * s, FLT_MAX, 0.f, tr("线路选择", "Region"));
        draw_luminous_text(ImGui::GetWindowDrawList(), bold, 14.5f * s,
                           ImVec2(row_pos.x, center_text_y(row_pos.y, row_pos.y + row_h, title_sz.y)),
                           tr("线路选择", "Region"), text, ImGui::GetStyle().Alpha, true);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - 86.f * s);
        if (glass_button(tr("获取最新##fetch", "Get latest##fetch"), ImVec2(86.f * s, row_h), pal, ButtonStyle::OutlineAccent))
            app.fetch_version();
    }
    ImGui::Dummy(ImVec2(0, 2.f * s));

    const char* labels[]{"CN", "World", "Nexon"};
    const char* tags[]{"NETEASE", "GLOBAL", "KR"};
    for (int i = 0; i < 3; ++i) {
        const auto& line = state.versions.candidates[i];
        const auto candidate = line.variants.size() == 1 ? line.variants[0].version
            : line.variants.empty() ? tr("尚未获取候选", "Not fetched")
            : tr("多个候选 · 点选", "Multiple versions");
        if (region_card(labels[i], tags[i], candidate, state.versions.selected == i, i, compact, pal))
            app.select_line(i);
    }

    // Section 2: Version input
    ImGui::Dummy(ImVec2(0, (compact ? 4.f : 8.f) * s));
    ImGui::TextColored(muted, "%s", tr("归档版本号", "Archive version"));
    const int line = state.versions.selected;
    if (line >= 0) {
        const auto& latest = state.versions.candidates[line];
        if (latest.variants.size() == 1 && latest.variants[0].version != state.versions.version()) {
            ImGui::SameLine();
            if (ImGui::SmallButton(tr("采用候选", "Use latest"))) app.set_version(latest.variants[0].version);
        } else if (latest.variants.size() > 1) {
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo("##online_versions", tr("选择线上候选…", "Choose a version…"))) {
                for (const auto& candidate : latest.variants)
                    if (ImGui::Selectable((candidate.version + " (" + candidate.services + ")").c_str()))
                        app.set_version(candidate.version);
                ImGui::EndCombo();
            }
        }
        if (!latest.error.empty()) ImGui::TextColored(amber, "%s", diagnostic(latest.error).c_str());
    }
    static char version[128]{};
    const auto current = state.versions.version();
    if (std::string(version) != current) std::snprintf(version, sizeof(version), "%s", current.c_str());
    ImGui::BeginDisabled(line < 0);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##archive_ver", line < 0 ? tr("先选择线路", "Select a region first") : tr("输入或粘贴版本号", "Enter or paste version"), version, sizeof(version)))
        app.set_version(version);
    ImGui::EndDisabled();

    // Section 3: Input Source & DMA PE Dump
    ImGui::Dummy(ImVec2(0, (compact ? 8.f : 12.f) * s));
    heading(tr("样本与 DMA", "Source & DMA"), 14.5f, text);
    ImGui::Dummy(ImVec2(0, 2.f * s));
    const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    if (glass_button(tr("载入 PE##open", "Load PE##open"), ImVec2(half, 34.f * s), pal, ButtonStyle::Neutral)) {
        if (auto path = choose_file(window, preferred_output_dir(state, true)); !path.empty()) app.open(path);
    }
    hint(tr("载入本地 PE 镜像或历史 result.json 进行离线分析（默认打开程序旁 output）",
            "Load a local PE dump or saved result.json for offline analysis (starts in local output)"));
    ImGui::SameLine();
    if (glass_button(state.connected ? tr("已连接 DMA##dma", "DMA Connected##dma") : tr("连接 DMA##dma", "Connect DMA##dma"),
                     ImVec2(half, 34.f * s), pal, state.connected ? ButtonStyle::OutlineGreen : ButtonStyle::OutlineAccent)) {
        if (state.connected) app.disconnect(); else app.connect();
    }
    hint(state.connected ? tr("DMA 已连接，点击断开", "DMA connected; click to disconnect") : tr("连接 FPGA DMA 读取目标进程", "Connect FPGA DMA to target process"));

    // One-click PE Dump directly into output\<YYYYMMDD>\<version>\ (requires selected region + connected DMA)
    const bool can_dump_pe = state.connected && line >= 0;
    ImGui::BeginDisabled(!can_dump_pe);
    if (glass_button(tr("导出 PE 镜像##dump_pe", "Export PE Dump##dump_pe"), ImVec2(-FLT_MIN, 34.f * s), pal, ButtonStyle::OutlineAccent)) {
        app.dump_pe();
    }
    ImGui::EndDisabled();
    hint(!state.connected ? tr("请先连接 DMA 设备", "Connect DMA first")
         : line < 0 ? tr("请先在上方选择 CN / World / Nexon 线路", "Select CN / World / Nexon region above first")
         : tr("导出当前所选线路的 IDA PE 镜像至 output\\日期\\版本号\\", "Export IDA PE dump into output\\YYYYMMDD\\version\\"));

    // Source badge card
    {
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float box_h = 34.f * s;
        const ImVec2 p1(p0.x + ImGui::GetContentRegionAvail().x, p0.y + box_h);
        draw_glass_panel(ImGui::GetWindowDrawList(), p0, p1, 10.f * s, pal.card_code, pal.border, false);
        const std::string src_text = state.input_name.empty()
            ? std::string(tr("尚未选择 PE / DMA", "No PE / DMA selected"))
            : state.input_name;
        auto* sdraw = ImGui::GetWindowDrawList();
        const ImVec2 src_sz = mono->CalcTextSizeA(12.5f * s, FLT_MAX, 0.f, src_text.c_str());
        sdraw->PushClipRect(ImVec2(p0.x + 10.f * s, p0.y), ImVec2(p1.x - 10.f * s, p1.y), true);
        sdraw->AddText(mono, 12.5f * s, ImVec2(p0.x + 12.f * s, center_text_y(p0.y, p1.y, src_sz.y)),
                       col(state.input_name.empty() ? muted : text, ImGui::GetStyle().Alpha), src_text.c_str());
        sdraw->PopClipRect();
        ImGui::Dummy(ImVec2(0, box_h));
        hint(src_text);
    }

    // Section 4: Local Export Directory (always under <exe>/output/<YYYYMMDD>/<version>/)
    ImGui::Dummy(ImVec2(0, (compact ? 6.f : 10.f) * s));
    heading(tr("导出目录", "Export Folder"), 14.5f, text);
    ImGui::Dummy(ImVec2(0, 2.f * s));
    const bool has_saved = !state.saved.empty() && cached_dir_exists(state.saved);
    const fs::path export_dir = has_saved ? state.saved : state.output;
    auto folder = utf8(export_dir.filename().wstring());
    if (folder.empty()) folder = utf8(export_dir.wstring());
    const std::string export_btn = std::string(tr("打开  ·  ", "Open  ·  ")) + folder + "###open_out_dir";
    if (glass_button(export_btn.c_str(), ImVec2(-FLT_MIN, 34.f * s), pal, has_saved ? ButtonStyle::OutlineGreen : ButtonStyle::Neutral)) {
        open_in_explorer(window, export_dir, !has_saved);
    }
    hint(utf8(export_dir.wstring()));

    ImGui::EndDisabled();
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // Persistent Status Line + Details
    ImGui::SetCursorPos(ImVec2(16.f * s, size.y - 102.f * s));
    const ImVec4 dot_col = state.error ? accent : state.busy ? text : state.saved.empty() ? muted : emerald;
    const auto status = state.error ? tr("出错 · 查看详情", "Error · details")
        : state.busy ? tr("处理中…", "Working…")
        : state.saved.empty() ? tr("就绪", "Ready")
        : tr("已保存到本地", "Saved locally");
    const ImVec2 sp = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(sp.x + 5.f * s, sp.y + 8.f * s), 3.5f * s, col(dot_col), 12);
    ImGui::SetCursorPosX(30.f * s);
    ImGui::TextColored(state.error ? accent : text_soft, "%s", status);
    hint(diagnostic(state.message));
    if (state.error || state.busy || !state.message.empty()) {
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("详情", "Details"))) ImGui::OpenPopup("##task_details_popup");
    }
    if (ImGui::BeginPopup("##task_details_popup")) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.f);
        ImGui::TextUnformatted(diagnostic(state.message).c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndPopup();
    }

    // Primary UN Crimson CTA Button
    ImGui::SetCursorPos(ImVec2(16.f * s, size.y - 74.f * s));
    ImGui::BeginDisabled(!state.busy && (!state.can_scan || line < 0));
    if (glass_button(state.busy ? tr("取消当前任务##cta", "Cancel task##cta") : tr("开始分析##cta", "Analyze##cta"),
                     ImVec2(inner_w, 42.f * s), pal, ButtonStyle::Primary)) {
        if (state.busy) app.cancel(); else app.run();
    }
    ImGui::EndDisabled();
    ImGui::SetCursorPos(ImVec2(16.f * s, size.y - 26.f * s));
    ImGui::TextColored(muted, "%s",
        state.busy ? tr("可随时安全取消", "Cancellation available")
        : line < 0 ? tr("请先在上方选择线路", "Select a region above")
        : tr("F5 分析  ·  Ctrl+O 打开", "F5 analyze  ·  Ctrl+O open"));
    ImGui::PopStyleVar();
}

void draw_kpi_card(ImDrawList* draw, ImVec2 a, ImVec2 b, const char* title, const std::string& value, const std::string& sub,
                   const ImVec4& value_tint, const ImVec4& bar_tint, const ActivePalette& pal) {
    const float s = density;
    draw_glass_panel(draw, a, b, 14.f * s, pal.card, pal.border_strong, true);
    draw->AddRectFilled(ImVec2(a.x + 14.f * s, a.y + 1.f), ImVec2(a.x + 44.f * s, a.y + 3.2f * s), col(bar_tint, 0.90f), 2.f * s);
    const float t_px = 11.5f * s, v_px = 22.f * s, s_px = 11.5f * s;
    const ImVec2 t_sz = bold->CalcTextSizeA(t_px, FLT_MAX, 0.f, title);
    const ImVec2 v_sz = bold->CalcTextSizeA(v_px, FLT_MAX, 0.f, value.c_str());
    const ImVec2 s_sz = regular->CalcTextSizeA(s_px, FLT_MAX, 0.f, sub.c_str());
    const float gap1 = 3.f * s, gap2 = 3.f * s;
    const float y0 = center_text_y(a.y + 3.f * s, b.y, t_sz.y + gap1 + v_sz.y + gap2 + s_sz.y);
    draw->AddText(bold, t_px, ImVec2(a.x + 14.f * s, y0), col(text_soft), title);
    draw_luminous_text(draw, bold, v_px, ImVec2(a.x + 14.f * s, std::round(y0 + t_sz.y + gap1)), value.c_str(), value_tint, 1.f, true);
    draw->AddText(regular, s_px, ImVec2(a.x + 14.f * s, std::round(y0 + t_sz.y + gap1 + v_sz.y + gap2)), col(muted), sub.c_str());
}

void result_rows(const Result& result, int& selected, const std::string& query_lower, int status_filter, bool by_checklist,
                 std::string& copied_toast, const ActivePalette& pal) {
    const float s = density;
    auto matches_filter = [&](const Field& f) {
        if (f.hidden) return false;
        if (status_filter == 1 && f.status != Status::Located) return false;
        if (status_filter == 2 && f.status != Status::Candidate) return false;
        if (status_filter == 3 && (f.status == Status::Located || f.status == Status::Candidate)) return false;
        if (query_lower.empty()) return true;
        const std::string hay = to_lower_ascii(f.name + " " + f.id + " " + f.group + " " + checklist_group(f) + " " + result.value_text(f) + " " + f.note);
        return hay.find(query_lower) != std::string::npos;
    };
    const bool show_details = selected >= 0 && static_cast<size_t>(selected) < result.fields.size() &&
        matches_filter(result.fields[static_cast<size_t>(selected)]);
    const float details = !show_details ? 0.f : std::min(205.f * s, ImGui::GetContentRegionAvail().y * 0.44f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##field_list", ImVec2(0, details ? -details - 10.f * s : 0));

    std::vector<std::string> groups;
    if (by_checklist) {
        for (const auto* cg : checklist_groups) groups.emplace_back(cg);
    } else {
        for (const auto& f : result.fields)
            if (!f.hidden && std::find(groups.begin(), groups.end(), f.group) == groups.end())
                groups.push_back(f.group);
    }

    size_t shown_total = 0;
    for (const auto& group : groups) {
        size_t group_count = 0;
        for (const auto& f : result.fields) {
            const std::string gname = by_checklist ? checklist_group(f) : f.group;
            if (gname == group && matches_filter(f)) ++group_count;
        }
        if (group_count == 0) continue;
        shown_total += group_count;

        const std::string hdr = group + "  (" + std::to_string(group_count) + ")##grp_" + group;
        if (!ImGui::CollapsingHeader(hdr.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) continue;
        if (ImGui::BeginTable(("##tbl_" + group).c_str(), 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn(tr("字段", "Field"), ImGuiTableColumnFlags_WidthStretch, 1.40f);
            ImGui::TableSetupColumn(tr("值", "Value"), ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn(tr("状态", "State"), ImGuiTableColumnFlags_WidthFixed, 106.f * s);
            for (size_t i = 0; i < result.fields.size(); ++i) {
                const auto& f = result.fields[i];
                const std::string gname = by_checklist ? checklist_group(f) : f.group;
                if (gname != group || !matches_filter(f)) continue;
                ImGui::PushID(static_cast<int>(i));
                ImGui::TableNextRow(0, 29.f * s);
                ImGui::TableSetColumnIndex(0);
                if (ImGui::Selectable(f.name.c_str(), selected == static_cast<int>(i), ImGuiSelectableFlags_SpanAllColumns))
                    selected = static_cast<int>(i);
                hint(diagnostic(f.note));

                ImGui::TableSetColumnIndex(1);
                const bool has_val = (f.status == Status::Located || f.status == Status::Candidate) && (f.value || !f.text.empty());
                const std::string val = has_val ? result.value_text(f) : "—";
                ImGui::PushFont(mono, 13.5f);
                ImGui::TextColored(has_val ? (f.status == Status::Located ? text : amber) : muted, "%s", val.c_str());
                ImGui::PopFont();

                ImGui::TableSetColumnIndex(2);
                const ImVec2 bp = ImGui::GetCursorScreenPos();
                const char* badge_txt = f.corroboration == CorroborationStatus::VerifiedStatic && has_val
                    ? (f.status == Status::Located ? tr("2x 定位", "2x Loc") : tr("2x 候选", "2x Cand"))
                    : field_status(f.status);
                const ImVec4 badge_col = status_color(f.status);
                const float badge_h = std::round((10.5f + 9.f) * s);
                const float badge_y = std::round(bp.y + (ImGui::GetTextLineHeight() - badge_h) * 0.5f);
                draw_pill_badge(ImGui::GetWindowDrawList(), ImVec2(bp.x, badge_y), badge_txt, badge_col, 10.5f, nullptr, 104.f * s);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::Dummy(ImVec2(0, 6.f * s));
    }

    if (shown_total == 0 && !result.fields.empty()) {
        ImGui::Dummy(ImVec2(0, 14.f * s));
        ImGui::TextColored(muted, "%s", tr("当前筛选条件下无匹配字段。", "No fields match the current filter."));
    }
    if (!result.recipes.empty() && query_lower.empty() && ImGui::CollapsingHeader(tr("解码与读取配方##recipes", "Decode & read recipes##recipes"), ImGuiTreeNodeFlags_DefaultOpen)) {
        for (const auto& r : result.recipes) {
            ImGui::TextColored(text_soft, "%s", r.name.c_str());
            ImGui::SameLine();
            ImGui::TextColored(status_color(r.status), "[%s]", field_status(r.status));
        }
    }
    if (result.fields.empty()) {
        ImGui::Dummy(ImVec2(0, 10.f * s));
        ImGui::TextWrapped(tr("%s 的提取方法尚未接入。", "Extraction for %s is not available yet."), result.region.c_str());
        ImGui::TextColored(muted, "%s", tr("本次已保存输入信息", "Input details were archived"));
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // Selected Field Glass Inspector Drawer
    if (details > 0.f && selected >= 0 && static_cast<size_t>(selected) < result.fields.size()) {
        const ImVec2 dp0 = ImGui::GetCursorScreenPos();
        const ImVec2 dp1(dp0.x + ImGui::GetContentRegionAvail().x, dp0.y + details);
        draw_glass_panel(ImGui::GetWindowDrawList(), dp0, dp1, 14.f * s, pal.card_elevated, pal.border_strong, true);

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::BeginChild("##field_inspector", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding);
        const auto& f = result.fields.at(static_cast<size_t>(selected));
        heading(f.name.c_str(), 14.5f, text);
        const bool has_val = (f.status == Status::Located || f.status == Status::Candidate) && (f.value || !f.text.empty());
        if (has_val) {
            ImGui::SameLine();
            ImGui::PushFont(mono, 14.f);
            ImGui::TextColored(f.status == Status::Located ? emerald : amber, "  %s", result.value_text(f).c_str());
            ImGui::PopFont();
            ImGui::SameLine();
            if (ImGui::SmallButton(tr("复制值", "Copy value"))) {
                ImGui::SetClipboardText(result.value_text(f).c_str());
                copied_toast = tr("已复制字段值", "Field value copied");
            }
        }

        ImGui::Dummy(ImVec2(0, 2.f * s));
        const ImVec2 row_p = ImGui::GetCursorScreenPos();
        float x_off = 0.f, w_tmp = 0.f;
        draw_pill_badge(ImGui::GetWindowDrawList(), ImVec2(row_p.x + x_off, row_p.y),
                        corroboration_key(f.corroboration).c_str(), corroboration_color(f.corroboration), 10.5f, &w_tmp);
        x_off += w_tmp + 6.f * s;
        const std::string layer_lbl = f.anchor_layer.empty() ? "unspecified" : f.anchor_layer;
        draw_pill_badge(ImGui::GetWindowDrawList(), ImVec2(row_p.x + x_off, row_p.y), layer_lbl.c_str(), text_soft, 10.5f, &w_tmp);
        ImGui::Dummy(ImVec2(0, 22.f * s));

        ImGui::TextColored(muted, "Static / Offline / Live: %s / %s / %s",
                           f.tri_state.static_state.empty() ? "not_recorded" : f.tri_state.static_state.c_str(),
                           f.tri_state.offline_state.empty() ? "not_recorded" : f.tri_state.offline_state.c_str(),
                           f.tri_state.live_state.empty() ? "not_recorded" : f.tri_state.live_state.c_str());
        if (f.previous && f.value) {
            const bool same = *f.previous == *f.value;
            ImGui::TextColored(same ? emerald : amber, "Baseline: %s -> %s (%s)",
                               hex(*f.previous).c_str(), hex(*f.value).c_str(), same ? "match" : "changed");
        }
        ImGui::TextWrapped("%s", diagnostic(f.note).c_str());
        if (!f.consumer.empty()) ImGui::TextColored(text_soft, "UN: %s", f.consumer.c_str());
        if (!f.evidence.empty() && ImGui::TreeNode(tr("证据指令##ev", "Disassembly evidence##ev"))) {
            ImGui::PushFont(mono, 12.5f);
            for (const auto& e : f.evidence)
                ImGui::TextWrapped("%s  %-22s  %s", hex(e.rva).c_str(), e.bytes.c_str(), e.instruction.c_str());
            ImGui::PopFont();
            ImGui::TreePop();
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }
}

void code_preview(const std::string& value, const char* id, const ActivePalette& pal) {
    ImGui::PushFont(mono, 13.5f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, pal.card_code);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
    ImGui::InputTextMultiline(id, const_cast<char*>(value.c_str()), value.size() + 1, ImVec2(-FLT_MIN, -FLT_MIN), ImGuiInputTextFlags_ReadOnly);
    ImGui::PopStyleColor(2);
    ImGui::PopFont();
}

bool view_tab(const char* label, bool selected) {
    const float s = density;
    const ImVec2 ts = bold->CalcTextSizeA(13.5f * s, FLT_MAX, 0.f, label);
    const ImVec2 sz(ts.x + 24.f * s, 30.f * s);
    const ImGuiID id = ImGui::GetID(label);
    const bool clicked = ImGui::InvisibleButton(label, sz);
    const bool hov = ImGui::IsItemHovered();
    const float t = animate_id(id, selected ? 1.f : hov ? 0.5f : 0.f, 16.f);
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    auto* draw = ImGui::GetWindowDrawList();
    if (selected || t > 0.02f) {
        draw->AddRectFilled(a, b, col(selected ? selected_fill : ImVec4(1, 1, 1, 0.05f * t)), 9.f * s);
        if (selected) {
            draw->AddRect(a, b, col(selected_border), 9.f * s, 0, 1.f);
            draw->AddRectFilled(ImVec2(a.x + 12.f * s, b.y - 2.5f * s), ImVec2(b.x - 12.f * s, b.y - 0.5f * s), col(accent), 2.f * s);
        }
    }
    draw_luminous_text(draw, bold, 13.5f * s, ImVec2(std::round(a.x + (sz.x - ts.x) * 0.5f), center_text_y(a.y, b.y, ts.y)),
                       label, selected ? text : lerp_col(muted, text, t), 1.f, selected);
    return clicked;
}

std::string short_path_label(const fs::path& p, const char* empty_fallback) {
    if (p.empty()) return empty_fallback;
    const auto full = utf8(p.wstring());
    if (full.size() <= 38) return full;
    size_t start = full.size() - 35;
    // Never slice inside a multi-byte UTF-8 sequence (continuation bytes are 10xxxxxx).
    while (start < full.size() && (static_cast<unsigned char>(full[start]) & 0xC0u) == 0x80u) {
        ++start;
    }
    return "…" + full.substr(start);
}

void draw_assets_workspace(App& app, const ViewState& state, const ActivePalette& pal, HWND window, ImVec2 origin, ImVec2 size, float x, float width) {
    const float s = density;
    auto* draw = ImGui::GetWindowDrawList();
    const auto& report = state.asset_report;

    static std::weak_ptr<const AssetScanReport> last_report;
    static std::unordered_set<std::string> selected_heroes;
    static std::unordered_set<std::string> selected_maps;
    static char hero_search[96]{};
    static char map_search[96]{};
    static bool heroes_new_only{false};
    static bool maps_new_only{false};
    static bool overwrite_existing{false};

    const bool report_changed = last_report.owner_before(report) || report.owner_before(last_report);
    if (report_changed) {
        last_report = report;
        selected_heroes.clear();
        selected_maps.clear();
        if (report && report->ok) {
            for (const auto& h : report->heroes) if (h.is_new) selected_heroes.insert(h.slug);
            for (const auto& m : report->maps) if (m.is_new) selected_maps.insert(m.hex_id);
        }
    } else if (!report || !report->ok) {
        selected_heroes.clear();
        selected_maps.clear();
    }

    // Header
    ImGui::SetCursorPos(ImVec2(x, (header_height + 16.f) * s));
    heading(tr("本地静态资产提取（Heroes / Ability Icons / Maps）", "Local Static Asset Sync (Heroes / Ability Icons / Maps)"), 19.f, text);

    // KPI Strip
    const float kpi_y = origin.y + (header_height + 48.f) * s;
    const float kpi_h = 68.f * s, kpi_gap = 12.f * s;
    const float kpi_w = (width - kpi_gap * 3.f) * 0.25f;
    const std::string build_val = report && report->build_version ? std::to_string(report->build_version) : "—";
    const std::string build_sub = report && !report->client_version.empty() ? report->client_version : tr("点击扫描检测客户端", "Click Scan to detect");
    const std::string hero_val = report && report->ok ? (std::to_string(report->hero_new_count) + " / " + std::to_string(report->hero_total)) : "—";
    const std::string map_val = report && report->ok ? (std::to_string(report->map_new_count) + " / " + std::to_string(report->map_total)) : "—";
    const std::string crypto_val = !report ? "—"
        : report->crypto_status == "built-in" ? tr("内置支持", "Built-in")
        : report->crypto_status == "override" ? tr("PE 密钥覆盖", "PE Override")
        : report->crypto_status == "unsupported-build" ? tr("需 Day-0 密钥", "Needs Override")
        : report->crypto_status == "invalid-override" ? tr("覆盖文件无效", "Invalid Override")
        : report->crypto_status == "invalid-keyring" ? tr("Keyring 无效", "Invalid Keyring")
        : tr("异常", "Error");
    const ImVec4 crypto_col = !report ? muted
        : report->crypto_status == "built-in" ? emerald
        : report->crypto_status == "override" ? amber : accent;

    draw_kpi_card(draw, ImVec2(origin.x + x, kpi_y), ImVec2(origin.x + x + kpi_w, kpi_y + kpi_h),
                  tr("客户端构建", "CLIENT BUILD"), build_val, build_sub, text, text_soft, pal);
    draw_kpi_card(draw, ImVec2(origin.x + x + (kpi_w + kpi_gap), kpi_y), ImVec2(origin.x + x + kpi_w * 2.f + kpi_gap, kpi_y + kpi_h),
                  tr("英雄缺项 / 总数", "HEROES NEW / TOTAL"), hero_val,
                  tr("头像 + 技能图标 + 脚手架", "Avatars + abilities + scaffold"), report && report->hero_new_count > 0 ? amber : emerald, accent, pal);
    draw_kpi_card(draw, ImVec2(origin.x + x + (kpi_w + kpi_gap) * 2.f, kpi_y), ImVec2(origin.x + x + kpi_w * 3.f + kpi_gap * 2.f, kpi_y + kpi_h),
                  tr("地图缺项 / 总数", "MAPS NEW / TOTAL"), map_val,
                  tr("MSTU LOS 碰撞 .tri", "MSTU LOS collision .tri"), report && report->map_new_count > 0 ? amber : emerald, emerald, pal);
    const std::string crypto_sub = (report && report->crypto_status == "invalid-keyring" && !state.extra_keyring_path.empty())
        ? utf8(state.extra_keyring_path.filename().wstring())
        : (state.cmf_override_path.empty() ? std::string(tr("未加载外部覆盖", "No override file")) : utf8(state.cmf_override_path.filename().wstring()));
    draw_kpi_card(draw, ImVec2(origin.x + x + (kpi_w + kpi_gap) * 3.f, kpi_y), ImVec2(origin.x + x + width, kpi_y + kpi_h),
                  tr("CMF 密钥状态", "CMF CRYPTO"), crypto_val, crypto_sub,
                  crypto_col, crypto_col, pal);

    // Progress Bar when Busy
    if (state.busy) {
        const float py = kpi_y + kpi_h + 6.f * s;
        const ImVec2 p0(origin.x + x, py), p1(origin.x + x + width, py + 3.5f * s);
        draw->AddRectFilled(p0, p1, col(ImVec4(1, 1, 1, 0.08f)), 2.f * s);
        const float fill_w = width * std::clamp(state.progress, 0.04f, 1.f);
        add_rounded_gradient_v(draw, p0, ImVec2(p0.x + fill_w, p1.y), col(accent_hover), col(accent), 2.f * s);
    }

    // Config Glass Card (paths + scan button)
    const float cfg_y = (header_height + 130.f) * s;
    const float cfg_h = 92.f * s;
    const ImVec2 cp0(origin.x + x, origin.y + cfg_y);
    const ImVec2 cp1(cp0.x + width, cp0.y + cfg_h);
    draw_glass_panel(draw, cp0, cp1, 14.f * s, pal.card, pal.border_strong, true);

    ImGui::SetCursorPos(ImVec2(x, cfg_y));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##asset_cfg", ImVec2(width, cfg_h), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::BeginDisabled(state.busy);

    const float avail = ImGui::GetContentRegionAvail().x;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float scan_w = 128.f * s;
    const float path_w = std::max(120.f * s, (avail - scan_w - spacing * 2.f) * 0.5f);

    if (glass_button((std::string(tr("OW 客户端: ", "OW Client: ")) + short_path_label(state.ow_client_dir, tr("未选择", "Select…")) + "###ow_dir").c_str(),
                     ImVec2(path_w, 30.f * s), pal, ButtonStyle::Neutral, true)) {
        if (auto p = choose_folder(window, tr("选择本地 Overwatch 安装目录", "Choose local Overwatch installation folder"), state.ow_client_dir); !p.empty())
            app.set_ow_client_dir(p);
    }
    hint(utf8(state.ow_client_dir.wstring()));
    ImGui::SameLine();
    if (glass_button((std::string(tr("UN 资产目录: ", "UN Assets: ")) + short_path_label(state.un_assets_dir, tr("未选择", "Select…")) + "###assets_dir").c_str(),
                     ImVec2(path_w, 30.f * s), pal, ButtonStyle::Neutral, true)) {
        if (auto p = choose_folder(window, tr("选择 UN assets 目录", "Choose UN assets directory"), state.un_assets_dir); !p.empty())
            app.set_un_assets_dir(p);
    }
    hint(utf8(state.un_assets_dir.wstring()));
    ImGui::SameLine();
    if (glass_button(tr("扫描差异##asset_scan", "Scan Diff##asset_scan"), ImVec2(scan_w, 30.f * s), pal, ButtonStyle::Primary, true)) {
        app.scan_assets();
    }

    // Row 2: CMF override + Extra keyring + Import from PE + Overwrite toggle
    const bool cmf_set = !state.cmf_override_path.empty();
    const bool cmf_missing = cmf_set && !cached_file_exists(state.cmf_override_path);
    const bool kr_set = !state.extra_keyring_path.empty();
    const bool kr_missing = kr_set && !cached_file_exists(state.extra_keyring_path);
    const bool has_pe_cmf = state.result && state.result->cmf.valid;
    const char* ow_chk_lbl = tr("覆盖已有文件", "Overwrite existing");
    const char* pe_cmf_lbl = tr("从当前 PE 导出 CMF##pe_cmf", "Export PE CMF##pe_cmf");
    const float ow_chk_w = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(ow_chk_lbl).x + 2.f * s;
    const float export_w = has_pe_cmf ? (ImGui::CalcTextSize(pe_cmf_lbl, visible_text_end(pe_cmf_lbl)).x + 22.f * s) : 0.f;
    const float clr_w = 26.f * s;
    const float clr_gap = 4.f * s;
    const float reserved = ow_chk_w + (has_pe_cmf ? (export_w + spacing) : 0.f) +
        (cmf_set ? (clr_gap + clr_w) : 0.f) + (kr_set ? (clr_gap + clr_w) : 0.f) + spacing * 2.f;
    const float rem = std::max(160.f * s, avail - reserved);
    const float cmf_btn_w = std::max(80.f * s, rem * 0.55f);
    const float kr_btn_w = std::max(72.f * s, rem - cmf_btn_w);

    const std::string cmf_lbl = std::string(tr("CMF 覆盖: ", "CMF Override: ")) +
        (cmf_missing ? tr("(文件缺失) ", "(missing) ") : "") +
        short_path_label(state.cmf_override_path, tr("自动/内置", "Built-in")) + "###cmf_file";
    if (glass_button(cmf_lbl.c_str(), ImVec2(cmf_btn_w, 28.f * s), pal, cmf_missing ? ButtonStyle::OutlineAccent : ButtonStyle::Neutral, true)) {
        static constexpr COMDLG_FILTERSPEC kCmfFilters[]{
            {L"CMF Override JSON (*.json)", L"*.json"},
            {L"All files (*.*)", L"*.*"},
        };
        if (auto p = choose_filtered_file(window, kCmfFilters, tr("选择 cmf_override.json", "Select cmf_override.json"), preferred_output_dir(state, true)); !p.empty())
            app.set_cmf_override_path(p);
    }
    hint(cmf_missing ? (std::string(tr("文件不存在：", "File not found: ")) + utf8(state.cmf_override_path.wstring()))
         : !cmf_set ? tr("Day-0 新版本可加载由 PE 分析导出的 cmf_override.json", "Load PE-exported cmf_override.json for Day-0 builds")
         : utf8(state.cmf_override_path.wstring()));
    if (cmf_set) {
        ImGui::SameLine(0, clr_gap);
        if (glass_button("×##clr_cmf", ImVec2(clr_w, 28.f * s), pal, ButtonStyle::Neutral, true)) {
            app.set_cmf_override_path({});
        }
        hint(tr("清除 CMF 覆盖（恢复内置）", "Clear CMF override (use built-in)"));
    }
    ImGui::SameLine();
    const std::string kr_lbl = std::string(tr("Keyring: ", "Keyring: ")) +
        (kr_missing ? tr("(文件缺失) ", "(missing) ") : "") +
        short_path_label(state.extra_keyring_path, tr("无额外密钥", "None")) + "###kr_file";
    if (glass_button(kr_lbl.c_str(), ImVec2(kr_btn_w, 28.f * s), pal, kr_missing ? ButtonStyle::OutlineAccent : ButtonStyle::Neutral, true)) {
        static constexpr COMDLG_FILTERSPEC kKeyringFilters[]{
            {L"Keyring text (*.txt;*.keyring)", L"*.txt;*.keyring"},
            {L"All files (*.*)", L"*.*"},
        };
        if (auto p = choose_filtered_file(window, kKeyringFilters, tr("选择额外 TACT Keyring 文件", "Select extra TACT keyring file"), preferred_output_dir(state, true)); !p.empty())
            app.set_extra_keyring_path(p);
    }
    hint(kr_missing ? (std::string(tr("文件不存在：", "File not found: ")) + utf8(state.extra_keyring_path.wstring()))
         : !kr_set ? tr("可选：追加额外 TACT Keyring 文本文件", "Optional: load extra TACT keyring text file")
         : utf8(state.extra_keyring_path.wstring()));
    if (kr_set) {
        ImGui::SameLine(0, clr_gap);
        if (glass_button("×##clr_kr", ImVec2(clr_w, 28.f * s), pal, ButtonStyle::Neutral, true)) {
            app.set_extra_keyring_path({});
        }
        hint(tr("清除额外 Keyring", "Clear extra keyring"));
    }
    if (has_pe_cmf) {
        ImGui::SameLine();
        if (glass_button(pe_cmf_lbl, ImVec2(export_w, 28.f * s), pal, ButtonStyle::OutlineAccent, true)) {
            app.export_cmf_override_from_result();
        }
    }
    ImGui::SameLine();
    ImGui::Checkbox(ow_chk_lbl, &overwrite_existing);

    ImGui::EndDisabled();
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // Main Diff Workspace Area
    const float body_y = cfg_y + cfg_h + 12.f * s;
    const float body_h = size.y - body_y - 62.f * s;

    if (!report || !report->ok) {
        const ImVec2 hp0(origin.x + x, origin.y + body_y);
        const ImVec2 hp1(hp0.x + width, hp0.y + body_h);
        draw_glass_panel(draw, hp0, hp1, 16.f * s, pal.card, pal.border_strong, true);
        ImGui::SetCursorPos(ImVec2(x + 28.f * s, body_y + 28.f * s));
        if (report && !report->ok) {
            heading(tr("无法打开本地 Overwatch CASC", "Unable to open local Overwatch CASC"), 17.f, accent);
            ImGui::SetCursorPosX(x + 28.f * s);
            ImGui::PushTextWrapPos(x + width - 28.f * s);
            ImGui::TextColored(text_soft, "%s", report->error.c_str());
            if (report->crypto_status == "unsupported-build") {
                ImGui::Dummy(ImVec2(0, 8.f * s));
                ImGui::SetCursorPosX(x + 28.f * s);
                ImGui::TextColored(amber, "%s", tr("提示：请先在「偏移分析」页连接 DMA 导出当日 PE 或载入脱壳 PE，系统会自动生成 cmf_override.json 并回填此处，无需等待 OWLib 上游更新。",
                                                   "Tip: Dump or analyze today's unpacked Overwatch PE in the Offsets tab to auto-generate cmf_override.json—no need to wait for upstream OWLib."));
            }
            ImGui::PopTextWrapPos();
        } else {
            heading(tr("点击上方「扫描差异」检测新增英雄与地图", "Click Scan Diff above to detect new heroes & maps"), 17.f, text);
            ImGui::SetCursorPosX(x + 28.f * s);
            ImGui::TextColored(text_soft, "%s", tr("• 英雄：提取 256×256 UI/Overlay 头像 + 全部技能/专长 PNG + GameData/AbilityIcons C++ 脚手架\n• 地图：直接从 CASC .00C MSTU 编译 Embree LOS 碰撞 .tri（无需 Python 或中间文件）",
                                                   "- Heroes: 256x256 UI/Overlay avatars + all ability/perk PNGs + GameData/AbilityIcons C++ scaffold\n- Maps: direct in-memory CASC .00C MSTU -> Embree LOS .tri (zero Python or temp staging)"));
        }
    } else {
        const float gap = 14.f * s;
        const float left_w = width * 0.50f - gap * 0.5f;
        const float right_w = width - left_w - gap;

        // Left Panel: Heroes
        const ImVec2 lp0(origin.x + x, origin.y + body_y);
        const ImVec2 lp1(lp0.x + left_w, lp0.y + body_h);
        draw_glass_panel(draw, lp0, lp1, 16.f * s, pal.card, pal.border_strong, true);
        ImGui::SetCursorPos(ImVec2(x, body_y));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::BeginChild("##hero_diff_panel", ImVec2(left_w, body_h), ImGuiChildFlags_AlwaysUseWindowPadding);
        heading(tr("英雄与技能图标", "Heroes & Ability Icons"), 15.f, text);
        ImGui::SetNextItemWidth(std::max(110.f * s, ImGui::GetContentRegionAvail().x - 196.f * s));
        ImGui::InputTextWithHint("##h_search", tr("搜索英雄名 / slug…", "Search hero / slug…"), hero_search, sizeof(hero_search));
        ImGui::SameLine();
        ImGui::Checkbox(tr("仅缺项##h_new", "New##h_new"), &heroes_new_only);
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("全选缺项##h_sel", "Sel New##h_sel"))) {
            selected_heroes.clear();
            for (const auto& h : report->heroes) if (h.is_new) selected_heroes.insert(h.slug);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("清空##h_clr", "Clear##h_clr"))) selected_heroes.clear();

        const std::string hq = to_lower_ascii(hero_search);
        if (ImGui::BeginTable("##tbl_heroes", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp, ImVec2(0, 0))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("##chk", ImGuiTableColumnFlags_WidthFixed, 28.f * s);
            ImGui::TableSetupColumn(tr("英雄", "Hero"), ImGuiTableColumnFlags_WidthStretch, 1.35f);
            ImGui::TableSetupColumn("ID / Slug", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn(tr("状态", "State"), ImGuiTableColumnFlags_WidthFixed, 96.f * s);
            ImGui::TableHeadersRow();
            for (size_t i = 0; i < report->heroes.size(); ++i) {
                const auto& h = report->heroes[i];
                if (heroes_new_only && !h.is_new) continue;
                if (!hq.empty()) {
                    const auto hay = to_lower_ascii(h.name + " " + h.zh_name + " " + h.slug + " " + h.hero_low_hex);
                    if (hay.find(hq) == std::string::npos) continue;
                }
                ImGui::PushID(static_cast<int>(i));
                ImGui::TableNextRow(0, 28.f * s);
                ImGui::TableSetColumnIndex(0);
                bool checked = selected_heroes.contains(h.slug);
                if (ImGui::Checkbox("##hc", &checked)) {
                    if (checked) selected_heroes.insert(h.slug); else selected_heroes.erase(h.slug);
                }
                ImGui::TableSetColumnIndex(1);
                const std::string label = h.zh_name.empty() ? h.name : (h.name + " · " + h.zh_name);
                ImGui::TextColored(h.is_new ? text : text_soft, "%s", label.c_str());
                ImGui::TableSetColumnIndex(2);
                ImGui::PushFont(mono, 12.5f);
                ImGui::TextColored(muted, "%s  %s", h.hero_low_hex.c_str(), h.slug.c_str());
                ImGui::PopFont();
                ImGui::TableSetColumnIndex(3);
                const std::string st = (!h.has_avatar || !h.has_overlay) ? tr("缺头像", "No Avatar")
                    : h.ability_missing > 0 ? (std::string(tr("缺 ", "Miss ")) + std::to_string(h.ability_missing) + tr(" 技能", " abil"))
                    : tr("完整", "Complete");
                const ImVec4 sc = (!h.has_avatar || !h.has_overlay) ? accent : (h.ability_missing > 0 ? amber : emerald);
                ImGui::TextColored(sc, "%s", st.c_str());
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        // Right Panel: Maps
        const float rx = x + left_w + gap;
        const ImVec2 rp0(origin.x + rx, origin.y + body_y);
        const ImVec2 rp1(rp0.x + right_w, rp0.y + body_h);
        draw_glass_panel(draw, rp0, rp1, 16.f * s, pal.card, pal.border_strong, true);
        ImGui::SetCursorPos(ImVec2(rx, body_y));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::BeginChild("##map_diff_panel", ImVec2(right_w, body_h), ImGuiChildFlags_AlwaysUseWindowPadding);
        heading(tr("地图碰撞网格 (.tri)", "Map Collision Meshes (.tri)"), 15.f, text);
        ImGui::SetNextItemWidth(std::max(110.f * s, ImGui::GetContentRegionAvail().x - 196.f * s));
        ImGui::InputTextWithHint("##m_search", tr("搜索地图名 / HEX4…", "Search map / HEX4…"), map_search, sizeof(map_search));
        ImGui::SameLine();
        ImGui::Checkbox(tr("仅新增##m_new", "New##m_new"), &maps_new_only);
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("全选新增##m_sel", "Sel New##m_sel"))) {
            selected_maps.clear();
            for (const auto& m : report->maps) if (m.is_new) selected_maps.insert(m.hex_id);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("清空##m_clr", "Clear##m_clr"))) selected_maps.clear();

        const std::string mq = to_lower_ascii(map_search);
        if (ImGui::BeginTable("##tbl_maps", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp, ImVec2(0, 0))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("##mchk", ImGuiTableColumnFlags_WidthFixed, 28.f * s);
            ImGui::TableSetupColumn("HEX", ImGuiTableColumnFlags_WidthFixed, 54.f * s);
            ImGui::TableSetupColumn(tr("地图", "Map"), ImGuiTableColumnFlags_WidthStretch, 1.5f);
            ImGui::TableSetupColumn(tr("状态", "State"), ImGuiTableColumnFlags_WidthFixed, 72.f * s);
            ImGui::TableHeadersRow();
            for (size_t i = 0; i < report->maps.size(); ++i) {
                const auto& m = report->maps[i];
                if (maps_new_only && !m.is_new) continue;
                if (!mq.empty()) {
                    const auto hay = to_lower_ascii(m.hex_id + " " + m.name + " " + m.mode + " " + m.tri_filename);
                    if (hay.find(mq) == std::string::npos) continue;
                }
                ImGui::PushID(static_cast<int>(i));
                ImGui::TableNextRow(0, 28.f * s);
                ImGui::TableSetColumnIndex(0);
                bool checked = selected_maps.contains(m.hex_id);
                if (ImGui::Checkbox("##mc", &checked)) {
                    if (checked) selected_maps.insert(m.hex_id); else selected_maps.erase(m.hex_id);
                }
                ImGui::TableSetColumnIndex(1);
                ImGui::PushFont(mono, 12.5f);
                ImGui::TextColored(m.is_new ? amber : muted, "%s", m.hex_id.c_str());
                ImGui::PopFont();
                ImGui::TableSetColumnIndex(2);
                ImGui::TextColored(m.is_new ? text : text_soft, "%s", m.name.c_str());
                hint(m.tri_filename + " (" + m.mode + ")");
                ImGui::TableSetColumnIndex(3);
                ImGui::TextColored(m.is_new ? accent : emerald, "%s", m.is_new ? tr("缺失", "Missing") : tr("已存在", "Ready"));
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    // Bottom Action Bar
    ImGui::SetCursorPos(ImVec2(x, size.y - 48.f * s));
    const bool has_ok_report = report && report->ok;
    ImGui::BeginDisabled(state.busy || !has_ok_report);
    if (glass_button(tr("一键提取全部新增##sync_new", "Sync All New##sync_new"), ImVec2(148.f * s, 32.f * s), pal, ButtonStyle::Primary)) {
        AssetSyncRequest req;
        req.heroes_filter = "new";
        req.maps_filter = "new";
        req.overwrite = overwrite_existing;
        app.sync_assets(std::move(req));
    }
    ImGui::SameLine();
    const bool any_selected = !selected_heroes.empty() || !selected_maps.empty();
    ImGui::BeginDisabled(!any_selected);
    const std::string sel_btn = std::string(tr("提取所选 (", "Sync Selected (")) +
        std::to_string(selected_heroes.size()) + "H / " + std::to_string(selected_maps.size()) + "M)##sync_sel";
    if (glass_button(sel_btn.c_str(), ImVec2(168.f * s, 32.f * s), pal, ButtonStyle::OutlineAccent)) {
        auto join_set = [](const std::unordered_set<std::string>& items) -> std::string {
            if (items.empty()) return "none";
            std::string joined;
            for (const auto& item : items) {
                if (!joined.empty()) joined.push_back(',');
                joined += item;
            }
            return joined;
        };
        AssetSyncRequest req;
        req.heroes_filter = join_set(selected_heroes);
        req.maps_filter = join_set(selected_maps);
        req.overwrite = overwrite_existing;
        app.sync_assets(std::move(req));
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();

    if (!state.last_scaffold_hpp.empty() && cached_file_exists(state.last_scaffold_hpp)) {
        ImGui::SameLine();
        if (glass_button(tr("打开脚手架 .hpp##open_scaf", "Open Scaffold .hpp##open_scaf"), ImVec2(144.f * s, 32.f * s), pal, ButtonStyle::OutlineGreen)) {
            ShellExecuteW(window, L"open", state.last_scaffold_hpp.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        hint(utf8(state.last_scaffold_hpp.wstring()));
    }
    if (!state.un_assets_dir.empty() && cached_dir_exists(state.un_assets_dir)) {
        ImGui::SameLine();
        if (glass_button(tr("打开资产目录##open_assets", "Open Assets##open_assets"), ImVec2(114.f * s, 32.f * s), pal, ButtonStyle::Neutral)) {
            ShellExecuteW(window, L"open", state.un_assets_dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }
}
} // namespace

void release_ui_assets() {
    if (brand_logo) { brand_logo->Release(); brand_logo = nullptr; }
    anim_hover.clear();
}

void load_ui_assets(void* graphics, const fs::path& runtime) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> factory; ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame; ComPtr<IWICFormatConverter> converter;
    const auto path = runtime / L"assets/unleashed-logo.png";
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        throw std::runtime_error("Cannot load UN logo: " + utf8(path.wstring()));
    UINT width{}, height{}; converter->GetSize(&width, &height);
    if (!width || !height || width > 4096 || height > 4096) throw std::runtime_error("UN logo dimensions are invalid");
    Bytes pixels(static_cast<size_t>(width) * height * 4);
    if (FAILED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels.size()), pixels.data())))
        throw std::runtime_error("Cannot decode UN logo");
    D3D11_TEXTURE2D_DESC desc{}; desc.Width = width; desc.Height = height; desc.MipLevels = 1; desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc.Count = 1; desc.Usage = D3D11_USAGE_IMMUTABLE; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{pixels.data(), width * 4, 0}; ComPtr<ID3D11Texture2D> texture;
    auto* device = static_cast<ID3D11Device*>(graphics);
    if (FAILED(device->CreateTexture2D(&desc, &data, &texture)) || FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, &brand_logo)))
        throw std::runtime_error("Cannot create UN logo texture");
}

void initialize_theme(float scale) {
    density = scale;
    auto& io = ImGui::GetIO(); io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard; io.IniFilename = nullptr;
    io.Fonts->Clear();
    ImFontConfig primary_cfg;
    primary_cfg.OversampleH = 3;
    primary_cfg.OversampleV = 2;
    primary_cfg.PixelSnapH = false;
    primary_cfg.RasterizerMultiply = 1.18f;
    wchar_t win_dir_buf[MAX_PATH]{};
    const UINT win_dir_len = GetWindowsDirectoryW(win_dir_buf, MAX_PATH);
    const fs::path fonts_dir = (win_dir_len > 0 && win_dir_len < MAX_PATH ? fs::path(win_dir_buf) : fs::path(L"C:\\Windows")) / L"Fonts";
    const auto font = [&](const wchar_t* name, const wchar_t* cjk_name, float px = 15.f) {
        std::error_code font_ec;
        const auto primary_path = utf8((fonts_dir / name).wstring());
        auto* face = fs::exists(fonts_dir / name, font_ec) ? io.Fonts->AddFontFromFileTTF(primary_path.c_str(), px, &primary_cfg) : nullptr;
        if (face) {
            ImFontConfig merge = primary_cfg;
            merge.MergeMode = true;
            merge.GlyphOffset.y = -1.2f;
            const fs::path cjk_full = fs::exists(fonts_dir / cjk_name, font_ec) ? (fonts_dir / cjk_name) : (fonts_dir / L"msyh.ttc");
            if (fs::exists(cjk_full, font_ec)) {
                const auto cjk_utf8 = utf8(cjk_full.wstring());
                io.Fonts->AddFontFromFileTTF(cjk_utf8.c_str(), px, &merge, io.Fonts->GetGlyphRangesChineseFull());
            }
        }
        return face;
    };
    regular = font(L"segoeui.ttf", L"msyh.ttc", 15.f);
    bold = font(L"segoeuib.ttf", L"msyhbd.ttc", 15.f);
    mono = font(L"consola.ttf", L"msyh.ttc", 15.f);
    brand_font = font(L"segoeuib.ttf", L"msyhbd.ttc", 22.f);
    if (!regular) regular = io.Fonts->AddFontDefault();
    if (!bold) bold = regular;
    if (!mono) mono = regular;
    if (!brand_font) brand_font = bold;
    io.FontDefault = regular;

    ImGui::StyleColorsDark();
    auto& style = ImGui::GetStyle();
    style.WindowRounding = 0.f; style.ChildRounding = 14.f; style.FrameRounding = 10.f;
    style.PopupRounding = 12.f; style.ScrollbarRounding = 8.f; style.GrabRounding = 8.f; style.TabRounding = 10.f;
    style.WindowPadding = ImVec2(14, 12); style.FramePadding = ImVec2(11, 7);
    style.ItemSpacing = ImVec2(8, 7); style.CellPadding = ImVec2(8, 5);
    style.WindowBorderSize = 0.f; style.ChildBorderSize = 0.f; style.FrameBorderSize = 1.f; style.PopupBorderSize = 1.f;
    style.ScrollbarSize = 7.f;

    auto& c = style.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = ImVec4(15.f / 255.f, 16.f / 255.f, 20.f / 255.f, 0.96f);
    c[ImGuiCol_Text] = text; c[ImGuiCol_TextDisabled] = muted;
    c[ImGuiCol_Border] = ImVec4(border_rgb.x, border_rgb.y, border_rgb.z, 0.16f);
    c[ImGuiCol_FrameBg] = ImVec4(base_code_rgb.x, base_code_rgb.y, base_code_rgb.z, 0.52f);
    c[ImGuiCol_FrameBgHovered] = hover; c[ImGuiCol_FrameBgActive] = active_bg;
    c[ImGuiCol_Button] = control; c[ImGuiCol_ButtonHovered] = hover; c[ImGuiCol_ButtonActive] = selected_fill;
    c[ImGuiCol_Header] = ImVec4(26.f / 255.f, 28.f / 255.f, 34.f / 255.f, 0.44f);
    c[ImGuiCol_HeaderHovered] = ImVec4(38.f / 255.f, 40.f / 255.f, 48.f / 255.f, 0.62f);
    c[ImGuiCol_HeaderActive] = selected_fill;
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1.f, 1.f, 1.f, 0.022f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(1.f, 1.f, 1.f, 0.18f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1.f, 1.f, 1.f, 0.34f);
    c[ImGuiCol_ScrollbarGrabActive] = accent;
    c[ImGuiCol_CheckMark] = accent; c[ImGuiCol_SliderGrab] = accent; c[ImGuiCol_NavCursor] = focus;
    c[ImGuiCol_TextSelectedBg] = ImVec4(accent.x, accent.y, accent.z, 0.38f);

    style.ScaleAllSizes(scale); style.FontSizeBase = 15.f; style.FontScaleDpi = scale;
}

void draw_ui(App& app, void* handle) {
    const auto state = app.view();
    const auto pal = active_palette(state);
    const auto window = static_cast<HWND>(handle);
    const float s = density;
    language = state.language;
    const auto* viewport = ImGui::GetMainViewport();
    const auto size = viewport->WorkSize;
    const auto origin = viewport->WorkPos;

    ImGui::SetNextWindowPos(origin);
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("Unleashed Dumper", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar();

    chrome(app, state, pal, window, size);

    if (!state.busy && !ImGui::GetIO().WantTextInput && !ImGui::GetIO().WantCaptureKeyboard && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_O)) {
            if (auto path = choose_file(window, preferred_output_dir(state, true)); !path.empty()) app.open(path);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_F5)) app.run();
    }

    sidebar_view(app, state, pal, window, size);

    static std::weak_ptr<const Result> last_result;
    static int selected = -1, view = 0, status_filter = 0;
    static bool bbcode{}, by_checklist{};
    static char search_buf[128]{};
    static Language last_language = Language::Chinese;
    static std::string post, engineering, header_code, json_dump, copied;

    const auto& result = state.result;
    const bool result_changed = last_result.owner_before(result) || result.owner_before(last_result);
    if (result_changed || last_language != language) {
        last_result = result; last_language = language; selected = -1;
        post = result ? forum_text(*result, bbcode) : "";
        engineering = result ? engineering_text(*result, language) : "";
        header_code = result ? reference_header(*result) : "";
        json_dump = result ? result_json(*result) : "";
        copied.clear();
    }

    const float x = (sidebar_width + 20.f) * s;
    const float width = size.x - x - 20.f * s;
    auto* draw = ImGui::GetWindowDrawList();

    if (state.active_workspace == 1) {
        draw_assets_workspace(app, state, pal, window, origin, size, x, width);
        ImGui::End();
        return;
    }

    // Workspace Header & KPI Strip (clean, no redundant subtext or banners)
    ImGui::SetCursorPos(ImVec2(x, (header_height + 16.f) * s));
    if (result) {
        heading((result->region + "   /   " + result_version(*result)).c_str(), 20.f, text);

        const size_t methods = static_cast<size_t>(std::count_if(result->recipes.begin(), result->recipes.end(),
            [](const Recipe& recipe) { return (recipe.status == Status::Located || recipe.status == Status::Candidate) && !recipe.body.empty(); }));
        const size_t verified_static = static_cast<size_t>(std::count_if(result->fields.begin(), result->fields.end(),
            [](const Field& f) { return !f.hidden && f.corroboration == CorroborationStatus::VerifiedStatic; }));
        const size_t candidates = result->candidate_count();
        const uint64_t missing_code = result->code_total > result->code_valid ? result->code_total - result->code_valid : 0;

        const float kpi_y = origin.y + (header_height + 48.f) * s;
        const float kpi_h = 74.f * s, kpi_gap = 12.f * s;
        const float kpi_w = (width - kpi_gap * 3.f) * 0.25f;
        draw_kpi_card(draw, ImVec2(origin.x + x, kpi_y), ImVec2(origin.x + x + kpi_w, kpi_y + kpi_h),
                      tr("已定位字段", "LOCATED"), std::to_string(result->located_count()),
                      tr("可导出常量", "Export-ready"), emerald, emerald, pal);
        draw_kpi_card(draw, ImVec2(origin.x + x + (kpi_w + kpi_gap), kpi_y), ImVec2(origin.x + x + kpi_w * 2.f + kpi_gap, kpi_y + kpi_h),
                      tr("静态候选", "CANDIDATES"), std::to_string(candidates),
                      tr("待实机核对", "Pending live check"), text, amber, pal);
        draw_kpi_card(draw, ImVec2(origin.x + x + (kpi_w + kpi_gap) * 2.f, kpi_y), ImVec2(origin.x + x + kpi_w * 3.f + kpi_gap * 2.f, kpi_y + kpi_h),
                      tr("双源交叉佐证", "CORROBORATED"), std::to_string(verified_static),
                      tr("静态互证通过", "Verified static"), text, accent, pal);
        draw_kpi_card(draw, ImVec2(origin.x + x + (kpi_w + kpi_gap) * 3.f, kpi_y), ImVec2(origin.x + x + width, kpi_y + kpi_h),
                      tr("代码与配方", "COVERAGE"),
                      missing_code == 0 && result->code_total ? "100%" : (std::to_string(missing_code) + "B gap"),
                      std::to_string(methods) + "/" + std::to_string(result->recipes.size()) + tr(" 解码配方", " recipes"),
                      missing_code == 0 && result->code_total ? text : accent,
                      missing_code == 0 && result->code_total ? text_soft : accent, pal);
    } else {
        heading(tr("工作台", "Workspace"), 20.f, text);
    }

    // Animated Progress Bar when Busy (UN Crimson)
    if (state.busy) {
        const float py = origin.y + (result ? (header_height + 128.f) : (header_height + 50.f)) * s;
        const ImVec2 p0(origin.x + x, py), p1(origin.x + x + width, py + 3.5f * s);
        draw->AddRectFilled(p0, p1, col(ImVec4(1, 1, 1, 0.08f)), 2.f * s);
        const float fill_w = width * std::clamp(state.progress, 0.04f, 1.f);
        add_rounded_gradient_v(draw, p0, ImVec2(p0.x + fill_w, p1.y), col(accent_hover), col(accent), 2.f * s);
    }

    const float body_y = (result ? (header_height + 136.f) : (header_height + 58.f)) * s;
    const float body_h = size.y - body_y - (result ? 62.f : 22.f) * s;
    ImGui::SetCursorPos(ImVec2(x, body_y));

    if (!result) {
        // Minimal, Stay Cool workflow panel — concise steps only, zero duplicate buttons or verbose spec cards
        const ImVec2 hp0(origin.x + x, origin.y + body_y);
        const ImVec2 hp1(hp0.x + width, hp0.y + body_h);
        draw_glass_panel(draw, hp0, hp1, 16.f * s, pal.card, pal.border_strong, true);

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::BeginChild("##welcome_hero", ImVec2(width, body_h));
        const float pad_x = 38.f * s;
        const float start_y = std::max(36.f * s, body_h * 0.14f);
        ImGui::SetCursorPos(ImVec2(pad_x, start_y));
        heading(state.busy ? tr("正在执行任务…", "Task in progress…") : tr("使用流程", "Workflow"), 22.f, text);

        const struct { const char* num; const char* title; const char* desc; } steps[4]{
            {"01", tr("获取最新并选择线路", "Fetch & Select Region"),
             tr("在左侧点击「获取最新」，手动点选当前对应的 CN / World / Nexon 线路。",
                "Click Get latest on the left and select the active CN / World / Nexon region.")},
            {"02", tr("连接 DMA 或载入本地 PE", "Connect DMA or Load PE"),
             tr("点击「连接 DMA」（连上后转为绿框），或点击「载入 PE」打开本地镜像或结果。",
                "Click Connect DMA (turns green when connected), or click Load PE to open a local dump or result.")},
            {"03", tr("导出 PE 镜像或开始分析", "Export PE or Analyze"),
             tr("一键导出 IDA PE 镜像，或直接点击底部「开始分析」提取全部偏移与解码配方。",
                "Export an IDA-ready PE dump or click Analyze to extract offsets and recipes.")},
            {"04", tr("按日期与版本自动归档", "Structured Local Archive"),
             tr("PE 镜像与分析结果统一保存至 output\\日期\\版本号\\，不覆盖旧记录。",
                "PE dumps and analysis bundles are archived under output\\YYYYMMDD\\version\\.")}
        };

        const float step_w = std::min(width - pad_x * 2.f, 640.f * s);
        const float step_h = 66.f * s;
        const float step_gap = 12.f * s;
        float sy = hp0.y + start_y + 44.f * s;
        for (int i = 0; i < 4; ++i) {
            if (sy + step_h > hp1.y - 18.f * s) break;
            const ImVec2 sa(hp0.x + pad_x, sy);
            const ImVec2 sb(sa.x + step_w, sy + step_h);
            draw_glass_panel(draw, sa, sb, 13.f * s, pal.card_elevated, pal.border, true);
            draw->PushClipRect(ImVec2(sa.x + 4.f * s, sa.y + 4.f * s), ImVec2(sb.x - 4.f * s, sb.y - 4.f * s), true);

            // Minimal UN crimson step badge
            const ImVec2 ba(sa.x + 14.f * s, std::round(sa.y + (step_h - 32.f * s) * 0.5f));
            const ImVec2 bb(ba.x + 36.f * s, ba.y + 32.f * s);
            draw->AddRectFilled(ba, bb, col(accent, 0.16f), 9.f * s);
            draw->AddRect(ba, bb, col(accent, 0.65f), 9.f * s, 0, 1.f);
            const ImVec2 ns = bold->CalcTextSizeA(13.f * s, FLT_MAX, 0.f, steps[i].num);
            draw->AddText(bold, 13.f * s, ImVec2(std::round(ba.x + (36.f * s - ns.x) * 0.5f), center_text_y(ba.y, bb.y, ns.y)), col(text), steps[i].num);

            const float wrap_w = step_w - 82.f * s;
            const ImVec2 t_sz = bold->CalcTextSizeA(15.f * s, FLT_MAX, wrap_w, steps[i].title);
            const ImVec2 d_sz = regular->CalcTextSizeA(12.8f * s, FLT_MAX, wrap_w, steps[i].desc);
            const float text_gap = 5.f * s;
            const float block_y = center_text_y(sa.y, sb.y, t_sz.y + text_gap + d_sz.y);
            draw_luminous_text(draw, bold, 15.f * s, ImVec2(bb.x + 16.f * s, block_y), steps[i].title, text, 1.f, true);
            draw->AddText(regular, 12.8f * s, ImVec2(bb.x + 16.f * s, std::round(block_y + t_sz.y + text_gap)), col(text_soft), steps[i].desc, nullptr, wrap_w);
            draw->PopClipRect();
            sy += step_h + step_gap;
        }

        ImGui::EndChild();
        ImGui::PopStyleColor();
    } else {
        // Split Glass Results Workspace
        const bool split = width >= 840.f * s;
        if (split && view == 4) view = 0;
        const float gap = 14.f * s;
        const float left_w = split ? width * 0.48f : width;

        auto draw_filter_toolbar = [&]() {
            ImGui::SetNextItemWidth(std::max(140.f * s, ImGui::GetContentRegionAvail().x - 108.f * s));
            ImGui::InputTextWithHint("##field_search", tr("搜索字段名 / RVA / 备注…", "Search field, RVA, note…"), search_buf, sizeof(search_buf));
            ImGui::SameLine();
            if (glass_button(by_checklist ? tr("按清单组##grp_mode", "Checklist##grp_mode") : tr("按分类##grp_mode", "By Group##grp_mode"),
                             ImVec2(98.f * s, 28.f * s), pal, ButtonStyle::Neutral))
                by_checklist = !by_checklist;
            ImGui::Dummy(ImVec2(0, 2.f * s));
            const char* flt_labels[]{tr("全部", "All"), tr("已定位", "Located"), tr("候选", "Candidate"), tr("缺口/未支持", "Issues")};
            for (int fi = 0; fi < 4; ++fi) {
                if (fi) ImGui::SameLine(0, 5.f * s);
                if (view_tab(flt_labels[fi], status_filter == fi)) status_filter = fi;
            }
            ImGui::Dummy(ImVec2(0, 4.f * s));
        };

        const std::string q_lower = to_lower_ascii(search_buf);

        if (split) {
            const ImVec2 lp0(origin.x + x, origin.y + body_y);
            const ImVec2 lp1(lp0.x + left_w, lp0.y + body_h);
            draw_glass_panel(draw, lp0, lp1, 16.f * s, pal.card, pal.border_strong, true);

            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
            ImGui::BeginChild("##fields_panel", ImVec2(left_w, body_h), ImGuiChildFlags_AlwaysUseWindowPadding);
            draw_filter_toolbar();
            result_rows(*result, selected, q_lower, status_filter, by_checklist, copied, pal);
            ImGui::EndChild();
            ImGui::PopStyleColor();

            ImGui::SetCursorPos(ImVec2(x + left_w + gap, body_y));
        }

        const float right_w = split ? (width - left_w - gap) : width;
        const ImVec2 rp0(origin.x + (split ? (x + left_w + gap) : x), origin.y + body_y);
        const ImVec2 rp1(rp0.x + right_w, rp0.y + body_h);
        draw_glass_panel(draw, rp0, rp1, 16.f * s, pal.card, pal.border_strong, true);

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::BeginChild("##output_panel", ImVec2(right_w, body_h), ImGuiChildFlags_AlwaysUseWindowPadding);
        if (!split) { if (view_tab(tr("字段列表", "Fields"), view == 4)) view = 4; ImGui::SameLine(); }
        if (view_tab(tr("帖子文本", "Forum text"), view == 0)) view = 0; ImGui::SameLine();
        if (view_tab(tr("UN 参考", "UN reference"), view == 1)) view = 1; ImGui::SameLine();
        if (view_tab(tr("C++ 头文件", "C++ header"), view == 2)) view = 2; ImGui::SameLine();
        if (view_tab("JSON", view == 3)) view = 3;
        ImGui::Dummy(ImVec2(0, 6.f * s));

        if (view == 4 && !split) {
            draw_filter_toolbar();
            result_rows(*result, selected, q_lower, status_filter, by_checklist, copied, pal);
        } else {
            const std::string& active_doc = view == 1 ? engineering : view == 2 ? header_code : view == 3 ? json_dump : post;
            code_preview(active_doc, "##output_preview", pal);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        // Bottom Export Action Bar
        ImGui::SetCursorPos(ImVec2(x, size.y - 48.f * s));
        const char* copy_label = view == 1 ? tr("复制参考", "Copy reference")
            : view == 2 ? tr("复制头文件", "Copy header")
            : view == 3 ? tr("复制 JSON", "Copy JSON")
            : tr("复制帖子", "Copy post");
        if (glass_button(copy_label, ImVec2(114.f * s, 32.f * s), pal, ButtonStyle::OutlineAccent)) {
            const std::string& active_doc = view == 1 ? engineering : view == 2 ? header_code : view == 3 ? json_dump : post;
            ImGui::SetClipboardText(active_doc.c_str());
            copied = tr("已复制到剪贴板", "Copied to clipboard");
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(state.busy);
        if (glass_button(tr("另存归档…", "Save as…"), ImVec2(92.f * s, 32.f * s), pal, ButtonStyle::Neutral)) {
            if (auto path = choose_folder(window, nullptr, preferred_output_dir(state, true)); !path.empty()) app.save(path);
        }
        ImGui::EndDisabled();
        if (!state.saved.empty()) {
            ImGui::SameLine();
            if (glass_button(tr("打开目录", "Open folder"), ImVec2(92.f * s, 32.f * s), pal, ButtonStyle::OutlineGreen))
                open_in_explorer(window, state.saved);
            hint(utf8(state.saved.wstring()));
        }
        if (view == 0) {
            ImGui::SameLine();
            if (ImGui::Checkbox("[code]", &bbcode)) post = forum_text(*result, bbcode);
        }
        if (!copied.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(emerald, "  %s", copied.c_str());
        }
    }

    ImGui::End();
}
} // namespace ud
