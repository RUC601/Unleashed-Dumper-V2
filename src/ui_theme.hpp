#pragma once
#include <array>
#include <cstdint>
#include <imgui.h>

namespace ud::theme {
inline constexpr float header_height = 76.f, sidebar_width = 294.f;
inline constexpr float header_switch_height = 32.f;
inline constexpr float header_ws_offset = 22.f, header_ws_width = 196.f;
inline constexpr float header_lang_offset = 230.f, header_lang_width = 140.f;
inline constexpr float header_glass_offset = 382.f, header_glass_width = 152.f;
inline constexpr float header_toolbar_left_offset = header_ws_offset - 2.f;
inline constexpr float header_toolbar_right_offset = header_glass_offset + header_glass_width + 4.f;
inline constexpr int min_width = 960, min_height = 640;

// 4 selectable glass translucency presets (0 = Deep Smoke, 1 = Cool Clear [default], 2 = High Crystal, 3 = Ultra Clear)
struct GlassPreset {
    const char* name_zh;
    const char* name_en;
    float shell_a;
    float header_a;
    float sidebar_a;
    float card_a;
    float card_elevated_a;
    float code_a;
    float border_a;
    float border_strong_a;
    uint32_t acrylic_tint_abgr; // AABBGGRR passed to SetWindowCompositionAttribute
};

inline constexpr std::array<GlassPreset, 4> glass_presets{{
    {"深烟玻璃", "Deep Smoke",  0.58f, 0.52f, 0.56f, 0.46f, 0.58f, 0.68f, 0.14f, 0.22f, 0x46100E0Cu},
    {"冷透亚克力", "Cool Acrylic", 0.36f, 0.30f, 0.34f, 0.30f, 0.42f, 0.56f, 0.16f, 0.26f, 0x2A100E0Cu},
    {"高透晶体", "High Crystal", 0.22f, 0.18f, 0.22f, 0.22f, 0.32f, 0.48f, 0.18f, 0.30f, 0x18100E0Cu},
    {"极透冰晶", "Ultra Clear",  0.11f, 0.09f, 0.12f, 0.15f, 0.24f, 0.42f, 0.20f, 0.34f, 0x0C100E0Cu},
}};

inline const GlassPreset& preset_at(int idx) {
    if (idx < 0) idx = 0;
    if (idx >= static_cast<int>(glass_presets.size())) idx = static_cast<int>(glass_presets.size()) - 1;
    return glass_presets[static_cast<size_t>(idx)];
}

// Neutral UN charcoal-obsidian glass surfaces (zero blue/purple cast)
inline constexpr ImVec4 base_shell_rgb{11.f / 255.f, 12.f / 255.f, 15.f / 255.f, 1.0f};
inline constexpr ImVec4 base_header_rgb{9.f / 255.f, 10.f / 255.f, 13.f / 255.f, 1.0f};
inline constexpr ImVec4 base_sidebar_rgb{10.f / 255.f, 11.f / 255.f, 14.f / 255.f, 1.0f};
inline constexpr ImVec4 base_card_rgb{18.f / 255.f, 19.f / 255.f, 24.f / 255.f, 1.0f};
inline constexpr ImVec4 base_elev_rgb{24.f / 255.f, 26.f / 255.f, 32.f / 255.f, 1.0f};
inline constexpr ImVec4 base_code_rgb{12.f / 255.f, 13.f / 255.f, 17.f / 255.f, 1.0f};

// Frosted dark opaque fallback values
inline constexpr ImVec4 shell_frosted{14.f / 255.f, 15.f / 255.f, 19.f / 255.f, 0.95f};
inline constexpr ImVec4 header_frosted{12.f / 255.f, 13.f / 255.f, 17.f / 255.f, 0.97f};
inline constexpr ImVec4 sidebar_frosted{13.f / 255.f, 14.f / 255.f, 18.f / 255.f, 0.97f};

// Interactive controls
inline constexpr ImVec4 control{26.f / 255.f, 28.f / 255.f, 34.f / 255.f, 0.44f};
inline constexpr ImVec4 hover{38.f / 255.f, 40.f / 255.f, 48.f / 255.f, 0.66f};
inline constexpr ImVec4 active_bg{46.f / 255.f, 48.f / 255.f, 58.f / 255.f, 0.78f};

// Clean neutral glass specular edges
inline constexpr ImVec4 border_rgb{220.f / 255.f, 224.f / 255.f, 232.f / 255.f, 1.0f};
inline constexpr ImVec4 specular_top{255.f / 255.f, 255.f / 255.f, 255.f / 255.f, 0.16f};
inline constexpr ImVec4 glass_sheen_top{255.f / 255.f, 255.f / 255.f, 255.f / 255.f, 0.055f};
inline constexpr ImVec4 glass_sheen_bot{0.f, 0.f, 0.f, 0.06f};

// Typography (luminous crisp white hierarchy over translucent acrylic glass)
inline constexpr ImVec4 text{1.0f, 1.0f, 1.0f, 1.0f};
inline constexpr ImVec4 text_soft{0.93f, 0.95f, 0.98f, 1.0f};
inline constexpr ImVec4 muted{0.73f, 0.76f, 0.82f, 1.0f};
inline constexpr ImVec4 text_glow{1.0f, 1.0f, 1.0f, 0.24f};
inline constexpr ImVec4 text_shadow{0.0f, 0.0f, 0.0f, 0.48f};

// Official UN Brand Crimson (#E41143 / #A90A2E — matches un-dma-v3 Theme.hpp, never pinkish)
inline constexpr ImVec4 accent{228.f / 255.f, 17.f / 255.f, 67.f / 255.f, 1.0f};
inline constexpr ImVec4 accent_hover{240.f / 255.f, 26.f / 255.f, 76.f / 255.f, 1.0f};
inline constexpr ImVec4 accent_active{169.f / 255.f, 10.f / 255.f, 46.f / 255.f, 1.0f};
inline constexpr ImVec4 selected_fill{228.f / 255.f, 17.f / 255.f, 67.f / 255.f, 0.20f};
inline constexpr ImVec4 selected_border{228.f / 255.f, 17.f / 255.f, 67.f / 255.f, 0.78f};

// Restrained status tones (Stay Cool: only connected/located green + subtle amber for candidates)
inline constexpr ImVec4 emerald{47.f / 255.f, 212.f / 255.f, 123.f / 255.f, 1.0f};
inline constexpr ImVec4 amber{217.f / 255.f, 164.f / 255.f, 65.f / 255.f, 1.0f};
inline constexpr ImVec4 focus{228.f / 255.f, 17.f / 255.f, 67.f / 255.f, 0.90f};
}
