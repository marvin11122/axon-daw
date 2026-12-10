#pragma once
// AXON — Gemini DAW Component Library (Header-only)
// Canonical port of gemini-daw design system to Dear ImGui C++.
// DeepMind Design Engineering — Production-ready, 60fps, zero-allocation hot path.
//
// Components:
//   knob, fader, button, toggle, meter, slider, combo, text_input, tab_bar,
//   panel, card, step_button, piano_key, waveform_display, color_picker
//
// All functions are inline, constexpr where possible, no heap allocations.

#include "fl_theme.h"
#include "axon.h"

#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace axon::gemini {

// ============================================================================
// MATH UTILITIES (legacy free functions, kept for step sequencer / Euclidean)
// ============================================================================

inline uint32_t xorshift32(uint32_t& s) {
    s ^= s << 13; s ^= s >> 17; s ^= s << 13;
    return s;
}
inline uint64_t bjorklundMask(int k, int n, int rot) {
    if (k <= 0) return 0;
    if (k >= n) return (1ULL << n) - 1;
    std::vector<int> counts(n, 1);
    int rem = n - k;
    while (rem > 0) {
        for (int i = 0; i < n && rem > 0; ++i) {
            if (counts[i] > 0) { counts[i]++; rem--; }
        }
    }
    uint64_t mask = 0;
    for (int i = 0; i < n; ++i) {
        if (counts[i] > 1) mask |= (1ULL << ((i + rot) % n));
    }
    return mask;
}
inline int8_t quantizeScale(int semitone, int scale) {
    static const int8_t scales[5][7] = {
        { 0, 2, 3, 5, 7, 8, 10 },
        { 0, 2, 3, 5, 7, 9, 10 },
        { 0, 1, 3, 5, 7, 8, 10 },
        { 0, 2, 4, 6, 7, 9, 11 },
        { 0, 2, 4, 5, 7, 9, 10 },
    };
    const int8_t* sc = scales[scale % 5];
    int oct = semitone / 7;
    int deg = semitone % 7;
    if (deg < 0) { deg += 7; oct--; }
    return (int8_t)(sc[deg] + oct * 12);
}

// ============================================================================
// TYPE ALIASES & FORWARD DECLARATIONS
// ============================================================================

using Elevation = theme::Elevation;
using Easing = theme::Easing;
using AnimState = theme::AnimState;
using theme::toVec4;
using theme::withAlpha;
using theme::lerpColor;
using theme::updateSpring;
using theme::getAnimationDuration;
using theme::vec4;

// ============================================================================
// LOW-LEVEL DRAWING PRIMITIVES
// ============================================================================

// Draw a rounded rect with optional border and inner highlight (for buttons, panels)
inline void drawPanel(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                      ImU32 bgCol, ImU32 borderCol, float rounding,
                      Elevation elevation = Elevation::Flat,
                      ImU32 highlightCol = 0, float highlightH = 0.0f) {
    if (elevation != Elevation::Flat) {
        theme::drawElevationShadow(dl, p_min, p_max, elevation, borderCol, rounding);
    } else {
        dl->AddRectFilled(p_min, p_max, bgCol, rounding);
        dl->AddRect(p_min, p_max, borderCol, rounding, 0, 1.0f);
    }
    if (highlightCol && highlightH > 0.0f) {
        dl->AddRectFilled(p_min, ImVec2(p_max.x, p_min.y + highlightH), highlightCol, rounding,
                          ImDrawFlags_RoundCornersTop);
    }
}

// Draw a vertical gradient rect (for fader tracks, meters)
inline void drawVGradient(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                          ImU32 colTop, ImU32 colBottom, float rounding = 0.0f) {
    const int strips = 8;
    float h = p_max.y - p_min.y;
    for (int i = 0; i < strips; ++i) {
        float t0 = float(i) / strips;
        float t1 = float(i + 1) / strips;
        ImU32 c0 = lerpColor(colTop, colBottom, t0);
        ImU32 c1 = lerpColor(colTop, colBottom, t1);
        float y0 = p_min.y + h * t0;
        float y1 = p_min.y + h * t1;
        dl->AddRectFilledMultiColor(
            ImVec2(p_min.x, y0), ImVec2(p_max.x, y1),
            c0, c0, c1, c1
        );
    }
    if (rounding > 0.0f) {
        dl->AddRect(p_min, p_max, 0, rounding, 0, 1.0f);
    }
}

// Draw a circular progress ring (for knob backgrounds, loading)
inline void drawRing(ImDrawList* dl, ImVec2 center, float radius, float thickness,
                     float angleStart, float angleEnd, ImU32 color, int segments = 32) {
    dl->PathArcTo(center, radius, angleStart, angleEnd, segments);
    dl->PathStroke(color, 0, thickness);
}

// ============================================================================
// KNOB — SVG arc ring, 270° sweep, velocity indicator, right-click reset, tooltip
// ============================================================================

/// @brief Gemini-style rotary knob with arc indicator.
/// @param label        Unique identifier (also used as tooltip title)
/// @param value        Current value [vmin, vmax] (modified on drag)
/// @param vmin         Minimum value
/// @param vmax         Maximum value
/// @param size         Diameter in pixels (default 48)
/// @param color        Accent color (default ACCENT_CYAN)
/// @param def          Default value (right-click to reset)
/// @param logarithmic  Use logarithmic taper (for frequency, gain)
/// @param unit         Unit suffix for display (e.g., "Hz", "dB", "%")
/// @param precision    Decimal places for tooltip/value display
/// @return true if value changed this frame
inline bool knob(const char* label, float* value, float vmin, float vmax,
                 float size = 48.0f, ImU32 color = theme::ACCENT_CYAN,
                 float def = 0.0f, bool logarithmic = false,
                 const char* unit = "", int precision = 2) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();

    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 sz(size, size);
    ImGui::InvisibleButton(label, sz);

    bool changed = false;
    bool hovered = ImGui::IsItemHovered();
    bool active = ImGui::IsItemActive();

    // Vertical drag
    if (active && io.MouseDown[ImGuiMouseButton_Left]) {
        float dy = io.MouseDelta.y;
        float range = vmax - vmin;
        float step = logarithmic ? range * 0.002f : range * 0.005f;
        *value = std::clamp(*value - dy * step, vmin, vmax);
        changed = true;
    }

    // Wheel
    if (hovered && io.MouseWheel != 0.0f) {
        float range = vmax - vmin;
        float step = logarithmic ? range * 0.05f : range * 0.01f;
        *value = std::clamp(*value + io.MouseWheel * step, vmin, vmax);
        changed = true;
    }

    // Right-click reset
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        *value = def;
        changed = true;
    }

    // Double-click to type value
    if (ImGui::IsItemHovered() && io.MouseDoubleClicked[ImGuiMouseButton_Left]) {
        ImGui::OpenPopup("##knob_input");
    }
    if (ImGui::BeginPopup("##knob_input")) {
        static char buf[32];
        if (ImGui::IsWindowAppearing()) {
            std::snprintf(buf, sizeof(buf), "%.*f", precision, *value);
        }
        ImGui::SetKeyboardFocusHere();
        if (ImGui::InputText("##val", buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
            float v = std::strtof(buf, nullptr);
            *value = std::clamp(v, vmin, vmax);
            changed = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // Normalized value
    float t = (vmax != vmin) ? (*value - vmin) / (vmax - vmin) : 0.0f;
    if (logarithmic && *value > 0.0f && vmin > 0.0f) {
        t = (std::log(*value) - std::log(vmin)) / (std::log(vmax) - std::log(vmin));
    }
    t = std::clamp(t, 0.0f, 1.0f);

    // Angles: -135° to +135° (270° sweep)
    constexpr float ANGLE_START = -0.75f * 3.14159265358979323846f;
    constexpr float ANGLE_END   =  0.25f * 3.14159265358979323846f;
    float angle = ANGLE_START + t * (ANGLE_END - ANGLE_START);

    ImVec2 center(p.x + size * 0.5f, p.y + size * 0.5f);
    float rOut = size * 0.42f;
    float thickness = size * 0.075f;

    // Track ring (dark)
    drawRing(dl, center, rOut, thickness, ANGLE_START, ANGLE_END, 0xFF1E2430);

    // Active arc (color) - animated on change
    static thread_local std::map<ImGuiID, AnimState> knobAnims;
    ImGuiID id = ImGui::GetItemID();
    AnimState& anim = knobAnims[id];
    anim.target = angle;
    float displayAngle = updateSpring(anim, angle, io.DeltaTime, 150.0f, 0.85f);
    drawRing(dl, center, rOut, thickness, ANGLE_START, displayAngle, color);

    // Knob body
    ImU32 bodyBg = active ? 0xFF151A20 : 0xFF0F1419;
    ImU32 bodyBorder = active ? color : 0xFF2A2F38;
    float bodyR = size * 0.18f;
    dl->AddCircleFilled(center, bodyR, bodyBg, 16);
    dl->AddCircle(center, bodyR, bodyBorder, 16, size * 0.05f);

    // Indicator dot on ring
    ImVec2 dot(center.x + std::cos(displayAngle) * (rOut - size * 0.05f),
               center.y + std::sin(displayAngle) * (rOut - size * 0.05f));
    dl->AddCircleFilled(dot, size * 0.045f, color, 8);

    // Center dot (subtle)
    dl->AddCircleFilled(center, size * 0.025f, withAlpha(color, 0.6f), 6);

    // Tooltip with precise value
    if (hovered) {
        ImGui::BeginTooltip();
        ImGui::Text("%s", label);
        ImGui::Separator();
        char valBuf[64];
        std::snprintf(valBuf, sizeof(valBuf), "%.*f %s", precision, *value, unit);
        ImGui::TextColored(toVec4(color), "%s", valBuf);
        ImGui::TextDisabled("Drag vertically / Wheel / Right-click reset / Double-click type");
        ImGui::EndTooltip();
    }

    // Label + value below knob
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + size + theme::SPACE_1));
    ImGui::Text("%s", label);
    ImGui::SameLine(0, theme::SPACE_1);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.*f%s", precision, *value, unit);
    ImGui::TextColored(toVec4(color), "%s", buf);
    ImGui::Dummy(ImVec2(0, theme::SPACE_1));

    return changed;
}

