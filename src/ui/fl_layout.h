#pragma once
// AXON — Gemini DAW design system ported to Dear ImGui.
//
// Visual language (from gemini-daw):
//   bg        : #07090d  (near-black, blue-tinted canvas)
//   panel     : #0a0c11  (main workspace panels)
//   panelAlt  : #0e1117  (transport/subheader)
//   panelDeep : #121620  (cards, modules)
//   border    : #1f2937  (zinc-800)
//   borderDim : #374151  (zinc-700)
//   text      : #fafafa  (zinc-50)
//   textDim   : #9ca3af  (zinc-400)
//   textMuted : #6b7280  (zinc-500)
//   cyan      : #22d3ee  (accent, arranger, play)
//   indigo    : #818cf8  (piano roll)
//   purple    : #c084fc  (synth, delay)
//   rose      : #f43f5e  (drums, record)
//   emerald   : #34d399  (filter, stop)
//   amber     : #f59e0b  (drive, ADSR)
//   fuchsia   : #ec4899  (reverb)
//   slateRing : rgba(34,211,238,0.2)

#include "axon.h"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace axon::gemini {

struct Colors {
    ImU32 bg        = 0xFF07090D;
    ImU32 panel     = 0xFF0A0C11;
    ImU32 panelAlt  = 0xFF0E1117;
    ImU32 panelDeep = 0xFF121620;
    ImU32 border    = 0xFF1F2937;
    ImU32 borderDim = 0xFF374151;
    ImU32 text      = 0xFFFAFAFA;
    ImU32 textDim   = 0xFF9CA3AF;
    ImU32 textMuted = 0xFF6B7280;
    ImU32 cyan      = 0xFF22D3EE;
    ImU32 indigo    = 0xFF818CF8;
    ImU32 purple    = 0xFFC084FC;
    ImU32 rose      = 0xFFF43F5E;
    ImU32 emerald   = 0xFF34D399;
    ImU32 amber     = 0xFFF59E0B;
    ImU32 orange      = 0xFFF59E0B;
    ImU32 fuchsia   = 0xFFEC4899;
    // Compatibility aliases for legacy main.cpp
    ImU32 aqua      = 0xFF22D3EE;  // == cyan
    ImU32 red       = 0xFFF43F5E;  // == rose
    ImU32 green     = 0xFF34D399;  // == emerald
    ImU32 slateRing = 0x3322D3EE;
};
using Theme = Colors;

inline Colors &c() { static Colors col; return col; }

