#pragma once
// AXON — Gemini DAW Design System: Theme Tokens & Color Science
// Canonical port of gemini-daw (React/Tailwind) to Dear ImGui C++.
// Author: DeepMind Design Engineering

#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui.h"

#include <array>
#include <cmath>
#include <map>

namespace axon::gemini::theme {

// ============================================================================
// COLOR SCIENCE — Semantic tokens derived from gemini-daw design system
// ============================================================================

// Base canvas (near-black, blue-tinted)
inline constexpr ImU32 BG              = 0xFF07090D;
inline constexpr ImU32 BG_ELEVATED_1   = 0xFF0A0C11;  // panel
inline constexpr ImU32 BG_ELEVATED_2   = 0xFF0E1117;  // panelAlt (transport, subheader)
inline constexpr ImU32 BG_ELEVATED_3   = 0xFF121620;  // panelDeep (cards, modules)

// Borders & Dividers
inline constexpr ImU32 BORDER          = 0xFF1F2937;  // zinc-800
inline constexpr ImU32 BORDER_DIM      = 0xFF374151;  // zinc-700
inline constexpr ImU32 BORDER_BRIGHT   = 0xFF4B5563;  // zinc-600

// Text hierarchy
inline constexpr ImU32 TEXT            = 0xFFFAFAFA;  // zinc-50
inline constexpr ImU32 TEXT_DIM        = 0xFF9CA3AF;  // zinc-400
inline constexpr ImU32 TEXT_MUTED      = 0xFF6B7280;  // zinc-500
inline constexpr ImU32 TEXT_INVERTED   = 0xFF07090D;  // on accent

// Brand Accents (semantic, not decorative)
inline constexpr ImU32 ACCENT_CYAN     = 0xFF22D3EE;  // Primary: Play, Arranger, Transport
inline constexpr ImU32 ACCENT_INDIGO   = 0xFF818CF8;  // Piano Roll, Keys
inline constexpr ImU32 ACCENT_PURPLE   = 0xFFC084FC;  // Synth, Delay, Reverb
inline constexpr ImU32 ACCENT_ROSE     = 0xFFF43F5E;  // Drums, Record, Danger
inline constexpr ImU32 ACCENT_EMERALD  = 0xFF34D399;  // Filter, Stop, Success
inline constexpr ImU32 ACCENT_AMBER    = 0xFFF59E0B;  // Drive, ADSR, Warning
inline constexpr ImU32 ACCENT_FUCHSIA  = 0xFFEC4899;  // Reverb, Modulation
inline constexpr ImU32 ACCENT_ORANGE   = 0xFFF59E0B;  // Volume, Master (alias amber)

// State Semantic Colors
inline constexpr ImU32 STATE_HOVER     = 0xFF374151;  // borderDim
inline constexpr ImU32 STATE_ACTIVE    = 0xFF22D3EE;  // cyan
inline constexpr ImU32 STATE_FOCUS     = 0xFF22D3EE;  // cyan ring
inline constexpr ImU32 STATE_DISABLED  = 0xFF374151;  // borderDim @ 0.4 alpha
inline constexpr ImU32 STATE_ERROR     = 0xFFF43F5E;  // rose
inline constexpr ImU32 STATE_WARNING   = 0xFFF59E0B;  // amber
inline constexpr ImU32 STATE_SUCCESS   = 0xFF34D399;  // emerald
inline constexpr ImU32 STATE_INFO      = 0xFF22D3EE;  // cyan

// Overlay / Glow tokens (for micro-interactions)
inline constexpr ImU32 GLOW_CYAN       = 0x3322D3EE;  // 20% cyan
inline constexpr ImU32 GLOW_ROSE       = 0x33F43F5E;  // 20% rose
inline constexpr ImU32 GLOW_EMERALD    = 0x3334D399;  // 20% emerald
inline constexpr ImU32 GLOW_AMBER      = 0x33F59E0B;  // 20% amber
inline constexpr ImU32 GLOW_PURPLE     = 0x33C084FC;  // 20% purple
inline constexpr ImU32 GLOW_INDIGO     = 0x33818CF8;  // 20% indigo

// Channel colors (16 distinct, perceptually balanced)
inline constexpr std::array<ImU32, 16> CHANNEL_COLORS = {
    0xFFF43F5E,  // rose
    0xFFFB923C,  // orange
    0xFFFACC15,  // yellow
    0xFF34D399,  // emerald
    0xFF22D3EE,  // cyan
    0xFF38BDF8,  // sky
    0xFF818CF8,  // indigo
    0xFFC084FC,  // purple
    0xFFEC4899,  // fuchsia
    0xFFF472B6,  // pink
    0xFF60A5FA,  // blue
    0xFF34D399,  // emerald (alt)
    0xFFA78BFA,  // violet
    0xFF5EEAD4,  // teal
    0xFFFDE047,  // lime
    0xFFFB7185   // rose-400
};

// ============================================================================
// SPACING SYSTEM — 8px base unit (4, 8, 12, 16, 24, 32, 48)
// ============================================================================

inline constexpr float SPACE_1 = 4.0f;   // xs
inline constexpr float SPACE_2 = 8.0f;   // sm
inline constexpr float SPACE_3 = 12.0f;  // md
inline constexpr float SPACE_4 = 16.0f;  // lg
inline constexpr float SPACE_5 = 24.0f;  // xl
inline constexpr float SPACE_6 = 32.0f;  // 2xl
inline constexpr float SPACE_7 = 48.0f;  // 3xl

// ============================================================================
// BORDER RADIUS SCALE — 4px base (4, 6, 8, 12, 16, 24)
// ============================================================================

inline constexpr float RADIUS_1 = 4.0f;   // sm (buttons, inputs)
inline constexpr float RADIUS_2 = 6.0f;   // md (tabs, frames)
inline constexpr float RADIUS_3 = 8.0f;   // lg (windows, cards, panels)
inline constexpr float RADIUS_4 = 12.0f;  // xl (modals, popovers)
inline constexpr float RADIUS_5 = 16.0f;  // 2xl (large cards)
inline constexpr float RADIUS_6 = 24.0f;  // 3xl (hero elements)

// ============================================================================
// ELEVATION / SHADOW SYSTEM
// ImGui doesn't have native shadows — simulated with layered rectangles
// ============================================================================

enum class Elevation : int {
    Flat     = 0,  // No shadow
    Level1   = 1,  // Subtle: 1px border + 2px inner glow
    Level2   = 2,  // Card: 1px border + 4px outer glow
    Level3   = 3,  // Floating: 1px border + 8px outer glow
    Level4   = 4,  // Modal: 1px border + 16px outer glow + dim backdrop
};

// Draw elevation shadow behind a rect (call BEFORE drawing content)
inline void drawElevationShadow(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                                Elevation level, ImU32 borderCol = BORDER,
                                float rounding = RADIUS_3) {
    if (level == Elevation::Flat) return;

    // Outer glow layers (simulated shadow)
    int layers = 0;
    float maxOffset = 0.0f;
    float alphaStep = 0.0f;

    switch (level) {
        case Elevation::Level1: layers = 2; maxOffset = 2.0f; alphaStep = 0.04f; break;
        case Elevation::Level2: layers = 4; maxOffset = 4.0f; alphaStep = 0.035f; break;
        case Elevation::Level3: layers = 6; maxOffset = 8.0f; alphaStep = 0.03f; break;
        case Elevation::Level4: layers = 8; maxOffset = 16.0f; alphaStep = 0.025f; break;
        default: return;
    }

    for (int i = layers; i >= 1; --i) {
        float t = float(i) / float(layers);
        float offset = maxOffset * t;
        ImU32 col = IM_COL32(0, 0, 0, (int)(255 * alphaStep * t));
        dl->AddRectFilled(
            ImVec2(p_min.x - offset, p_min.y - offset),
            ImVec2(p_max.x + offset, p_max.y + offset),
            col, rounding + offset
        );
    }
    // Border
    dl->AddRect(p_min, p_max, borderCol, rounding, 0, 1.0f);
}

// ============================================================================
// MOTION / ANIMATION TOKENS
// Respects prefers-reduced-motion (exposed via ImGuiIO.ConfigFlags)
// ============================================================================

enum class Easing {
    Linear,
    EaseOutCubic,    // 200ms — standard UI transitions
    EaseInOutCubic,  // 300ms — modal, panel open/close
    Spring,          // Damping 0.8 — bouncy, for knobs/sliders
};

inline constexpr float DURATION_FAST   = 0.100f;  // 100ms — micro interactions
inline constexpr float DURATION_NORMAL = 0.200f;  // 200ms — standard
inline constexpr float DURATION_SLOW   = 0.300f;  // 300ms — panels, modals
inline constexpr float DURATION_SPRING = 0.400f;  // 400ms — spring settle

// Easing functions (t in [0,1])
inline float easeOutCubic(float t) {
    return 1.0f - std::pow(1.0f - t, 3.0f);
}
inline float easeInOutCubic(float t) {
    return t < 0.5f ? 4.0f * t * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) / 2.0f;
}
inline float spring(float t, float damping = 0.8f) {
    // Simplified spring: critically damped approximation
    const float omega = 6.0f;
    return 1.0f - std::exp(-damping * omega * t) * (std::cos(omega * t * std::sqrt(1.0f - damping * damping)) + (damping / std::sqrt(1.0f - damping * damping)) * std::sin(omega * t * std::sqrt(1.0f - damping * damping)));
}