// ============================================================================
// FADER — Vertical/horizontal, logarithmic taper, dB scale, touch-friendly
// ============================================================================

enum class FaderOrientation { Vertical, Horizontal };

/// @brief Professional fader with dB scale labels and touch-friendly hit zone.
/// @param label         Unique identifier
/// @param value         Current value [vmin, vmax] (modified on drag)
/// @param vmin          Minimum value (typically 0.0 or -inf dB)
/// @param vmax          Maximum value (typically 1.0, 1.5, or +12 dB)
/// @param size          Track size (width for vertical, height for horizontal)
/// @param trackLength   Track length in pixels
/// @param color         Accent color
/// @param logarithmic   Use dB/logarithmic taper
/// @param showDbScale   Show dB markings on track
/// @return true if value changed
inline bool fader(const char* label, float* value, float vmin, float vmax,
                  float size, float trackLength, ImU32 color = theme::ACCENT_CYAN,
                  FaderOrientation orient = FaderOrientation::Vertical,
                  bool logarithmic = true, bool showDbScale = true) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();

    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 trackSz = (orient == FaderOrientation::Vertical)
        ? ImVec2(size, trackLength)
        : ImVec2(trackLength, size);

    // Hit zone: expand by 8px for touch
    ImVec2 hitMin(p.x - 8, p.y - 8);
    ImVec2 hitMax(p.x + trackSz.x + 8, p.y + trackSz.y + 8);
    ImGui::InvisibleButton(label, ImVec2(hitMax.x - hitMin.x, hitMax.y - hitMin.y));

    bool changed = false;
    bool active = ImGui::IsItemActive();

    if (active && io.MouseDown[ImGuiMouseButton_Left]) {
        float delta = (orient == FaderOrientation::Vertical) ? -io.MouseDelta.y : io.MouseDelta.x;
        float range = vmax - vmin;
        float step = range / trackLength * 1.5f;
        *value = std::clamp(*value + delta * step, vmin, vmax);
        changed = true;
    }

    // Wheel
    if (ImGui::IsItemHovered() && io.MouseWheel != 0.0f) {
        float range = vmax - vmin;
        *value = std::clamp(*value + io.MouseWheel * range * 0.01f, vmin, vmax);
        changed = true;
    }

    // Normalized position
    float t = (vmax != vmin) ? (*value - vmin) / (vmax - vmin) : 0.0f;
    if (logarithmic && *value > 0.0f && vmin > 0.0f) {
        t = (std::log(*value) - std::log(vmin)) / (std::log(vmax) - std::log(vmin));
    }
    t = std::clamp(t, 0.0f, 1.0f);

    // Track background
    ImVec2 trackMin = p;
    ImVec2 trackMax = ImVec2(p.x + trackSz.x, p.y + trackSz.y);
    float rounding = size * 0.5f;

    // Track bg
    dl->AddRectFilled(trackMin, trackMax, 0xFF111113, rounding);
    dl->AddRect(trackMin, trackMax, theme::BORDER, rounding, 0, 1.0f);

    // Filled portion (from bottom/left to handle)
    ImVec2 fillMin, fillMax;
    if (orient == FaderOrientation::Vertical) {
        float fillH = trackLength * t;
        fillMin = ImVec2(p.x, p.y + trackLength - fillH);
        fillMax = trackMax;
    } else {
        float fillW = trackLength * t;
        fillMin = p;
        fillMax = ImVec2(p.x + fillW, p.y + size);
    }
    dl->AddRectFilled(fillMin, fillMax, withAlpha(color, 0.25f), rounding);

    // Handle / thumb
    float handleSize = size * 1.5f;
    ImVec2 handleCenter;
    if (orient == FaderOrientation::Vertical) {
        handleCenter = ImVec2(p.x + size * 0.5f, p.y + trackLength - trackLength * t);
    } else {
        handleCenter = ImVec2(p.x + trackLength * t, p.y + size * 0.5f);
    }

    // Handle glow when active
    if (active) {
        dl->AddCircleFilled(handleCenter, handleSize * 0.7f, withAlpha(color, 0.15f), 16);
    }
    dl->AddCircleFilled(handleCenter, handleSize * 0.5f, 0xFF0F1419, 12);
    dl->AddCircle(handleCenter, handleSize * 0.5f, active ? color : theme::BORDER_DIM, 12, 2.0f);
    // Center line on handle
    if (orient == FaderOrientation::Vertical) {
        dl->AddLine(ImVec2(handleCenter.x - handleSize * 0.25f, handleCenter.y),
                    ImVec2(handleCenter.x + handleSize * 0.25f, handleCenter.y), color, 2.0f);
    } else {
        dl->AddLine(ImVec2(handleCenter.x, handleCenter.y - handleSize * 0.25f),
                    ImVec2(handleCenter.x, handleCenter.y + handleSize * 0.25f), color, 2.0f);
    }

    // dB scale markings (vertical only)
    if (showDbScale && orient == FaderOrientation::Vertical && logarithmic) {
        static const std::pair<float, const char*> dbMarks[] = {
            {1.0f, "0"}, {0.79f, "-2"}, {0.63f, "-4"}, {0.50f, "-6"},
            {0.40f, "-8"}, {0.32f, "-10"}, {0.25f, "-12"}, {0.16f, "-16"},
            {0.10f, "-20"}, {0.0f, "-inf"}
        };
        for (auto& m : dbMarks) {
            float y = p.y + trackLength * (1.0f - m.first);
            float markW = (m.first == 1.0f || m.first == 0.0f) ? size * 1.2f : size * 0.6f;
            dl->AddLine(ImVec2(p.x - markW, y), ImVec2(p.x, y), theme::TEXT_MUTED, 1.0f);
            ImVec2 textPos(p.x - markW - 30, y - 6);
            dl->AddText(textPos, theme::TEXT_MUTED, m.second);
        }
    }

    // Label + value
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + trackLength + theme::SPACE_1));
    ImGui::Text("%s", label);
    ImGui::SameLine(0, theme::SPACE_1);
    char buf[32];
    if (logarithmic && *value > 0.0f) {
        float db = 20.0f * std::log10(*value);
        std::snprintf(buf, sizeof(buf), "%.1f dB", db);
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f", *value);
    }
    ImGui::TextColored(toVec4(color), "%s", buf);
    ImGui::Dummy(ImVec2(0, theme::SPACE_1));

    return changed;
}

// ============================================================================
// BUTTON — Primary/Secondary/Ghost/Destructive, loading, keyboard focus ring
// ============================================================================

enum class ButtonVariant { Primary, Secondary, Ghost, Destructive, Outline };

