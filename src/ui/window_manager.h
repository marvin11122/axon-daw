#pragma once
// AXON — native floating-window registry.
// The first backend is intentionally X11-only: VST3's X11EmbedWindowID
// requires the real X11 Window value, never SDL_GetWindowID().

#include <SDL.h>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace axon::ui {

class WindowManager {
public:
    WindowManager() = default;
    ~WindowManager();

    WindowManager(const WindowManager&) = delete;
    WindowManager& operator=(const WindowManager&) = delete;

    // Creates an SDL top-level window and returns its native X11 Window ID
    // encoded as the opaque parent handle expected by IPlugView::attached().
    bool createVstEditorWindow(int owner, const std::string& title, int width, int height,
                               SDL_Window*& window, void*& nativeHandle, std::string& error);

    void destroyVstEditorWindow(int owner);
    void destroyAll();

    SDL_Window* findVstEditorWindow(int owner) const;
    int ownerForSdlWindow(Uint32 sdlWindowId) const;
    std::vector<int> vstEditorOwners() const;

private:
    struct Entry {
        SDL_Window* window = nullptr;
        Uint32 sdlWindowId = 0;
        std::uintptr_t nativeX11Window = 0;
    };

    std::map<int, Entry> vstEditors_;
};

} // namespace axon::ui