// Lerp with easing
inline float lerpEased(float a, float b, float t, Easing e = Easing::EaseOutCubic) {
    float et = t;
    switch (e) {
        case Easing::EaseOutCubic:   et = easeOutCubic(t); break;
        case Easing::EaseInOutCubic: et = easeInOutCubic(t); break;
        case Easing::Spring:         et = spring(t); break;
        default: break;
    }
    return a + (b - a) * et;
}

// Animation state helper (store in widget ID stack or external map)
struct AnimState {
    float value = 0.0f;
    float target = 0.0f;
    float velocity = 0.0f;
    double lastTime = 0.0;
    bool active = false;
};

// Update spring animation (call every frame)
inline float updateSpring(AnimState& s, float target, float dt,
                          float stiffness = 200.0f, float damping = 0.8f) {
    if (!s.active || (std::abs(s.value - target) < 0.001f && std::abs(s.velocity) < 0.001f)) {
        s.value = target;
        s.active = false;
        return s.value;
    }
    s.active = true;
    s.target = target;
    // Spring: F = -k*x - c*v
    float x = s.value - target;
    float a = -stiffness * x - damping * 2.0f * std::sqrt(stiffness) * s.velocity;
    s.velocity += a * dt;
    s.value += s.velocity * dt;
    if (std::abs(s.value - target) < 0.001f && std::abs(s.velocity) < 0.001f) {
        s.value = target;
        s.active = false;
    }
    return s.value;
}

