#pragma once

#include <memory>
#include <string>

#include <SDL.h>

namespace axon::vst3 { class Instance; }

namespace axon::ui {

// Owns one SDL top-level window and one native X11 child window per channel.
// The VST3 IPlugView is attached to the child XID, never to SDL's window ID.
class PluginWindowManager {
public:
    PluginWindowManager();
    ~PluginWindowManager();

    PluginWindowManager(const PluginWindowManager&) = delete;
    PluginWindowManager& operator=(const PluginWindowManager&) = delete;

    bool open(int channel, vst3::Instance* instance,
              const std::string& title, std::string& error);
    void close(int channel);
    void closeAll();

    // Returns true when an event belongs to a plugin window.
    bool handleEvent(const SDL_Event& event);

    // Applies an asynchronous IPlugFrame resize request on the GUI thread.
    void applyResize(int channel, int editorWidth, int editorHeight);

    bool contains(int channel) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace axon::ui
