#include "vst3_window_manager.h"

#include "vst3_host.h"

#include <SDL_syswm.h>

#include <X11/Xlib.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <utility>

namespace axon::ui {
namespace {
constexpr int kChromeHeight = 34;
constexpr int kMinEditorWidth = 160;
constexpr int kMinEditorHeight = 100;

void drawChrome(Display* display, Window parent, int width,
                const std::string& title) {
    if (!display || !parent) return;
    GC gc = XCreateGC(display, parent, 0, nullptr);
    if (!gc) return;

    XSetForeground(display, gc, 0x17212d);
    XFillRectangle(display, parent, gc, 0, 0,
                   static_cast<unsigned>(std::max(width, 1)), kChromeHeight);

    XSetForeground(display, gc, 0x35c6a2);
    XFillRectangle(display, parent, gc, 0, kChromeHeight - 2,
                   static_cast<unsigned>(std::max(width, 1)), 2);

    XSetForeground(display, gc, 0xe8eef5);
    const std::string label = "AXON  /  VST3  /  " + title;
    XDrawString(display, parent, gc, 12, 22, label.c_str(),
                static_cast<int>(label.size()));

    XSetForeground(display, gc, 0xff7777);
    XDrawString(display, parent, gc, std::max(12, width - 24), 22, "X", 1);
    XFreeGC(display, gc);
    XFlush(display);
}
} // namespace

struct PluginWindowManager::Impl {
    struct Entry {
        int channel = -1;
        SDL_Window* sdl = nullptr;
        Display* display = nullptr; // borrowed from SDL
        Window parent = 0;          // borrowed from SDL
        Window editorHost = 0;      // owned X11 child
        vst3::Instance* instance = nullptr; // owned by the channel instrument
        std::string title;
        int width = 800;
        int height = 500;
    };

    std::map<int, Entry> entries;

    static bool getX11Window(SDL_Window* window, Display*& display,
                             Window& nativeWindow, std::string& error) {
        SDL_SysWMinfo wm {};
        SDL_VERSION(&wm.version);
        if (SDL_GetWindowWMInfo(window, &wm) != SDL_TRUE) {
            error = std::string("SDL_GetWindowWMInfo: ") + SDL_GetError();
            return false;
        }
        if (wm.subsystem != SDL_SYSWM_X11) {
            error = "AXON VST3 editor backend requires SDL's X11 video driver";
            return false;
        }
        display = wm.info.x11.display;
        nativeWindow = wm.info.x11.window;
        if (!display || !nativeWindow) {
            error = "SDL returned an invalid native X11 window";
            return false;
        }
        return true;
    }

    void resizeEditorHost(Entry& e, int width, int height) {
        e.width = std::max(width, kMinEditorWidth);
        e.height = std::max(height, kMinEditorHeight);
        if (e.editorHost) {
            XMoveResizeWindow(e.display, e.editorHost, 0, kChromeHeight,
                              static_cast<unsigned>(e.width),
                              static_cast<unsigned>(e.height));
            XMapWindow(e.display, e.editorHost);
            XFlush(e.display);
        }
        if (e.sdl) drawChrome(e.display, e.parent, e.width, e.title);
    }

