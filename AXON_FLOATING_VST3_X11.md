# AXON Floating VST3 Windows — X11 Prototype

## Scope

This branch adds a minimal floating-editor manager to the existing SDL2/ImGui AXON UI.

- SDL owns each decorated top-level window.
- SDL's native X11 window is queried with `SDL_GetWindowWMInfo`.
- AXON creates a dedicated X11 child window below a small AXON wrapper strip.
- The VST3 `IPlugView` attaches to the child X11 `Window` XID using `X11EmbedWindowID`.
- The wrapper strip is drawn by AXON using Xlib; the plugin's own editor remains unmodified.
- Closing the wrapper calls `Instance::closeEditor()` before destroying the child host window.
- Plugin-requested resize is marshalled through the existing pending-resize queue and applied on the UI thread.

## Why this changes the previous implementation

The previous UI passed `SDL_GetWindowID()` to the VST3 host. That value is an SDL event identifier, not an X11 native window handle. The VST3 X11 embedding interface needs the actual X11 `Window` XID. This prototype fixes that by creating a dedicated X11 child window.

The previous map was keyed by channel and directly owned `SDL_Window*`. It is now encapsulated by `PluginWindowManager`, which owns the native child-window lifecycle and editor detach order.

## Build

Debian/Ubuntu dependencies:

```sh
sudo apt-get install -y libsdl2-dev libx11-dev libgl1-mesa-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DAXON_BUILD_UI=ON
cmake --build build -j"$(nproc)"
```

The UI target now requires pkg-config module `x11` when SDL2 UI is enabled.

## Manual smoke test

1. Start AXON under an X11 session (not a Wayland-only SDL backend).
2. Scan and load a VST3 instrument into a channel.
3. Open its editor from Channel Inspector.
4. Confirm the original plugin GUI appears below the AXON wrapper strip.
5. Resize the window; verify the plugin editor follows the content size.
6. Close with the wrapper X or window-manager close button.
7. Reopen the editor; verify the plugin instance remains loaded.
8. Open editors on multiple channels simultaneously.
9. Replace a channel's VST; verify its old editor detaches before the old instance is replaced.
10. Play audio while opening, resizing and closing editors.

## Current limitations

- Linux/X11 only. Wayland-native support is not implemented.
- One editor window per channel/instance, as required by the VST3 editor lifecycle.
- The wrapper is intentionally minimal: title strip and close control. Bypass, preset controls, pinning and full geometry persistence are later milestones.
- Geometry is not yet serialized into AXON project files.
- No runtime build or plugin smoke test is claimed by this change; it must be compiled and exercised on an X11 machine with a real VST3 plugin.

## Lifecycle invariant

`IPlugView::removed()` and `setFrame(nullptr)` happen before the native X11 child window is destroyed. The plugin instance remains owned by the channel instrument and is not unloaded merely because its editor window closes.
