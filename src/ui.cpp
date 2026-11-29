#include "app.hpp"
#include "ui_theme.hpp"
#include <windows.h>
#include <commdlg.h>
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
#include <stdexcept>
#include <unordered_map>

namespace ud {
namespace {
using namespace theme;
float density = 1.f;
ImFont *regular{}, *bold{}, *mono{}, *brand_font{};
ID3D11ShaderResourceView* brand_logo{};
Language language = Language::Chinese;
std::unordered_map<ImGuiID, float> anim_hover;

const char* tr(const char* zh, const char* en) { return local_text(language, zh, en); }
std::string diagnostic(const std::string& value) { return diagnostic_text(language, value); }

ImU32 col(const ImVec4& c, float alpha_mul = 1.f) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, std::clamp(c.w * alpha_mul, 0.f, 1.f)));
}
ImVec4 lerp_col(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}
float ease_step(float current, float target, float speed = 12.f) {
    const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.001f, 0.05f);
    return current + (target - current) * (1.f - std::exp(-dt * speed));
}
float animate_id(ImGuiID id, float target, float speed = 14.f) {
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
    case Status::Ambiguous: return coral;
    case Status::Missing: return muted;
    default: return muted;
    }
}
ImVec4 corroboration_color(CorroborationStatus status) {
    switch (status) {
    case CorroborationStatus::VerifiedStatic: return cyan;
    case CorroborationStatus::Conflict: return coral;
    case CorroborationStatus::MissingSecondary: return amber;
    case CorroborationStatus::SingleSource: return text_soft;
    default: return muted;
    }
}

void heading(const char* label, float size = 16.f, const ImVec4& tint = text) {
    ImGui::PushFont(bold, size);
    ImGui::PushStyleColor(ImGuiCol_Text, tint);
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}
void hint(const std::string& label) {
    if (!label.empty() && (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible)))
        ImGui::SetTooltip("%s", label.c_str());
}

// Lumin / Neverlose-inspired rounded gradient fill via post-pass vertex tinting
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

