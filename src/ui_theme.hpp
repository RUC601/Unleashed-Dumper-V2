#pragma once
#include <imgui.h>

namespace ud::theme {
inline constexpr float header_height = 64.f, sidebar_width = 290.f;
inline constexpr int min_width = 960, min_height = 640;

// Glassmorphism base layers (translucent over Windows Acrylic or deep frosted obsidian)
inline constexpr ImVec4 shell_acrylic{10.f / 255.f, 13.f / 255.f, 22.f / 255.f, 0.72f};
inline constexpr ImVec4 shell_frosted{11.f / 255.f, 14.f / 255.f, 22.f / 255.f, 0.95f};
inline constexpr ImVec4 header_acrylic{8.f / 255.f, 11.f / 255.f, 19.f / 255.f, 0.62f};
inline constexpr ImVec4 header_frosted{13.f / 255.f, 16.f / 255.f, 25.f / 255.f, 0.96f};
inline constexpr ImVec4 sidebar_acrylic{8.f / 255.f, 11.f / 255.f, 19.f / 255.f, 0.66f};
inline constexpr ImVec4 sidebar_frosted{14.f / 255.f, 17.f / 255.f, 26.f / 255.f, 0.97f};

// Floating glass cards & interactive surfaces
inline constexpr ImVec4 card{18.f / 255.f, 23.f / 255.f, 36.f / 255.f, 0.56f};
inline constexpr ImVec4 card_elevated{24.f / 255.f, 30.f / 255.f, 47.f / 255.f, 0.68f};
inline constexpr ImVec4 card_code{10.f / 255.f, 13.f / 255.f, 21.f / 255.f, 0.72f};
inline constexpr ImVec4 control{28.f / 255.f, 35.f / 255.f, 52.f / 255.f, 0.64f};
inline constexpr ImVec4 hover{38.f / 255.f, 48.f / 255.f, 70.f / 255.f, 0.80f};
inline constexpr ImVec4 active_bg{46.f / 255.f, 56.f / 255.f, 82.f / 255.f, 0.88f};

// Glass refraction borders & specular highlights (Lumin + Neverlose aesthetic)
inline constexpr ImVec4 border{175.f / 255.f, 198.f / 255.f, 240.f / 255.f, 0.13f};
inline constexpr ImVec4 border_strong{190.f / 255.f, 212.f / 255.f, 255.f / 255.f, 0.22f};
inline constexpr ImVec4 specular_top{255.f / 255.f, 255.f / 255.f, 255.f / 255.f, 0.14f};
inline constexpr ImVec4 glass_sheen_top{255.f / 255.f, 255.f / 255.f, 255.f / 255.f, 0.055f};
inline constexpr ImVec4 glass_sheen_bot{0.f, 0.f, 0.f, 0.06f};

// Typography (100% crisp opaque text over frosted glass)
inline constexpr ImVec4 text{0.96f, 0.97f, 0.99f, 1.0f};
inline constexpr ImVec4 text_soft{0.80f, 0.84f, 0.91f, 1.0f};
inline constexpr ImVec4 muted{0.56f, 0.62f, 0.73f, 1.0f};

// Brand & Semantic Accents (UN Crimson + Neverlose Sapphire-Ice + Status)
inline constexpr ImVec4 accent{228.f / 255.f, 17.f / 255.f, 67.f / 255.f, 1.0f};
inline constexpr ImVec4 accent_bright{255.f / 255.f, 48.f / 255.f, 102.f / 255.f, 1.0f};
inline constexpr ImVec4 accent_hover{242.f / 255.f, 34.f / 255.f, 84.f / 255.f, 1.0f};
inline constexpr ImVec4 accent_active{186.f / 255.f, 12.f / 255.f, 52.f / 255.f, 1.0f};
inline constexpr ImVec4 selected_fill{228.f / 255.f, 17.f / 255.f, 67.f / 255.f, 0.24f};
inline constexpr ImVec4 selected_border{245.f / 255.f, 52.f / 255.f, 100.f / 255.f, 0.62f};

inline constexpr ImVec4 sapphire{92.f / 255.f, 168.f / 255.f, 255.f / 255.f, 1.0f};
inline constexpr ImVec4 emerald{52.f / 255.f, 211.f / 255.f, 153.f / 255.f, 1.0f};
inline constexpr ImVec4 amber{251.f / 255.f, 191.f / 255.f, 36.f / 255.f, 1.0f};
inline constexpr ImVec4 coral{251.f / 255.f, 113.f / 255.f, 133.f / 255.f, 1.0f};
inline constexpr ImVec4 cyan{56.f / 255.f, 189.f / 255.f, 248.f / 255.f, 1.0f};
inline constexpr ImVec4 focus{1.0f, 0.85f, 0.45f, 1.0f};
}