// Apply Gemini design colors to ImGui style (direct set, no push/pop imbalance).
inline void applyGeminiStyle() {
    ImGuiStyle &s = ImGui::GetStyle();
    s.WindowRounding = 8.0f;
    s.ChildRounding = 8.0f;
    s.FrameRounding = 6.0f;
    s.PopupRounding = 8.0f;
    s.GrabRounding = 4.0f;
    s.TabRounding = 6.0f;
    s.ItemSpacing = ImVec2(6, 4);
    s.FramePadding = ImVec2(6, 3);
    s.WindowPadding = ImVec2(8, 8);
    s.ScrollbarSize = 10.0f;
    s.ScrollbarRounding = 4.0f;

    ImVec4 *col = s.Colors;
    Colors &C = c();
    auto toVec4 = [](ImU32 u32) -> ImVec4 {
        return ImVec4(((u32 >> 16) & 0xFF) / 255.f, ((u32 >> 8) & 0xFF) / 255.f,
                      (u32 & 0xFF) / 255.f, (u32 >> 24) / 255.f);
    };
    col[ImGuiCol_WindowBg]        = toVec4(C.bg);
    col[ImGuiCol_ChildBg]         = toVec4(C.panel);
    col[ImGuiCol_PopupBg]         = toVec4(C.panelDeep);
    col[ImGuiCol_FrameBg]         = toVec4(C.panelAlt);
    col[ImGuiCol_FrameBgHovered]  = toVec4(C.border);
    col[ImGuiCol_FrameBgActive]   = toVec4(C.borderDim);
    col[ImGuiCol_TitleBg]         = toVec4(C.panelAlt);
    col[ImGuiCol_TitleBgActive]   = toVec4(C.panelDeep);
    col[ImGuiCol_Button]          = toVec4(C.panelAlt);
    col[ImGuiCol_ButtonHovered]   = toVec4(C.borderDim);
    col[ImGuiCol_ButtonActive]    = toVec4(C.cyan);
    col[ImGuiCol_Header]          = toVec4(C.panelAlt);
    col[ImGuiCol_HeaderHovered]   = toVec4(C.borderDim);
    col[ImGuiCol_HeaderActive]    = toVec4(C.cyan);
    col[ImGuiCol_SliderGrab]      = toVec4(C.cyan);
    col[ImGuiCol_SliderGrabActive]= toVec4(C.cyan);
    col[ImGuiCol_CheckMark]       = toVec4(C.cyan);
    col[ImGuiCol_Border]          = toVec4(C.border);
    col[ImGuiCol_Text]            = toVec4(C.text);
    col[ImGuiCol_TextDisabled]    = toVec4(C.textDim);
    col[ImGuiCol_Separator]       = toVec4(C.border);
    col[ImGuiCol_ScrollbarBg]     = toVec4(C.panel);
    col[ImGuiCol_ScrollbarGrab]   = toVec4(C.borderDim);
    col[ImGuiCol_ScrollbarGrabHovered] = toVec4(C.border);
    col[ImGuiCol_Tab]             = toVec4(C.panelAlt);
    col[ImGuiCol_TabHovered]      = toVec4(C.borderDim);
    col[ImGuiCol_TabActive]       = toVec4(C.cyan);
    col[ImGuiCol_TabUnfocused]    = toVec4(C.panelAlt);
    col[ImGuiCol_TabUnfocusedActive] = toVec4(C.borderDim);
}

// Restore AXON's previous blue/green style (for F2 toggle).
inline void applyAXONStyle() {
    ImGuiStyle &s = ImGui::GetStyle();
    s.WindowRounding = 6.0f;
    s.ChildRounding = 6.0f;
    s.FrameRounding = 4.0f;
    s.PopupRounding = 6.0f;
    s.GrabRounding = 4.0f;
    s.TabRounding = 4.0f;
    s.ItemSpacing = ImVec2(6, 5);
    s.FramePadding = ImVec2(6, 4);
    ImVec4 *col = s.Colors;
    col[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.06f, 0.07f, 1.0f);
    col[ImGuiCol_ChildBg] = ImVec4(0.075f, 0.08f, 0.095f, 1.0f);
    col[ImGuiCol_FrameBg] = ImVec4(0.11f, 0.12f, 0.14f, 1.0f);
    col[ImGuiCol_FrameBgHovered] = ImVec4(0.16f, 0.17f, 0.20f, 1.0f);
    col[ImGuiCol_FrameBgActive] = ImVec4(0.20f, 0.21f, 0.25f, 1.0f);
    col[ImGuiCol_TitleBg] = ImVec4(0.07f, 0.075f, 0.09f, 1.0f);
    col[ImGuiCol_TitleBgActive] = ImVec4(0.09f, 0.10f, 0.12f, 1.0f);
    col[ImGuiCol_Button] = ImVec4(0.14f, 0.15f, 0.18f, 1.0f);
    col[ImGuiCol_ButtonHovered] = ImVec4(0.20f, 0.22f, 0.27f, 1.0f);
    col[ImGuiCol_ButtonActive] = ImVec4(0.10f, 0.55f, 0.52f, 1.0f);
    col[ImGuiCol_Header] = ImVec4(0.12f, 0.30f, 0.28f, 1.0f);
    col[ImGuiCol_HeaderHovered] = ImVec4(0.16f, 0.38f, 0.35f, 1.0f);
    col[ImGuiCol_HeaderActive] = ImVec4(0.10f, 0.55f, 0.52f, 1.0f);
    col[ImGuiCol_SliderGrab] = ImVec4(0.15f, 0.80f, 0.74f, 1.0f);
    col[ImGuiCol_SliderGrabActive] = ImVec4(0.45f, 0.95f, 0.90f, 1.0f);
    col[ImGuiCol_CheckMark] = ImVec4(0.15f, 0.85f, 0.78f, 1.0f);
    col[ImGuiCol_Border] = ImVec4(0.16f, 0.17f, 0.20f, 1.0f);
    col[ImGuiCol_Text] = ImVec4(0.88f, 0.89f, 0.91f, 1.0f);
    col[ImGuiCol_TextDisabled] = ImVec4(0.45f, 0.47f, 0.52f, 1.0f);
    col[ImGuiCol_Separator] = ImVec4(0.16f, 0.17f, 0.20f, 1.0f);
    col[ImGuiCol_ScrollbarBg] = ImVec4(0.07f, 0.075f, 0.09f, 1.0f);
    col[ImGuiCol_ScrollbarGrab] = ImVec4(0.20f, 0.21f, 0.25f, 1.0f);
    col[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.26f, 0.27f, 0.32f, 1.0f);
    col[ImGuiCol_PopupBg] = ImVec4(0.08f, 0.085f, 0.10f, 0.98f);
}