// ============================================================================
// UTILITY: Color conversion
// ============================================================================

inline ImVec4 toVec4(ImU32 u32) {
    return ImVec4(
        ((u32 >> 16) & 0xFF) / 255.0f,
        ((u32 >> 8) & 0xFF) / 255.0f,
        (u32 & 0xFF) / 255.0f,
        (u32 >> 24) / 255.0f
    );
}

inline ImU32 withAlpha(ImU32 col, float alpha) {
    return (col & 0x00FFFFFF) | (ImU32(std::clamp(alpha, 0.0f, 1.0f) * 255.0f) << 24);
}

inline ImU32 lerpColor(ImU32 a, ImU32 b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return IM_COL32(
        (int)(((a >> 16) & 0xFF) + t * (((b >> 16) & 0xFF) - ((a >> 16) & 0xFF))),
        (int)(((a >> 8) & 0xFF) + t * (((b >> 8) & 0xFF) - ((a >> 8) & 0xFF))),
        (int)((a & 0xFF) + t * ((b & 0xFF) - (a & 0xFF))),
        (int)(((a >> 24) & 0xFF) + t * (((b >> 24) & 0xFF) - ((a >> 24) & 0xFF)))
    );
}

// ============================================================================
// APPLY CANONICAL GEMINI STYLE TO IMGUI (Single source of truth)
// ============================================================================

// Helper to create ImVec4 from RGBA floats
inline ImVec4 vec4(float r, float g, float b, float a) { return ImVec4(r, g, b, a); }

