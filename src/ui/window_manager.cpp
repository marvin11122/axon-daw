#include "window_manager.h"

#include <SDL_syswm.h>

#include <X11/Xatom.h>

#include <cstdint>
#include <string>

namespace axon::ui {
namespace {

constexpr long kXEmbedEmbeddedNotify = 0;
constexpr long kXEmbedWindowActivate = 1;
constexpr long kXEmbedRequestFocus = 3;
constexpr long kXEmbedFocusIn = 4;

bool readXEmbedInfo(Display* display, Window pluginWindow, Atom infoAtom,
                    unsigned long& version, unsigned long& flags) {
    Atom actualType = None;
    int actualFormat = 0;
    unsigned long itemCount = 0;
    unsigned long bytesAfter = 0;
    unsigned char* property = nullptr;

    const int status = XGetWindowProperty(display, pluginWindow, infoAtom, 0, 2, False,
                                          infoAtom, &actualType, &actualFormat,
                                          &itemCount, &bytesAfter, &property);
    if (status != Success || actualType != infoAtom || actualFormat != 32 ||
        itemCount < 2 || property == nullptr) {
        if (property) XFree(property);
        return false;
    }

    // Xlib represents format-32 property elements as unsigned long even on LP64.
    const auto* values = reinterpret_cast<const unsigned long*>(property);
    version = values[0];
    flags = values[1];
    XFree(property);
    return true;
}

} // namespace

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

#if !defined(SDL_VIDEO_DRIVER_X11)
    error = "AXON was built against SDL2 without X11 video-driver support";
    SDL_DestroyWindow(created);
    return false;
#else
    if (wmInfo.subsystem != SDL_SYSWM_X11 || !wmInfo.info.x11.display ||
        wmInfo.info.x11.window == 0) {
        error = "AXON VST3 editor backend requires an active SDL X11 window";
        SDL_DestroyWindow(created);
        return false;
    }

    const char* displayName = DisplayString(wmInfo.info.x11.display);
    Display* xDisplay = XOpenDisplay(displayName);
    if (!xDisplay) {
        error = "XOpenDisplay failed while creating the VST3 XEmbed socket";
        SDL_DestroyWindow(created);
        return false;
    }

    const Window socket = XCreateSimpleWindow(
        xDisplay, wmInfo.info.x11.window, 0, 0,
        static_cast<unsigned int>(width), static_cast<unsigned int>(height),
        0, BlackPixel(xDisplay, DefaultScreen(xDisplay)),
        BlackPixel(xDisplay, DefaultScreen(xDisplay)));
    if (socket == 0) {
        error = "XCreateSimpleWindow failed for the VST3 XEmbed socket";
        XCloseDisplay(xDisplay);
        SDL_DestroyWindow(created);
        return false;
    }

    Entry entry;
    entry.window = created;
    entry.sdlWindowId = SDL_GetWindowID(created);
    entry.display = xDisplay;
    entry.xembedSocket = socket;
    entry.xembedInfoAtom = XInternAtom(xDisplay, "_XEMBED_INFO", False);
    entry.xembedAtom = XInternAtom(xDisplay, "_XEMBED", False);
    entry.width = width;
    entry.height = height;

    if (entry.sdlWindowId == 0 || entry.xembedInfoAtom == None || entry.xembedAtom == None) {
        error = "failed to initialize SDL window ID or XEmbed atoms";
        XDestroyWindow(xDisplay, socket);
        XCloseDisplay(xDisplay);
        SDL_DestroyWindow(created);
        return false;
    }

    // Observe plugin child creation and its _XEMBED_INFO property updates.
    XSelectInput(xDisplay, socket, SubstructureNotifyMask | StructureNotifyMask |
                                  PropertyChangeMask);
    XMapWindow(xDisplay, socket);
    XFlush(xDisplay);

    vstEditors_.emplace(owner, entry);
    window = created;
    // VST3 kPlatformTypeX11EmbedWindowID expects the X11 socket Window value,
    // not SDL_GetWindowID() and not the outer top-level window.
    nativeHandle = reinterpret_cast<void*>(static_cast<std::uintptr_t>(socket));
    return true;
#endif
}

void WindowManager::sendXEmbedMessage(Entry& entry, Window target, long opcode,
                                      long detail, long data1, long data2) {
    if (!entry.display || !target || entry.xembedAtom == None) return;
    XEvent message{};
    message.xclient.type = ClientMessage;
    message.xclient.window = target;
    message.xclient.message_type = entry.xembedAtom;
    message.xclient.format = 32;
    message.xclient.data.l[0] = CurrentTime;
    message.xclient.data.l[1] = opcode;
    message.xclient.data.l[2] = detail;
    message.xclient.data.l[3] = data1;
    message.xclient.data.l[4] = data2;
    XSendEvent(entry.display, target, False, NoEventMask, &message);
    XFlush(entry.display);
}