inline ImVec4 toVec4(ImU32 u32) {
    return ImVec4(((u32 >> 16) & 0xFF) / 255.f, ((u32 >> 8) & 0xFF) / 255.f,
                  (u32 & 0xFF) / 255.f, (u32 >> 24) / 255.f);
}

// ------------------------------------------------------------------ helpers ---


// Draw a Gemini-style knob: SVG arc ring + body + indicator dot.
// Vertical drag changes value. Right-click resets to default.
// Returns true when value changed.
inline bool knob(const char *label, float *v, float vmin, float vmax,
                 float size, ImU32 color, float def) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 sz(size, size);
    ImGui::InvisibleButton(label, sz);
    bool changed = false;
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        float dy = ImGui::GetIO().MouseDelta.y;
        float step = (vmax - vmin) * 0.005f;
        *v = std::clamp(*v - dy * step, vmin, vmax);
        changed = true;
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        *v = def;
        changed = true;
    }
    float t = (*v - vmin) / (vmax - vmin);
    // Arc from -135 deg to +135 deg (270 deg sweep)
    float angleStart = -0.75f * 3.1415926535f;
    float angleEnd   = 0.25f * 3.1415926535f;
    float angle = angleStart + t * (angleEnd - angleStart);
    ImVec2 center(p.x + size * 0.5f, p.y + size * 0.5f);
    float rOut = size * 0.42f, rIn = size * 0.28f;
    // Track ring (dark)
    dl->PathClear();
    dl->PathArcTo(center, rOut, angleStart, angleEnd, 32);
    dl->PathStroke(0xFF1E2430, 0, size * 0.075f);
    // Active arc (color)
    dl->PathClear();
    dl->PathArcTo(center, rOut, angleStart, angle, 32);
    dl->PathStroke(color, 0, size * 0.075f);
    // Knob body
    dl->AddCircleFilled(center, size * 0.18f, 0xFF0F1419, 12);
    dl->AddCircle(center, size * 0.18f, 0xFF2A2F38, 12, size * 0.06f);
    // Indicator dot/line
    ImVec2 dot(center.x + std::cos(angle) * (rOut - size * 0.06f),
               center.y + std::sin(angle) * (rOut - size * 0.06f));
    dl->AddCircleFilled(dot, size * 0.05f, color, 8);
    // Label + value below
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + size + 2.0f));
    ImGui::Text("%s", label);
    ImGui::SameLine();
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.2f", *v);
    ImGui::TextColored(toVec4(color), "%s", buf);
    ImGui::Dummy(ImVec2(0, 4));
    return changed;
}
// LED toggle (mute/solo/record style).
inline bool ledToggle(const char *label, bool *state, ImU32 onColor, float size = 10.0f) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 sz(size, size);
    ImGui::InvisibleButton(label, sz);
    bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    if (clicked) *state = !*state;
    bool on = *state;
    ImU32 col = on ? onColor : 0xFF111113;
    dl->AddCircleFilled(ImVec2(p.x + size * 0.5f, p.y + size * 0.5f), size * 0.45f, col);
    dl->AddCircle(ImVec2(p.x + size * 0.5f, p.y + size * 0.5f), size * 0.5f, 0xFF33333A, 0, 1.0f);
    if (on) dl->AddCircleFilled(ImVec2(p.x + size * 0.5f, p.y + size * 0.5f), size * 0.25f, 0xFF000000);
    return clicked;
}