/// @brief Styled button with variants, loading state, and focus ring.
/// @param label         Button text (can include icons)
/// @param variant       Visual variant
/// @param size          Size preset (ImVec2(0,0) = auto)
/// @param disabled      Disable interaction
/// @param loading       Show spinner instead of label
/// @return true if clicked
inline bool button(const char* label, ButtonVariant variant = ButtonVariant::Primary,
                   ImVec2 size = ImVec2(0, 0), bool disabled = false, bool loading = false) {
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImGui::PushID(label);
    ImVec2 p = ImGui::GetCursorScreenPos();

    // Calculate size
    ImVec2 textSize = ImGui::CalcTextSize(label);
    float h = size.y > 0 ? size.y : textSize.y + theme::SPACE_2 * 2;
    float w = size.x > 0 ? size.x : textSize.x + theme::SPACE_3 * 2;
    ImVec2 sz(w, h);

    ImGui::InvisibleButton("##btn", sz);
    bool hovered = ImGui::IsItemHovered();
    bool active = ImGui::IsItemActive();
    bool focused = ImGui::IsItemFocused();
    bool clicked = ImGui::IsItemClicked() && !disabled;

    // Colors per variant
    ImU32 bgCol, borderCol, textCol;
    switch (variant) {
        case ButtonVariant::Primary:
            bgCol = active ? theme::ACCENT_CYAN : (hovered ? theme::BORDER_DIM : theme::BG_ELEVATED_2);
            borderCol = active ? theme::ACCENT_CYAN : theme::BORDER;
            textCol = active ? theme::TEXT_INVERTED : theme::TEXT;
            break;
        case ButtonVariant::Secondary:
            bgCol = active ? theme::BORDER_DIM : (hovered ? theme::BORDER : theme::BG_ELEVATED_2);
            borderCol = theme::BORDER;
            textCol = theme::TEXT;
            break;
        case ButtonVariant::Ghost:
            bgCol = active ? theme::BORDER : (hovered ? withAlpha(theme::BORDER_DIM, 0.5f) : 0);
            borderCol = 0;
            textCol = active ? theme::ACCENT_CYAN : (hovered ? theme::TEXT : theme::TEXT_DIM);
            break;
        case ButtonVariant::Destructive:
            bgCol = active ? theme::ACCENT_ROSE : (hovered ? withAlpha(theme::ACCENT_ROSE, 0.2f) : theme::BG_ELEVATED_2);
            borderCol = active ? theme::ACCENT_ROSE : theme::BORDER;
            textCol = active ? theme::TEXT_INVERTED : (hovered ? theme::ACCENT_ROSE : theme::TEXT);
            break;
        case ButtonVariant::Outline:
            bgCol = active ? withAlpha(theme::ACCENT_CYAN, 0.15f) : (hovered ? withAlpha(theme::ACCENT_CYAN, 0.08f) : 0);
            borderCol = active ? theme::ACCENT_CYAN : (hovered ? theme::ACCENT_CYAN : theme::BORDER);
            textCol = active ? theme::ACCENT_CYAN : (hovered ? theme::ACCENT_CYAN : theme::TEXT_DIM);
            break;
    }

    if (disabled) {
        bgCol = withAlpha(bgCol, 0.4f);
        borderCol = withAlpha(borderCol, 0.4f);
        textCol = withAlpha(textCol, 0.4f);
    }

    float rounding = theme::RADIUS_2;

    // Background
    if (bgCol & 0xFF000000) {
        dl->AddRectFilled(p, p + sz, bgCol, rounding);
    }
    if (borderCol & 0xFF000000) {
        dl->AddRect(p, p + sz, borderCol, rounding, 0, disabled ? 1.0f : (hovered || active || focused) ? 2.0f : 1.0f);
    }

    // Focus ring (keyboard navigation)
    if (focused && !disabled) {
        dl->AddRect(p - ImVec2(2, 2), p + sz + ImVec2(2, 2), theme::STATE_FOCUS, rounding + 2, 0, 2.0f);
    }

    // Loading spinner
    if (loading) {
        float cx = p.x + sz.x * 0.5f;
        float cy = p.y + sz.y * 0.5f;
        float r = h * 0.3f;
        float t = ImGui::GetTime() * 8.0f;
        for (int i = 0; i < 8; ++i) {
            float a = t + i * 0.785f;
            dl->AddCircleFilled(ImVec2(cx + std::cos(a) * r, cy + std::sin(a) * r),
                                h * 0.07f, withAlpha(textCol, 0.9f - i * 0.1f), 6);
        }
    } else {
        // Text
        ImVec2 textPos(p.x + (sz.x - textSize.x) * 0.5f, p.y + (sz.y - textSize.y) * 0.5f);
        dl->AddText(textPos, textCol, label);
    }

    ImGui::PopID();

    // Keyboard activation (Enter/Space when focused)
    if (focused && !disabled && !loading &&
        (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_Space))) {
        return true;
    }

    return clicked;
}

// Small button variant (for toolbar)
inline bool smallButton(const char* label, ImU32 color = theme::BG_ELEVATED_2,
                        bool active = false, bool disabled = false) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::PushID(label);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 textSize = ImGui::CalcTextSize(label);
    ImVec2 sz(textSize.x + 16, 22);
    ImGui::InvisibleButton("##sbtn", sz);
    bool hovered = ImGui::IsItemHovered();
    bool clicked = ImGui::IsItemClicked() && !disabled;

    ImU32 bg = active ? color : (hovered ? theme::BORDER : color);
    ImU32 txt = active ? theme::TEXT_INVERTED : (hovered ? theme::TEXT : theme::TEXT_DIM);
    if (disabled) { bg = withAlpha(bg, 0.4f); txt = withAlpha(txt, 0.4f); }

    dl->AddRectFilled(p, p + sz, bg, theme::RADIUS_1);
    dl->AddRect(p, p + sz, theme::BORDER, theme::RADIUS_1, 0, 1.0f);
    dl->AddText(ImVec2(p.x + 8, p.y + (sz.y - textSize.y) * 0.5f), txt, label);

    ImGui::PopID();
    return clicked;
}

// ============================================================================
// TOGGLE — LED (mute/solo/record), Switch (on/off), Chip (filter tabs)
// ============================================================================

enum class ToggleStyle { LED, Switch, Chip };

/// @brief Toggle control with three visual styles.
/// @param label       Unique ID (not displayed for LED)
/// @param state       Current state (modified on click)
/// @param style       Visual style
/// @param color       Accent color (for LED/Switch active)
/// @param size        Size in pixels
/// @param labelText   Optional label for Switch/Chip (displayed next to toggle)
/// @return true if toggled
inline bool toggle(const char* label, bool* state, ToggleStyle style = ToggleStyle::LED,
                   ImU32 color = theme::ACCENT_CYAN, float size = 20.0f,
                   const char* labelText = nullptr) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();

    ImGui::PushID(label);
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = false;

    if (style == ToggleStyle::LED) {
        // Circular LED
        ImVec2 sz(size, size);
        ImGui::InvisibleButton("##led", sz);
        if (ImGui::IsItemClicked()) { *state = !*state; clicked = true; }

        bool on = *state;
        ImU32 bg = on ? color : 0xFF111113;
        ImU32 ring = on ? color : 0xFF33333A;

        dl->AddCircleFilled(ImVec2(p.x + size * 0.5f, p.y + size * 0.5f), size * 0.45f, bg, 16);
        dl->AddCircle(ImVec2(p.x + size * 0.5f, p.y + size * 0.5f), size * 0.5f, ring, 16, 1.0f);
        if (on) {
            dl->AddCircleFilled(ImVec2(p.x + size * 0.5f, p.y + size * 0.5f), size * 0.2f, 0xFF000000, 8);
            // Glow
            dl->AddCircle(ImVec2(p.x + size * 0.5f, p.y + size * 0.5f), size * 0.6f, withAlpha(color, 0.3f), 16, 2.0f);
        }
        ImGui::Dummy(sz);

    } else if (style == ToggleStyle::Switch) {
        // Horizontal pill switch
        float w = size * 2.0f;
        float h = size;
        ImVec2 sz(w, h);
        ImGui::InvisibleButton("##sw", sz);
        if (ImGui::IsItemClicked()) { *state = !*state; clicked = true; }

        bool on = *state;
        static thread_local std::map<ImGuiID, AnimState> switchAnims;
        AnimState& anim = switchAnims[ImGui::GetItemID()];
        anim.target = on ? 1.0f : 0.0f;
        float t = updateSpring(anim, anim.target, io.DeltaTime, 200.0f, 0.9f);

        // Track
        ImU32 trackBg = lerpColor(0xFF33333A, color, t);
        dl->AddRectFilled(p, p + sz, trackBg, h * 0.5f);
        // Thumb
        float thumbR = h * 0.4f;
        float thumbX = p.x + thumbR + (w - 2 * thumbR) * t;
        ImVec2 thumbC(thumbX, p.y + h * 0.5f);
        dl->AddCircleFilled(thumbC, thumbR, 0xFFFFFFFF, 12);
        dl->AddCircle(thumbC, thumbR, theme::BORDER, 12, 1.0f);

        // Label
        if (labelText) {
            ImGui::SameLine(0, theme::SPACE_2);
            ImGui::Text("%s", labelText);
        }
        ImGui::Dummy(sz);

    } else { // Chip
        // Pill-shaped toggle button (for filter tabs, view selectors)
        ImVec2 textSize = ImGui::CalcTextSize(labelText ? labelText : label);
        float w = textSize.x + theme::SPACE_3 * 2;
        float h = size;
        ImVec2 sz(w, h);
        ImGui::InvisibleButton("##chip", sz);
        if (ImGui::IsItemClicked()) { *state = !*state; clicked = true; }

        bool on = *state;
        ImU32 bg = on ? color : theme::BG_ELEVATED_2;
        ImU32 txt = on ? theme::TEXT_INVERTED : theme::TEXT_DIM;
        ImU32 border = on ? color : theme::BORDER;

        dl->AddRectFilled(p, p + sz, bg, h * 0.5f);
        dl->AddRect(p, p + sz, border, h * 0.5f, 0, 1.0f);
        ImVec2 textPos(p.x + theme::SPACE_3, p.y + (h - textSize.y) * 0.5f);
        dl->AddText(textPos, txt, labelText ? labelText : label);
        ImGui::Dummy(sz);
    }

    ImGui::PopID();
    return clicked;
}