// Smooth GPU-interpolated radial glow (zero concentric ring banding)
void add_radial_glow(ImDrawList* draw, ImVec2 center, float radius, const ImVec4& tint, float peak_alpha) {
    if (radius <= 1.f || peak_alpha <= 0.001f) return;
    constexpr int segs = 40;
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    const ImU32 c_center = col(tint, peak_alpha * 0.48f);
    const ImU32 c_mid = col(tint, peak_alpha * 0.14f);
    const ImU32 c_edge = col(tint, 0.f);
    const float r_mid = radius * 0.45f;
    // Inner fan: center -> r_mid (segs triangles), Outer ring: r_mid -> radius (segs quads = 2*segs triangles)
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

void draw_glass_panel(ImDrawList* draw, ImVec2 a, ImVec2 b, float rounding, const ImVec4& fill = card, const ImVec4& stroke = border, bool sheen = true, ImDrawFlags flags = ImDrawFlags_RoundCornersAll) {
    const float s = density;
    // Soft outer glass elevation shadow
    draw->AddRect(ImVec2(a.x - 1.f * s, a.y), ImVec2(b.x + 1.f * s, b.y + 2.f * s), IM_COL32(0, 0, 0, 56), rounding + 1.f * s, flags, 2.f * s);
    // Translucent frosted core
    draw->AddRectFilled(a, b, col(fill), rounding, flags);
    if (sheen) {
        // Subtle top-down glass refraction sheen
        add_rounded_gradient_v(draw, a, b, col(glass_sheen_top), col(glass_sheen_bot), rounding, flags);
        // 1px specular top-edge inner reflection
        const float inset = std::min(rounding, (b.x - a.x) * 0.25f);
        if (b.x - a.x > inset * 2.f + 4.f)
            draw->AddLine(ImVec2(a.x + inset, a.y + 1.f), ImVec2(b.x - inset, a.y + 1.f), col(specular_top), 1.f);
    }
    draw->AddRect(a, b, col(stroke), rounding, flags, 1.f);
}

void draw_pill_badge(ImDrawList* draw, ImVec2 pos, const char* text_label, const ImVec4& tint, float font_px = 12.f, float* out_width = nullptr, float max_width = 0.f) {
    const float s = density;
    const ImVec2 ts = bold->CalcTextSizeA(font_px * s, FLT_MAX, 0.f, text_label);
    const float pad_x = 9.f * s, h = (font_px + 8.f) * s;
    const float dot_space = 10.f * s;
    float w = ts.x + pad_x * 2.f + dot_space;
    if (max_width > 0.f) w = std::min(w, max_width);
    const ImVec2 b(pos.x + w, pos.y + h);
    draw->PushClipRect(pos, b, true);
    draw->AddRectFilled(pos, b, col(tint, 0.16f), h * 0.5f);
    draw->AddRect(pos, b, col(tint, 0.42f), h * 0.5f, 0, 1.f);
    draw->AddCircleFilled(ImVec2(pos.x + pad_x + 2.5f * s, pos.y + h * 0.5f), 2.8f * s, col(tint), 12);
    draw->AddText(bold, font_px * s, ImVec2(pos.x + pad_x + dot_space, pos.y + (h - ts.y) * 0.5f), col(tint), text_label);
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

bool glass_button(const char* label, ImVec2 size = {}, bool primary = false, bool subtle = false, const ImVec4* custom_tint = nullptr) {
    const float s = density;
    const char* visible_end = visible_text_end(label);
    const ImVec2 text_size = ImGui::CalcTextSize(label, visible_end);
    if (size.x > 0.f) size.x = std::max(size.x, text_size.x + 22.f * s);
    if (size.x == 0.f) size.x = text_size.x + 24.f * s;
    if (size.y == 0.f) size.y = 32.f * s;

    const ImGuiID id = ImGui::GetID(label);
    const bool clicked = ImGui::InvisibleButton(label, size);
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const bool focused = ImGui::IsItemFocused();
    const float t = animate_id(id, held ? 1.f : hovered ? 0.72f : 0.f, 16.f);

    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    auto* draw = ImGui::GetWindowDrawList();
    const float r = 8.f * s;
    const float sa = ImGui::GetStyle().Alpha;

    if (primary) {
        // Luminous UN crimson glass CTA with soft ambient bloom
        const ImVec4 c_top = lerp_col(accent_bright, ImVec4(1.f, 0.28f, 0.46f, 1.f), t);
        const ImVec4 c_bot = lerp_col(accent, accent_active, held ? 0.8f : 0.15f);
        if (t > 0.02f && sa > 0.99f) {
            draw->AddRect(ImVec2(a.x - 2.f * s, a.y - 2.f * s), ImVec2(b.x + 2.f * s, b.y + 2.f * s),
                          col(accent_bright, 0.22f * t * sa), r + 2.f * s, 0, 3.f * s);
        }
        add_rounded_gradient_v(draw, a, b, col(c_top, sa), col(c_bot, sa), r);
        draw->AddLine(ImVec2(a.x + r, a.y + 1.f), ImVec2(b.x - r, a.y + 1.f), IM_COL32(255, 255, 255, static_cast<int>(76 * sa)), 1.f);
        draw->AddRect(a, b, col(ImVec4(1.f, 0.45f, 0.58f, (0.50f + 0.35f * t) * sa)), r, 0, 1.f);
    } else {
        const ImVec4 base = subtle ? ImVec4(control.x, control.y, control.z, 0.24f) : control;
        const ImVec4 target_bg = custom_tint ? ImVec4(custom_tint->x, custom_tint->y, custom_tint->z, 0.26f) : hover;
        const ImVec4 bg = lerp_col(base, target_bg, t);
        const ImVec4 brd = custom_tint
            ? lerp_col(ImVec4(custom_tint->x, custom_tint->y, custom_tint->z, 0.36f), ImVec4(custom_tint->x, custom_tint->y, custom_tint->z, 0.72f), t)
            : lerp_col(border, border_strong, t);
        draw->AddRectFilled(a, b, col(bg, sa), r);
        add_rounded_gradient_v(draw, a, b, IM_COL32(255, 255, 255, static_cast<int>((10 + 8 * t) * sa)), IM_COL32(0, 0, 0, static_cast<int>(14 * sa)), r);
        draw->AddLine(ImVec2(a.x + r, a.y + 1.f), ImVec2(b.x - r, a.y + 1.f), IM_COL32(255, 255, 255, static_cast<int>((20 + 20 * t) * sa)), 1.f);
        draw->AddRect(a, b, col(focused ? focus : brd, sa), r, 0, 1.f);
    }

    const ImVec4 label_col = primary ? ImVec4(1.f, 1.f, 1.f, 1.f)
        : custom_tint ? lerp_col(*custom_tint, ImVec4(1.f, 1.f, 1.f, 1.f), 0.35f * t)
        : lerp_col(text_soft, text, t);
    const ImVec2 tp(std::max(a.x + 8.f * s, a.x + (b.x - a.x - text_size.x) * 0.5f), a.y + (b.y - a.y - text_size.y) * 0.5f);
    draw->PushClipRect(ImVec2(a.x + 6.f * s, a.y), ImVec2(b.x - 6.f * s, b.y), true);
    draw->AddText(tp, col(label_col, sa), label, visible_end);
    draw->PopClipRect();
    return clicked;
}

bool segmented_two(const char* id, const char* left_label, const char* right_label, bool right_active, float width, float height) {
    const float s = density;
    ImGui::PushID(id);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    const float r = height * 0.5f;
    draw->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), col(ImVec4(12.f / 255.f, 16.f / 255.f, 26.f / 255.f, 0.72f)), r);
    draw->AddRect(pos, ImVec2(pos.x + width, pos.y + height), col(border), r, 0, 1.f);

    static std::unordered_map<ImGuiID, float> slide_pos;
    const ImGuiID gid = ImGui::GetID("##seg_slide");
    float& slide = slide_pos[gid];
    slide = ease_step(slide, right_active ? 1.f : 0.f, 16.f);

    const float pad = 3.f * s;
    const float pill_w = (width - pad * 2.f) * 0.5f;
    const ImVec2 p0(pos.x + pad + slide * pill_w, pos.y + pad);
    const ImVec2 p1(p0.x + pill_w, pos.y + height - pad);
    add_rounded_gradient_v(draw, p0, p1, col(ImVec4(235.f / 255.f, 34.f / 255.f, 84.f / 255.f, 0.42f)),
                           col(ImVec4(190.f / 255.f, 14.f / 255.f, 54.f / 255.f, 0.34f)), (height - pad * 2.f) * 0.5f);
    draw->AddRect(p0, p1, col(selected_border), (height - pad * 2.f) * 0.5f, 0, 1.f);

    bool toggled = false;
    ImGui::SetCursorScreenPos(pos);
    if (ImGui::InvisibleButton("##seg_left", ImVec2(width * 0.5f, height)) && right_active) toggled = true;
    ImGui::SetCursorScreenPos(ImVec2(pos.x + width * 0.5f, pos.y));
    if (ImGui::InvisibleButton("##seg_right", ImVec2(width * 0.5f, height)) && !right_active) toggled = true;

    const ImVec2 ls = ImGui::CalcTextSize(left_label);
    const ImVec2 rs = ImGui::CalcTextSize(right_label);
    draw->AddText(ImVec2(pos.x + (width * 0.5f - ls.x) * 0.5f, pos.y + (height - ls.y) * 0.5f),
                  col(lerp_col(text, muted, slide)), left_label);
    draw->AddText(ImVec2(pos.x + width * 0.5f + (width * 0.5f - rs.x) * 0.5f, pos.y + (height - rs.y) * 0.5f),
                  col(lerp_col(muted, text, slide)), right_label);
    ImGui::PopID();
    return toggled;
}

fs::path choose_file(HWND window) {
    wchar_t filename[32768]{};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog); dialog.hwndOwner = window; dialog.lpstrFile = filename; dialog.nMaxFile = static_cast<DWORD>(std::size(filename));
    dialog.lpstrFilter = L"Dump / Capture / V2 Result\0*.exe;*.dll;*.bin;*.json\0All files\0*.*\0";
    const auto title = wide(tr("打开 Dump 或保存结果", "Open Dump or saved result")); dialog.lpstrTitle = title.c_str();
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameW(&dialog) ? fs::path(filename) : fs::path{};
}
fs::path choose_folder(HWND window) {
    IFileOpenDialog* dialog{};
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return {};
    DWORD options{};
    dialog->GetOptions(&options); dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dialog->SetTitle(wide(tr("选择保存位置", "Choose output folder")).c_str());
    fs::path path;
    if (SUCCEEDED(dialog->Show(window))) {
        IShellItem* item{};
        if (SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR value{};
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &value))) { path = value; CoTaskMemFree(value); }
            item->Release();
        }
    }
    dialog->Release(); return path;
}

std::string to_lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

