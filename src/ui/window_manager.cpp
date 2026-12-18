#include "window_manager.h"

#include <SDL_syswm.h>

#include <utility>

namespace axon::ui {

WindowManager::~WindowManager() {
    destroyAll();
}

bool WindowManager::createVstEditorWindow(int owner, const std::string& title,
                                          int width, int height, SDL_Window*& window,
                                          void*& nativeHandle, std::string& error) {
    window = nullptr;
    nativeHandle = nullptr;

    if (owner < 0) {
        error = "invalid VST editor owner";
        return false;
    }
    if (vstEditors_.count(owner) != 0) {
        error = "VST editor window already exists for this channel";
        return false;
    }

    SDL_Window* created = SDL_CreateWindow(title.c_str(),
                                           SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                           width, height,
                                           SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    if (!created) {
        error = std::string("SDL_CreateWindow: ") + SDL_GetError();
        return false;
    }

    SDL_SysWMinfo wmInfo{};
    SDL_VERSION(&wmInfo.version);
    if (SDL_GetWindowWMInfo(created, &wmInfo) != SDL_TRUE) {
        error = std::string("SDL_GetWindowWMInfo: ") + SDL_GetError();
        SDL_DestroyWindow(created);
        return false;
    }

#if defined(SDL_VIDEO_DRIVER_X11)
    if (wmInfo.subsystem != SDL_SYSWM_X11) {
        error = "AXON VST3 editor backend requires SDL's X11 video driver";
        SDL_DestroyWindow(created);
        return false;
    }

    const std::uintptr_t nativeId = static_cast<std::uintptr_t>(wmInfo.info.x11.window);
    if (nativeId == 0) {
        error = "SDL returned an empty native X11 Window ID";
        SDL_DestroyWindow(created);
        return false;
    }
#else
    error = "AXON was built against SDL2 without X11 video-driver support";
    SDL_DestroyWindow(created);
    return false;
#endif

#if defined(SDL_VIDEO_DRIVER_X11)
    const Uint32 sdlId = SDL_GetWindowID(created);
    if (sdlId == 0) {
        error = std::string("SDL_GetWindowID: ") + SDL_GetError();
        SDL_DestroyWindow(created);
        return false;
    }

    Entry entry;
    entry.window = created;
    entry.sdlWindowId = sdlId;
    entry.nativeX11Window = nativeId;
    vstEditors_.emplace(owner, entry);

    window = created;
    // VST3 kPlatformTypeX11EmbedWindowID expects the X11 Window XID value.
    // SDL's Uint32 event ID is a separate namespace and must not be passed.
    nativeHandle = reinterpret_cast<void*>(nativeId);
    return true;
#endif
}

void WindowManager::destroyVstEditorWindow(int owner) {
    const auto it = vstEditors_.find(owner);
    if (it == vstEditors_.end()) return;
    SDL_Window* window = it->second.window;
    vstEditors_.erase(it);
    if (window) SDL_DestroyWindow(window);
}

void WindowManager::destroyAll() {
    while (!vstEditors_.empty()) destroyVstEditorWindow(vstEditors_.begin()->first);
}

SDL_Window* WindowManager::findVstEditorWindow(int owner) const {
    const auto it = vstEditors_.find(owner);
    return it == vstEditors_.end() ? nullptr : it->second.window;
}

int WindowManager::ownerForSdlWindow(Uint32 sdlWindowId) const {
    for (const auto& item : vstEditors_) {
        if (item.second.sdlWindowId == sdlWindowId) return item.first;
    }
    return -1;
}

std::vector<int> WindowManager::vstEditorOwners() const {
    std::vector<int> owners;
    owners.reserve(vstEditors_.size());
    for (const auto& item : vstEditors_) owners.push_back(item.first);
    return owners;
}

} // namespace axon::ui