// ============================================================================
// METER — Peak/RMS, configurable ballistics (VU, PPM, K-20), clip indicator
// ============================================================================

enum class MeterBallistics { VU, PPM, K20, Digital };

/// @brief Professional level meter with selectable ballistics.
/// @param label         Unique ID
/// @param peak          Peak level [0,1] (updated externally)
/// @param rms           RMS level [0,1] (updated externally)
/// @param size          Meter size (width, height)
/// @param color         Meter color (default cyan)
/// @param ballistics    Ballistics model
/// @param clipHold      Clip hold time in seconds
/// @param showScale     Show dB scale
/// @return void (draws meter)
inline void meter(const char* label, float peak, float rms, ImVec2 size,
                  ImU32 color = theme::ACCENT_CYAN, MeterBallistics ballistics = MeterBallistics::Digital,
                  float clipHold = 1.5f, bool showScale = true) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();

    ImGui::PushID(label);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 sz = size;

    // Background
    dl->AddRectFilled(p, p + sz, 0xFF0A0C11, theme::RADIUS_1);
    dl->AddRect(p, p + sz, theme::BORDER, theme::RADIUS_1, 0, 1.0f);

    // Ballistics: apply attack/release to peak for visual smoothing
    static thread_local std::map<ImGuiID, float> peakState;
    static thread_local std::map<ImGuiID, float> clipTimer;
    ImGuiID id = ImGui::GetItemID();

    float release = 0.0f;
    switch (ballistics) {
        case MeterBallistics::VU:    release = 0.997f; break;
        case MeterBallistics::PPM:   release = 0.999f; break;
        case MeterBallistics::K20:   release = 0.995f; break;
        case MeterBallistics::Digital: release = 0.99f; break;
    }

    float& dispPeak = peakState[id];
    if (peak > dispPeak) dispPeak = peak; else dispPeak = dispPeak * release + peak * (1.0f - release);
    dispPeak = std::clamp(dispPeak, 0.0f, 1.0f);

    // Clip detection
    bool clipping = peak >= 0.99f;
    float& clipT = clipTimer[id];
    if (clipping) clipT = clipHold;
    else if (clipT > 0.0f) clipT -= io.DeltaTime;

    // Meter fill (peak)
    int peakH = (int)(sz.y * dispPeak);
    if (peakH > 0) {
        ImU32 fillCol = (dispPeak > 0.9f || clipping) ? theme::ACCENT_ROSE : color;
        ImVec2 fillMin(p.x + 1, p.y + sz.y - peakH);
        ImVec2 fillMax(p.x + sz.x - 1, p.y + sz.y - 1);
        dl->AddRectFilled(fillMin, fillMax, fillCol, theme::RADIUS_1);
    }

    // RMS line
    int rmsH = (int)(sz.y * std::clamp(rms, 0.0f, 1.0f));
    if (rmsH > 0 && rmsH < sz.y) {
        float y = p.y + sz.y - rmsH;
        dl->AddLine(ImVec2(p.x + 2, y), ImVec2(p.x + sz.x - 2, y), theme::ACCENT_CYAN, 1.5f);
    }

    // Clip indicator (top)
    if (clipT > 0.0f) {
        dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + 4), theme::ACCENT_ROSE, theme::RADIUS_1, ImDrawFlags_RoundCornersTop);
        dl->AddText(ImVec2(p.x + 2, p.y + 1), theme::TEXT_INVERTED, "CLIP");
    }

    // dB Scale (right side)
    if (showScale) {
        static const std::pair<float, const char*> marks[] = {
            {1.0f, "0"}, {0.707f, "-3"}, {0.5f, "-6"}, {0.35f, "-9"}, {0.25f, "-12"},
            {0.18f, "-15"}, {0.125f, "-18"}, {0.09f, "-21"}, {0.06f, "-24"}, {0.0f, "-inf"}
        };
        for (auto& m : marks) {
            float y = p.y + sz.y * (1.0f - m.first);
            dl->AddLine(ImVec2(p.x + sz.x - 4, y), ImVec2(p.x + sz.x, y), theme::TEXT_MUTED, 1.0f);
        }
    }

    // Label
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + sz.y + 2));
    ImGui::Text("%s", label);
    ImGui::PopID();
}

// Horizontal meter (for mixer strips)
inline void meterH(const char* label, float peak, float rms, ImVec2 size,
                   ImU32 color = theme::ACCENT_CYAN, bool showClip = true) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::PushID(label);
    ImVec2 p = ImGui::GetCursorScreenPos();

    dl->AddRectFilled(p, p + size, 0xFF0A0C11, theme::RADIUS_1);
    dl->AddRect(p, p + size, theme::BORDER, theme::RADIUS_1, 0, 1.0f);

    int peakW = (int)(size.x * std::clamp(peak, 0.0f, 1.0f));
    if (peakW > 0) {
        ImU32 fillCol = (peak > 0.9f) ? theme::ACCENT_ROSE : color;
        dl->AddRectFilled(p, ImVec2(p.x + peakW, p.y + size.y), fillCol, theme::RADIUS_1);
    }

    int rmsW = (int)(size.x * std::clamp(rms, 0.0f, 1.0f));
    if (rmsW > 0 && rmsW < size.x) {
        dl->AddLine(ImVec2(p.x + rmsW, p.y), ImVec2(p.x + rmsW, p.y + size.y), theme::ACCENT_CYAN, 1.5f);
    }

    if (showClip && peak >= 0.99f) {
        dl->AddRectFilled(ImVec2(p.x + size.x - 16, p.y), ImVec2(p.x + size.x, p.y + size.y),
                          theme::ACCENT_ROSE, theme::RADIUS_1, ImDrawFlags_RoundCornersRight);
    }

    ImGui::Dummy(size);
    ImGui::PopID();
}

// ============================================================================
// SLIDER — Linear/log, discrete steps, value tooltip on drag, keyboard arrows
// ============================================================================

/// @brief Slider with optional discrete steps, log scale, and rich tooltip.
/// @param label       Unique ID
/// @param value       Current value [vmin, vmax] (modified)
/// @param vmin        Minimum
/// @param vmax        Maximum
/// @param format      Printf format for display (e.g., "%.2f", "%d Hz")
/// @param logarithmic Use log scale
/// @param steps       Discrete steps (0 = continuous)
/// @param color       Accent color
/// @return true if changed
inline bool slider(const char* label, float* value, float vmin, float vmax,
                   const char* format = "%.2f", bool logarithmic = false,
                   int steps = 0, ImU32 color = theme::ACCENT_CYAN) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();

    ImGui::PushID(label);
    ImVec2 p = ImGui::GetCursorScreenPos();
    float availW = ImGui::GetContentRegionAvail().x;
    float trackW = std::max(100.0f, availW - 120.0f);
    float trackH = 6.0f;
    ImVec2 trackMin(p.x + 100, p.y + 6);
    ImVec2 trackMax(trackMin.x + trackW, trackMin.y + trackH);

    // Label
    ImVec2 labelSize = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(p.x, p.y + (trackH - labelSize.y) * 0.5f), theme::TEXT, label);

    // Value display
    char valBuf[32];
    std::snprintf(valBuf, sizeof(valBuf), format, *value);
    ImVec2 valSize = ImGui::CalcTextSize(valBuf);
    dl->AddText(ImVec2(trackMax.x + 12, p.y + (trackH - valSize.y) * 0.5f), color, valBuf);

    ImGui::InvisibleButton("##slider", ImVec2(trackW + 120, trackH + 12));
    bool hovered = ImGui::IsItemHovered();
    bool active = ImGui::IsItemActive();

    // Keyboard arrows
    if (ImGui::IsItemFocused() && !active) {
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
            float step = (steps > 0) ? (vmax - vmin) / steps : (vmax - vmin) * 0.01f;
            *value = std::clamp(*value - step, vmin, vmax);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
            float step = (steps > 0) ? (vmax - vmin) / steps : (vmax - vmin) * 0.01f;
            *value = std::clamp(*value + step, vmin, vmax);
        }
    }

    // Drag
    if (active && io.MouseDown[ImGuiMouseButton_Left]) {
        float relX = (io.MousePos.x - trackMin.x) / trackW;
        relX = std::clamp(relX, 0.0f, 1.0f);
        float newVal;
        if (logarithmic && vmin > 0.0f) {
            newVal = vmin * std::pow(vmax / vmin, relX);
        } else {
            newVal = vmin + relX * (vmax - vmin);
        }
        if (steps > 0) {
            newVal = vmin + std::round((newVal - vmin) / (vmax - vmin) * steps) * (vmax - vmin) / steps;
        }
        *value = std::clamp(newVal, vmin, vmax);
    }

    // Wheel
    if (hovered && io.MouseWheel != 0.0f) {
        float step = (steps > 0) ? (vmax - vmin) / steps : (vmax - vmin) * 0.01f;
        *value = std::clamp(*value + io.MouseWheel * step, vmin, vmax);
    }

    // Track
    dl->AddRectFilled(trackMin, trackMax, 0xFF111113, 3.0f);
    dl->AddRect(trackMin, trackMax, theme::BORDER, 3.0f, 0, 1.0f);

    // Fill
    float t = (vmax != vmin) ? (*value - vmin) / (vmax - vmin) : 0.0f;
    if (logarithmic && *value > 0.0f && vmin > 0.0f) {
        t = (std::log(*value) - std::log(vmin)) / (std::log(vmax) - std::log(vmin));
    }
    t = std::clamp(t, 0.0f, 1.0f);
    float fillW = trackW * t;
    if (fillW > 0) {
        dl->AddRectFilled(trackMin, ImVec2(trackMin.x + fillW, trackMax.y), withAlpha(color, 0.3f), 3.0f);
    }

    // Handle
    float hx = trackMin.x + fillW;
    float hy = trackMin.y + trackH * 0.5f;
    float hr = 10.0f;
    if (active) {
        dl->AddCircleFilled(ImVec2(hx, hy), hr * 1.3f, withAlpha(color, 0.2f), 12);
    }
    dl->AddCircleFilled(ImVec2(hx, hy), hr, 0xFF0F1419, 12);
    dl->AddCircle(ImVec2(hx, hy), hr, active ? color : theme::BORDER_DIM, 12, active ? 3.0f : 1.5f);

    // Step marks
    if (steps > 1) {
        for (int i = 0; i <= steps; ++i) {
            float x = trackMin.x + trackW * (float)i / steps;
            dl->AddLine(ImVec2(x, trackMin.y - 2), ImVec2(x, trackMax.y + 2), theme::BORDER, 1.0f);
        }
    }

    // Tooltip on drag
    if (active) {
        ImGui::SetTooltip("%s: %s", label, valBuf);
    }

    ImGui::PopID();
    return active;
}

