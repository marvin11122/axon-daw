# AXON — Brand Identity System
**Version 1.0** | *DeepMind-Grade Design Specification*

---

## 1. Brand Essence

### 1.1 Core Philosophy
> **"The DAW that gets out of your way."**

AXON is the first digital audio workstation built from first principles for the *composer*, not the corporation. No subscription. No phone-home. No bloat. Just you and the sound.

### 1.2 Brand Pillars

| Pillar | Manifestation |
|--------|---------------|
| **Radical Honesty** | Open source (Apache 2.0), lock-free audio thread, no hidden telemetry |
| **Craftsmanship** | C++20, SSE2 SIMD, hand-written ALSA backend, raw VST3 hosting |
| **Workflow Sovereignty** | FL Studio muscle memory, keyboard-first, zero mouse required |
| **Extensibility** | NEURON-X synth, VST3, sampler, drum engine — all first-class |
| **Performance as Feature** | 83× realtime on 1 thread, XRUN recovery, offline render |

### 1.3 Voice & Tone
- **Technical but accessible** — "Lock-free snapshot publishing" not "proprietary audio engine technology"
- **Confident, not arrogant** — "34/34 tests pass" not "industry-leading quality assurance"
- **Builder-to-builder** — We document internals because you might want to fork them

---

## 2. Visual Identity

### 2.1 Logo System

```
Primary Mark (Logomark):
  ████████  ████████  ████████
  ██      ██      ██      ██
  ████████  ████████  ████████
  ██      ██      ██      ██
  ██      ████████  ████████

Wordmark:  A X O N
           tracking: +200
           weight: 600 (Semi-bold)
```

**Construction:** 3×3 grid, 8px unit. Represents: sample → process → output (the audio pipeline).

### 2.2 Color System (Gemini-DAW Canonical)

```css
/* === SURFACE LAYER === */
--bg:           #07090d;   /* Near-black canvas, blue tint */
--panel:        #0a0c11;   /* Primary workspace */
--panel-alt:    #0e1117;   /* Transport bar, sub-header */
--panel-deep:   #121620;   /* Cards, modules, modals */

/* === BORDER LAYER === */
--border:       #1f2937;   /* Primary borders (zinc-800) */
--border-dim:   #374151;   /* Hover/focus borders (zinc-700) */

/* === TEXT LAYER === */
--text:         #fafafa;   /* Primary (zinc-50) */
--text-dim:     #9ca3af;   /* Secondary (zinc-400) */
--text-muted:   #6b7280;   /* Disabled/muted (zinc-500) */

/* === SEMANTIC ACCENTS === */
--cyan:         #22d3ee;   /* Play, arranger, primary action */
--indigo:       #818cf8;   /* Piano roll, melodic */
--purple:       #c084fc;   /* Synth, modulation */
--rose:         #f43f5e;   /* Record, drums, destructive */
--emerald:      #34d399;   /* Stop, filter, success */
--amber:        #f59e0b;   /* Drive, ADSR, warning */
--fuchsia:      #ec4899;   /* Reverb, creative FX */
--slate-ring:   rgba(34,211,238,0.2); /* Focus rings, glows */
```

**Usage Rules:**
- Accents *only* for interactive elements and state indication
- Never use accents for decorative fills
- Text on accent backgrounds: `#000000` (cyan/emerald/amber), `#ffffff` (indigo/purple/rose/fuchsia)
- WCAG AA compliant on all surface layers

### 2.3 Typography

```css
/* Display / Brand */
--font-display: "Space Grotesk", "IBM Plex Sans", system-ui, sans-serif;
--font-display-weight: 600;
--font-display-tracking: +50;

/* UI / Code */
--font-ui: "IBM Plex Mono", "JetBrains Mono", "Fira Code", monospace;
--font-ui-weight: 400 / 500 / 600;

/* Scale (8px base unit) */
--text-xs:    11px;  /* Labels, hints */
--text-sm:    12px;  /* Body UI */
--text-base:  13px;  /* Primary UI */
--text-lg:    14px;  /* Emphasis */
--text-xl:    16px;  /* Section headers */
--text-2xl:   20px;  /* Page titles */
--text-3xl:   28px;  /* Hero */
--text-4xl:   40px;  /* Logomark only */
```

### 2.4 Spacing & Radius Scale

```css
/* 8px base unit */
--space-1:  4px;   --space-2:  8px;   --space-3:  12px;
--space-4:  16px;  --space-5:  24px;  --space-6:  32px;
--space-8:  48px;  --space-10: 64px;  --space-12: 96px;

/* 4px radius base */
--radius-xs: 4px;   --radius-sm: 6px;   --radius-md: 8px;
--radius-lg: 12px;  --radius-xl: 16px;  --radius-2xl: 24px;
--radius-full: 9999px;
```

