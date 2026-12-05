#pragma once

#if defined(VMONI_HAS_IMGUI) && VMONI_HAS_IMGUI
#include <imgui.h>
#include <algorithm>
#include <cmath>

namespace vmoni::ui::skeuo {

// Studio Hardware Console Palette
namespace Palette {
    inline constexpr ImU32 ChassisBg       = IM_COL32(30, 33, 38, 255);    // #1E2126
    inline constexpr ImU32 ChassisHeader   = IM_COL32(40, 44, 52, 255);    // #282C34
    inline constexpr ImU32 WellBg          = IM_COL32(20, 23, 27, 255);    // #14171B
    inline constexpr ImU32 WellInnerShadow = IM_COL32(10, 12, 15, 255);    // #0A0C0F
    inline constexpr ImU32 BevelHighlight  = IM_COL32(66, 73, 86, 255);    // #424956
    inline constexpr ImU32 BevelDark       = IM_COL32(14, 16, 20, 255);    // #0E1014

    inline constexpr ImU32 LedGreen        = IM_COL32(46, 204, 113, 255);  // #2ECC71
    inline constexpr ImU32 LedAmber        = IM_COL32(243, 156, 18, 255);  // #F39C12
    inline constexpr ImU32 LedRed          = IM_COL32(231, 76, 60, 255);   // #E74C3C
    inline constexpr ImU32 LedCyan         = IM_COL32(52, 172, 224, 255);  // #34ACE0
    inline constexpr ImU32 LedOff          = IM_COL32(45, 50, 58, 255);