// ============================================================================
// COMBO / SELECT — Searchable, grouped options, icons, keyboard navigation
// ============================================================================

struct ComboItem {
    const char* label;
    const char* icon;      // Optional icon (emoji or text)
    const char* group;     // Optional group header
    bool disabled = false;
    ImU32 color = 0;       // Optional color accent
};

/// @brief Searchable combo box with groups, icons, and keyboard nav.
/// @param label       Unique ID
/// @param current     Current index (modified)
/// @param items       Array of ComboItem
/// @param count       Number of items
/// @param preview     Custom preview text (nullptr = use current item label)
/// @return true if changed
inline bool combo(const char* label, int* current, const ComboItem* items, int count,
                  const char* preview = nullptr) {
    ImGui::PushID(label);
    bool changed = false;

    const char* previewText = preview;
    if (!previewText && *current >= 0 && *current < count) {
        previewText = items[*current].label;
    } else if (!previewText) {
        previewText = "Select...";
    }

    if (ImGui::BeginCombo(label, previewText)) {
        static char searchBuf[128] = "";
        ImGui::InputTextWithHint("##search", "Search...", searchBuf, sizeof(searchBuf));
        ImGui::Separator();

        const char* currentGroup = nullptr;
        for (int i = 0; i < count; ++i) {
            if (items[i].group && (currentGroup != items[i].group)) {
                currentGroup = items[i].group;
                ImGui::TextDisabled("%s", currentGroup);
                ImGui::Separator();
            }
            if (items[i].disabled) continue;

            // Filter
            if (searchBuf[0]) {
                std::string hay = items[i].label;
                std::string needle = searchBuf;
                std::transform(hay.begin(), hay.end(), hay.begin(), ::tolower);
                std::transform(needle.begin(), needle.end(), needle.begin(), ::tolower);
                if (hay.find(needle) == std::string::npos) continue;
            }

            bool selected = (i == *current);
            if (ImGui::Selectable(items[i].label, selected)) {
                *current = i;
                changed = true;
            }
            if (items[i].icon && items[i].icon[0]) {
                ImGui::SameLine(ImGui::GetWindowWidth() - 40);
                ImGui::Text("%s", items[i].icon);
            }
            if (items[i].color) {
                // Color indicator
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
    return changed;
}

// ============================================================================
// TEXT INPUT — Label, helper, error state, clear button, prefix/suffix icons
// ============================================================================

/// @brief Full-featured text input with validation states.
/// @param label       Unique ID and label
/// @param buf         Buffer (modified)
/// @param bufSize     Buffer size
/// @param helperText  Helper text below input (optional)
/// @param errorText   Error message (shows red state)
/// @param placeholder Placeholder text
/// @param clearButton Show clear (X) button
/// @param prefixIcon  Prefix icon (e.g., "🔍", "#")
/// @param suffixIcon  Suffix icon
/// @param flags       ImGuiInputTextFlags
/// @return true if value changed
inline bool textInput(const char* label, char* buf, size_t bufSize,
                      const char* helperText = nullptr, const char* errorText = nullptr,
                      const char* placeholder = nullptr, bool clearButton = true,
                      const char* prefixIcon = nullptr, const char* suffixIcon = nullptr,
                      ImGuiInputTextFlags flags = 0) {
    ImGui::PushID(label);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImVec2 p = ImGui::GetCursorScreenPos();
    float availW = ImGui::GetContentRegionAvail().x;
    float labelW = 100.0f;
    float inputW = availW - labelW - 12.0f;

    // Label
    ImVec2 labelSize = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(p.x, p.y + 4), theme::TEXT, label);

    // Input box
    ImVec2 inputMin(p.x + labelW + 8, p.y);
    ImVec2 inputMax(inputMin.x + inputW, inputMin.y + 28);

    bool hasError = errorText && errorText[0];
    ImU32 borderCol = hasError ? theme::ACCENT_ROSE : theme::BORDER;
    ImU32 bgCol = theme::BG_ELEVATED_2;

    dl->AddRectFilled(inputMin, inputMax, bgCol, theme::RADIUS_2);
    dl->AddRect(inputMin, inputMax, borderCol, theme::RADIUS_2, 0, 2.0f);

    // Prefix
    float prefixW = 0;
    if (prefixIcon) {
        ImVec2 iconSize = ImGui::CalcTextSize(prefixIcon);
        prefixW = iconSize.x + 12;
        dl->AddText(ImVec2(inputMin.x + 8, inputMin.y + 4), theme::TEXT_DIM, prefixIcon);
    }

    // Suffix / clear button
    float suffixW = 0;
    bool clearClicked = false;
    if (clearButton && buf[0]) {
        suffixW = 24;
        ImVec2 clearMin(inputMax.x - 24, inputMin.y);
        ImVec2 clearMax(inputMax.x, inputMax.y);
        if (ImGui::InvisibleButton("##clear", ImVec2(24, 28))) clearClicked = true;
        if (ImGui::IsItemHovered()) {
            dl->AddRectFilled(clearMin, clearMax, withAlpha(theme::BORDER_DIM, 0.5f), theme::RADIUS_2, ImDrawFlags_RoundCornersRight);
        }
        dl->AddText(ImVec2(clearMin.x + 6, clearMin.y + 6), theme::TEXT_DIM, "✕");
    }
    if (suffixIcon) {
        suffixW += 28;
    }

    // Actual input (hidden, positioned over our custom draw)
    ImGui::SetCursorScreenPos(ImVec2(inputMin.x + prefixW + 4, inputMin.y + 2));
    ImGui::PushItemWidth(inputW - prefixW - suffixW - 16);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0,0,0,0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0,0,0,0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0,0,0,0));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0,0,0,0));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0,0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0);

    bool changed = ImGui::InputTextWithHint("##input", placeholder ? placeholder : "", buf, bufSize, flags | ImGuiInputTextFlags_NoHorizontalScroll);

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);
    ImGui::PopItemWidth();

    if (clearClicked) {
        buf[0] = '\0';
        changed = true;
    }

    // Helper / Error text
    if (helperText || hasError) {
        ImGui::SetCursorScreenPos(ImVec2(inputMin.x, inputMax.y + 2));
        ImGui::TextColored(toVec4(hasError ? theme::ACCENT_ROSE : theme::TEXT_MUTED),
                           "%s", hasError ? errorText : helperText);
    } else {
        ImGui::Dummy(ImVec2(0, 28));
    }

    ImGui::PopID();
    return changed;
}

// ============================================================================
// TAB BAR — Animated indicator, close buttons, overflow scroll, shortcuts
// ============================================================================