### 2.5 Motion System

```css
/* Durations */
--motion-instant:  0ms;
--motion-fast:     100ms;   /* Micro: button press, tooltip */
--motion-base:     200ms;   /* Standard: panel slide, tab switch */
--motion-slow:     300ms;   /* Complex: modal, drawer */
--motion-spring:   400ms;   /* Playful: knob grab, fader touch */

/* Easings */
--ease-out-cubic:     cubic-bezier(0.33, 1, 0.68, 1);
--ease-in-out-cubic:  cubic-bezier(0.65, 0, 0.35, 1);
--ease-spring:        cubic-bezier(0.34, 1.56, 0.64, 1); /* damped */
--ease-sharp:         cubic-bezier(0.4, 0, 0.6, 1);       /* Material */

/* Reduced Motion */
@media (prefers-reduced-motion: reduce) {
  *, *::before, *::after {
    animation-duration: 0.01ms !important;
    transition-duration: 0.01ms !important;
  }
}
```

### 2.6 Elevation (Simulated Shadows)

```css
/* ImGui doesn't have native shadows — layer rectangles */
--elev-1: 0 1px 2px rgba(0,0,0,0.3), 0 0 1px rgba(0,0,0,0.2);  /* Card */
--elev-2: 0 4px 8px rgba(0,0,0,0.4), 0 0 2px rgba(0,0,0,0.3);  /* Dropdown */
--elev-3: 0 8px 24px rgba(0,0,0,0.5), 0 0 4px rgba(0,0,0,0.4); /* Modal */
--elev-4: 0 16px 48px rgba(0,0,0,0.6), 0 0 8px rgba(0,0,0,0.5); /* Tooltip (rare) */

/* Glow variants (for active/recording states) */
--glow-cyan:   0 0 0 2px var(--slate-ring), 0 0 16px rgba(34,211,238,0.3);
--glow-rose:   0 0 0 2px rgba(244,63,94,0.3), 0 0 16px rgba(244,63,94,0.4);
--glow-emerald: 0 0 0 2px rgba(52,211,153,0.3), 0 0 16px rgba(52,211,153,0.4);
```

---

## 3. Component Specifications

### 3.1 Knob (Canonical)
```
Anatomy:
┌─────────────────────────────────────┐
│  ╭─────────────────────────────╮   │
│  │  ████████████████████████   │   │  ← Track ring (--border)
│  │  ████████░░░░░░░░░░░░░░░░   │   │  ← Active arc (accent color)
│  │  ████████████████████████   │   │
│  │       ●                     │   │  ← Indicator dot
│  │    ╭───╮                    │   │  ← Knob body
│  │    │   │                    │   │
│  │    ╰───╯                    │   │
│  ╰─────────────────────────────╯   │
│  Label                    1.00      │  ← Value (accent color)
└─────────────────────────────────────┘

Specs:
- Size: 48px / 56px / 64px (S/M/L)
- Sweep: 270° (-135° to +135°)
- Track width: 7.5% of size
- Active arc width: 7.5% of size
- Knob body: 36% of size, 2px border
- Indicator dot: 10% of size at 84% radius
- Vertical drag: 0.5% range per pixel
- Right-click → reset to default
- Tooltip on hover: label + precise value + unit
- Keyboard: Arrow Up/Down (±1%), Shift+Arrow (±10%), Home/End (min/max)
```

### 3.2 Fader (Vertical/Horizontal)
```
Vertical (Mixer Strip):
┌─────┐
│ 0dB │  ← Scale marks every 6dB
│     │
│ ┌─┐ │  ← Thumb (16px × 8px, accent)
│ │█│ │
│ │█│ │
│ └─┘ │
│ -∞  │
└─────┘

Specs:
- Track: 8px wide, full height minus 24px margins
- Thumb: 24px × 16px (V) / 16px × 24px (H), radius 4px
- Taper: Logarithmic (dB) or Linear (gain)
- Scale: dB labels at 0, -6, -12, -18, -24, -36, -∞
- Touch zone: 32px wide (forgiving grab)
- Double-click → 0dB (unity)
- Keyboard: Arrow Up/Down (±0.5dB), PgUp/PgDn (±6dB)
```

### 3.3 Transport Bar (Top, 56px fixed)
```
┌─────────────────────────────────────────────────────────────────────────────┐
│ AXON  ◄────►  |⏮| ⏭| ⏹| ▶| ⏺|  120.000 BPM  4/4  ▼  00:00:00.000  ▼  🎛  │
│  Brand      Transport          Tempo/TS    Playhead (time/beats)  CPU%    │
└─────────────────────────────────────────────────────────────────────────────┘

States:
- Stop: ▶ (cyan), ⏺ (dim)
- Play: ⏸ (cyan pulse), ⏺ (dim)
- Record: ▶ + ⏺ (rose pulse, glow-rose on transport bar)
- Loop: ⟲ (indigo when active)
```