    inline constexpr ImU32 TextPrimary     = IM_COL32(232, 236, 242, 255);
    inline constexpr ImU32 TextSecondary   = IM_COL32(158, 167, 180, 255);
    inline constexpr ImU32 TextMuted       = IM_COL32(105, 114, 128, 255);
} // namespace Palette

inline void ApplySkeuoStyle() {
    ImGui::StyleColorsDark();
    ImGuiStyle &style = ImGui::GetStyle();

    style.WindowRounding    = 8.0f;
    style.ChildRounding     = 6.0f;
    style.FrameRounding     = 5.0f;
    style.PopupRounding     = 6.0f;
    style.ScrollbarRounding = 6.0f;
    style.GrabRounding      = 4.0f;
    style.TabRounding       = 5.0f;

    style.WindowPadding     = ImVec2(14.0f, 12.0f);
    style.FramePadding      = ImVec2(10.0f, 6.0f);
    style.ItemSpacing       = ImVec2(10.0f, 8.0f);
    style.ItemInnerSpacing  = ImVec2(6.0f, 4.0f);
    style.ScrollbarSize     = 12.0f;
    style.GrabMinSize       = 14.0f;

    style.WindowBorderSize  = 1.0f;
    style.ChildBorderSize   = 1.0f;
    style.FrameBorderSize   = 1.0f;

    ImVec4 *colors = style.Colors;
    colors[ImGuiCol_WindowBg]             = ImVec4(0.118f, 0.129f, 0.149f, 1.00f); // #1E2126
    colors[ImGuiCol_ChildBg]              = ImVec4(0.078f, 0.090f, 0.106f, 1.00f); // #14171B
    colors[ImGuiCol_PopupBg]              = ImVec4(0.110f, 0.122f, 0.141f, 0.98f);
    colors[ImGuiCol_Border]               = ImVec4(0.220f, 0.247f, 0.294f, 0.85f);
    colors[ImGuiCol_BorderShadow]         = ImVec4(0.039f, 0.047f, 0.059f, 0.80f);

    colors[ImGuiCol_FrameBg]              = ImVec4(0.067f, 0.078f, 0.094f, 1.00f); // Recessed input
    colors[ImGuiCol_FrameBgHovered]       = ImVec4(0.094f, 0.110f, 0.133f, 1.00f);
    colors[ImGuiCol_FrameBgActive]        = ImVec4(0.118f, 0.137f, 0.165f, 1.00f);

    colors[ImGuiCol_TitleBg]              = ImVec4(0.137f, 0.153f, 0.180f, 1.00f);
    colors[ImGuiCol_TitleBgActive]        = ImVec4(0.157f, 0.173f, 0.204f, 1.00f);

    colors[ImGuiCol_Button]               = ImVec4(0.204f, 0.227f, 0.267f, 1.00f);
    colors[ImGuiCol_ButtonHovered]        = ImVec4(0.251f, 0.282f, 0.333f, 1.00f);
    colors[ImGuiCol_ButtonActive]         = ImVec4(0.157f, 0.176f, 0.212f, 1.00f);

    colors[ImGuiCol_Header]               = ImVec4(0.184f, 0.208f, 0.247f, 1.00f);
    colors[ImGuiCol_HeaderHovered]        = ImVec4(0.235f, 0.267f, 0.318f, 1.00f);
    colors[ImGuiCol_HeaderActive]         = ImVec4(0.204f, 0.231f, 0.278f, 1.00f);

    colors[ImGuiCol_Tab]                  = ImVec4(0.137f, 0.153f, 0.180f, 1.00f);
    colors[ImGuiCol_TabHovered]           = ImVec4(0.220f, 0.247f, 0.294f, 1.00f);
#if defined(IMGUI_VERSION_NUM) && IMGUI_VERSION_NUM >= 19100
    colors[ImGuiCol_TabSelected]          = ImVec4(0.196f, 0.224f, 0.271f, 1.00f);
#else
    colors[ImGuiCol_TabActive]            = ImVec4(0.196f, 0.224f, 0.271f, 1.00f);
#endif

    colors[ImGuiCol_SliderGrab]           = ImVec4(0.204f, 0.675f, 0.878f, 1.00f);
    colors[ImGuiCol_SliderGrabActive]     = ImVec4(0.290f, 0.749f, 0.941f, 1.00f);
    colors[ImGuiCol_CheckMark]            = ImVec4(0.180f, 0.800f, 0.443f, 1.00f);

    colors[ImGuiCol_Text]                 = ImVec4(0.910f, 0.925f, 0.949f, 1.00f);
    colors[ImGuiCol_TextDisabled]         = ImVec4(0.450f, 0.490f, 0.549f, 1.00f);
}

inline void DrawLedIndicator(ImDrawList *dl, ImVec2 center, float radius, ImU32 color, bool active) {
    // Outer metallic bezel
    dl->AddCircleFilled(center, radius + 2.0f, IM_COL32(14, 16, 20, 255));
    dl->AddCircle(center, radius + 2.0f, IM_COL32(62, 68, 80, 180), 0, 1.0f);

    if (active) {
        // Soft outer glow
        const ImU32 glow = (color & 0x00FFFFFF) | 0x44000000;
        dl->AddCircleFilled(center, radius + 4.5f, glow);
        dl->AddCircleFilled(center, radius, color);
        // Specular highlight dot
        dl->AddCircleFilled(ImVec2(center.x - radius * 0.30f, center.y - radius * 0.30f),
                            std::max(1.2f, radius * 0.28f), IM_COL32(255, 255, 255, 200));
    } else {
        dl->AddCircleFilled(center, radius, Palette::LedOff);
        dl->AddCircleFilled(ImVec2(center.x - radius * 0.25f, center.y - radius * 0.25f),
                            std::max(1.0f, radius * 0.22f), IM_COL32(255, 255, 255, 45));
    }
}

inline bool TactileButton(const char *label, const ImVec2 &size_arg = ImVec2(0, 0),
                          ImU32 accent_col = IM_COL32(58, 66, 80, 255), bool is_selected = false) {
    ImGui::PushID(label);
    const ImVec2 label_size = ImGui::CalcTextSize(label, nullptr, true);
    ImVec2 size = size_arg;
    if (size.x <= 0.0f) size.x = label_size.x + ImGui::GetStyle().FramePadding.x * 2.4f;
    if (size.y <= 0.0f) size.y = label_size.y + ImGui::GetStyle().FramePadding.y * 2.0f;

    const bool pressed = ImGui::InvisibleButton("##btn", size);
    const bool hovered = ImGui::IsItemHovered();
    const bool held    = ImGui::IsItemActive();

    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 p_min = ImGui::GetItemRectMin();
    ImVec2 p_max = ImGui::GetItemRectMax();

    // Physical press offset
    const float y_off = (held || is_selected) ? 1.0f : 0.0f;
    p_min.y += y_off;
    p_max.y += y_off;

    const int r = (accent_col >> IM_COL32_R_SHIFT) & 0xFF;
    const int g = (accent_col >> IM_COL32_G_SHIFT) & 0xFF;
    const int b = (accent_col >> IM_COL32_B_SHIFT) & 0xFF;

    const float mult_top = (held || is_selected) ? 0.85f : (hovered ? 1.18f : 1.06f);
    const float mult_bot = (held || is_selected) ? 0.72f : (hovered ? 0.95f : 0.82f);

    auto scale_col = [&](float m) -> ImU32 {
        return IM_COL32(
            std::clamp(static_cast<int>(r * m), 0, 255),
            std::clamp(static_cast<int>(g * m), 0, 255),
            std::clamp(static_cast<int>(b * m), 0, 255),
            255);
    };

    // Drop shadow under keycap
    if (!held && !is_selected) {
        dl->AddRectFilled(ImVec2(p_min.x, p_min.y + 2.0f), ImVec2(p_max.x, p_max.y + 2.0f),
                          IM_COL32(8, 10, 12, 190), 5.0f);
    }

    // Keycap gradient body
    dl->AddRectFilledMultiColor(p_min, p_max, scale_col(mult_top), scale_col(mult_top),
                                scale_col(mult_bot), scale_col(mult_bot));

    // Outer bevel border
    dl->AddRect(p_min, p_max, IM_COL32(14, 16, 20, 255), 5.0f, 0, 1.0f);
    // Top specular highlight
    dl->AddLine(ImVec2(p_min.x + 3.0f, p_min.y + 1.0f), ImVec2(p_max.x - 3.0f, p_min.y + 1.0f),
                (held || is_selected) ? IM_COL32(255, 255, 255, 25) : IM_COL32(255, 255, 255, 55), 1.0f);

    // Centered label
    const ImVec2 text_pos(
        p_min.x + (size.x - label_size.x) * 0.5f,
        p_min.y + (size.y - label_size.y) * 0.5f);
    dl->AddText(ImVec2(text_pos.x, text_pos.y + 1.0f), IM_COL32(0, 0, 0, 140), label);
    dl->AddText(text_pos, Palette::TextPrimary, label);

    ImGui::PopID();
    return pressed;
}

inline bool BeginRackModule(const char *id, const char *title, const ImVec2 &size = ImVec2(0, 0),
                            ImU32 status_led = 0, bool led_active = false) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.078f, 0.090f, 0.106f, 1.00f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 7.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));

    const bool open = ImGui::BeginChild(id, size, ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 w_min = ImGui::GetWindowPos();
    const ImVec2 w_max = ImVec2(w_min.x + ImGui::GetWindowWidth(), w_min.y + ImGui::GetWindowHeight());

    // Inner top shadow for recessed well feel
    dl->AddLine(ImVec2(w_min.x + 4.0f, w_min.y + 1.0f), ImVec2(w_max.x - 4.0f, w_min.y + 1.0f),
                Palette::WellInnerShadow, 2.0f);

    // Module header bar
    if (title && title[0] != '\0') {
        const float header_h = 26.0f;
        dl->AddRectFilled(w_min, ImVec2(w_max.x, w_min.y + header_h), Palette::ChassisHeader, 6.0f,
                          ImDrawFlags_RoundCornersTop);
        dl->AddLine(ImVec2(w_min.x, w_min.y + header_h), ImVec2(w_max.x, w_min.y + header_h),
                    Palette::BevelDark, 1.0f);

        float text_x = w_min.x + 12.0f;
        if (status_led != 0) {
            DrawLedIndicator(dl, ImVec2(w_min.x + 16.0f, w_min.y + header_h * 0.5f), 4.2f, status_led, led_active);
            text_x = w_min.x + 28.0f;
        }
        dl->AddText(ImVec2(text_x, w_min.y + 6.0f), Palette::TextPrimary, title);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + header_h - 4.0f);
    }
    return open;
}