// Step button (drum/step sequencer): off / active / accent / ghost velocities.
// Returns true when clicked; use ImGui::IsItemClicked(ImGuiMouseButton_Right) for clear.
inline bool stepButton(int step, float velocity, bool active, ImU32 color, float size,
                       bool currentStep = false) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 sz(size, size);
    ImGui::InvisibleButton(std::string("step" + std::to_string(step)).c_str(), sz);
    bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    bool rightClicked = ImGui::IsItemClicked(ImGuiMouseButton_Right);
    // Background: alternating quarter groups
    bool isQuarter = ((step / 4) % 2) == 0;
    ImU32 bgCol = isQuarter ? 0xFF151923 : 0xFF0F131A;
    if (active) {
        // Lit step with top shine
        dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y), color, 2.0f);
        dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y * 0.4f), 0xFF3A3F4A, 2.0f);
        // velocity indicator at bottom
        int velH = (int)(sz.y * 0.5f * velocity);
        dl->AddRectFilled(ImVec2(p.x + 2, p.y + sz.y - velH - 1),
                          ImVec2(p.x + sz.x - 2, p.y + sz.y - 1), color, 1.0f);
    } else {
        dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y), bgCol, 2.0f);
        dl->AddRect(p, ImVec2(p.x + sz.x, p.y + sz.y), 0xFF1F2937, 2.0f, 0, 1.0f);
    }
    if (currentStep) {
        dl->AddRect(p, ImVec2(p.x + sz.x, p.y + sz.y), c().cyan, 2.0f, 0, 2.0f);
    }
    return clicked || rightClicked;
}


// ------------------------------------------------------------------ math ---

inline uint32_t xorshift32(uint32_t &s) {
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
    const int8_t *sc = scales[scale % 5];
    int oct = semitone / 7;
    int deg = semitone % 7;
    if (deg < 0) { deg += 7; oct--; }
    return (int8_t)(sc[deg] + oct * 12);
}

inline void peakMeterV(ImVec2 size, float peak, float rms, ImU32 accent) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), 0xFF111113, 2.0f);
    int peakH = (int)(size.y * std::clamp(peak, 0.0f, 1.0f));
    if (peakH > 0) {
        ImU32 col = peak > 0.9f ? c().rose : accent;
        dl->AddRectFilled(ImVec2(p.x, p.y + size.y - peakH),
                          ImVec2(p.x + size.x, p.y + size.y), col, 2.0f);
    }
    int rmsH = (int)(size.y * std::clamp(rms, 0.0f, 1.0f));
    if (rmsH > 0 && rmsH < (int) size.y) {
        dl->AddLine(ImVec2(p.x, p.y + size.y - rmsH),
                    ImVec2(p.x + size.x, p.y + size.y - rmsH), c().cyan, 1.0f);
    }
    dl->AddRect(p, ImVec2(p.x + size.x, p.y + size.y), 0xFF33333A, 2.0f, 0, 1.0f);
    ImGui::Dummy(size);
}

inline void sectionHeader(const char *title, ImU32 accent) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    dl->AddCircleFilled(ImVec2(p.x + 4.0f, p.y + 5.0f), 3.0f, accent);
    ImGui::Dummy(ImVec2(10, 10));
    ImGui::SameLine(0, 4);
    ImGui::TextColored(toVec4(accent), "%s", title);
    ImGui::Separator();
}

} // namespace axon::gemini