void chrome(App& app, const ViewState& state, HWND window, ImVec2 size) {
    auto* draw = ImGui::GetWindowDrawList();
    const auto origin = ImGui::GetWindowPos();
    const float s = density, rail = sidebar_width * s, top = header_height * s, r = 12.f * s;
    const float now = static_cast<float>(ImGui::GetTime());

    const ImVec4 sh = state.glass_acrylic ? shell_acrylic : shell_frosted;
    const ImVec4 hd = state.glass_acrylic ? header_acrylic : header_frosted;
    const ImVec4 sb = state.glass_acrylic ? sidebar_acrylic : sidebar_frosted;

    // 1. Base frosted window canvas
    draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), col(sh), r);

    // 2. Ambient Neverlose / Lumin background orbs (subtle breathing depth behind glass)
    const float breathe = 0.88f + 0.12f * std::sin(now * 1.15f);
    draw->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
    add_radial_glow(draw, ImVec2(origin.x + rail * 0.42f, origin.y + size.y * 0.14f), 220.f * s, accent, 0.24f * breathe);
    add_radial_glow(draw, ImVec2(origin.x + rail * 0.50f, origin.y + size.y * 0.92f), 210.f * s, accent_bright, 0.20f * breathe);
    add_radial_glow(draw, ImVec2(origin.x + size.x * 0.86f, origin.y + size.y * 0.18f), 320.f * s, sapphire, 0.18f);
    add_radial_glow(draw, ImVec2(origin.x + size.x * 0.62f, origin.y + size.y * 0.88f), 260.f * s, cyan, 0.10f);
    draw->PopClipRect();

    // 3. Layered translucent header & left glass sidebar
    draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + top), col(hd), r, ImDrawFlags_RoundCornersTop);
    draw->AddRectFilled(ImVec2(origin.x, origin.y + top), ImVec2(origin.x + rail, origin.y + size.y), col(sb), r, ImDrawFlags_RoundCornersBottomLeft);
    // Specular glass dividers
    draw->AddLine(ImVec2(origin.x + rail, origin.y + top), ImVec2(origin.x + rail, origin.y + size.y - 1.f), col(border), 1.f);
    draw->AddLine(ImVec2(origin.x + 1.f, origin.y + top), ImVec2(origin.x + size.x - 1.f, origin.y + top), col(border), 1.f);
    draw->AddLine(ImVec2(origin.x + r, origin.y + 1.f), ImVec2(origin.x + size.x - r, origin.y + 1.f), col(specular_top), 1.f);
    draw->AddRect(origin, ImVec2(origin.x + size.x - 1.f, origin.y + size.y - 1.f), col(border_strong), r, 0, 1.f);

    // 4. Brand emblem + Bahnschrift title (per AGENTS.md brand spec)
    const ImVec2 logo_c(origin.x + 38.f * s, origin.y + 32.f * s);
    add_radial_glow(draw, logo_c, 34.f * s, accent, 0.30f);
    draw->AddCircleFilled(logo_c, 22.f * s, col(ImVec4(255.f / 255.f, 255.f / 255.f, 255.f / 255.f, 0.05f)), 28);
    draw->AddCircle(logo_c, 22.f * s, col(selected_border, 0.6f), 28, 1.f);
    if (brand_logo) {
        draw->AddImage(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(brand_logo)),
                       ImVec2(origin.x + 19.f * s, origin.y + 13.f * s), ImVec2(origin.x + 57.f * s, origin.y + 51.f * s));
    }
    draw->AddText(brand_font, 23.f * s, ImVec2(origin.x + 70.f * s, origin.y + 9.f * s), col(text), "Unleashed");
    draw->AddText(bold, 12.5f * s, ImVec2(origin.x + 71.f * s, origin.y + 37.f * s), col(muted), "Dumper V2");
    draw_pill_badge(draw, ImVec2(origin.x + 150.f * s, origin.y + 35.f * s), "4-LAYER", sapphire, 10.5f);

    // 5. Top bar interactive glass pills (Language + Glass Backdrop)
    ImGui::SetCursorPos(ImVec2(rail + 22.f * s, 16.f * s));
    if (segmented_two("##lang_seg", "中文", "English", language == Language::English, 152.f * s, 32.f * s)) {
        app.set_language(language == Language::Chinese ? Language::English : Language::Chinese);
    }
    ImGui::SetCursorPos(ImVec2(rail + 186.f * s, 16.f * s));
    if (segmented_two("##glass_seg", tr("亚克力", "Acrylic"), tr("磨砂暗", "Frosted"), !state.glass_acrylic, 164.f * s, 32.f * s)) {
        app.set_glass_acrylic(!state.glass_acrylic);
    }
    hint(tr("切换 Windows 亚克力实时玻璃模糊 / 深色磨砂玻璃", "Toggle live Windows Acrylic glass blur / deep frosted dark glass"));

    // Right status indicator pill before window controls
    if (size.x > 1060.f * s) {
        const char* mode_pill = state.connected ? tr("DMA 在线", "DMA Live")
            : state.can_scan ? tr("离线样本", "Offline PE")
            : state.result ? tr("已载入结果", "Result Loaded") : tr("待选源", "Idle");
        const ImVec4 mode_col = state.connected ? emerald : state.can_scan ? sapphire : state.result ? cyan : muted;
        const ImVec2 ts = bold->CalcTextSizeA(11.5f * s, FLT_MAX, 0.f, mode_pill);
        const float pw = ts.x + 28.f * s;
        draw_pill_badge(draw, ImVec2(origin.x + size.x - 148.f * s - pw, origin.y + 22.f * s), mode_pill, mode_col, 11.5f);
    }

    // 6. Custom Glass Window Controls (Minimize, Maximize/Restore, Close)
    const bool maximized = IsZoomed(window) != FALSE;
    const char* ctrl_ids[]{"##min_win", "##max_win", "##close_win"};
    const char* ctrl_tips[]{
        tr("最小化窗口", "Minimize window"),
        maximized ? tr("还原窗口", "Restore window") : tr("最大化窗口", "Maximize window"),
        tr("关闭窗口 · Alt+F4", "Close window · Alt+F4")
    };
    for (int i = 0; i < 3; ++i) {
        ImGui::SetCursorPos(ImVec2(size.x - (130.f - i * 40.f) * s, 16.f * s));
        const ImGuiID cid = ImGui::GetID(ctrl_ids[i]);
        const bool clicked = ImGui::InvisibleButton(ctrl_ids[i], ImVec2(32.f * s, 32.f * s));
        const bool hov = ImGui::IsItemHovered();
        const float ht = animate_id(cid, hov ? 1.f : 0.f, 18.f);
        hint(ctrl_tips[i]);
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        const ImVec2 c{(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
        const ImVec4 hover_bg = i == 2 ? ImVec4(accent.x, accent.y, accent.z, 0.85f * ht) : ImVec4(1.f, 1.f, 1.f, 0.11f * ht);
        if (ht > 0.01f) draw->AddRectFilled(a, b, col(hover_bg), 8.f * s);
        const ImU32 ic = col(i == 2 && ht > 0.3f ? ImVec4(1, 1, 1, 1) : lerp_col(text_soft, text, ht));
        if (i == 0) {
            draw->AddLine(ImVec2(c.x - 5.f * s, c.y), ImVec2(c.x + 5.f * s, c.y), ic, 1.5f * s);
        } else if (i == 1) {
            if (maximized) {
                draw->AddRect(ImVec2(c.x - 3.f * s, c.y - 5.f * s), ImVec2(c.x + 5.f * s, c.y + 3.f * s), ic, 1.5f * s, 0, 1.4f * s);
                draw->AddRectFilled(ImVec2(c.x - 5.f * s, c.y - 3.f * s), ImVec2(c.x + 3.f * s, c.y + 5.f * s), col(hd), 1.5f * s);
                draw->AddRect(ImVec2(c.x - 5.f * s, c.y - 3.f * s), ImVec2(c.x + 3.f * s, c.y + 5.f * s), ic, 1.5f * s, 0, 1.4f * s);
            } else {
                draw->AddRect(ImVec2(c.x - 4.5f * s, c.y - 4.5f * s), ImVec2(c.x + 4.5f * s, c.y + 4.5f * s), ic, 1.5f * s, 0, 1.4f * s);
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

bool region_card(const char* name, const char* tag, const std::string& version, bool selected, int id, bool compact) {
    const float s = density;
    ImGui::PushID(id);
    const float h = (compact ? 48.f : 56.f) * s;
    const ImGuiID gid = ImGui::GetID("##region_card");
    const bool clicked = ImGui::InvisibleButton("##region_card", ImVec2(-FLT_MIN, h));
    const bool hov = ImGui::IsItemHovered();
    const float ht = animate_id(gid, selected ? 1.f : hov ? 0.55f : 0.f, 15.f);

    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    auto* draw = ImGui::GetWindowDrawList();
    const float r = 10.f * s;

    const float sa = ImGui::GetStyle().Alpha;
    const ImVec4 fill = selected
        ? lerp_col(card_elevated, selected_fill, 0.55f)
        : lerp_col(card, card_elevated, ht);
    const ImVec4 brd = selected ? selected_border : lerp_col(border, border_strong, ht);
    draw_glass_panel(draw, a, b, r, ImVec4(fill.x, fill.y, fill.z, fill.w * sa), ImVec4(brd.x, brd.y, brd.z, brd.w * sa), true);

    draw->PushClipRect(a, b, true);
    if (selected) {
        // Luminous vertical crimson indicator pill
        draw->AddRectFilled(ImVec2(a.x + 3.f * s, a.y + 10.f * s), ImVec2(a.x + 6.5f * s, b.y - 10.f * s), col(accent_bright, sa), 3.f * s);
        add_radial_glow(draw, ImVec2(a.x + 10.f * s, (a.y + b.y) * 0.5f), 28.f * s, accent, 0.28f * sa);
    }

    draw->AddText(bold, 15.f * s, ImVec2(a.x + 16.f * s, a.y + (compact ? 6.f : 8.f) * s), col(selected ? text : lerp_col(text_soft, text, ht), sa), name);
    const ImVec2 tag_sz = bold->CalcTextSizeA(10.5f * s, FLT_MAX, 0.f, tag);
    const ImVec2 tag_pos(b.x - tag_sz.x - 14.f * s, a.y + (compact ? 8.f : 10.f) * s);
    draw->AddRectFilled(ImVec2(tag_pos.x - 6.f * s, tag_pos.y - 2.f * s),
                        ImVec2(tag_pos.x + tag_sz.x + 6.f * s, tag_pos.y + tag_sz.y + 2.f * s),
                        col(selected ? accent : sapphire, (selected ? 0.22f : 0.12f) * sa), 5.f * s);
    draw->AddText(bold, 10.5f * s, tag_pos, col(selected ? accent_bright : muted, sa), tag);

    draw->AddText(mono, 12.5f * s, ImVec2(a.x + 16.f * s, a.y + (compact ? 26.f : 31.f) * s), col(selected ? text_soft : muted, sa), version.c_str());
    draw->PopClipRect();
    hint(std::string(tr("选择线路：", "Select region: ")) + name);
    ImGui::PopID();
    return clicked;
}

void sidebar_view(App& app, const ViewState& state, HWND window, ImVec2 size) {
    const float s = density;
    const bool compact = size.y < 760.f * s;
    const float inner_w = (sidebar_width - 32.f) * s;

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.f * s, (compact ? 6.f : 8.f) * s));
    ImGui::SetCursorPos(ImVec2(16.f * s, (header_height + 16.f) * s));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##sidebar_scroll", ImVec2(inner_w, size.y - (header_height + 122.f) * s), ImGuiChildFlags_None);
    ImGui::BeginDisabled(state.busy);

    // Section 1: Region selector
    ImGui::AlignTextToFramePadding();
    heading(tr("线路选择", "Region"), 14.f, text_soft);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 86.f * s);
    if (glass_button(tr("获取最新##fetch", "Get latest##fetch"), ImVec2(86.f * s, 26.f * s), false, true, &sapphire))
        app.fetch_version();
    ImGui::Dummy(ImVec2(0, 2.f * s));

    const char* labels[]{"CN", "World", "Nexon"};
    const char* tags[]{"NETEASE", "GLOBAL", "KR"};
    for (int i = 0; i < 3; ++i) {
        const auto& line = state.versions.candidates[i];
        const auto candidate = line.variants.size() == 1 ? line.variants[0].version
            : line.variants.empty() ? tr("尚未获取候选", "Not fetched")
            : tr("多个候选 · 点选", "Multiple versions");
        if (region_card(labels[i], tags[i], candidate, state.versions.selected == i, i, compact))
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

    // Section 3: Input Source & Native DMA PE Dump
    ImGui::Dummy(ImVec2(0, (compact ? 8.f : 12.f) * s));
    heading(tr("样本与 DMA", "Source & DMA"), 14.f, text_soft);
    ImGui::Dummy(ImVec2(0, 2.f * s));
    const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    if (glass_button(tr("打开文件##open", "Open file##open"), ImVec2(half, 34.f * s))) {
        if (auto path = choose_file(window); !path.empty()) app.open(path);
    }
    ImGui::SameLine();
    const ImVec4 dma_tint = state.connected ? emerald : sapphire;
    if (glass_button(state.connected ? tr("断开 DMA##dma", "Disconnect##dma") : tr("连接 DMA##dma", "Connect DMA##dma"),
                     ImVec2(half, 34.f * s), false, false, &dma_tint)) {
        if (state.connected) app.disconnect(); else app.connect();
    }

    // Native IDA-ready PE Dump button (replaces Trustings with scatter DMA + coverage.json!)
    ImGui::BeginDisabled(!state.connected);
    if (glass_button(tr("DMA 导出 IDA PE 镜像##dump_pe", "Dump IDA PE via DMA##dump_pe"), ImVec2(-FLT_MIN, 32.f * s), false, true, state.connected ? &cyan : nullptr)) {
        if (auto dir = choose_folder(window); !dir.empty()) app.dump_pe(dir);
    }
    ImGui::EndDisabled();
    hint(tr("使用 1MiB Scatter DMA 批量采集内存布局 PE 并生成 coverage.json 缺页清单（比 Trustings 4KB 循环更快且无静默补零）",
            "Fast 1MiB Scatter DMA memory-layout PE dump + coverage.json gap manifest (faster & safer than 4KB zero-padded dumps)"));

    // Source badge card
    {
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float box_h = 34.f * s;
        const ImVec2 p1(p0.x + ImGui::GetContentRegionAvail().x, p0.y + box_h);
        draw_glass_panel(ImGui::GetWindowDrawList(), p0, p1, 8.f * s, card_code, border, false);
        const std::string src_text = state.input_name.empty()
            ? std::string(tr("尚未选择 PE Dump / 采集", "No PE Dump / Capture selected"))
            : state.input_name;
        auto* sdraw = ImGui::GetWindowDrawList();
        sdraw->PushClipRect(ImVec2(p0.x + 8.f * s, p0.y), ImVec2(p1.x - 8.f * s, p1.y), true);
        sdraw->AddText(mono, 12.f * s, ImVec2(p0.x + 10.f * s, p0.y + 10.f * s),
                       col(state.input_name.empty() ? muted : text_soft, ImGui::GetStyle().Alpha), src_text.c_str());
        sdraw->PopClipRect();
        ImGui::Dummy(ImVec2(0, box_h));
        hint(src_text);
    }

    // Section 4: Local Archive
    ImGui::Dummy(ImVec2(0, (compact ? 6.f : 10.f) * s));
    heading(tr("归档位置", "Archive Folder"), 14.f, text_soft);
    ImGui::Dummy(ImVec2(0, 2.f * s));
    auto folder = utf8(state.output.filename().wstring());
    if (folder.empty()) folder = utf8(state.output.wstring());
    if (glass_button((tr("目录  ·  ", "Folder  ·  ") + folder + "###out_dir").c_str(), ImVec2(-FLT_MIN, 32.f * s))) {
        if (auto path = choose_folder(window); !path.empty()) app.set_output(path);
    }
    hint(utf8(state.output.wstring()));

    ImGui::EndDisabled();
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // Persistent Status Line + Details Popover
    ImGui::SetCursorPos(ImVec2(16.f * s, size.y - 100.f * s));
    const ImVec4 dot_col = state.error ? coral : state.busy ? cyan : state.saved.empty() ? muted : emerald;
    const auto status = state.error ? tr("出错 · 查看详情", "Error · see details")
        : state.busy ? tr("正在分析…", "Working…")
        : state.saved.empty() ? tr("就绪", "Ready")
        : tr("已保存到本地", "Saved locally");
    const ImVec2 sp = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(sp.x + 5.f * s, sp.y + 8.f * s), 3.5f * s, col(dot_col), 12);
    ImGui::SetCursorPosX(30.f * s);
    ImGui::TextColored(state.error ? coral : text_soft, "%s", status);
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

    // Primary Glowing CTA Button
    ImGui::SetCursorPos(ImVec2(16.f * s, size.y - 72.f * s));
    ImGui::BeginDisabled(!state.busy && (!state.can_scan || line < 0));
    if (glass_button(state.busy ? tr("取消当前任务##cta", "Cancel task##cta") : tr("开始分析##cta", "Analyze##cta"),
                     ImVec2(inner_w, 42.f * s), true)) {
        if (state.busy) app.cancel(); else app.run();
    }
    ImGui::EndDisabled();
    ImGui::SetCursorPos(ImVec2(16.f * s, size.y - 25.f * s));
    ImGui::TextColored(muted, "%s",
        state.busy ? tr("可随时安全取消", "Cancellation is available")
        : line < 0 ? tr("请先在上方选择线路", "Select a region above")
        : tr("F5 分析  ·  Ctrl+O 打开", "F5 analyze  ·  Ctrl+O open"));
    ImGui::PopStyleVar();
}

void draw_kpi_card(ImDrawList* draw, ImVec2 a, ImVec2 b, const char* title, const std::string& value, const std::string& sub, const ImVec4& tint) {
    const float s = density;
    draw_glass_panel(draw, a, b, 10.f * s, card, ImVec4(tint.x, tint.y, tint.z, 0.24f), true);
    // Subtle top accent bar
    draw->AddRectFilled(ImVec2(a.x + 12.f * s, a.y + 1.f), ImVec2(a.x + 48.f * s, a.y + 3.5f * s), col(tint, 0.85f), 2.f * s);
    draw->AddText(bold, 11.5f * s, ImVec2(a.x + 12.f * s, a.y + 9.f * s), col(muted), title);
    draw->AddText(bold, 20.f * s, ImVec2(a.x + 12.f * s, a.y + 25.f * s), col(tint), value.c_str());
    draw->AddText(regular, 11.5f * s, ImVec2(a.x + 12.f * s, b.y - 19.f * s), col(text_soft), sub.c_str());
}

void result_rows(const Result& result, int& selected, const std::string& query_lower, int status_filter, bool by_checklist, std::string& copied_toast) {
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
                const ImVec4 badge_col = f.corroboration == CorroborationStatus::VerifiedStatic && has_val ? cyan : status_color(f.status);
                draw_pill_badge(ImGui::GetWindowDrawList(), ImVec2(bp.x, bp.y + 1.f * s), badge_txt, badge_col, 10.5f, nullptr, 104.f * s);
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
        draw_glass_panel(ImGui::GetWindowDrawList(), dp0, dp1, 10.f * s, card_elevated, border_strong, true);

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

        // Badge row: Anchor layer + Corroboration + Tri-state Static/Offline/Live
        ImGui::Dummy(ImVec2(0, 2.f * s));
        const ImVec2 row_p = ImGui::GetCursorScreenPos();
        float x_off = 0.f, w_tmp = 0.f;
        draw_pill_badge(ImGui::GetWindowDrawList(), ImVec2(row_p.x + x_off, row_p.y),
                        corroboration_key(f.corroboration).c_str(), corroboration_color(f.corroboration), 10.5f, &w_tmp);
        x_off += w_tmp + 6.f * s;
        const std::string layer_lbl = f.anchor_layer.empty() ? "unspecified" : f.anchor_layer;
        draw_pill_badge(ImGui::GetWindowDrawList(), ImVec2(row_p.x + x_off, row_p.y), layer_lbl.c_str(), sapphire, 10.5f, &w_tmp);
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
        if (!f.consumer.empty()) ImGui::TextColored(sapphire, "UN: %s", f.consumer.c_str());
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

void code_preview(const std::string& value, const char* id) {
    ImGui::PushFont(mono, 13.5f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, card_code);
    ImGui::PushStyleColor(ImGuiCol_Border, border);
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
        draw->AddRectFilled(a, b, col(selected ? selected_fill : ImVec4(1, 1, 1, 0.05f * t)), 7.f * s);
        if (selected) {
            draw->AddRect(a, b, col(selected_border), 7.f * s, 0, 1.f);
            draw->AddRectFilled(ImVec2(a.x + 10.f * s, b.y - 2.5f * s), ImVec2(b.x - 10.f * s, b.y - 0.5f * s), col(accent_bright), 2.f * s);
        }
    }
    draw->AddText(bold, 13.5f * s, ImVec2(a.x + (sz.x - ts.x) * 0.5f, a.y + (sz.y - ts.y) * 0.5f),
                  col(selected ? text : lerp_col(muted, text_soft, t)), label);
    return clicked;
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
    const auto font = [&](const char* path) {
        auto* face = io.Fonts->AddFontFromFileTTF(path, 15.f);
        if (face) {
            ImFontConfig merge; merge.MergeMode = true;
            io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\msyh.ttc", 15.f, &merge, io.Fonts->GetGlyphRangesChineseFull());
        }
        return face;
    };
    regular = font("C:\\Windows\\Fonts\\segoeui.ttf");
    bold = font("C:\\Windows\\Fonts\\segoeuib.ttf");
    mono = font("C:\\Windows\\Fonts\\consola.ttf");
    brand_font = font("C:\\Windows\\Fonts\\bahnschrift.ttf");
    if (!regular) regular = io.Fonts->AddFontDefault();
    if (!bold) bold = regular;
    if (!mono) mono = regular;
    if (!brand_font) brand_font = bold;
    io.FontDefault = regular;

    ImGui::StyleColorsDark();
    auto& style = ImGui::GetStyle();
    style.WindowRounding = 0.f; style.ChildRounding = 10.f; style.FrameRounding = 7.f;
    style.PopupRounding = 10.f; style.ScrollbarRounding = 8.f; style.GrabRounding = 6.f; style.TabRounding = 7.f;
    style.WindowPadding = ImVec2(14, 12); style.FramePadding = ImVec2(10, 7);
    style.ItemSpacing = ImVec2(8, 7); style.CellPadding = ImVec2(8, 5);
    style.WindowBorderSize = 0.f; style.ChildBorderSize = 0.f; style.FrameBorderSize = 1.f; style.PopupBorderSize = 1.f;
    style.ScrollbarSize = 8.f;

    auto& c = style.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = ImVec4(14.f / 255.f, 18.f / 255.f, 29.f / 255.f, 0.96f);
    c[ImGuiCol_Text] = text; c[ImGuiCol_TextDisabled] = muted; c[ImGuiCol_Border] = border;
    c[ImGuiCol_FrameBg] = card_code; c[ImGuiCol_FrameBgHovered] = hover; c[ImGuiCol_FrameBgActive] = active_bg;
    c[ImGuiCol_Button] = control; c[ImGuiCol_ButtonHovered] = hover; c[ImGuiCol_ButtonActive] = selected_fill;
    c[ImGuiCol_Header] = ImVec4(30.f / 255.f, 38.f / 255.f, 58.f / 255.f, 0.54f);
    c[ImGuiCol_HeaderHovered] = ImVec4(44.f / 255.f, 54.f / 255.f, 80.f / 255.f, 0.72f);
    c[ImGuiCol_HeaderActive] = selected_fill;
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1.f, 1.f, 1.f, 0.024f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(180.f / 255.f, 200.f / 255.f, 240.f / 255.f, 0.20f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(180.f / 255.f, 200.f / 255.f, 240.f / 255.f, 0.36f);
    c[ImGuiCol_ScrollbarGrabActive] = accent;
    c[ImGuiCol_CheckMark] = accent_bright; c[ImGuiCol_SliderGrab] = accent_bright; c[ImGuiCol_NavCursor] = focus;
    c[ImGuiCol_TextSelectedBg] = ImVec4(228.f / 255.f, 17.f / 255.f, 67.f / 255.f, 0.42f);

    style.ScaleAllSizes(scale); style.FontSizeBase = 15.f; style.FontScaleDpi = scale;
}

void draw_ui(App& app, void* handle) {
    const auto state = app.view();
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

    chrome(app, state, window, size);

    if (!state.busy && !ImGui::GetIO().WantTextInput && !ImGui::GetIO().WantCaptureKeyboard && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_O)) {
            if (auto path = choose_file(window); !path.empty()) app.open(path);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_F5)) app.run();
    }

    sidebar_view(app, state, window, size);

    static const Result* last{};
    static int selected = -1, view = 0, status_filter = 0;
    static bool bbcode{}, by_checklist{};
    static char search_buf[128]{};
    static Language last_language = Language::Chinese;
    static std::string post, engineering, header_code, json_dump, copied;

    const auto& result = state.result;
    if (last != result.get() || last_language != language) {
        last = result.get(); last_language = language; selected = -1;
        post = result ? forum_text(*result, bbcode) : "";
        engineering = result ? engineering_text(*result, language) : "";
        header_code = result ? reference_header(*result) : "";
        json_dump = result ? result_json(*result) : "";
        copied.clear();
    }

    const float x = (sidebar_width + 20.f) * s;
    const float width = size.x - x - 20.f * s;
    auto* draw = ImGui::GetWindowDrawList();

    // Top Workspace Title & KPI Strip
    ImGui::SetCursorPos(ImVec2(x, (header_height + 16.f) * s));
    if (result) {
        heading((result->region + "   /   " + result_version(*result)).c_str(), 20.f, text);
        ImGui::SameLine();
        const ImVec2 live_p = ImGui::GetCursorScreenPos();
        draw_pill_badge(draw, ImVec2(live_p.x + 8.f * s, live_p.y + 2.f * s),
                        tr("实机活体验证：外部探针/暂缓", "Live Probe: Deferred / External"), amber, 11.f);

        const size_t methods = static_cast<size_t>(std::count_if(result->recipes.begin(), result->recipes.end(),
            [](const Recipe& recipe) { return (recipe.status == Status::Located || recipe.status == Status::Candidate) && !recipe.body.empty(); }));
        const size_t verified_static = static_cast<size_t>(std::count_if(result->fields.begin(), result->fields.end(),
            [](const Field& f) { return !f.hidden && f.corroboration == CorroborationStatus::VerifiedStatic; }));
        const size_t candidates = result->candidate_count();
        const uint64_t missing_code = result->code_total > result->code_valid ? result->code_total - result->code_valid : 0;

        // 4 Floating Glass KPI Cards
        const float kpi_y = origin.y + (header_height + 50.f) * s;
        const float kpi_h = 74.f * s, kpi_gap = 12.f * s;
        const float kpi_w = (width - kpi_gap * 3.f) * 0.25f;
        draw_kpi_card(draw, ImVec2(origin.x + x, kpi_y), ImVec2(origin.x + x + kpi_w, kpi_y + kpi_h),
                      tr("已定位字段", "LOCATED"), std::to_string(result->located_count()),
                      tr("可直接导出常量", "Export-ready offsets"), emerald);
        draw_kpi_card(draw, ImVec2(origin.x + x + (kpi_w + kpi_gap), kpi_y), ImVec2(origin.x + x + kpi_w * 2.f + kpi_gap, kpi_y + kpi_h),
                      tr("静态候选", "CANDIDATES"), std::to_string(candidates),
                      tr("含射线/技能待实机", "Awaiting live / full cov"), amber);
        draw_kpi_card(draw, ImVec2(origin.x + x + (kpi_w + kpi_gap) * 2.f, kpi_y), ImVec2(origin.x + x + kpi_w * 3.f + kpi_gap * 2.f, kpi_y + kpi_h),
                      tr("双源交叉佐证", "CORROBORATED"), std::to_string(verified_static),
                      tr("4层锚点互证通过", "Verified static anchors"), cyan);
        draw_kpi_card(draw, ImVec2(origin.x + x + (kpi_w + kpi_gap) * 3.f, kpi_y), ImVec2(origin.x + x + width, kpi_y + kpi_h),
                      tr("代码与配方", "COVERAGE"),
                      missing_code == 0 && result->code_total ? "100%" : (std::to_string(missing_code) + "B gap"),
                      std::to_string(methods) + "/" + std::to_string(result->recipes.size()) + tr(" 解码配方", " recipes"),
                      missing_code == 0 && result->code_total ? sapphire : coral);
    } else {
        heading(tr("分析工作台", "Analysis Workspace"), 20.f, text);
        ImGui::SetCursorPosX(x);
        ImGui::TextColored(muted, "%s", tr("4 层原生锚点提取 · UniCore 射线 7 组 · 弹药/换弹契约 · 高速 Scatter DMA PE 采集",
                                           "4-layer native anchor engine · UniCore 7-group raycast · Skill/Ammo contracts · Fast Scatter DMA PE Dump"));
    }

    // Animated Glass Progress Bar when Busy
    if (state.busy) {
        const float py = origin.y + (result ? (header_height + 130.f) : (header_height + 68.f)) * s;
        const ImVec2 p0(origin.x + x, py), p1(origin.x + x + width, py + 4.f * s);
        draw->AddRectFilled(p0, p1, col(ImVec4(1, 1, 1, 0.08f)), 2.f * s);
        const float fill_w = width * std::clamp(state.progress, 0.04f, 1.f);
        add_rounded_gradient_v(draw, p0, ImVec2(p0.x + fill_w, p1.y), col(accent_bright), col(sapphire), 2.f * s);
    }

    const float body_y = (result ? (header_height + 138.f) : (header_height + 84.f)) * s;
    const float body_h = size.y - body_y - (result ? 62.f : 24.f) * s;
    ImGui::SetCursorPos(ImVec2(x, body_y));

    if (!result) {
        // Frosted Glass Hero Welcome State
        const ImVec2 hp0(origin.x + x, origin.y + body_y);
        const ImVec2 hp1(hp0.x + width, hp0.y + body_h);
        draw_glass_panel(draw, hp0, hp1, 14.f * s, card, border_strong, true);

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::BeginChild("##welcome_hero", ImVec2(width, body_h));
        const float top_pad = std::max(28.f * s, body_h * 0.14f);
        ImGui::SetCursorPos(ImVec2(32.f * s, top_pad));
        heading(state.busy ? tr("正在执行分析…", "Analysis in progress…") : tr("准备就绪 · 玻璃态单机分析台", "Ready · Standalone Glass Workspace"), 24.f, text);
        ImGui::SetCursorPosX(32.f * s);
        ImGui::PushTextWrapPos(width - 64.f * s);
        ImGui::TextColored(text_soft, "%s", tr("在左侧选择 CN / World / Nexon 线路，打开离线 PE Dump / 采集目录，或连接 DMA 实时采集并一键导出 IDA 内存布局镜像。",
                                               "Select CN / World / Nexon on the left, open an offline PE Dump or capture folder, or connect live DMA to scan or export an IDA-ready PE dump."));
        ImGui::PopTextWrapPos();

        // Quick Action Buttons inside Hero
        ImGui::Dummy(ImVec2(0, 14.f * s));
        ImGui::SetCursorPosX(32.f * s);
        ImGui::BeginDisabled(state.busy);
        if (glass_button(tr("打开 PE Dump / 结果##hero_open", "Open PE Dump / Result##hero_open"), ImVec2(190.f * s, 38.f * s), true)) {
            if (auto path = choose_file(window); !path.empty()) app.open(path);
        }
        ImGui::SameLine(0, 12.f * s);
        if (glass_button(state.connected ? tr("断开 DMA##hero_dma", "Disconnect DMA##hero_dma") : tr("连接 DMA 设备##hero_dma", "Connect DMA##hero_dma"),
                         ImVec2(160.f * s, 38.f * s), false, false, &sapphire)) {
            if (state.connected) app.disconnect(); else app.connect();
        }
        ImGui::EndDisabled();

        // 3 Glass Feature Capability Cards
        const float card_y = ImGui::GetCursorScreenPos().y + 26.f * s;
        const float avail_w = width - 64.f * s;
        if (hp1.y - card_y > 120.f * s && avail_w > 460.f * s) {
            const float cg = 14.f * s;
            const float cw = (avail_w - cg * 2.f) / 3.f;
            const float ch = std::min(118.f * s, hp1.y - card_y - 24.f * s);
            const struct { const char* title; const char* body; ImVec4 tint; } cards[3]{
                { tr("4 层锚点与双源互证", "4-Layer Native Anchors"),
                  tr("字节 / 调用拓扑 / Capstone 语义骨架 / 交叉佐证，缺失或冲突诚实拒填，永不回填旧基线。",
                     "Bytes, call topology, Capstone skeletons & cross-source checks. Never backfills stale baselines."), cyan },
                { tr("射线 7 组 + 弹药新链路", "Raycast 7-Group + Ammo"),
                  tr("已回灌 UN-R01 预设哈希键与三服回调候选、2026-11-29 +0x48→+0x60/+0x50 选择器与 +0x1928 浮点表。",
                     "Includes UN-R01 preset keys, World/Nexon aux callbacks, +0x48->+0x60/+0x50 selector & +0x1928 float table."), accent_bright },
                { tr("高速 Scatter PE 导出", "Scatter DMA PE Export"),
                  tr("1MiB 批量 Scatter 读取 + 身份稳定性校验 + coverage.json 缺页清单，替代 4KB 静默补零工具。",
                     "1MiB batched scatter DMA + identity guard + coverage.json gap manifest, outperforming 4KB dumpers."), emerald }
            };
            for (int i = 0; i < 3; ++i) {
                const ImVec2 ca(hp0.x + 32.f * s + i * (cw + cg), card_y);
                const ImVec2 cb(ca.x + cw, ca.y + ch);
                draw_glass_panel(draw, ca, cb, 11.f * s, card_elevated, ImVec4(cards[i].tint.x, cards[i].tint.y, cards[i].tint.z, 0.25f), true);
                draw->PushClipRect(ImVec2(ca.x + 4.f * s, ca.y + 4.f * s), ImVec2(cb.x - 4.f * s, cb.y - 4.f * s), true);
                draw->AddCircleFilled(ImVec2(ca.x + 18.f * s, ca.y + 20.f * s), 4.f * s, col(cards[i].tint), 14);
                draw->AddText(bold, 14.f * s, ImVec2(ca.x + 30.f * s, ca.y + 12.f * s), col(text), cards[i].title);
                draw->AddText(regular, 12.5f * s, ImVec2(ca.x + 16.f * s, ca.y + 40.f * s), col(muted),
                              cards[i].body, nullptr, cw - 32.f * s);
                draw->PopClipRect();
            }
            const float strip_y = card_y + ch + 18.f * s;
            if (hp1.y - strip_y > 54.f * s) {
                const ImVec2 sa(hp0.x + 32.f * s, strip_y);
                const ImVec2 sb(hp0.x + 32.f * s + avail_w, strip_y + 42.f * s);
                draw_glass_panel(draw, sa, sb, 10.f * s, card_code, border, false);
                const char* note = tr("三服独立提取：CN (NetEase) · World (US/EU/KR) · Nexon (KR)    |    只读活体探针：外部独立执行，离线扫描不伪造实机验收",
                                      "Isolated region rules: CN (NetEase) · World (US/EU/KR) · Nexon (KR)    |    Live read-only probes: external / deferred");
                draw->PushClipRect(ImVec2(sa.x + 8.f * s, sa.y), ImVec2(sb.x - 8.f * s, sb.y), true);
                draw->AddText(regular, 12.f * s, ImVec2(sa.x + 14.f * s, sa.y + 13.f * s), col(muted), note);
                draw->PopClipRect();
            }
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
                             ImVec2(98.f * s, 28.f * s), false, true, &sapphire))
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
            draw_glass_panel(draw, lp0, lp1, 12.f * s, card, border_strong, true);

            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
            ImGui::BeginChild("##fields_panel", ImVec2(left_w, body_h), ImGuiChildFlags_AlwaysUseWindowPadding);
            draw_filter_toolbar();
            result_rows(*result, selected, q_lower, status_filter, by_checklist, copied);
            ImGui::EndChild();
            ImGui::PopStyleColor();

            ImGui::SetCursorPos(ImVec2(x + left_w + gap, body_y));
        }

        const float right_w = split ? (width - left_w - gap) : width;
        const ImVec2 rp0(origin.x + (split ? (x + left_w + gap) : x), origin.y + body_y);
        const ImVec2 rp1(rp0.x + right_w, rp0.y + body_h);
        draw_glass_panel(draw, rp0, rp1, 12.f * s, card, border_strong, true);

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
            result_rows(*result, selected, q_lower, status_filter, by_checklist, copied);
        } else {
            const std::string& active_doc = view == 1 ? engineering : view == 2 ? header_code : view == 3 ? json_dump : post;
            code_preview(active_doc, "##output_preview");
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        // Bottom Export Action Bar
        ImGui::SetCursorPos(ImVec2(x, size.y - 48.f * s));
        const char* copy_label = view == 1 ? tr("复制参考", "Copy reference")
            : view == 2 ? tr("复制头文件", "Copy header")
            : view == 3 ? tr("复制 JSON", "Copy JSON")
            : tr("复制帖子", "Copy post");
        if (glass_button(copy_label, ImVec2(114.f * s, 32.f * s), false, false, &sapphire)) {
            const std::string& active_doc = view == 1 ? engineering : view == 2 ? header_code : view == 3 ? json_dump : post;
            ImGui::SetClipboardText(active_doc.c_str());
            copied = tr("已复制到剪贴板", "Copied to clipboard");
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(state.busy);
        if (glass_button(tr("另存归档…", "Save as…"), ImVec2(92.f * s, 32.f * s))) {
            if (auto path = choose_folder(window); !path.empty()) app.save(path);
        }
        ImGui::EndDisabled();
        if (!state.saved.empty()) {
            ImGui::SameLine();
            if (glass_button(tr("打开目录", "Open folder"), ImVec2(92.f * s, 32.f * s), false, false, &emerald))
                ShellExecuteW(window, L"open", state.saved.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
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
