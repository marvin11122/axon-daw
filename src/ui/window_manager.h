#pragma once
// AXON — X11/XEmbed floating-window manager for native VST3 editors.
// SDL owns the top-level window; this manager owns a dedicated XEmbed socket
// child window and its X11 protocol lifecycle.

#include <SDL.h>
#include <X11/Xlib.h>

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

    // Creates an SDL top-level window plus an XEmbed socket child. The opaque
    // handle returned is the child X11 Window ID required by VST3.
    bool createVstEditorWindow(int owner, const std::string& title, int width, int height,
                               SDL_Window*& window, void*& nativeHandle, std::string& error);

    void destroyVstEditorWindow(int owner);
    void destroyAll();
    void resizeVstEditorWindow(int owner, int width, int height);
    void pumpNativeEvents();

    SDL_Window* findVstEditorWindow(int owner) const;
    int ownerForSdlWindow(Uint32 sdlWindowId) const;
    std::vector<int> vstEditorOwners() const;

private:
    struct Entry {
        SDL_Window* window = nullptr;
        Uint32 sdlWindowId = 0;
        Display* display = nullptr;       // independent Xlib connection
        Window xembedSocket = 0;          // child of the SDL top-level X11 window
        Window pluginWindow = 0;          // child created by the VST3 editor
        Atom xembedInfoAtom = None;
        Atom xembedAtom = None;
        int width = 0;
        int height = 0;
        bool xembedHandshakeComplete = false;
    };

    static bool completeXEmbedHandshake(Entry& entry);
    static void sendXEmbedMessage(Entry& entry, Window target, long opcode,
                                  long detail, long data1, long data2);

    std::map<int, Entry> vstEditors_;
};

} // namespace axon::ui