bool WindowManager::completeXEmbedHandshake(Entry& entry) {
    if (!entry.display || !entry.pluginWindow) return false;
    if (entry.xembedHandshakeComplete) return true;

    unsigned long version = 0;
    unsigned long flags = 0;
    if (!readXEmbedInfo(entry.display, entry.pluginWindow, entry.xembedInfoAtom,
                        version, flags)) return false;

    // Select only non-exclusive notifications on the plugin's child window.
    XSelectInput(entry.display, entry.pluginWindow, StructureNotifyMask | PropertyChangeMask);
    sendXEmbedMessage(entry, entry.pluginWindow, kXEmbedEmbeddedNotify, 0,
                      static_cast<long>(entry.xembedSocket), static_cast<long>(version));
    XMapWindow(entry.display, entry.pluginWindow);
    XResizeWindow(entry.display, entry.pluginWindow,
                  static_cast<unsigned int>(entry.width),
                  static_cast<unsigned int>(entry.height));
    sendXEmbedMessage(entry, entry.pluginWindow, kXEmbedWindowActivate, 0,
                      static_cast<long>(entry.xembedSocket), static_cast<long>(version));
    sendXEmbedMessage(entry, entry.pluginWindow, kXEmbedFocusIn, 0,
                      static_cast<long>(entry.xembedSocket), static_cast<long>(version));
    XSync(entry.display, False);
    entry.xembedHandshakeComplete = true;
    (void)flags;
    return true;
}

void WindowManager::pumpNativeEvents() {
    for (auto& item : vstEditors_) {
        Entry& entry = item.second;
        if (!entry.display) continue;

        while (XPending(entry.display) > 0) {
            XEvent event{};
            XNextEvent(entry.display, &event);

            if (event.type == CreateNotify && event.xcreatewindow.parent == entry.xembedSocket) {
                entry.pluginWindow = event.xcreatewindow.window;
                entry.xembedHandshakeComplete = false;
                XSelectInput(entry.display, entry.pluginWindow,
                             StructureNotifyMask | PropertyChangeMask);
                completeXEmbedHandshake(entry);
            } else if (event.type == PropertyNotify &&
                       event.xproperty.window == entry.pluginWindow &&
                       event.xproperty.atom == entry.xembedInfoAtom) {
                completeXEmbedHandshake(entry);
            } else if (event.type == ClientMessage &&
                       event.xclient.window == entry.pluginWindow &&
                       event.xclient.message_type == entry.xembedAtom &&
                       event.xclient.data.l[1] == kXEmbedRequestFocus) {
                unsigned long version = 0, flags = 0;
                if (readXEmbedInfo(entry.display, entry.pluginWindow, entry.xembedInfoAtom,
                                   version, flags)) {
                    sendXEmbedMessage(entry, entry.pluginWindow, kXEmbedFocusIn, 0,
                                      static_cast<long>(entry.xembedSocket),
                                      static_cast<long>(version));
                }
            } else if (event.type == DestroyNotify &&
                       event.xdestroywindow.window == entry.pluginWindow) {
                entry.pluginWindow = 0;
                entry.xembedHandshakeComplete = false;
            }
        }
    }
}

void WindowManager::resizeVstEditorWindow(int owner, int width, int height) {
    const auto it = vstEditors_.find(owner);
    if (it == vstEditors_.end()) return;
    Entry& entry = it->second;
    entry.width = width;
    entry.height = height;
    if (!entry.display || !entry.xembedSocket) return;

    XResizeWindow(entry.display, entry.xembedSocket,
                  static_cast<unsigned int>(width), static_cast<unsigned int>(height));
    if (entry.pluginWindow) {
        XResizeWindow(entry.display, entry.pluginWindow,
                      static_cast<unsigned int>(width), static_cast<unsigned int>(height));
    }
    XFlush(entry.display);
}

void WindowManager::destroyVstEditorWindow(int owner) {
    const auto it = vstEditors_.find(owner);
    if (it == vstEditors_.end()) return;
    Entry entry = it->second;
    vstEditors_.erase(it);

    if (entry.display) {
        if (entry.xembedSocket) XDestroyWindow(entry.display, entry.xembedSocket);
        XSync(entry.display, False);
        XCloseDisplay(entry.display);
    }
    if (entry.window) SDL_DestroyWindow(entry.window);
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