### 3.4 View Tabs (Sub-header, 40px)
```
┌────────────────────────────────────────────────────────────┐
│  Arranger  Piano Roll  Drums  Synth  Browser  Mixer        │
│  ████                                                   ← Animated indicator (cyan)
└────────────────────────────────────────────────────────────┘

Specs:
- Height: 40px, padding 12px 16px
- Active: bg accent/10, text accent, indicator 3px
- Inactive: text --text-dim, hover --text
- Icons: 16px (Layers, Piano, Disc, Sliders, Layers, Sliders)
- Keyboard: F5–F10, Cmd/Ctrl+1–6
```

---

## 4. Application Layout (4-View Architecture)

### 4.1 Global Structure
```
┌─────────────────────────────────────────────────────────────┐
│ Transport Bar (56px, fixed)                                 │
├─────────────────────────────────────────────────────────────┤
│ View Tabs (40px, fixed)                                     │
├──────────────┬────────────────────────────────┬─────────────┤
│              │                                 │             │
│   Browser    │      MAIN WORKSPACE             │  Inspector  │
│   (280px,    │                                 │  (320px,    │
│   collaps.)  │  ┌──────────────────────────┐  │   collaps.) │
│              │  │   CONTENT VIEW           │  │             │
│  Tracks/     │  │   (Arranger / Piano      │  │  Device/    │
│  Devices/    │  │    Roll / Drums / Synth) │  │  Channel    │
│  Presets     │  │                          │  │  Settings   │
│              │  └──────────────────────────┘  │             │
├──────────────┴────────────────────────────────┴─────────────┤
│ Bottom Panel (variable, 200px default, resizable)           │
│  Mixer / Piano Roll Detail / Device Chain / Console         │
└─────────────────────────────────────────────────────────────┘
```

### 4.2 View Specifications

#### Arranger (F5) — Playlist/Timeline
- Track lanes with color-coded clips
- Bar/beat ruler, playhead, loop brace
- Clip drag-drop, resize, split (S), duplicate (D)
- Automation lanes (toggle per track)
- Time selection → loop / render range
- Zoom: +/- / mouse wheel / touch pinch

#### Piano Roll (F7) — Note Editor
- 88-key piano roll, configurable grid (1/4, 1/8, 1/16, 1/32, triplet)
- Velocity lane (bottom, 80px)
- Note draw (pencil), select (marquee), move, resize
- Quantize (Q), humanize (H), transpose (T), scale highlight
- Ghost notes from other patterns
- MIDI import/drag-drop

#### Drum Sequencer (F6) — Step Grid
- 16/32/64 steps × N voices (configurable per pattern)
- 4 velocity tiers (off/low/med/high/accent) — click cycles
- Probability per step (right-click → %)
- Pattern chaining (A/B/C/D), polymeter per voice
- FL-style channel rack on left
- Per-voice: mute, solo, pan, gain, output routing

#### Synth Lab (F8) — Parameter Matrix
- NEURON-X macro knobs (8) + full parameter grid
- Modulation matrix: source × destination × amount
- Patch browser (categories, favorites, search)
- Randomize (R) / mutate (M) / morph (crossfade patches)
- Oscilloscope + spectrum (real-time)
- MIDI learn (right-click knob → move controller)

---

## 5. Icon System

**Source:** Lucide React (consistent with gemini-daw) → rasterized for ImGui
**Size:** 16px base, 2px stroke, 24×24 viewBox

| Icon | Name | Use |
|------|------|-----|
| `Layers` | Arranger view |
| `Piano` | Piano Roll view |
| `Disc` | Drum Sequencer view |
| `Sliders` | Synth Lab / Mixer |
| `Play` / `Pause` | Transport |
| `Circle` (filled rose) | Record |
| `RotateCcw` | Loop |
| `SkipBack` / `SkipForward` | Locator |
| `Volume2` / `VolumeX` | Master mute |
| `Cpu` | Performance meter |
| `Search` | Browser filter |
| `Plus` / `Minus` | Add/remove tracks |
| `Settings` | Preferences |
| `HelpCircle` | Command palette |
| `ChevronDown/Up/Left/Right` | Disclosure |
| `X` | Close/clear |
| `Trash2` | Delete |
| `Copy` / `Scissors` | Duplicate/split |

---

## 6. Accessibility (a11y)