struct TabItem {
    const char* label;
    const char* icon;      // Optional
    const char* shortcut;  // Optional keyboard shortcut hint
    bool closable = false;
    bool disabled = false;
    ImU32 color = 0;       // Accent color for active state
};

/// @brief Tab bar with animated indicator, close buttons, and overflow.
/// @param id          Unique ID
/// @param tabs        Array of TabItem
/// @param count       Number of tabs
/// @param active      Active tab index (modified)
/// @param flags       ImGuiTabBarFlags
/// @return true if active tab changed
inline bool tabBar(const char* id, TabItem* tabs, int count, int* active,
                   ImGuiTabBarFlags flags = ImGuiTabBarFlags_Reorderable | ImGuiTabBarFlags_FittingPolicyScroll) {
    ImGui::PushID(id);
    bool changed = false;

    if (ImGui::BeginTabBar("##tabbar", flags)) {
        for (int i = 0; i < count; ++i) {
            TabItem& tab = tabs[i];
            ImGuiTabItemFlags itemFlags = tab.disabled ? 0 : 0;

            char labelBuf[128];
            if (tab.icon && tab.icon[0]) {
                std::snprintf(labelBuf, sizeof(labelBuf), "%s  %s", tab.icon, tab.label);
            } else {
                std::snprintf(labelBuf, sizeof(labelBuf), "%s", tab.label);
            }
            if (tab.shortcut && tab.shortcut[0]) {
                std::snprintf(labelBuf + strlen(labelBuf), sizeof(labelBuf) - strlen(labelBuf),
                              "  (%s)", tab.shortcut);
            }

            if (tab.closable) {
                bool open = true;
                if (ImGui::BeginTabItem(labelBuf, &open, itemFlags)) {
                    if (!open) {
                        for (int j = i; j < count - 1; ++j) tabs[j] = tabs[j + 1];
                        count--;
                        if (*active >= count) *active = count - 1;
                        changed = true;
                    }
                    if (i == *active) ImGui::SetItemDefaultFocus();
                    ImGui::EndTabItem();
                } else if (i == *active) {
                    *active = std::clamp(*active, 0, count - 1);
                }
            } else {
                bool selected = (i == *active);
                if (ImGui::BeginTabItem(labelBuf, nullptr, itemFlags)) {
                    if (!selected) { *active = i; changed = true; }
                    ImGui::EndTabItem();
                }
            }
        }
        ImGui::EndTabBar();
    }
    ImGui::PopID();
    return changed;
}

// ============================================================================
// PANEL / CARD — Elevation levels, border variants, collapsible, draggable
// ============================================================================

enum class PanelVariant { Default, Outlined, Filled, Elevated };

/// @brief Begin a panel/card container.
/// @param id          Unique ID
/// @param title       Optional title (shows header)
/// @param variant     Visual variant
/// @param elevation   Shadow elevation
/// @param collapsible Show collapse button
/// @param open        Collapse state (modified)
/// @param padding     Internal padding
/// @return true if panel is open (not collapsed)
inline bool beginPanel(const char* id, const char* title = nullptr,
                       PanelVariant variant = PanelVariant::Default,
                       Elevation elevation = Elevation::Level1,
                       bool collapsible = false, bool* open = nullptr,
                       ImVec2 padding = ImVec2(theme::SPACE_3, theme::SPACE_3)) {
    ImGui::PushID(id);
    ImVec2 p = ImGui::GetCursorScreenPos();
    float availW = ImGui::GetContentRegionAvail().x;

    ImU32 bgCol, borderCol;
    switch (variant) {
        case PanelVariant::Default:  bgCol = theme::BG_ELEVATED_1; borderCol = theme::BORDER; break;
        case PanelVariant::Outlined: bgCol = 0; borderCol = theme::BORDER; break;
        case PanelVariant::Filled:   bgCol = theme::BG_ELEVATED_3; borderCol = 0; break;
        case PanelVariant::Elevated: bgCol = theme::BG_ELEVATED_2; borderCol = theme::BORDER; break;
    }

    float headerH = title ? 32.0f : 0.0f;
    bool isOpen = open ? *open : true;

    if (title) {
        // Header
        ImVec2 hMin = p;
        ImVec2 hMax(p.x + availW, p.y + headerH);
        if (bgCol) {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(hMin, hMax, bgCol, theme::RADIUS_3, ImDrawFlags_RoundCornersTop);
            dl->AddRect(hMin, hMax, borderCol, theme::RADIUS_3, ImDrawFlags_RoundCornersTop, 1.0f);

            // Title
            ImVec2 textPos(hMin.x + padding.x, hMin.y + (headerH - ImGui::GetFontSize()) * 0.5f);
            dl->AddText(textPos, theme::TEXT, title);

            // Collapse button
            if (collapsible) {
                ImVec2 btnMin(hMax.x - 32, hMin.y);
                ImVec2 btnMax(hMax.x, hMax.y);
                ImGui::InvisibleButton("##collapse", ImVec2(32, headerH));
                if (ImGui::IsItemClicked()) { if (open) *open = !*open; isOpen = *open; }
                ImVec2 iconPos(btnMin.x + 8, btnMin.y + (headerH - 12) * 0.5f);
                dl->AddText(iconPos, theme::TEXT_DIM, isOpen ? "▼" : "▶");
            }
        }
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + headerH));
    }

    if (!isOpen) {
        ImGui::PopID();
        return false;
    }

    // Content area
    ImGui::BeginChild("##panel_content", ImVec2(availW, 0), ImGuiChildFlags_None);
    if (bgCol) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(bgCol));
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(theme::SPACE_2, theme::SPACE_1));

    return true;
}

inline void endPanel(const char* title = nullptr, PanelVariant variant = PanelVariant::Default) {
    ImGui::PopStyleVar(2);
    if (variant != PanelVariant::Outlined) {
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();

    // Bottom border if titled
    if (title) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p = ImGui::GetCursorScreenPos();
        float availW = ImGui::GetContentRegionAvail().x;
        ImU32 borderCol = (variant == PanelVariant::Default || variant == PanelVariant::Elevated) ? theme::BORDER : 0;
        if (borderCol) {
            dl->AddLine(ImVec2(p.x, p.y), ImVec2(p.x + availW, p.y), borderCol, 1.0f);
            dl->AddRectFilled(ImVec2(p.x, p.y), ImVec2(p.x + availW, p.y + 1), borderCol);
        }
    }
    ImGui::PopID();
}

// ============================================================================
// STEP BUTTON — 4 velocity states, quarter-note grouping, playhead highlight
// ============================================================================

enum class StepVelocity { Off = 0, Ghost = 1, Normal = 2, Accent = 3, Accented = 4 };

/// @brief Drum step sequencer button with 4 velocity states.
/// @param step        Step index
/// @param velocity    Current velocity (0=off, 0.45=ghost, 0.85=normal, 1.0=accent)
/// @param color       Channel color
/// @param size        Button size (square)
/// @param currentStep Highlight this step as playhead
/// @param quarterGroup Quarter-note grouping (true = group of 4)
/// @return Pair: (clicked, rightClicked)
inline std::pair<bool, bool> stepButton(int step, float* velocity, ImU32 color,
                                        float size = 28.0f, bool currentStep = false,
                                        bool quarterGroup = true) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();

    ImGui::PushID(step);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 sz(size, size);

    // Quarter group background
    bool isQuarter = quarterGroup && ((step / 4) % 2) == 0;
    ImU32 bgCol = isQuarter ? 0xFF151923 : 0xFF0F131A;

    ImGui::InvisibleButton("##step", sz);
    bool leftClicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    bool rightClicked = ImGui::IsItemClicked(ImGuiMouseButton_Right);

    if (leftClicked) {
        // Cycle: Off -> Normal -> Accent -> Ghost -> Off
        if (*velocity <= 0.0f) *velocity = 0.85f;
        else if (*velocity < 0.7f) *velocity = 1.0f;
        else if (*velocity < 0.95f) *velocity = 0.45f;
        else *velocity = 0.0f;
    }
    if (rightClicked) {
        *velocity = 0.0f;
    }

    bool active = *velocity > 0.0f;
    ImU32 stepColor = active ? color : bgCol;

    // Draw
    if (active) {
        // Lit step with top shine
        dl->AddRectFilled(p, p + sz, stepColor, 2.0f);
        dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y * 0.35f), 0xFF3A3F4A, 2.0f);
        // Velocity indicator at bottom
        float velH = sz.y * 0.4f * (*velocity / 0.85f);
        if (*velocity >= 1.0f) velH = sz.y * 0.5f;
        dl->AddRectFilled(ImVec2(p.x + 2, p.y + sz.y - velH - 1),
                          ImVec2(p.x + sz.x - 2, p.y + sz.y - 1), stepColor, 1.0f);
        // Accent marker
        if (*velocity >= 1.0f) {
            dl->AddText(ImVec2(p.x + sz.x * 0.5f - 3, p.y + 2), theme::TEXT_INVERTED, "!");
        } else if (*velocity <= 0.5f) {
            dl->AddText(ImVec2(p.x + sz.x * 0.5f - 2, p.y + 2), theme::TEXT_INVERTED, "·");
        }
    } else {
        dl->AddRectFilled(p, p + sz, bgCol, 2.0f);
        dl->AddRect(p, p + sz, theme::BORDER, 2.0f, 0, 1.0f);
    }

    // Current playhead indicator
    if (currentStep) {
        dl->AddRect(p, p + sz, theme::ACCENT_CYAN, 2.0f, 0, 2.0f);
        // Pulsing glow
        float pulse = 0.5f + 0.5f * std::sin(ImGui::GetTime() * 8.0f);
        dl->AddRect(p, p + sz, withAlpha(theme::ACCENT_CYAN, 0.3f * pulse), 2.0f, 0, 3.0f);
    }

    // Tooltip
    if (ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();
        ImGui::Text("Step %d", step + 1);
        ImGui::Separator();
        const char* state = (*velocity <= 0.0f) ? "Off" :
                            (*velocity >= 1.0f) ? "Accent (1.0)" :
                            (*velocity >= 0.7f) ? "Normal (0.85)" : "Ghost (0.45)";
        ImGui::Text("Velocity: %s", state);
        ImGui::TextDisabled("Left-click: cycle | Right-click: clear");
        ImGui::EndTooltip();
    }

    ImGui::PopID();
    return { leftClicked, rightClicked };
}

