#pragma once

#include "editor.hpp"

namespace maha::studio::ui {
inline constexpr ImU32 accent = IM_COL32(74, 220, 196, 255);
inline constexpr ImU32 aqua = IM_COL32(128, 230, 213, 255);
inline constexpr ImU32 sky = IM_COL32(130, 185, 255, 255);
inline constexpr ImU32 amber = IM_COL32(255, 192, 104, 255);
inline constexpr ImU32 muted = IM_COL32(146, 159, 179, 255);
inline constexpr ImU32 ink = IM_COL32(225, 231, 240, 255);
inline constexpr ImU32 red = IM_COL32(252, 123, 130, 255);
inline constexpr ImU32 violet = IM_COL32(185, 156, 250, 255);
inline constexpr ImU32 line = IM_COL32(54, 62, 75, 255);
inline constexpr ImU32 surface = IM_COL32(32, 37, 46, 255);
inline constexpr ImU32 inset = IM_COL32(24, 28, 36, 255);
inline constexpr ImU32 top = IM_COL32(21, 25, 32, 255);

inline ImVec4 color(ImU32 rgba) { return ImGui::ColorConvertU32ToFloat4(rgba); }
inline void tint(ImU32 rgba, const std::string& text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, rgba);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopStyleColor();
}
inline void gap(float h) { ImGui::Dummy({0, h}); }
inline bool popup() { return ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup); }
inline std::string short_id(const std::string& id) { return id.substr(0, 6) + "..." + id.substr(id.size() - 4); }
inline void strong(Theme& theme, const char* label)
{
    ImGui::PushFont(theme.bold, 0);
    ImGui::TextUnformatted(label);
    ImGui::PopFont();
}
void icon(Glyph glyph, ImVec2 center, ImU32 rgba, float size = 16);
void badge(const char* label, ImU32 rgba);
std::string profile_label(const std::string& profile);
}