    void destroy(Entry& e) {
        // Detach the plugin while its native host window still exists.
        if (e.instance) e.instance->closeEditor();
        if (e.display && e.editorHost) {
            XUnmapWindow(e.display, e.editorHost);
            XDestroyWindow(e.display, e.editorHost);
            XSync(e.display, False);
            e.editorHost = 0;
        }
        if (e.sdl) {
            SDL_DestroyWindow(e.sdl);
            e.sdl = nullptr;
        }
        e.instance = nullptr;
    }
};

PluginWindowManager::PluginWindowManager() : impl_(std::make_unique<Impl>()) {}

PluginWindowManager::~PluginWindowManager() { closeAll(); }

bool PluginWindowManager::open(int channel, vst3::Instance* instance,
                               const std::string& title, std::string& error) {
    if (!instance) {
        error = "null VST3 instance";
        return false;
    }
    if (impl_->entries.count(channel)) return true;

    int editorWidth = 800;
    int editorHeight = 500;
    instance->editorSize(editorWidth, editorHeight);
    editorWidth = std::clamp(editorWidth, 320, 1400);
    editorHeight = std::clamp(editorHeight, 200, 1000);

    SDL_Window* sdl = SDL_CreateWindow(
        title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        editorWidth, editorHeight + kChromeHeight,
        SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!sdl) {
        error = std::string("SDL_CreateWindow: ") + SDL_GetError();
        return false;
    }

    Impl::Entry entry;
    entry.channel = channel;
    entry.sdl = sdl;
    entry.instance = instance;
    entry.title = title;
    entry.width = editorWidth;
    entry.height = editorHeight;

    if (!Impl::getX11Window(sdl, entry.display, entry.parent, error)) {
        SDL_DestroyWindow(sdl);
        return false;
    }

    entry.editorHost = XCreateSimpleWindow(
        entry.display, entry.parent, 0, kChromeHeight,
        static_cast<unsigned>(editorWidth), static_cast<unsigned>(editorHeight),
        0, 0, 0x10151d);
    if (!entry.editorHost) {
        error = "XCreateSimpleWindow failed for VST3 editor host";
        SDL_DestroyWindow(sdl);
        return false;
    }

    XMapWindow(entry.display, entry.editorHost);
    XSync(entry.display, False);
    drawChrome(entry.display, entry.parent, editorWidth, title);

    // VST3 X11EmbedWindowID requires the native XID, not SDL_GetWindowID().
    void* nativeXid = reinterpret_cast<void*>(
        static_cast<std::uintptr_t>(entry.editorHost));
    if (!instance->openEditor(nativeXid, error)) {
        XDestroyWindow(entry.display, entry.editorHost);
        XSync(entry.display, False);
        SDL_DestroyWindow(sdl);
        return false;
    }

    impl_->entries.emplace(channel, std::move(entry));
    return true;
}

void PluginWindowManager::close(int channel) {
    auto it = impl_->entries.find(channel);
    if (it == impl_->entries.end()) return;
    impl_->destroy(it->second);
    impl_->entries.erase(it);
}

void PluginWindowManager::closeAll() {
    while (!impl_->entries.empty()) close(impl_->entries.begin()->first);
}

bool PluginWindowManager::handleEvent(const SDL_Event& event) {
    for (auto it = impl_->entries.begin(); it != impl_->entries.end(); ++it) {
        auto& e = it->second;
        const Uint32 id = SDL_GetWindowID(e.sdl);

        if (event.type == SDL_WINDOWEVENT && event.window.windowID == id) {
            switch (event.window.event) {
                case SDL_WINDOWEVENT_CLOSE:
                    close(e.channel);
                    return true;
                case SDL_WINDOWEVENT_SIZE_CHANGED:
                case SDL_WINDOWEVENT_RESIZED: {
                    const int contentW = std::max(event.window.data1, kMinEditorWidth);
                    const int contentH = std::max(event.window.data2 - kChromeHeight,
                                                  kMinEditorHeight);
                    e.width = contentW;
                    e.height = contentH;
                    resizeEditorHost(e, contentW, contentH);
                    if (e.instance) e.instance->updateEditorSize(contentW, contentH);
                    return true;
                }
                case SDL_WINDOWEVENT_EXPOSED:
                    drawChrome(e.display, e.parent, e.width, e.title);
                    return true;
                default:
                    return true;
            }
        }

        if (event.type == SDL_MOUSEBUTTONDOWN &&
            event.button.windowID == id &&
            event.button.button == SDL_BUTTON_LEFT &&
            event.button.y < kChromeHeight &&
            event.button.x >= e.width - 34) {
            close(e.channel);
            return true;
        }
    }
    return false;
}

void PluginWindowManager::applyResize(int channel, int editorWidth, int editorHeight) {
    auto it = impl_->entries.find(channel);
    if (it == impl_->entries.end()) return;
    auto& e = it->second;
    const int w = std::clamp(editorWidth, kMinEditorWidth, 2000);
    const int h = std::clamp(editorHeight, kMinEditorHeight, 1400);
    SDL_SetWindowSize(e.sdl, w, h + kChromeHeight);
    e.width = w;
    e.height = h;
    impl_->resizeEditorHost(e, w, h);
}

bool PluginWindowManager::contains(int channel) const {
    return impl_->entries.count(channel) != 0;
}

} // namespace axon::ui