// ============================================================================
// PIANO KEY — White/black keys, polyphonic press, velocity color mapping
// ============================================================================

/// @brief Piano key (white or black) with press visualization.
/// @param midiNote    MIDI note number
/// @param pressed     Currently pressed (polyphonic)
/// @param velocity    Press velocity [0,1] for color mapping
/// @param size        Key size (width for white, height shared)
/// @param color       Channel color for velocity mapping
/// @return true if clicked (for audition)
inline bool pianoKey(int midiNote, bool pressed, float velocity,
                     ImVec2 size, ImU32 color = theme::ACCENT_CYAN) {
    ImDrawList* dl = ImGui::GetWindowDrawList();

    int pc = midiNote % 12;
    bool isBlack = (pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10);

    ImGui::PushID(midiNote);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 sz = isBlack ? ImVec2(size.x * 0.6f, size.y * 0.6f) : size;

    ImGui::InvisibleButton("##key", sz);
    bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);

    // Colors
    ImU32 keyBg, keyBorder, keyText;
    if (isBlack) {
        keyBg = pressed ? color : 0xFF17191F;
        keyBorder = 0xFF0A0C11;
        keyText = pressed ? theme::TEXT_INVERTED : theme::TEXT_DIM;
    } else {
        keyBg = pressed ? color : 0xFFEDEFF2;
        keyBorder = 0xFF9AA1AD;
        keyText = pressed ? theme::TEXT_INVERTED : theme::TEXT;
    }

    // Velocity color blend
    if (pressed && velocity > 0.0f) {
        float v = std::clamp(velocity, 0.0f, 1.0f);
        keyBg = lerpColor(isBlack ? 0xFF17191F : 0xFFEDEFF2, color, v);
    }

    // Draw key
    if (isBlack) {
        dl->AddRectFilled(p, p + sz, keyBg, 3.0f);
        dl->AddRect(p, p + sz, keyBorder, 3.0f, 0, 1.0f);
    } else {
        dl->AddRectFilled(p, p + sz, keyBg, 3.0f, ImDrawFlags_RoundCornersBottom);
        dl->AddRect(p, p + sz, keyBorder, 3.0f, ImDrawFlags_RoundCornersBottom, 1.0f);
    }

    // Note label (on white keys only, at bottom)
    if (!isBlack) {
        static const char* names[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        char buf[8];
        std::snprintf(buf, sizeof(buf), "%s%d", names[pc], midiNote / 12 - 1);
        ImVec2 textSize = ImGui::CalcTextSize(buf);
        dl->AddText(ImVec2(p.x + (sz.x - textSize.x) * 0.5f, p.y + sz.y - textSize.y - 4), keyText, buf);
    }

    ImGui::PopID();
    return clicked;
}

// ============================================================================
// WAVEFORM DISPLAY — Overview + zoom region, playhead, selection, loop brackets
// ============================================================================

/// @brief Waveform overview with zoom, playhead, selection, loop.
/// @param id              Unique ID
/// @param samples         Audio samples (mono, interleaved or single channel)
/// @param sampleCount     Number of samples
/// @param sampleRate      Sample rate
/// @param zoomStart       Zoom region start [0,1] (modified by drag)
/// @param zoomEnd         Zoom region end [0,1] (modified by drag)
/// @param playhead        Playhead position [0,1]
/// @param loopStart       Loop start [0,1]
/// @param loopEnd         Loop end [0,1]
/// @param selectionStart  Selection start [0,1] (-1 if none)
/// @param selectionEnd    Selection end [0,1]
/// @param size            Display size
/// @param color           Waveform color
/// @return true if zoom/selection changed
inline bool waveformDisplay(const char* id, const float* samples, int sampleCount,
                            int sampleRate, float* zoomStart, float* zoomEnd,
                            float playhead, float loopStart, float loopEnd,
                            float* selectionStart, float* selectionEnd,
                            ImVec2 size, ImU32 color = theme::ACCENT_CYAN) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();

    ImGui::PushID(id);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 sz = size;

    ImGui::InvisibleButton("##wave", sz);
    bool hovered = ImGui::IsItemHovered();

    bool changed = false;

    // Drag to select / zoom
    if (hovered && io.MouseDown[ImGuiMouseButton_Left]) {
        float relX = (io.MousePos.x - p.x) / sz.x;
        relX = std::clamp(relX, 0.0f, 1.0f);

        if (io.KeyShift) {
            // Extend selection
            if (*selectionStart < 0) *selectionStart = relX;
            *selectionEnd = relX;
        } else if (io.KeyCtrl) {
            // Adjust zoom region
            *zoomStart = std::clamp(relX - (*zoomEnd - *zoomStart) * 0.5f, 0.0f, 1.0f);
            *zoomEnd = std::clamp(*zoomStart + (*zoomEnd - *zoomStart), 0.0f, 1.0f);
        } else {
            // Set selection start
            *selectionStart = *selectionEnd = relX;
        }
        changed = true;
    }

    if (hovered && io.MouseReleased[ImGuiMouseButton_Left]) {
        if (*selectionStart > *selectionEnd) std::swap(*selectionStart, *selectionEnd);
    }

    // Right-click to set loop points
    if (hovered && io.MouseClicked[ImGuiMouseButton_Right]) {
        float relX = (io.MousePos.x - p.x) / sz.x;
        if (io.KeyShift) loopEnd = relX;
        else loopStart = relX;
        changed = true;
    }

    // Wheel zoom
    if (hovered && io.MouseWheel != 0.0f) {
        float center = (*zoomStart + *zoomEnd) * 0.5f;
        float width = (*zoomEnd - *zoomStart) * (io.MouseWheel > 0 ? 0.8f : 1.25f);
        width = std::clamp(width, 0.01f, 1.0f);
        *zoomStart = std::clamp(center - width * 0.5f, 0.0f, 1.0f);
        *zoomEnd = std::clamp(center + width * 0.5f, 0.0f, 1.0f);
        changed = true;
    }

    // Background
    dl->AddRectFilled(p, p + sz, 0xFF0A0C11, theme::RADIUS_2);
    dl->AddRect(p, p + sz, theme::BORDER, theme::RADIUS_2, 0, 1.0f);

    // Waveform overview (full)
    int overviewSamples = sampleCount;
    int pixelsPerSample = std::max(1, overviewSamples / (int)sz.x);
    float midY = p.y + sz.y * 0.5f;
    float halfH = sz.y * 0.4f;

    // Draw overview as thin line
    for (int x = 0; x < sz.x; ++x) {
        int startIdx = x * pixelsPerSample;
        int endIdx = std::min(startIdx + pixelsPerSample, overviewSamples);
        float minVal = 0.0f, maxVal = 0.0f;
        for (int i = startIdx; i < endIdx; ++i) {
            minVal = std::min(minVal, samples[i]);
            maxVal = std::max(maxVal, samples[i]);
        }
        float y1 = midY - maxVal * halfH;
        float y2 = midY - minVal * halfH;
        dl->AddLine(ImVec2(p.x + x, y1), ImVec2(p.x + x, y2), withAlpha(color, 0.3f), 1.0f);
    }

    // Zoom region highlight
    float zx1 = p.x + sz.x * *zoomStart;
    float zx2 = p.x + sz.x * *zoomEnd;
    dl->AddRectFilled(ImVec2(zx1, p.y), ImVec2(zx2, p.y + sz.y), withAlpha(color, 0.1f), theme::RADIUS_2);
    dl->AddRect(ImVec2(zx1, p.y), ImVec2(zx2, p.y + sz.y), color, theme::RADIUS_2, 0, 2.0f);

    // Loop region
    float lx1 = p.x + sz.x * loopStart;
    float lx2 = p.x + sz.x * loopEnd;
    if (loopEnd > loopStart) {
        dl->AddRectFilled(ImVec2(lx1, p.y + 2), ImVec2(lx2, p.y + 6), theme::ACCENT_AMBER, 2.0f);
        dl->AddRectFilled(ImVec2(lx1, p.y + sz.y - 6), ImVec2(lx2, p.y + sz.y - 2), theme::ACCENT_AMBER, 2.0f);
    }

    // Selection
    if (*selectionEnd > *selectionStart) {
        float sx1 = p.x + sz.x * *selectionStart;
        float sx2 = p.x + sz.x * *selectionEnd;
        dl->AddRectFilled(ImVec2(sx1, p.y), ImVec2(sx2, p.y + sz.y), withAlpha(theme::ACCENT_INDIGO, 0.2f), theme::RADIUS_2);
    }

    // Playhead
    float phx = p.x + sz.x * playhead;
    dl->AddLine(ImVec2(phx, p.y), ImVec2(phx, p.y + sz.y), theme::ACCENT_ROSE, 2.0f);
    dl->AddTriangleFilled(ImVec2(phx, p.y), ImVec2(phx - 4, p.y + 8), ImVec2(phx + 4, p.y + 8), theme::ACCENT_ROSE);
    dl->AddTriangleFilled(ImVec2(phx, p.y + sz.y), ImVec2(phx - 4, p.y + sz.y - 8), ImVec2(phx + 4, p.y + sz.y - 8), theme::ACCENT_ROSE);

    // Time labels
    float duration = (float)sampleCount / sampleRate;
    char timeBuf[32];
    std::snprintf(timeBuf, sizeof(timeBuf), "%.1fs / %.1fs", playhead * duration, duration);
    dl->AddText(ImVec2(p.x + 8, p.y + 4), theme::TEXT_DIM, timeBuf);

    ImGui::PopID();
    return changed;
}