inline void EndRackModule() {
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

inline void SegmentedMeter(const char *label, float fraction, const char *overlay_text, ImU32 fill_col) {
    fraction = std::clamp(fraction, 0.0f, 1.0f);
    ImGui::TextColored(ImVec4(0.62f, 0.65f, 0.71f, 1.0f), "%s", label);
    ImGui::SameLine(110.0f);

    const float avail_w = std::max(120.0f, ImGui::GetContentRegionAvail().x);
    const float bar_h = 18.0f;
    const ImVec2 p_min = ImGui::GetCursorScreenPos();
    const ImVec2 p_max(p_min.x + avail_w, p_min.y + bar_h);

    ImDrawList *dl = ImGui::GetWindowDrawList();
    // Recessed meter housing
    dl->AddRectFilled(p_min, p_max, IM_COL32(10, 12, 15, 255), 4.0f);
    dl->AddRect(p_min, p_max, Palette::BevelHighlight, 4.0f, 0, 1.0f);

    const int segments = 20;
    const float pad = 3.0f;
    const float inner_w = avail_w - pad * 2.0f;
    const float seg_gap = 2.0f;
    const float seg_w = (inner_w - seg_gap * (segments - 1)) / static_cast<float>(segments);
    const int lit_segments = static_cast<int>(std::round(fraction * segments));

    for (int i = 0; i < segments; ++i) {
        const float sx = p_min.x + pad + i * (seg_w + seg_gap);
        const ImVec2 s_min(sx, p_min.y + pad);
        const ImVec2 s_max(sx + seg_w, p_max.y - pad);
        ImU32 col = (i < lit_segments) ? fill_col : IM_COL32(28, 32, 38, 255);
        if (i < lit_segments && i >= segments - 3) {
            col = Palette::LedRed; // Peak zone
        } else if (i < lit_segments && i >= segments - 6) {
            col = Palette::LedAmber; // Warn zone
        }
        dl->AddRectFilled(s_min, s_max, col, 1.5f);
    }

    if (overlay_text) {
        const ImVec2 ts = ImGui::CalcTextSize(overlay_text);
        dl->AddText(ImVec2(p_max.x - ts.x - 6.0f, p_min.y + (bar_h - ts.y) * 0.5f),
                    Palette::TextPrimary, overlay_text);
    }

    ImGui::Dummy(ImVec2(avail_w, bar_h));
}

} // namespace vmoni::ui::skeuo
#endif