| Requirement | Implementation |
|-------------|----------------|
| **Keyboard navigation** | Tab order logical, focus visible (2px cyan ring), focus trap in modals |
| **Screen readers** | ImGui `SetItemTooltip` + custom `aria-label` equivalents via platform APIs |
| **High contrast** | `--contrast-mode` flag: borders 2px, text #ffffff/#000000 only, accents full saturation |
| **Scalable UI** | `--ui-scale` 1.0–2.0 (8px base unit scales), persists in config |
| **Reduced motion** | Respects `prefers-reduced-motion`, disables all animations |
| **Color blind safe** | Accents differentiated by hue + shape (not hue alone), patterns on meters |

---

## 7. Brand Applications

### 7.1 Splash Screen (2s, skip on any key)
```
┌────────────────────────────────────┐
│                                    │
│        ████████  ████████          │
│        ██      ██      ██          │
│        ████████  ████████          │
│        ██      ██      ██          │
│        ██      ████████  ████████  │
│                                    │
│              A X O N               │
│                                    │
│        v1.0.0  •  Apache 2.0       │
│                                    │
│    Built from first principles     │
│                                    │
└────────────────────────────────────┘
```

### 7.2 Empty States
```
┌────────────────────────────────────┐
│                                    │
│           🎹                       │
│                                    │
│      No patterns yet               │
│                                    │
│   Press F6 for Channel Rack        │
│   or F7 for Piano Roll             │
│                                    │
│   [+ Create Pattern]               │
│                                    │
└────────────────────────────────────┘
```

### 7.3 About Dialog
```
┌────────────────────────────────────┐
│  ████████  ████████  ████████      │
│  ██      ██      ██      ██      │
│  ████████  ████████  ████████      │
│  ██      ██      ██      ██      │
│  ██      ████████  ████████      │
│                                    │
│              A X O N               │
│         Version 1.0.0              │
│                                    │
│  C++20 • FL Studio workflow        │
│  Lock-free audio • VST3 native     │
│  NEURON-X synth • 83× realtime     │
│                                    │
│  Apache 2.0 • github.com/axon-daw  │
│                                    │
│  [GitHub] [Issues] [License] [OK]  │
└────────────────────────────────────┘
```

---

## 8. Implementation Checklist

### Phase 1: Foundation (Week 1)
- [ ] Create `fl_theme.h` with all tokens (this spec → code)
- [ ] Replace `setupStyle()` with `applyGeminiStyle()` as sole entry point
- [ ] Remove `setFLStyle()`, `restoreAXONStyle()`, F2 theme toggle
- [ ] Verify build + all 34 tests pass

### Phase 2: Component Library (Week 2)
- [ ] Rewrite `knob()`, `fader()`, `button()`, `toggle()`, `meter()`
- [ ] Add `slider()`, `combo()`, `text_input()`, `tab_bar()`, `panel()`
- [ ] Add `step_button()`, `piano_key()`, `waveform_display()`, `color_picker()`
- [ ] Unit test each component in isolation

### Phase 3: Layout Rebuild (Week 3)
- [ ] Implement 4-view architecture in `main.cpp`
- [ ] Transport bar, view tabs, browser, inspector, bottom panel
- [ ] Docking (ImGui `ImGuiConfigFlags_DockingEnable`)
- [ ] Resizable splitters with persistence

### Phase 4: View Implementations (Week 4)
- [ ] Arranger: clips, ruler, automation lanes, selection
- [ ] Piano Roll: note grid, velocity, quantize, scale highlight
- [ ] Drum Sequencer: step grid, probability, pattern chaining
- [ ] Synth Lab: macro knobs, mod matrix, patch browser

### Phase 5: Polish (Week 5)
- [ ] Keyboard shortcuts (full FL parity + modern)
- [ ] Command palette (Cmd/Ctrl+K)
- [ ] Undo/redo history with branching
- [ ] Drag-drop (audio, MIDI, VST presets)
- [ ] Tooltips with shortcut hints
- [ ] Empty states, loading skeletons
- [ ] Accessibility audit
- [ ] Performance profile (target 60fps @ 4K)

---

## 9. Legal & Attribution

```
AXON DAW
Copyright 2024 AXON Contributors

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy at http://www.apache.org/licenses/LICENSE-2.0

Third-party acknowledgments:
- Dear ImGui (Omar Cornut et al.) — MIT License
- SDL2 (Sam Lantinga et al.) — zlib License
- Steinberg VST3 SDK — Steinberg VST3 License
- NEURON-X Synth — Original author license
- Lucide Icons — ISC License
- gemini-daw design system — Google (reference only, not code)
```

---

*This brand system is a living document. Update with each major release.*
*Last updated: 2024-12-10 | Version 1.0*