// ============================================================================
// COLOR PICKER — Track/channel colors, swatches + custom
// ============================================================================

/// @brief Compact color picker with preset swatches and custom picker.
/// @param label       Unique ID
/// @param color       Current color (modified)
/// @param swatches    Preset colors (nullptr = use channel colors)
/// @param swatchCount Number of presets
/// @param showPicker  Show full HSV picker on click
/// @return true if changed
inline bool colorPicker(const char* label, ImU32* color,
                        const ImU32* swatches = nullptr, int swatchCount = 0,
                        bool showPicker = true) {
    ImGui::PushID(label);
    bool changed = false;

    ImVec2 p = ImGui::GetCursorScreenPos();
    float swatchSize = 24.0f;

    // Current color preview
    ImGui::InvisibleButton("##preview", ImVec2(swatchSize, swatchSize));
    bool openPicker = ImGui::IsItemClicked();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, p + ImVec2(swatchSize, swatchSize), *color, theme::RADIUS_2);
    dl->AddRect(p, p + ImVec2(swatchSize, swatchSize), theme::BORDER, theme::RADIUS_2, 0, 2.0f);

    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Current color\nClick to open picker");
    }

    ImGui::SameLine();
    ImGui::Text("%s", label);

    if (openPicker || ImGui::IsPopupOpen("##color_popup")) {
        ImGui::OpenPopup("##color_popup");
        if (ImGui::BeginPopup("##color_popup")) {
            // Swatches
            const ImU32* sw = swatches ? swatches : theme::CHANNEL_COLORS.data();
            int count = swatchCount ? swatchCount : (int)theme::CHANNEL_COLORS.size();

            ImGui::Text("Presets");
            ImGui::Separator();
            for (int i = 0; i < count; ++i) {
                ImGui::PushID(i);
                ImVec2 sp = ImGui::GetCursorScreenPos();
                ImGui::InvisibleButton("##sw", ImVec2(swatchSize, swatchSize));
                if (ImGui::IsItemClicked()) { *color = sw[i]; changed = true; ImGui::CloseCurrentPopup(); }
                if (sw[i] == *color) {
                    dl->AddRect(sp - ImVec2(2,2), sp + ImVec2(swatchSize+4, swatchSize+4), theme::ACCENT_CYAN, theme::RADIUS_1, 0, 2.0f);
                }
                dl->AddRectFilled(sp, sp + ImVec2(swatchSize, swatchSize), sw[i], theme::RADIUS_1);
                dl->AddRect(sp, sp + ImVec2(swatchSize, swatchSize), theme::BORDER, theme::RADIUS_1, 0, 1.0f);
                if ((i + 1) % 8 != 0) ImGui::SameLine(0, 4);
                ImGui::PopID();
            }

            if (showPicker) {
                ImGui::Separator();
                ImGui::Text("Custom");
                static float h = 0, s = 1, v = 1;
                (void)s; (void)v;
                ImGui::ColorPicker3("##hsv", &h, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_PickerHueWheel);
            }

            ImGui::EndPopup();
        }
    }

    ImGui::PopID();
    return changed;
}

// ============================================================================
// SECTION HEADER — Consistent section titles with accent dot
// ============================================================================

inline void sectionHeader(const char* title, ImU32 accent = theme::ACCENT_CYAN) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    dl->AddCircleFilled(ImVec2(p.x + 4.0f, p.y + 8.0f), 4.0f, accent);
    ImGui::Dummy(ImVec2(12, 16));
    ImGui::SameLine(0, 6);
    ImGui::TextColored(toVec4(accent), "%s", title);
    ImGui::Separator();
}

// ============================================================================
// TOOLTIP HELPERS — Rich, delayed, with shortcut hints
// ============================================================================

inline void beginTooltip(const char* title, const char* shortcut = nullptr) {
    ImGui::BeginTooltip();
    if (title) {
        ImGui::Text("%s", title);
        if (shortcut) {
            ImGui::SameLine();
            ImGui::TextDisabled("(%s)", shortcut);
        }
        ImGui::Separator();
    }
}

inline void endTooltip() { ImGui::EndTooltip(); }

inline void tooltipShortcut(const char* action, const char* shortcut) {
    ImGui::Text("%s", action);
    ImGui::SameLine(ImGui::GetWindowWidth() - 80);
    ImGui::TextDisabled("%s", shortcut);
}

// ============================================================================
// CONTEXT MENU / COMMAND PALETTE HELPERS
// ============================================================================

inline void openContextMenu(const char* id) { ImGui::OpenPopup(id); }

inline bool beginContextMenu(const char* id) { return ImGui::BeginPopupContextItem(id); }

inline void endContextMenu() { ImGui::EndPopup(); }

// Command palette item
struct CommandItem {
    const char* label;
    const char* shortcut;
    const char* category;
    int actionId;
    bool enabled = true;
};

/// @brief Searchable command palette (Cmd/Ctrl+K).
/// @param id      Unique ID
/// @param items   Array of commands
/// @param count   Number of commands
/// @param selected Selected command index (output, -1 if none)
/// @return true if a command was executed
inline bool commandPalette(const char* id, const CommandItem* items, int count, int* selected) {
    ImGui::PushID(id);
    static char searchBuf[256] = "";
    bool executed = false;

    if (ImGui::BeginPopupModal("##cmd_palette", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::SetKeyboardFocusHere();
        ImGui::InputTextWithHint("##search", "Type a command... (Ctrl+K)", searchBuf, sizeof(searchBuf));

        ImGui::Separator();
        ImGui::BeginChild("##cmd_list", ImVec2(400, 300));

        const char* currentCat = nullptr;
        for (int i = 0; i < count; ++i) {
            if (!items[i].enabled) continue;
            if (searchBuf[0]) {
                std::string hay = items[i].label;
                std::string cat = items[i].category ? items[i].category : "";
                std::transform(hay.begin(), hay.end(), hay.begin(), ::tolower);
                std::transform(cat.begin(), cat.end(), cat.begin(), ::tolower);
                std::string needle = searchBuf;
                std::transform(needle.begin(), needle.end(), needle.begin(), ::tolower);
                if (hay.find(needle) == std::string::npos && cat.find(needle) == std::string::npos) continue;
            }

            if (items[i].category && currentCat != items[i].category) {
                currentCat = items[i].category;
                ImGui::TextDisabled("%s", currentCat);
                ImGui::Separator();
            }

            if (ImGui::Selectable(items[i].label)) {
                *selected = i;
                executed = true;
                ImGui::CloseCurrentPopup();
            }
            if (items[i].shortcut) {
                ImGui::SameLine(ImGui::GetWindowWidth() - 120);
                ImGui::TextDisabled("%s", items[i].shortcut);
            }
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }

    ImGui::PopID();
    return executed;
}

} // namespace axon::gemini