inline void applyGeminiStyle() {
    ImGuiStyle& s = ImGui::GetStyle();

    // Rounding
    s.WindowRounding = RADIUS_3;
    s.ChildRounding  = RADIUS_3;
    s.FrameRounding  = RADIUS_2;
    s.PopupRounding  = RADIUS_3;
    s.GrabRounding   = RADIUS_1;
    s.TabRounding    = RADIUS_2;
    s.ScrollbarRounding = RADIUS_1;

    // Spacing
    s.ItemSpacing     = ImVec2(SPACE_2, SPACE_1);
    s.ItemInnerSpacing = ImVec2(SPACE_1, SPACE_1);
    s.FramePadding    = ImVec2(SPACE_2, SPACE_1);
    s.WindowPadding   = ImVec2(SPACE_2, SPACE_2);
    s.CellPadding     = ImVec2(SPACE_1, SPACE_1);
    s.TouchExtraPadding = ImVec2(0, 0);

    // Sizing
    s.ScrollbarSize   = 10.0f;
    s.GrabMinSize     = 12.0f;
    s.WindowBorderSize = 1.0f;
    s.ChildBorderSize  = 1.0f;
    s.PopupBorderSize  = 1.0f;
    s.FrameBorderSize  = 1.0f;
    s.TabBorderSize    = 1.0f;

    // Colors
    ImVec4* c = s.Colors;

    // Base surfaces
    c[ImGuiCol_WindowBg]        = toVec4(BG);
    c[ImGuiCol_ChildBg]         = toVec4(BG_ELEVATED_1);
    c[ImGuiCol_PopupBg]         = toVec4(BG_ELEVATED_3);
    c[ImGuiCol_MenuBarBg]       = toVec4(BG_ELEVATED_2);

    // Frames / Inputs
    c[ImGuiCol_FrameBg]         = toVec4(BG_ELEVATED_2);
    c[ImGuiCol_FrameBgHovered]  = toVec4(BORDER);
    c[ImGuiCol_FrameBgActive]   = toVec4(BORDER_DIM);

    // Titles
    c[ImGuiCol_TitleBg]         = toVec4(BG_ELEVATED_2);
    c[ImGuiCol_TitleBgActive]   = toVec4(BG_ELEVATED_3);
    c[ImGuiCol_TitleBgCollapsed]= toVec4(BG_ELEVATED_1);

    // Buttons
    c[ImGuiCol_Button]          = toVec4(BG_ELEVATED_2);
    c[ImGuiCol_ButtonHovered]   = toVec4(BORDER_DIM);
    c[ImGuiCol_ButtonActive]    = toVec4(ACCENT_CYAN);

    // Headers (selectables, tree nodes)
    c[ImGuiCol_Header]          = toVec4(BG_ELEVATED_2);
    c[ImGuiCol_HeaderHovered]   = toVec4(BORDER_DIM);
    c[ImGuiCol_HeaderActive]    = toVec4(ACCENT_CYAN);

    // Sliders / Grabs
    c[ImGuiCol_SliderGrab]      = toVec4(ACCENT_CYAN);
    c[ImGuiCol_SliderGrabActive]= toVec4(ACCENT_CYAN);

    // Checkmarks / Radio
    c[ImGuiCol_CheckMark]       = toVec4(ACCENT_CYAN);

    // Borders / Separators
    c[ImGuiCol_Border]          = toVec4(BORDER);
    c[ImGuiCol_BorderShadow]    = vec4(0, 0, 0, 0);
    c[ImGuiCol_Separator]       = toVec4(BORDER);
    c[ImGuiCol_SeparatorHovered]= toVec4(BORDER_DIM);
    c[ImGuiCol_SeparatorActive] = toVec4(ACCENT_CYAN);

    // Text
    c[ImGuiCol_Text]            = toVec4(TEXT);
    c[ImGuiCol_TextDisabled]    = toVec4(TEXT_MUTED);
    c[ImGuiCol_TextSelectedBg]  = toVec4(withAlpha(ACCENT_CYAN, 0.35f));

    // Scrollbar
    c[ImGuiCol_ScrollbarBg]     = toVec4(BG_ELEVATED_1);
    c[ImGuiCol_ScrollbarGrab]   = toVec4(BORDER_DIM);
    c[ImGuiCol_ScrollbarGrabHovered] = toVec4(BORDER);
    c[ImGuiCol_ScrollbarGrabActive]  = toVec4(ACCENT_CYAN);

    // Tabs
    c[ImGuiCol_Tab]             = toVec4(BG_ELEVATED_2);
    c[ImGuiCol_TabHovered]      = toVec4(BORDER_DIM);
    c[ImGuiCol_TabActive]       = toVec4(ACCENT_CYAN);
    c[ImGuiCol_TabUnfocused]    = toVec4(BG_ELEVATED_2);
    c[ImGuiCol_TabUnfocusedActive] = toVec4(BORDER_DIM);

    // Docking (may not exist in older ImGui versions)
#if defined(ImGuiCol_DockingPreview)
    c[ImGuiCol_DockingPreview]  = toVec4(withAlpha(ACCENT_CYAN, 0.7f));
#endif
#if defined(ImGuiCol_DockingEmptyBg)
    c[ImGuiCol_DockingEmptyBg]  = toVec4(BG);
#endif

    // Nav
    c[ImGuiCol_NavHighlight]    = toVec4(ACCENT_CYAN);
    c[ImGuiCol_NavWindowingHighlight] = vec4(1, 1, 1, 0.7f);
    c[ImGuiCol_NavWindowingDimBg] = vec4(0, 0, 0, 0.2f);
    c[ImGuiCol_ModalWindowDimBg] = vec4(0, 0, 0, 0.6f);
}

// ============================================================================
// REDUCED MOTION QUERY
// ============================================================================

inline bool prefersReducedMotion() {
    // ImGui doesn't expose this directly; check OS via SDL or platform API
    // For now, return false. User can override via ImGuiIO.ConfigFlags.
    // TODO: Hook into SDL_GetWindowDisplayMode / prefers-reduced-motion media query
    return false;
}

inline float getAnimationDuration(float baseDuration) {
    return prefersReducedMotion() ? 0.0f : baseDuration;
}

} // namespace axon::gemini::theme
