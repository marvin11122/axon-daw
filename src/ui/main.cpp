// AXON — SDL2 + OpenGL + ImGui Frontend with Gemini DAW Design System
// The audio engine (axon.h) is realtime-safe and lock-free; this file only
// ever touches it through queueLiveNote/setFx/publish. Editing works on a
// local Snapshot copy that is published atomically after each change.
//
// Architecture: 4-View DAW (Arranger, Piano Roll, Drum Sequencer, Synth Lab)
// Design System: fl_theme.h + fl_layout.h (Gemini DAW canonical port)

#include <SDL.h>
#include <SDL_opengl.h>

#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_opengl2.h"

#include "axon.h"
#include "audio_alsa.h"
#include "vst3_host.h"
#include "vst_instrument.h"
#include "fl_layout.h"
#include "fl_theme.h"

namespace fl = axon::gemini;
using namespace axon::gemini::theme;
using fl::ToggleStyle;
using fl::ButtonVariant;
using fl::FaderOrientation;
using fl::MeterBallistics;
using fl::PanelVariant;
using fl::Elevation;
using fl::StepVelocity;
using fl::CommandItem;
using fl::knob;
using fl::fader;
using fl::button;
using fl::smallButton;
using fl::toggle;
using fl::meter;
using fl::meterH;
using fl::slider;
using fl::combo;
using fl::textInput;
using fl::tabBar;
using fl::beginPanel;
using fl::endPanel;
using fl::stepButton;
using fl::pianoKey;
using fl::waveformDisplay;
using fl::colorPicker;
using fl::sectionHeader;

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace axon;

// ============================================================================
// HELPERS
// ============================================================================

static std::string noteName(int midi) {
    static const char* names[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%s%d", names[((midi % 12) + 12) % 12], midi / 12 - 1);
    return buf;
}

static std::string b64encode(const std::string& in) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    while (i < in.size()) {
        const uint32_t a = (uint8_t) in[i++];
        uint32_t b = 0, c = 0;
        bool hasB = false, hasC = false;
        if (i < in.size()) { b = (uint8_t) in[i++]; hasB = true; }
        if (i < in.size()) { c = (uint8_t) in[i++]; hasC = true; }
        out.push_back(t[a >> 2]);
        out.push_back(t[((a & 3) << 4) | (hasB ? b >> 4 : 0)]);
        out.push_back(hasB ? t[((b & 15) << 2) | (hasC ? c >> 6 : 0)] : '=');
        out.push_back(hasC ? t[c & 63] : '=');
    }
    return out;
}

static std::string b64decode(const std::string& in) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::string out;
    int acc = 0, bits = 0;
    for (char c : in) {
        const int v = val(c);
        if (v < 0) continue;
        acc = (acc << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((char) ((acc >> bits) & 0xFF));
        }
    }
    return out;
}

static bool startsWith(const std::string& s, const char* p) {
    return s.rfind(p, 0) == 0;
}

// ============================================================================
// APP STATE
// ============================================================================

struct App {
    Engine engine;
    AudioDevice audio;

    Snapshot song;                    // local editable copy, published on change
    int selectedChannel = 0;
    int selectedPattern = 0;
    char status[512] = "ready";

    // ---------------------------------------------------------------- undo ---
    static constexpr size_t kUndoLimit = 64;
    std::vector<Snapshot> undoStack, redoStack;
    std::vector<std::array<ChannelState, kMaxChannels>> chUndoStack, chRedoStack;

    void pushUndo() {
        if (undoStack.size() >= kUndoLimit) undoStack.erase(undoStack.begin());
        undoStack.push_back(song);
        std::array<ChannelState, kMaxChannels> cs {};
        for (int i = 0; i < kMaxChannels; ++i) cs[i] = engine.channel(i);
        if (chUndoStack.size() >= kUndoLimit) chUndoStack.erase(chUndoStack.begin());
        chUndoStack.push_back(cs);
        redoStack.clear(); chRedoStack.clear();
    }
    void undo() {
        if (undoStack.empty()) { setStatus("undo: nothing"); return; }
        redoStack.push_back(song);
        std::array<ChannelState, kMaxChannels> cs {};
        for (int i = 0; i < kMaxChannels; ++i) cs[i] = engine.channel(i);
        if (chRedoStack.size() >= kUndoLimit) chRedoStack.erase(chRedoStack.begin());
        chRedoStack.push_back(cs);
        song = std::move(undoStack.back()); undoStack.pop_back();
        auto cs2 = std::move(chUndoStack.back()); chUndoStack.pop_back();
        for (int i = 0; i < kMaxChannels; ++i) engine.channel(i) = cs2[i];
        publish();
        setStatus("undone");
    }
    void redo() {
        if (redoStack.empty()) { setStatus("redo: nothing"); return; }
        undoStack.push_back(song);
        std::array<ChannelState, kMaxChannels> cs {};
        for (int i = 0; i < kMaxChannels; ++i) cs[i] = engine.channel(i);
        if (chUndoStack.size() >= kUndoLimit) chUndoStack.erase(chUndoStack.begin());
        chUndoStack.push_back(cs);
        song = std::move(redoStack.back()); redoStack.pop_back();
        auto cs2 = std::move(chRedoStack.back()); chRedoStack.pop_back();
        for (int i = 0; i < kMaxChannels; ++i) engine.channel(i) = cs2[i];
        publish();
        setStatus("redone");
    }

    char projectPath[512] = "axon-project.axon";
    char exportPath[512] = "axon_export.wav";
    char samplePath[512] = "";
    char nameBuf[128] = "";
    int nameBufForChannel = -1;
    char vstFilter[128] = "";

    std::vector<vst3::PluginInfo> vstPlugins;
    int fxKind[kMaxChannels][kMaxFxSlots] = {};

    // Piano / computer keyboard
    int heldPianoNote = -1;
    std::map<int, int> heldComputerNotes;   // scancode -> midi

    // VST editor windows (X11 embed)
    std::map<int, SDL_Window*> vstWindows;
    std::mutex resizeMutex;
    std::map<int, std::pair<int, int>> pendingResizes;

    // Fallback dummy audio thread
    std::thread fallbackThread;
    std::atomic<bool> fallbackRunning { false };

    // UI State
    enum class View { Arranger, PianoRoll, DrumSequencer, SynthLab } currentView = View::Arranger;
    bool showMixer = true;
    bool showBrowser = false;
    bool songMode = true;          // F10: Song mode vs Pattern mode
    bool loopEnabled = true;
    bool metronomeEnabled = false;

    // Arranger state
    float arrangerZoomStart = 0.0f;
    float arrangerZoomEnd = 1.0f;
    float arrangerPlayhead = 0.0f;
    float arrangerLoopStart = 0.0f;
    float arrangerLoopEnd = 1.0f;
    float arrangerSelStart = -1.0f;
    float arrangerSelEnd = -1.0f;

    // Piano Roll state
    int pianoRollNoteDuration = 4;  // 16th notes
    bool pianoRollScaleHighlight = true;
    std::string pianoRollKey = "D";
    std::string pianoRollScale = "minor";

    // Drum Sequencer state
    int drumSteps = 16;
    std::string drumAiPrompt = "";

    // Synth Lab state
    std::string synthAiPrompt = "";

    // Command palette
    bool showCommandPalette = false;
    int commandPaletteSelection = -1;

    void publish() { engine.publish(std::make_shared<Snapshot>(song)); }

    void setStatus(const std::string& s) { std::snprintf(status, sizeof(status), "%s", s.c_str()); }

    bool startAudio(std::string& err) {
        engine.prepare(48000.0, 512);
        if (audio.start(engine, 48000.0, 256, 4, "", err)) return true;
        fallbackRunning.store(true);
        fallbackThread = std::thread([this] {
            std::vector<float> l(256), r(256);
            auto next = std::chrono::steady_clock::now();
            while (fallbackRunning.load()) {
                engine.process(l.data(), r.data(), 256);
                next += std::chrono::milliseconds(5);
                std::this_thread::sleep_until(next);
                if (std::chrono::steady_clock::now() > next + std::chrono::seconds(1))
                    next = std::chrono::steady_clock::now();
            }
        });
        err = "ALSA unavailable (" + err + ") — using silent pump thread";
        return false;
    }

    void stopAudio() {
        fallbackRunning.store(false);
        if (fallbackThread.joinable()) fallbackThread.join();
        audio.stop();
    }
    bool audioAlive() const { return audio.running() || fallbackRunning.load(); }

    // ------------------------------------------------------------ VST3 host ---

    VstInstrument* vstFor(int ch) {
        Instrument* inst = engine.instrument(ch);
        return inst ? dynamic_cast<VstInstrument*>(inst) : nullptr;
    }

    bool loadVst(int ch, const vst3::PluginInfo& info, std::string& err) {
        auto inst = vst3::Instance::create(info, engine.sampleRate() > 0 ? engine.sampleRate() : 48000.0, 512, err);
        if (!inst) return false;
        vst3::Instance* raw = inst.get();
        raw->onResizeRequest = [this, ch, raw](int w, int h) {
            (void) raw;
            std::lock_guard<std::mutex> lk(resizeMutex);
            pendingResizes[ch] = { w, h };
        };
        auto vi = std::make_shared<VstInstrument>(std::move(inst), info.name);
        engine.setChannelInstrument(ch, vi);
        ChannelState& cs = engine.channel(ch);
        cs.kind = InstKind::Vst;
        cs.vstPath = info.bundle + "|" + info.cid;
        cs.name = info.name;
        return true;
    }

    bool openVstEditor(int ch, std::string& err) {
        VstInstrument* vi = vstFor(ch);
        if (!vi || !vi->vst()) { err = "channel is not a VST"; return false; }
        if (vstWindows.count(ch)) { closeVstEditor(ch); return true; }
        int w = 800, h = 500;
        vi->vst()->editorSize(w, h);
        w = std::clamp(w, 320, 1100);
        h = std::clamp(h, 240, 800);
        SDL_Window* win = SDL_CreateWindow(vi->displayName().c_str(),
                                           SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                           w, h, SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
        if (!win) { err = SDL_GetError(); return false; }
        const Uint32 id = SDL_GetWindowID(win);
        if (!vi->vst()->openEditor((void*) (uintptr_t) id, err)) {
            SDL_DestroyWindow(win);
            return false;
        }
        vstWindows[ch] = win;
        return true;
    }

    void closeVstEditor(int ch) {
        auto it = vstWindows.find(ch);
        if (it == vstWindows.end()) return;
        if (VstInstrument* vi = vstFor(ch)) if (vi->vst()) vi->vst()->closeEditor();
        SDL_DestroyWindow(it->second);
        vstWindows.erase(it);
    }

    void closeAllVstEditors() {
        std::vector<int> keys;
        for (auto& kv : vstWindows) keys.push_back(kv.first);
        for (int ch : keys) closeVstEditor(ch);
    }

    // ------------------------------------------------------------ Project I/O ---

    bool saveProject(const std::string& path, std::string& err) {
        std::ofstream f(path);
        if (!f) { err = "cannot open " + path; return false; }
        f << "AXON1\n";
        f << "bpm=" << song.bpm << "\n";
        f << "master=" << engine.masterGain() << "\n";
        f << "pattern_count=" << song.patternCount << "\n";
        f << "current_pattern=" << song.currentPattern << "\n";
        f << "loop_bars=" << song.loopBars << "\n";
        f << "channels=" << engine.channelCount() << "\n";
        for (int ch = 0; ch < engine.channelCount(); ++ch) {
            const auto& cs = engine.channel(ch);
            f << "ch " << ch << " name=" << b64encode(cs.name)
              << " kind=" << (int) cs.kind << " mode=" << (int) cs.mode.load(std::memory_order_relaxed)
              << " base=" << cs.basePitch << " gain=" << cs.gain << " pan=" << cs.pan
              << " mute=" << (cs.mute ? 1 : 0) << " solo=" << (cs.solo ? 1 : 0)
              << " path=" << b64encode(cs.vstPath) << "\n";
            if (cs.kind == InstKind::Synth) {
                int preset = 0;
                if (auto* si = dynamic_cast<SynthInstrument*>(engine.instrument(ch))) preset = si->presetIndex();
                f << "synthpreset " << ch << " " << preset << "\n";
            }
            if (cs.kind == InstKind::Vst) {
                if (VstInstrument* vi = vstFor(ch)) {
                    std::vector<uint8_t> blob;
                    if (vi->vst()->saveState(blob) && !blob.empty()) {
                        f << "vststate " << ch << " "
                          << b64encode(std::string((const char*) blob.data(), blob.size())) << "\n";
                    }
                }
            }
            for (int s = 0; s < kMaxFxSlots; ++s) {
                const auto& p = cs.fx[s];
                f << "fx " << ch << " " << s << " kind=" << fxKind[ch][s]
                  << " on=" << (p.on ? 1 : 0) << " a=" << p.a << " b=" << p.b
                  << " c=" << p.c << " d=" << p.d << "\n";
            }
        }
        for (int p = 0; p < song.patternCount; ++p) {
            const auto& pat = song.patterns[(size_t) p];
            f << "pattern " << p << " length=" << pat.length << "\n";
            for (int ch = 0; ch < engine.channelCount(); ++ch) {
                for (int s = 0; s < pat.length && s < kMaxSteps; ++s) {
                    const auto& st = pat.grid[(size_t) ch][(size_t) s];
                    if (st.on) f << "step " << p << " " << ch << " " << s << " " << (int) st.pitch << " " << st.velocity << "\n";
                }
                for (const auto& n : pat.notes[(size_t) ch])
                    f << "note " << p << " " << ch << " " << n.start << " " << n.length << " " << (int) n.pitch << " " << (int) n.vel << "\n";
            }
        }
        for (const auto& c : song.playlist)
            f << "clip " << c.pattern << " " << c.startBar << " " << c.lengthBars << "\n";
        return true;
    }

    bool loadProject(const std::string& path, std::string& err) {
        std::ifstream f(path);
        if (!f) { err = "cannot open " + path; return false; }
        Snapshot ns;
        ns.patternCount = 1;
        struct ChCfg { ChannelState cs; int preset = 0; };
        std::map<int, ChCfg> cfgs;
        std::map<int, std::string> vstStates;
        float master = 0.85f;
        int channels = 8;
        std::string line;
        bool first = true;
        auto tokens = [](const std::string& s) {
            std::vector<std::string> out;
            size_t i = 0;
            while (i < s.size()) {
                while (i < s.size() && s[i] == ' ') ++i;
                size_t j = i;
                while (j < s.size() && s[j] != ' ') ++j;
                if (j > i) out.push_back(s.substr(i, j - i));
                i = j;
            }
            return out;
        };
        auto kv = [](const std::string& t, const char* key) -> std::string {
            const std::string k = std::string(key) + "=";
            if (t.rfind(k, 0) == 0) return t.substr(k.size());
            return "";
        };
        while (std::getline(f, line)) {
            if (line.empty()) continue;
            if (first) { first = false; if (line != "AXON1") { err = "not an AXON project"; return false; } continue; }
            auto t = tokens(line);
            if (t.empty()) continue;
            if (t[0] == "bpm=" || startsWith(t[0], "bpm=")) ns.bpm = std::atof(t[0].c_str() + 4);
            else if (startsWith(t[0], "master=")) master = (float) std::atof(t[0].c_str() + 7);
            else if (startsWith(t[0], "pattern_count=")) ns.patternCount = std::atoi(t[0].c_str() + 14);
            else if (startsWith(t[0], "current_pattern=")) ns.currentPattern = std::atoi(t[0].c_str() + 16);
            else if (startsWith(t[0], "loop_bars=")) ns.loopBars = std::atoi(t[0].c_str() + 10);
            else if (startsWith(t[0], "channels=")) channels = std::atoi(t[0].c_str() + 9);
            else if (t[0] == "ch" && t.size() >= 3) {
                const int ch = std::atoi(t[1].c_str());
                auto& cfg = cfgs[ch];
                cfg.cs = ChannelState {};
                for (size_t i = 2; i < t.size(); ++i) {
                    if (!kv(t[i], "name").empty() || startsWith(t[i], "name=")) cfg.cs.name = b64decode(kv(t[i], "name"));
                    else if (startsWith(t[i], "kind=")) cfg.cs.kind = (InstKind) std::atoi(kv(t[i], "kind").c_str());
                    else if (startsWith(t[i], "mode=")) cfg.cs.mode = (ChannelMode) std::atoi(kv(t[i], "mode").c_str());
                    else if (startsWith(t[i], "base=")) cfg.cs.basePitch = std::atoi(kv(t[i], "base").c_str());
                    else if (startsWith(t[i], "gain=")) cfg.cs.gain = (float) std::atof(kv(t[i], "gain").c_str());
                    else if (startsWith(t[i], "pan=")) cfg.cs.pan = (float) std::atof(kv(t[i], "pan").c_str());
                    else if (startsWith(t[i], "mute=")) cfg.cs.mute = kv(t[i], "mute") == "1";
                    else if (startsWith(t[i], "solo=")) cfg.cs.solo = kv(t[i], "solo") == "1";
                    else if (startsWith(t[i], "path=")) cfg.cs.vstPath = b64decode(kv(t[i], "path"));
                }
            } else if (t[0] == "synthpreset" && t.size() >= 3) {
                cfgs[std::atoi(t[1].c_str())].preset = std::atoi(t[2].c_str());
            } else if (t[0] == "vststate" && t.size() >= 3) {
                vstStates[std::atoi(t[1].c_str())] = b64decode(t[2]);
            } else if (t[0] == "fx" && t.size() >= 3) {
                const int ch = std::atoi(t[1].c_str());
                const int slot = std::atoi(t[2].c_str());
                auto& cfg = cfgs[ch];
                auto& p = cfg.cs.fx[(size_t) slot];
                for (size_t i = 3; i < t.size(); ++i) {
                    if (startsWith(t[i], "kind=")) fxKind[ch][slot] = std::atoi(kv(t[i], "kind").c_str());
                    else if (startsWith(t[i], "on=")) p.on = kv(t[i], "on") == "1";
                    else if (startsWith(t[i], "a=")) p.a = (float) std::atof(kv(t[i], "a").c_str());
                    else if (startsWith(t[i], "b=")) p.b = (float) std::atof(kv(t[i], "b").c_str());
                    else if (startsWith(t[i], "c=")) p.c = (float) std::atof(kv(t[i], "c").c_str());
                    else if (startsWith(t[i], "d=")) p.d = (float) std::atof(kv(t[i], "d").c_str());
                }
            } else if (t[0] == "pattern" && t.size() >= 3) {
                const int p = std::atoi(t[1].c_str());
                for (size_t i = 2; i < t.size(); ++i)
                    if (startsWith(t[i], "length=")) ns.patterns[(size_t) p].length = std::atoi(kv(t[i], "length").c_str());
            } else if (t[0] == "step" && t.size() >= 6) {
                const int p = std::atoi(t[1].c_str()), ch = std::atoi(t[2].c_str()), s = std::atoi(t[3].c_str());
                if (p >= 0 && p < kMaxPatterns && ch >= 0 && ch < kMaxChannels && s >= 0 && s < kMaxSteps)
                    ns.patterns[(size_t) p].grid[(size_t) ch][(size_t) s] =
                        Step { true, (int8_t) std::atoi(t[4].c_str()), (float) std::atof(t[5].c_str()) };
            } else if (t[0] == "note" && t.size() >= 7) {
                const int p = std::atoi(t[1].c_str()), ch = std::atoi(t[2].c_str());
                if (p >= 0 && p < kMaxPatterns && ch >= 0 && ch < kMaxChannels)
                    ns.patterns[(size_t) p].notes[(size_t) ch].push_back(NoteEv {
                        (uint16_t) std::atoi(t[3].c_str()), (uint16_t) std::atoi(t[4].c_str()),
                        (uint8_t) std::atoi(t[5].c_str()), (uint8_t) std::atoi(t[6].c_str()) });
            } else if (t[0] == "clip" && t.size() >= 4) {
                ns.playlist.push_back(Clip { (int16_t) std::atoi(t[1].c_str()),
                                             (int16_t) std::atoi(t[2].c_str()),
                                             (int16_t) std::atoi(t[3].c_str()) });
            }
        }

        closeAllVstEditors();
        ns.patternCount = std::clamp(ns.patternCount, 1, kMaxPatterns);
        ns.currentPattern = std::clamp(ns.currentPattern, 0, ns.patternCount - 1);
        song = ns;
        selectedPattern = song.currentPattern;
        engine.setChannelCount(std::clamp(channels, 1, kMaxChannels));
        engine.setMasterGain(master);
        publish();

        for (auto& [ch, cfg] : cfgs) {
            engine.channel(ch) = cfg.cs;
            switch (cfg.cs.kind) {
                case InstKind::Synth: engine.loadSynth(ch, cfg.preset); break;
                case InstKind::Drum: engine.loadDrums(ch); break;
                case InstKind::Sampler: {
                    std::string e;
                    engine.loadSampler(ch, cfg.cs.vstPath, e);
                    break;
                }
                case InstKind::Vst: {
                    const size_t bar = cfg.cs.vstPath.find('|');
                    vst3::PluginInfo info;
                    bool found = false;
                    if (bar != std::string::npos) {
                        const std::string bundle = cfg.cs.vstPath.substr(0, bar);
                        const std::string cid = cfg.cs.vstPath.substr(bar + 1);
                        for (const auto& pi : vstPlugins)
                            if (pi.bundle == bundle && pi.cid == cid) { info = pi; found = true; break; }
                        if (!found)
                            for (const auto& pi : vst3::scanBundle(bundle))
                                if (pi.cid == cid) { info = pi; found = true; break; }
                    }
                    std::string e;
                    if (found) loadVst(ch, info, e);
                    else setStatus("project: VST not found for channel " + std::to_string(ch));
                    break;
                }
            }
            engine.channel(ch) = cfg.cs;
            for (int s = 0; s < kMaxFxSlots; ++s)
                engine.setFx(ch, s, (FxKind) fxKind[ch][s], cfg.cs.fx[(size_t) s]);
            auto st = vstStates.find(ch);
            if (st != vstStates.end()) {
                if (VstInstrument* vi = vstFor(ch)) {
                    std::vector<uint8_t> blob(st->second.begin(), st->second.end());
                    vi->vst()->loadState(blob);
                }
            }
        }
        selectedChannel = 0;
        nameBufForChannel = -1;
        return true;
    }

    double exportSeconds() const {
        int bars = 0;
        for (const auto& c : song.playlist) bars = std::max(bars, (int) c.startBar + c.lengthBars);
        if (bars <= 0) bars = std::max(1, song.loopBars);
        const double sec = bars * 4.0 * 60.0 / std::max(song.bpm, 1.0);
        return std::clamp(sec, 1.0, 3600.0);
    }

    bool exportWav(const std::string& path, std::string& err) {
        const bool wasFallback = fallbackRunning.load();
        stopAudio();
        auto buf = engine.renderOffline(exportSeconds(), true);
        if (buf.empty()) { err = "render produced no audio"; startAudio(err); return false; }
        const int frames = (int) (buf.size() / 2);
        const bool ok = writeWavFloat(path, buf.data(), frames, 2, (int) engine.sampleRate(), err);
        (void) wasFallback;
        std::string restartErr;
        startAudio(restartErr);
        return ok;
    }
};

// ============================================================================
// CONSTANTS
// ============================================================================

static const ImU32 kChanColors[kMaxChannels] = {
    0xFFF43F5E, 0xFFFB923C, 0xFFFACC15, 0xFF34D399, 0xFF22D3EE, 0xFF38BDF8,
    0xFF818CF8, 0xFFC084FC, 0xFFEC4899, 0xFFF472B6, 0xFF60A5FA, 0xFF34D399,
    0xFFA78BFA, 0xFF5EEAD4, 0xFFFDE047, 0xFFFB7185
};

static const char* kKindNames[] = { "Synth NEURON-X", "Drums", "Sampler", "VST3" };
static const char* kFxNames[] = { "Filter", "Drive", "Chorus", "Delay", "Reverb", "Comp" };
static const char* kFxLabels[6][4] = {
    { "Cutoff", "Reso", "Mode", "" },
    { "Drive", "Tone", "Mix", "" },
    { "Rate", "Depth", "Mix", "" },
    { "Time", "Fdbk", "Mix", "P.Pong" },
    { "Size", "Damp", "Mix", "" },
    { "Thresh", "Ratio", "Attack", "Release" },
};

// ============================================================================
// VIEW: ARRANGER (F5) — Playlist/Timeline, Track Lanes, Clips, Automation
// ============================================================================

static void drawArrangerView(App& app) {
    const float availW = ImGui::GetContentRegionAvail().x;
    const float availH = ImGui::GetContentRegionAvail().y;
    const int totalSteps = app.song.loopBars * 16;
    const float trackHeaderW = 280.0f;

    // Track headers + timeline
    ImGui::BeginChild("##arranger_header", ImVec2(availW, 40), ImGuiChildFlags_Borders);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(BG_ELEVATED_2));

    ImGui::TextColored(toVec4(ACCENT_CYAN), "ARRANGER");
    ImGui::SameLine(0, SPACE_3);

    // Timeline ruler
    ImVec2 rulerPos = ImGui::GetCursorScreenPos();
    ImVec2 rulerSize(availW - trackHeaderW - 20, 32);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(rulerPos, rulerPos + rulerSize, BG_ELEVATED_3, RADIUS_2);
    dl->AddRect(rulerPos, rulerPos + rulerSize, BORDER, RADIUS_2, 0, 1.0f);

    // Bar markers
    for (int bar = 0; bar < app.song.loopBars; ++bar) {
        float x = rulerPos.x + rulerSize.x * (float)bar / app.song.loopBars;
        dl->AddLine(ImVec2(x, rulerPos.y), ImVec2(x, rulerPos.y + rulerSize.y), BORDER_DIM, 1.0f);
        dl->AddText(ImVec2(x + 4, rulerPos.y + 2), TEXT_DIM, std::to_string(bar + 1).c_str());
        // Beat subdivisions
        for (int beat = 1; beat < 4; ++beat) {
            float bx = x + rulerSize.x * beat / (4.0f * app.song.loopBars);
            dl->AddLine(ImVec2(bx, rulerPos.y + rulerSize.y * 0.5f), ImVec2(bx, rulerPos.y + rulerSize.y), BORDER, 0.5f);
        }
    }

    // Loop brace
    float lx1 = rulerPos.x + rulerSize.x * app.arrangerLoopStart;
    float lx2 = rulerPos.x + rulerSize.x * app.arrangerLoopEnd;
    dl->AddLine(ImVec2(lx1, rulerPos.y), ImVec2(lx1, rulerPos.y + 6), ACCENT_AMBER, 2.0f);
    dl->AddLine(ImVec2(lx2, rulerPos.y), ImVec2(lx2, rulerPos.y + 6), ACCENT_AMBER, 2.0f);
    dl->AddLine(ImVec2(lx1, rulerPos.y + 6), ImVec2(lx2, rulerPos.y + 6), ACCENT_AMBER, 2.0f);

    // Playhead
    float phx = rulerPos.x + rulerSize.x * app.arrangerPlayhead;
    dl->AddLine(ImVec2(phx, rulerPos.y), ImVec2(phx, rulerPos.y + rulerSize.y), ACCENT_ROSE, 2.0f);
    dl->AddTriangleFilled(ImVec2(phx, rulerPos.y), ImVec2(phx - 4, rulerPos.y + 8), ImVec2(phx + 4, rulerPos.y + 8), ACCENT_ROSE);

    ImGui::PopStyleColor();
    ImGui::EndChild();

    // Main arranger grid
    ImGui::BeginChild("##arranger_grid", ImVec2(availW, availH - 46), ImGuiChildFlags_None);

    // Track headers (left sidebar)
    ImGui::BeginChild("##track_headers", ImVec2(trackHeaderW, 0), ImGuiChildFlags_Borders);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(BG_ELEVATED_1));

    for (int ch = 0; ch < app.engine.channelCount(); ++ch) {
        ChannelState& cs = app.engine.channel(ch);
        bool sel = (ch == app.selectedChannel);
        ImGui::PushID(ch);

        // Track header row
        ImVec2 rowMin = ImGui::GetCursorScreenPos();
        ImVec2 rowMax(rowMin.x + trackHeaderW - 4, rowMin.y + 60);

        // Background
        if (sel) dl->AddRectFilled(rowMin, rowMax, withAlpha(kChanColors[ch], 0.15f), RADIUS_2);
        dl->AddRect(rowMin, rowMax, sel ? kChanColors[ch] : BORDER, RADIUS_2, 0, sel ? 2.0f : 1.0f);

        // Color indicator
        dl->AddCircleFilled(ImVec2(rowMin.x + 16, rowMin.y + 16), 8, kChanColors[ch], 12);

        // Name
        ImGui::SetCursorScreenPos(ImVec2(rowMin.x + 40, rowMin.y + 4));
        ImGui::Text("%s", cs.name.c_str());

        // Mute/Solo
        ImGui::SetCursorScreenPos(ImVec2(rowMin.x + 40, rowMin.y + 28));
        bool m = cs.mute;
        if (toggle("m", &m, ToggleStyle::LED, ACCENT_ROSE, 14)) { cs.mute = m; }
        ImGui::SameLine(0, 6);
        bool s = cs.solo;
        if (toggle("s", &s, ToggleStyle::LED, ACCENT_AMBER, 14)) { cs.solo = s; }
        ImGui::SameLine(0, 12);

        // Volume knob
        float gain = cs.gain;
        knob("vol", &gain, 0.0f, 1.5f, 36, ACCENT_ORANGE, 0.8f, false, "", 2);
        cs.gain = gain;

        // Pan knob
        ImGui::SameLine(0, 6);
        float pan = cs.pan;
        knob("pan", &pan, -1.0f, 1.0f, 36, ACCENT_CYAN, 0.0f, false, "", 2);
        cs.pan = pan;

        // Select on click
        if (ImGui::IsMouseClicked(0) && ImGui::IsItemHovered()) app.selectedChannel = ch;

        ImGui::PopID();
        ImGui::Dummy(ImVec2(0, 4));
    }

    ImGui::PopStyleColor();
    ImGui::EndChild();

    // Track lanes (right side)
    ImGui::SameLine(0, 4);
    ImGui::BeginChild("##track_lanes", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(BG));

    float laneH = 80.0f;
    for (int ch = 0; ch < app.engine.channelCount(); ++ch) {
        ChannelState& cs = app.engine.channel(ch);
        const auto& pat = app.song.patterns[(size_t) std::clamp(app.selectedPattern, 0, kMaxPatterns - 1)];

        ImGui::PushID(1000 + ch);
        ImVec2 laneMin = ImGui::GetCursorScreenPos();
        ImVec2 laneMax(laneMin.x + ImGui::GetContentRegionAvail().x, laneMin.y + laneH);

        // Lane background with bar grid
        dl->AddRectFilled(laneMin, laneMax, ch % 2 == 0 ? BG : BG_ELEVATED_1, 0);
        for (int bar = 0; bar <= app.song.loopBars; ++bar) {
            float x = laneMin.x + (laneMax.x - laneMin.x) * (float)bar / app.song.loopBars;
            dl->AddLine(ImVec2(x, laneMin.y), ImVec2(x, laneMax.y), BORDER, 0.5f);
        }

        // Draw clips from playlist
        for (const auto& clip : app.song.playlist) {
            if (clip.pattern >= kMaxPatterns) continue;
            const auto& clipPat = app.song.patterns[(size_t) clip.pattern];
            // Check if this channel has content in the clip
            bool hasContent = false;
            for (int s = 0; s < clipPat.length; ++s) {
                if (clipPat.grid[(size_t) ch][(size_t) s].on || !clipPat.notes[(size_t) ch].empty()) {
                    hasContent = true; break;
                }
            }
            if (!hasContent) continue;

            float cx1 = laneMin.x + (laneMax.x - laneMin.x) * (float)clip.startBar / app.song.loopBars;
            float cx2 = laneMin.x + (laneMax.x - laneMin.x) * (float)(clip.startBar + clip.lengthBars) / app.song.loopBars;
            ImVec2 clipMin(cx1, laneMin.y + 4);
            ImVec2 clipMax(cx2, laneMax.y - 4);

            // Clip color based on pattern type
            ImU32 clipColor = kChanColors[ch];
            if (clipPat.length > 16) clipColor = lerpColor(clipColor, ACCENT_INDIGO, 0.3f);

            dl->AddRectFilled(clipMin, clipMax, clipColor, RADIUS_2);
            dl->AddRect(clipMin, clipMax, withAlpha(clipColor, 0.8f), RADIUS_2, 0, 1.5f);

            // Clip label
            char clipLabel[32];
            std::snprintf(clipLabel, sizeof(clipLabel), "P%d (%db)", clip.pattern + 1, clip.lengthBars);
            ImVec2 ts = ImGui::CalcTextSize(clipLabel);
            dl->AddText(ImVec2(clipMin.x + 8, clipMin.y + (laneH - ts.y) * 0.5f), TEXT_INVERTED, clipLabel);
        }

        // Playhead in lane
        float phx2 = laneMin.x + (laneMax.x - laneMin.x) * app.arrangerPlayhead;
        dl->AddLine(ImVec2(phx2, laneMin.y), ImVec2(phx2, laneMax.y), withAlpha(ACCENT_ROSE, 0.7f), 1.0f);

        ImGui::Dummy(ImVec2(0, laneH));
        ImGui::PopID();
        ImGui::Dummy(ImVec2(0, 2));
    }

    ImGui::PopStyleColor();
    ImGui::EndChild();

    ImGui::EndChild();
}

// ============================================================================
// VIEW: PIANO ROLL (F7) — Note Grid, Velocity Lanes, Quantization, Scale Highlight
// ============================================================================

static void drawPianoRollView(App& app) {
    int ch = app.selectedChannel;
    ChannelState& cs = app.engine.channel(ch);
    int p = std::clamp(app.selectedPattern, 0, kMaxPatterns - 1);
    PatternData& pat = app.song.patterns[(size_t) p];
    int len = std::clamp(pat.length, 16, kMaxSteps);
    int totalSteps = len;

    // Toolbar
    ImGui::BeginChild("##pr_toolbar", ImVec2(0, 44), ImGuiChildFlags_Borders);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(BG_ELEVATED_2));

    ImGui::TextColored(toVec4(ACCENT_INDIGO), "PIANO ROLL  ·  %s (Pattern %d)", cs.name.c_str(), p + 1);
    ImGui::SameLine(0, SPACE_4);

    // Key/Scale selector
    static const char* keys[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    static const char* scales[] = { "Major", "Minor", "Dorian", "Phrygian", "Lydian", "Mixolydian", "Locrian" };

    ImGui::SetNextItemWidth(70);
    if (ImGui::BeginCombo("##key", app.pianoRollKey.c_str())) {
        for (const char* k : keys) {
            if (ImGui::Selectable(k, app.pianoRollKey == k)) app.pianoRollKey = k;
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine(0, 4);
    ImGui::SetNextItemWidth(100);
    if (ImGui::BeginCombo("##scale", app.pianoRollScale.c_str())) {
        for (const char* s : scales) {
            if (ImGui::Selectable(s, app.pianoRollScale == s)) app.pianoRollScale = s;
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine(0, 8);

    // Scale highlight toggle
    toggle("scale_hl", &app.pianoRollScaleHighlight, ToggleStyle::Chip, ACCENT_CYAN, 24, "Scale Guide");

    ImGui::SameLine(0, 16);

    // Note duration
    ImGui::TextDisabled("Dur:");
    ImGui::SameLine(0, 4);
    static const std::pair<int, const char*> durations[] = {
        {1, "1/16"}, {2, "1/8"}, {4, "1/4"}, {8, "1/2"}, {16, "1/1"}
    };
    for (auto& d : durations) {
        bool sel = (app.pianoRollNoteDuration == d.first);
        ImGui::PushStyleColor(ImGuiCol_Button, sel ? toVec4(ACCENT_INDIGO) : toVec4(BG_ELEVATED_3));
        ImGui::PushStyleColor(ImGuiCol_Text, sel ? ImVec4(0.08f, 0.08f, 0.09f, 1.0f) : toVec4(TEXT));
        if (ImGui::Button(d.second, ImVec2(0, 24))) app.pianoRollNoteDuration = d.first;
        ImGui::PopStyleColor(2);
        ImGui::SameLine(0, 2);
    }

    ImGui::SameLine(0, 16);

    // Quantize / Clear
    if (button("Quantize", ButtonVariant::Secondary, ImVec2(70, 24))) {
        for (auto& n : pat.notes[(size_t) ch]) {
            n.start = (uint16_t)std::round((float)n.start);
            n.length = (uint16_t)std::max(1, (int)std::round((float)n.length));
        }
        app.publish();
    }
    ImGui::SameLine(0, 4);
    if (button("Clear", ButtonVariant::Destructive, ImVec2(70, 24))) {
        pat.notes[(size_t) ch].clear();
        app.publish();
    }

    ImGui::PopStyleColor();
    ImGui::EndChild();

    // Piano Roll Grid
    const float leftKeyboardW = 56.0f;
    const float gridAvailW = ImGui::GetContentRegionAvail().x - leftKeyboardW - 4;
    const float rowH = 20.0f;
    const int hiNote = 84, loNote = 36;
    const int noteCount = hiNote - loNote + 1;

    // Calculate scale notes
    static const int8_t majorIntervals[7] = { 0, 2, 4, 5, 7, 9, 11 };
    static const int8_t minorIntervals[7] = { 0, 2, 3, 5, 7, 8, 10 };
    const int8_t* scaleIntervals = minorIntervals; // Simplified

    int rootNote = 0; // C = 0
    for (int i = 0; i < 12; ++i) if (keys[i] == app.pianoRollKey) { rootNote = i; break; }
    bool inScale[128] = { false };
    for (int oct = 0; oct < 11; ++oct) {
        for (int d = 0; d < 7; ++d) {
            int midi = oct * 12 + rootNote + scaleIntervals[d];
            if (midi >= 0 && midi < 128) inScale[midi] = true;
        }
    }

    // Left: Piano keyboard
    ImGui::BeginChild("##pr_keyboard", ImVec2(leftKeyboardW, 0), ImGuiChildFlags_Borders);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(BG_ELEVATED_3));

    for (int midi = hiNote; midi >= loNote; --midi) {
        int pc = midi % 12;
        bool isBlack = (pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10);
        bool inKey = app.pianoRollScaleHighlight && inScale[midi];

        ImGui::PushID(midi);
        if (isBlack) {
            // Black key - draw as thin button on right
            ImGui::Dummy(ImVec2(10, 0));
            ImGui::SameLine(0, 0);
            ImGui::PushStyleColor(ImGuiCol_Button, inKey ? toVec4(withAlpha(ACCENT_INDIGO, 0.2f)) : toVec4(0xFF0F1218));
            ImGui::PushStyleColor(ImGuiCol_Text, toVec4(TEXT_DIM));
            if (ImGui::Button("", ImVec2(leftKeyboardW - 14, rowH))) {
                app.engine.queueLiveNote(ch, midi, true, 0.8f);
                app.engine.queueLiveNote(ch, midi, false, 0.0f);
            }
            ImGui::PopStyleColor(2);
        } else {
            // White key
            ImGui::PushStyleColor(ImGuiCol_Button, inKey ? toVec4(withAlpha(ACCENT_INDIGO, 0.15f)) : toVec4(0xFF1A202C));
            ImGui::PushStyleColor(ImGuiCol_Text, toVec4(TEXT));
            char name[8];
            std::snprintf(name, sizeof(name), "%s%d", keys[pc], midi / 12 - 1);
            if (ImGui::Button(name, ImVec2(leftKeyboardW - 4, rowH))) {
                app.engine.queueLiveNote(ch, midi, true, 0.8f);
                app.engine.queueLiveNote(ch, midi, false, 0.0f);
            }
            ImGui::PopStyleColor(2);
        }
        ImGui::PopID();
    }

    ImGui::PopStyleColor();
    ImGui::EndChild();

    // Right: Note grid
    ImGui::SameLine(0, 4);
    ImGui::BeginChild("##pr_grid", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(BG));

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 gridPos = ImGui::GetCursorScreenPos();
    float gridW = gridAvailW;
    float gridH = noteCount * rowH;

    // Step header
    ImGui::Dummy(ImVec2(0, 24));
    ImVec2 stepHeaderPos = ImGui::GetCursorScreenPos();
    for (int s = 0; s < totalSteps; ++s) {
        float x = stepHeaderPos.x + gridW * (float)s / totalSteps;
        bool isBeat = (s % 4) == 0;
        dl->AddLine(ImVec2(x, stepHeaderPos.y), ImVec2(x, stepHeaderPos.y + gridH + 24),
                    isBeat ? BORDER_DIM : BORDER, isBeat ? 1.0f : 0.5f);
        if (isBeat) {
            dl->AddText(ImVec2(x + 2, stepHeaderPos.y - 20), isBeat ? ACCENT_INDIGO : TEXT_DIM,
                        std::to_string(s / 4 + 1).c_str());
        }
    }

    // Grid rows (notes)
    for (int noteIdx = 0; noteIdx < noteCount; ++noteIdx) {
        int midi = hiNote - noteIdx;
        int pc = midi % 12;
        bool isBlack = (pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10);
        bool inKey = app.pianoRollScaleHighlight && inScale[midi];

        float y = gridPos.y + 24 + noteIdx * rowH;

        // Row background
        ImU32 rowBg = isBlack ? 0xFF0F1218 : (inKey ? withAlpha(ACCENT_INDIGO, 0.05f) : 0xFF0A0C11);
        if (noteIdx % 2 == 0) rowBg = lerpColor(rowBg, 0xFF000000, 0.02f);
        dl->AddRectFilled(ImVec2(gridPos.x, y), ImVec2(gridPos.x + gridW, y + rowH), rowBg, 0);

        // Horizontal grid lines
        dl->AddLine(ImVec2(gridPos.x, y), ImVec2(gridPos.x + gridW, y), BORDER, 0.5f);

        // Draw notes on this row
        for (const auto& n : pat.notes[(size_t) ch]) {
            if (n.pitch != midi) continue;
            float nx1 = gridPos.x + gridW * (float)n.start / totalSteps;
            float nx2 = gridPos.x + gridW * (float)(n.start + n.length) / totalSteps;
            ImVec2 noteMin(nx1, y + 2);
            ImVec2 noteMax(nx2, y + rowH - 2);

            // Velocity color intensity
            float v = n.vel / 127.0f;
            ImU32 noteColor = lerpColor(kChanColors[ch], ACCENT_INDIGO, v * 0.3f);
            ImU32 noteBorder = lerpColor(noteColor, TEXT_INVERTED, 0.5f);

            dl->AddRectFilled(noteMin, noteMax, noteColor, 3.0f);
            dl->AddRect(noteMin, noteMax, noteBorder, 3.0f, 0, 1.0f);

            // Note label
            char noteLabel[16];
            std::snprintf(noteLabel, sizeof(noteLabel), "%s v%d", keys[pc], n.vel);
            ImVec2 ts = ImGui::CalcTextSize(noteLabel);
            if (nx2 - nx1 > ts.x + 8) {
                dl->AddText(ImVec2(noteMin.x + 4, noteMin.y + (rowH - ts.y) * 0.5f - 2), TEXT_INVERTED, noteLabel);
            }
        }
    }

    // Playhead
    float playheadBeats = app.engine.positionBeats();
    int curGlobalStep = (int)std::floor(playheadBeats * 4.0);
    int curStep = app.songMode ? (curGlobalStep % totalSteps) : -1;
    if (curStep >= 0 && app.engine.isPlaying()) {
        float phx = gridPos.x + gridW * (float)curStep / totalSteps;
        dl->AddLine(ImVec2(phx, gridPos.y + 24), ImVec2(phx, gridPos.y + 24 + gridH), ACCENT_ROSE, 2.0f);
        dl->AddTriangleFilled(ImVec2(phx, gridPos.y + 24), ImVec2(phx - 5, gridPos.y + 34), ImVec2(phx + 5, gridPos.y + 34), ACCENT_ROSE);
    }

    // Interaction: Click to add/remove notes
    ImGui::InvisibleButton("##pr_grid_click", ImVec2(gridW, gridH + 24));
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        ImVec2 mp = ImGui::GetMousePos();
        float relX = (mp.x - gridPos.x) / gridW;
        float relY = (mp.y - gridPos.y - 24) / gridH;
        int step = std::clamp((int)(relX * totalSteps), 0, totalSteps - 1);
        int note = hiNote - std::clamp((int)(relY * noteCount), 0, noteCount - 1);

        // Check if note exists at this position
        auto& notes = pat.notes[(size_t) ch];
        int existingIdx = -1;
        for (int i = 0; i < (int)notes.size(); ++i) {
            if (notes[i].pitch == note && step >= notes[i].start && step < notes[i].start + notes[i].length) {
                existingIdx = i; break;
            }
        }

        if (existingIdx >= 0) {
            notes.erase(notes.begin() + existingIdx);
        } else {
            notes.push_back(NoteEv { (uint16_t)step, (uint16_t)app.pianoRollNoteDuration, (uint8_t)note, 105 });
            app.engine.queueLiveNote(ch, note, true, 0.8f);
            app.engine.queueLiveNote(ch, note, false, 0.0f);
        }
        app.publish();
    }

    // Right-click to delete note
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        ImVec2 mp = ImGui::GetMousePos();
        float relX = (mp.x - gridPos.x) / gridW;
        float relY = (mp.y - gridPos.y - 24) / gridH;
        int step = std::clamp((int)(relX * totalSteps), 0, totalSteps - 1);
        int note = hiNote - std::clamp((int)(relY * noteCount), 0, noteCount - 1);

        auto& notes = pat.notes[(size_t) ch];
        for (int i = 0; i < (int)notes.size(); ++i) {
            if (notes[i].pitch == note && step >= notes[i].start && step < notes[i].start + notes[i].length) {
                notes.erase(notes.begin() + i);
                app.publish();
                break;
            }
        }
    }

    // Dummy to reserve space
    ImGui::Dummy(ImVec2(gridW, gridH + 24));

    ImGui::PopStyleColor();
    ImGui::EndChild();
}

// ============================================================================
// VIEW: DRUM SEQUENCER (F6) — 16-step × N voices, Pattern Chaining, Probability
// ============================================================================

static void drawDrumSequencerView(App& app) {
    int p = std::clamp(app.selectedPattern, 0, kMaxPatterns - 1);
    PatternData& pat = app.song.patterns[(size_t) p];
    int len = std::clamp(pat.length, 16, kMaxSteps);
    app.drumSteps = len;

    // Toolbar
    ImGui::BeginChild("##ds_toolbar", ImVec2(0, 44), ImGuiChildFlags_Borders);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(BG_ELEVATED_2));

    ImGui::TextColored(toVec4(ACCENT_ROSE), "DRUM SEQUENCER  ·  Pattern %d", p + 1);
    ImGui::SameLine(0, SPACE_3);

    if (smallButton("<")) app.selectedPattern = std::max(0, app.selectedPattern - 1);
    ImGui::SameLine(0, 2);
    ImGui::Text("Pat %d", p + 1);
    ImGui::SameLine(0, 2);
    if (smallButton(">")) app.selectedPattern = std::min(app.song.patternCount - 1, app.selectedPattern + 1);
    ImGui::SameLine(0, 8);

    ImGui::SetNextItemWidth(70);
    if (ImGui::InputInt("##steps", &app.drumSteps)) {
        pat.length = std::clamp(app.drumSteps, 16, kMaxSteps);
        app.publish();
    }
    ImGui::SameLine(0, 8);

    // Pattern chain / duplicate
    if (button("+ Pattern", ButtonVariant::Secondary, ImVec2(90, 24)) && p + 1 < kMaxPatterns) {
        app.song.patterns[(size_t) (p + 1)] = pat;
        app.selectedPattern = p + 1;
        app.song.patternCount = std::min(app.song.patternCount + 1, kMaxPatterns);
        app.publish();
    }
    ImGui::SameLine(0, 4);
    if (button("Duplicate", ButtonVariant::Secondary, ImVec2(90, 24)) && p + 1 < kMaxPatterns) {
        app.song.patterns[(size_t) (p + 1)] = pat;
        app.selectedPattern = p + 1;
        app.song.patternCount = std::min(app.song.patternCount + 1, kMaxPatterns);
        app.publish();
    }
    ImGui::SameLine(0, 8);

    // AI Groove / Euclidean / Mutate
    static int aiSeed = 1337;
    if (button("AI Groove", ButtonVariant::Primary, ImVec2(90, 24))) { app.pushUndo();
        uint32_t rng = (uint32_t)(++aiSeed * 2654435761u);
        int nCh = app.engine.channelCount();
        for (int c = 0; c < nCh; ++c) {
            int k = (c == 0) ? 4 : (c == 1) ? 2 : (c == 2) ? 11 : (3 + (int)(rng % 5));
            int rot = (c == 1) ? 4 : (int)(rng % 4);
            uint64_t mask = fl::bjorklundMask(k, len, rot);
            for (int s = 0; s < len; ++s) {
                Step& st = pat.grid[(size_t) c][(size_t) s];
                st.on = ((mask >> (s % 64)) & 1ULL) != 0;
                st.velocity = st.on ? (0.65f + 0.35f * ((float)(rng % 100) / 100.0f)) : 0.0f;
                if (c >= 3 && st.on) {
                    int raw = (int)(rng % 15) - 3;
                    st.pitch = (int8_t)fl::quantizeScale(raw, 0);
                }
                rng = fl::xorshift32(rng);
            }
        }
        app.publish();
    }
    ImGui::SameLine(0, 4);
    if (button("Clear All", ButtonVariant::Destructive, ImVec2(90, 24))) {
        for (int c = 0; c < app.engine.channelCount(); ++c) {
            for (int s = 0; s < kMaxSteps; ++s) pat.grid[(size_t) c][(size_t) s] = Step{};
        }
        app.publish();
    }

    ImGui::PopStyleColor();
    ImGui::EndChild();

    // Step Grid
    float availW = ImGui::GetContentRegionAvail().x;
    float availH = ImGui::GetContentRegionAvail().y;
    float leftColW = 180.0f;
    float stepW = std::max(22.0f, (availW - leftColW - 16) / (float)std::min(len, 32));
    float rowH = 36.0f;

    // Voice definitions
    struct DrumVoice { const char* name; const char* shortName; ImU32 color; int basePitch; };
    static const DrumVoice voices[] = {
        { "Kick", "KD", ACCENT_ROSE, 36 },
        { "Snare", "SD", 0xFFFB923C, 38 },
        { "Closed Hat", "CH", ACCENT_CYAN, 42 },
        { "Open Hat", "OH", ACCENT_INDIGO, 46 },
        { "Clap", "CP", ACCENT_FUCHSIA, 39 },
        { "Tom", "TM", ACCENT_EMERALD, 45 },
        { "Perc", "PC", ACCENT_AMBER, 48 },
        { "Sub 808", "S8", ACCENT_PURPLE, 35 },
    };
    const int voiceCount = 8;

    // Left: Voice labels + controls
    ImGui::BeginChild("##ds_voices", ImVec2(leftColW, 0), ImGuiChildFlags_Borders);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(BG_ELEVATED_1));

    for (int v = 0; v < voiceCount; ++v) {
        const auto& voice = voices[v];
        int ch = v; // Map to channel
        if (ch >= app.engine.channelCount()) continue;
        ChannelState& cs = app.engine.channel(ch);

        ImGui::PushID(v);
        ImVec2 rowMin = ImGui::GetCursorScreenPos();
        ImVec2 rowMax(rowMin.x + leftColW - 4, rowMin.y + rowH);

        // Voice color strip
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(rowMin, ImVec2(rowMin.x + 4, rowMax.y), voice.color);

        // Mute/Solo
        ImGui::SetCursorScreenPos(ImVec2(rowMin.x + 10, rowMin.y + 4));
        bool m = cs.mute;
        if (toggle("m", &m, ToggleStyle::LED, ACCENT_ROSE, 12)) cs.mute = m;
        ImGui::SameLine(0, 4);
        bool s = cs.solo;
        if (toggle("s", &s, ToggleStyle::LED, ACCENT_AMBER, 12)) cs.solo = s;
        ImGui::SameLine(0, 8);

        // Voice name
        ImGui::Text("%s", voice.shortName);
        ImGui::SameLine(0, 8);

        // Audition button
        if (smallButton("▶")) {
            app.engine.queueLiveNote(ch, voice.basePitch, true, 0.9f);
            app.engine.queueLiveNote(ch, voice.basePitch, false, 0.0f);
        }

        // Fill / Clear / Shift buttons
        ImGui::SameLine(0, 4);
        if (smallButton("Fill")) { app.pushUndo();
            for (int s = 0; s < len; s += 4) {
                pat.grid[(size_t) ch][(size_t) s] = Step { true, 0, 0.9f };
            }
            app.publish();
        }
        ImGui::SameLine(0, 2);
        if (smallButton("Clr")) { app.pushUndo();
            for (int s = 0; s < len; ++s) pat.grid[(size_t) ch][(size_t) s] = Step{};
            app.publish();
        }
        ImGui::SameLine(0, 2);
        if (smallButton("<<")) { app.pushUndo();
            // Shift left
            Step tmp = pat.grid[(size_t) ch][0];
            for (int s = 0; s < len - 1; ++s) pat.grid[(size_t) ch][s] = pat.grid[(size_t) ch][s + 1];
            pat.grid[(size_t) ch][len - 1] = tmp;
            app.publish();
        }
        ImGui::SameLine(0, 2);
        if (smallButton(">>")) { app.pushUndo();
            // Shift right
            Step tmp = pat.grid[(size_t) ch][len - 1];
            for (int s = len - 1; s > 0; --s) pat.grid[(size_t) ch][s] = pat.grid[(size_t) ch][s - 1];
            pat.grid[(size_t) ch][0] = tmp;
            app.publish();
        }

        ImGui::PopID();
    }

    ImGui::PopStyleColor();
    ImGui::EndChild();

    // Right: Step grid
    ImGui::SameLine(0, 4);
    ImGui::BeginChild("##ds_grid", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(BG));

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 gridPos = ImGui::GetCursorScreenPos();

    // Step numbers header
    for (int s = 0; s < len; ++s) {
        float x = gridPos.x + s * (stepW + 2) + (s % 4 == 0 ? 4 : 0);
        bool isBeat = (s % 4) == 0;
        dl->AddText(ImVec2(x + stepW * 0.5f - 4, gridPos.y - 20), isBeat ? ACCENT_ROSE : TEXT_DIM,
                    std::to_string(s + 1).c_str());
    }

    // Current step indicator
    float playheadBeats = app.engine.positionBeats();
    int curGlobalStep = (int)std::floor(playheadBeats * 4.0);
    int curStep = app.songMode ? (curGlobalStep % len) : -1;

    // Voice rows
    for (int v = 0; v < voiceCount; ++v) {
        const auto& voice = voices[v];
        int ch = v;
        if (ch >= app.engine.channelCount()) continue;

        float y = gridPos.y + v * (rowH + 4);
        ImVec2 rowMin(gridPos.x, y);
        ImVec2 rowMax(gridPos.x + len * (stepW + 2) + 8, y + rowH);

        // Row background (quarter grouping)
        for (int s = 0; s < len; ++s) {
            float x = gridPos.x + s * (stepW + 2) + (s % 4 == 0 ? 4 : 0);
            bool isQuarter = (s / 4) % 2 == 0;
            ImU32 bg = isQuarter ? 0xFF151923 : 0xFF0F131A;
            dl->AddRectFilled(ImVec2(x, y), ImVec2(x + stepW, y + rowH), bg, 2.0f);
        }

        // Steps
        for (int s = 0; s < len; ++s) {
            float x = gridPos.x + s * (stepW + 2) + (s % 4 == 0 ? 4 : 0);
            Step& st = pat.grid[(size_t) ch][(size_t) s];
            bool isCur = app.engine.isPlaying() && s == curStep;

            ImGui::SetCursorScreenPos(ImVec2(x, y));
            ImGui::PushID(s);
            auto [leftClicked, rightClicked] = stepButton(s, &st.velocity, voice.color, stepW, isCur, true);
            ImGui::PopID();

            if (leftClicked || rightClicked) { app.pushUndo();
                st.on = st.velocity > 0.0f;
                if (st.on && st.velocity <= 0.0f) st.velocity = 0.85f;
                app.publish();
            }

            // Audition on click
            if (leftClicked && st.on) {
                app.engine.queueLiveNote(ch, voice.basePitch, true, st.velocity);
                app.engine.queueLiveNote(ch, voice.basePitch, false, 0.0f);
            }
        }

        // Playhead marker
        if (curStep >= 0) {
            float px = gridPos.x + curStep * (stepW + 2) + (curStep % 4 == 0 ? 4 : 0);
            dl->AddRect(ImVec2(px, y), ImVec2(px + stepW, y + rowH), ACCENT_ROSE, 2.0f, 0, 2.0f);
        }
    }

    // Dummy for scroll
    ImGui::Dummy(ImVec2(len * (stepW + 2) + 16, voiceCount * (rowH + 4) + 16));

    ImGui::PopStyleColor();
    ImGui::EndChild();
}

// ============================================================================
// VIEW: SYNTH LAB (F8) — Parameter Matrix, Macro Knobs, Patch Browser, Mod Matrix
// ============================================================================

static void drawSynthLabView(App& app) {
    int ch = app.selectedChannel;
    ChannelState& cs = app.engine.channel(ch);

    // Only show for synth channels
    if (cs.kind != InstKind::Synth) {
        ImGui::BeginChild("##synth_empty", ImVec2(0, 0), ImGuiChildFlags_Borders);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(BG_ELEVATED_1));
        ImGui::Dummy(ImVec2(0, 60));
        ImGui::TextColored(toVec4(TEXT_DIM), "Select a Synth channel to edit parameters");
        ImGui::Dummy(ImVec2(0, 20));
        if (button("Load Synth", ButtonVariant::Primary, ImVec2(120, 32))) { app.pushUndo(); app.engine.loadSynth(ch, 0); app.publish(); }
        ImGui::PopStyleColor();
        ImGui::EndChild();
        return;
    }

    SynthInstrument* si = dynamic_cast<SynthInstrument*>(app.engine.instrument(ch));
    if (!si) return;

    // Get current patch
    int presetIdx = si->presetIndex();
    const auto& presets = neuronx::factoryPresets();
    const auto& patch = presets[(size_t)std::clamp(presetIdx, 0, (int)presets.size() - 1)];

    // Toolbar
    ImGui::BeginChild("##sl_toolbar", ImVec2(0, 44), ImGuiChildFlags_Borders);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(BG_ELEVATED_2));

    ImGui::TextColored(toVec4(ACCENT_PURPLE), "SYNTH LAB  ·  %s", cs.name.c_str());
    ImGui::SameLine(0, SPACE_3);

    // Preset selector
    char presetLabel[128];
    std::snprintf(presetLabel, sizeof(presetLabel), "%s  [%s]", patch.name.data(), patch.category.data());
    ImGui::SetNextItemWidth(280);
    if (ImGui::BeginCombo("##preset", presetLabel)) {
        for (int i = 0; i < (int)presets.size(); ++i) {
            char buf[160];
            std::snprintf(buf, sizeof(buf), "%s  [%s]", std::string(presets[(size_t)i].name).c_str(),
                          std::string(presets[(size_t)i].category).c_str());
            if (ImGui::Selectable(buf, i == presetIdx)) {
                si->loadPreset(i);
            }
            if (i == presetIdx) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine(0, 8);

    // Test note
    if (button("Test Note", ButtonVariant::Secondary, ImVec2(90, 24))) {
        int testNote = (cs.basePitch % 12) + 48; // Middle-ish
        app.engine.queueLiveNote(ch, testNote, true, 0.8f);
        app.engine.queueLiveNote(ch, testNote, false, 0.0f);
    }
    ImGui::SameLine(0, 8);

    // Randomize / Init
    if (button("Randomize", ButtonVariant::Ghost, ImVec2(90, 24))) {
        // TODO: Randomize patch
    }
    ImGui::SameLine(0, 4);
    if (button("Init", ButtonVariant::Ghost, ImVec2(60, 24))) {
        si->loadPreset(0);
    }

    ImGui::PopStyleColor();
    ImGui::EndChild();

    // Main parameter grid - 4 modules like gemini-daw
    float availW = ImGui::GetContentRegionAvail().x;
    float availH = ImGui::GetContentRegionAvail().y;
    float colW = (availW - 12) / 2;
    float rowH = (availH - 12) / 2;

    // Module 1: Oscillators
    ImGui::BeginChild("##sl_osc", ImVec2(colW, rowH), ImGuiChildFlags_Borders);
    if (beginPanel("osc_module", "OSCILLATORS", PanelVariant::Default, Elevation::Level1)) {
        // OSC 1 Waveform
        static const char* waves[] = { "Saw", "Square", "Sine", "Tri" };
        ImGui::Text("OSC 1");
        ImGui::SameLine(0, 8);
        for (int i = 0; i < 4; ++i) {
            bool sel = (patch.params.osc1Wave == i);
            ImGui::PushStyleColor(ImGuiCol_Button, sel ? toVec4(ACCENT_CYAN) : toVec4(BG_ELEVATED_3));
            if (ImGui::Button(waves[i], ImVec2(0, 24))) {
                // si->setOsc1Type((OscillatorWaveform)i);
            }
            ImGui::PopStyleColor();
            if (i < 3) ImGui::SameLine(0, 2);
        }

        // OSC 2 Waveform
        ImGui::Dummy(ImVec2(0, 8));
        ImGui::Text("OSC 2");
        ImGui::SameLine(0, 8);
        for (int i = 0; i < 4; ++i) {
            bool sel = (patch.params.osc2Wave == i);
            ImGui::PushStyleColor(ImGuiCol_Button, sel ? toVec4(ACCENT_INDIGO) : toVec4(BG_ELEVATED_3));
            if (ImGui::Button(waves[i], ImVec2(0, 24))) {
                // si->setOsc2Type((OscillatorWaveform)i);
            }
            ImGui::PopStyleColor();
            if (i < 3) ImGui::SameLine(0, 2);
        }

        // Knobs row
        ImGui::Dummy(ImVec2(0, 8));
        float k1 = patch.params.osc2Detune;
        knob("Detune", &k1, -50, 50, 48, ACCENT_INDIGO, 0, false, "c", 0);
        ImGui::SameLine(0, 8);
        float k2 = patch.params.osc2Level;
        knob("OSC 2 Mix", &k2, 0, 1, 48, ACCENT_INDIGO, 0.5f, false, "%", 2);
        ImGui::SameLine(0, 8);
        float k3 = patch.params.noiseLevel;
        knob("Noise", &k3, 0, 1, 48, 0xFF38BDF8, 0, false, "%", 2);

        endPanel("OSCILLATORS");
    }
    ImGui::EndChild();

    ImGui::SameLine(0, 4);

    // Module 2: Filter
    ImGui::BeginChild("##sl_filter", ImVec2(colW, rowH), ImGuiChildFlags_Borders);
    if (beginPanel("filter_module", "FILTER & TIMBRE", PanelVariant::Default, Elevation::Level1)) {
        static const char* filterTypes[] = { "Lowpass", "Highpass", "Bandpass" };
        ImGui::Text("Type");
        ImGui::SameLine(0, 8);
        for (int i = 0; i < 3; ++i) {
            bool sel = (patch.params.filterType == i);
            ImGui::PushStyleColor(ImGuiCol_Button, sel ? toVec4(ACCENT_EMERALD) : toVec4(BG_ELEVATED_3));
            if (ImGui::Button(filterTypes[i], ImVec2(0, 24))) {
                // si->setFilterType(i);
            }
            ImGui::PopStyleColor();
            if (i < 2) ImGui::SameLine(0, 2);
        }

        ImGui::Dummy(ImVec2(0, 8));
        float f1 = patch.params.cutoff;
        knob("Cutoff", &f1, 60, 18000, 48, ACCENT_EMERALD, 1000, true, "Hz", 0);
        ImGui::SameLine(0, 8);
        float f2 = patch.params.resonanceQ;
        knob("Res Q", &f2, 0.5f, 18, 48, ACCENT_EMERALD, 1.0f, false, "", 1);
        ImGui::SameLine(0, 8);
        float f3 = patch.params.filterEnvFollow;
        knob("Env Mod", &f3, -5000, 5000, 48, ACCENT_EMERALD, 0, false, "", 0);
        ImGui::SameLine(0, 8);
        float f4 = patch.params.distDrive;
        knob("Drive", &f4, 0, 100, 48, ACCENT_AMBER, 15, false, "", 0);

        endPanel("FILTER & TIMBRE");
    }
    ImGui::EndChild();

    // Module 3: ADSR & LFO
    ImGui::SameLine(0, 0);
    ImGui::Dummy(ImVec2(4, 0));
    ImGui::SameLine(0, 0);

    ImGui::BeginChild("##sl_adsr", ImVec2(colW, rowH), ImGuiChildFlags_Borders);
    if (beginPanel("adsr_module", "ADSR ENVELOPE & LFO", PanelVariant::Default, Elevation::Level1)) {
        // LFO Target
        static const char* lfoTargets[] = { "Cutoff", "Pitch", "Amp", "None" };
        ImGui::Text("LFO →");
        ImGui::SameLine(0, 8);
        for (int i = 0; i < 4; ++i) {
            bool sel = (patch.params.lfoTarget == i);
            ImGui::PushStyleColor(ImGuiCol_Button, sel ? toVec4(ACCENT_AMBER) : toVec4(BG_ELEVATED_3));
            if (ImGui::Button(lfoTargets[i], ImVec2(0, 24))) {
                // si->setLfoTarget(i);
            }
            ImGui::PopStyleColor();
            if (i < 3) ImGui::SameLine(0, 2);
        }

        ImGui::Dummy(ImVec2(0, 8));
        float l1 = patch.params.lfoRate;
        knob("LFO Rate", &l1, 0.1f, 25, 48, 0xFFFBBF24, 5.5f, true, "Hz", 1);
        ImGui::SameLine(0, 8);
        float l2 = patch.params.lfoDepth;
        knob("LFO Depth", &l2, 0, 100, 48, 0xFFFBBF24, 12, false, "", 0);

        ImGui::Dummy(ImVec2(0, 8));
        float a = patch.params.ampAttack;
        knob("Attack", &a, 0.002f, 2.5f, 48, ACCENT_AMBER, 0.05f, true, "s", 3);
        ImGui::SameLine(0, 8);
        float d = patch.params.ampDecay;
        knob("Decay", &d, 0.02f, 3.5f, 48, ACCENT_AMBER, 0.25f, true, "s", 2);
        ImGui::SameLine(0, 8);
        float s = patch.params.ampSustain;
        knob("Sustain", &s, 0, 1, 48, ACCENT_AMBER, 0.7f, false, "%", 0);
        ImGui::SameLine(0, 8);
        float r = patch.params.ampRelease;
        knob("Release", &r, 0.01f, 4.0f, 48, ACCENT_AMBER, 0.35f, true, "s", 2);

        endPanel("ADSR ENVELOPE & LFO");
    }
    ImGui::EndChild();

    ImGui::SameLine(0, 4);

    // Module 4: Delay & Reverb
    ImGui::BeginChild("##sl_fx", ImVec2(colW, rowH), ImGuiChildFlags_Borders);
    if (beginPanel("fx_module", "SPATIAL DELAY & REVERB", PanelVariant::Default, Elevation::Level1)) {
        float d1 = patch.params.delayTime;
        knob("Delay Time", &d1, 0.05f, 0.85f, 48, ACCENT_PURPLE, 0.25f, false, "s", 2);
        ImGui::SameLine(0, 8);
        float d2 = patch.params.delayFeedback;
        knob("Feedback", &d2, 0, 0.85f, 48, ACCENT_PURPLE, 0.3f, false, "%", 2);
        ImGui::SameLine(0, 8);
        float d3 = patch.params.revDecay;
        knob("Reverb", &d3, 0.3f, 6.0f, 48, ACCENT_FUCHSIA, 2.2f, false, "s", 1);
        ImGui::SameLine(0, 8);
        float d4 = patch.params.revMix;
        knob("Wet", &d4, 0, 1, 48, ACCENT_FUCHSIA, 0.3f, false, "%", 0);

        endPanel("SPATIAL DELAY & REVERB");
    }
    ImGui::EndChild();
}

// ============================================================================
// CHANNEL RACK (Legacy FL-style) — kept for compatibility
// ============================================================================

static void drawChannelRack(App& app, int curStep) {
    // ... existing FL-style channel rack (simplified)
    const int p = std::clamp(app.selectedPattern, 0, kMaxPatterns - 1);
    PatternData& pat = app.song.patterns[(size_t) p];
    int len = std::clamp(pat.length, 16, kMaxSteps);

    ImGui::TextColored(toVec4(ACCENT_ORANGE), "CHANNEL RACK");
    ImGui::SameLine();
    if (smallButton("<")) app.selectedPattern = std::max(0, app.selectedPattern - 1);
    ImGui::SameLine();
    ImGui::Text("Pat %d", p + 1);
    ImGui::SameLine();
    if (smallButton(">")) app.selectedPattern = std::min(app.song.patternCount - 1, app.selectedPattern + 1);
    ImGui::Separator();

    int n = app.engine.channelCount();
    float availW = ImGui::GetContentRegionAvail().x;
    int showSteps = std::min(len, 16);
    float leftW = 180.0f;
    float stepW = std::max(14.0f, (availW - leftW) / (float)showSteps);

    for (int ch = 0; ch < n; ++ch) {
        ChannelState& cs = app.engine.channel(ch);
        bool sel = (ch == app.selectedChannel);
        ImU32 color = kChanColors[ch];
        ImGui::PushID(ch);

        // Mute/Solo LEDs
        bool m = cs.mute;
        if (toggle("m", &m, ToggleStyle::LED, ACCENT_ROSE, 10)) cs.mute = m;
        ImGui::SameLine(0, 3);
        bool s = cs.solo;
        if (toggle("s", &s, ToggleStyle::LED, ACCENT_ORANGE, 10)) cs.solo = s;
        ImGui::SameLine(0, 6);

        // Pan/Vol knobs
        float pan = cs.pan;
        knob("pan", &pan, -1, 1, 10, ACCENT_CYAN, 0);
        ImGui::SameLine(0, 3);
        float gain = cs.gain;
        knob("vol", &gain, 0, 1.5f, 10, ACCENT_ORANGE, 0.8f);
        ImGui::SameLine(0, 6);

        // Channel button
        ImGui::PushStyleColor(ImGuiCol_Button, sel ? toVec4(color) : toVec4(BG_ELEVATED_2));
        if (ImGui::Button(cs.name.c_str(), ImVec2(100, 18))) app.selectedChannel = ch;
        ImGui::PopStyleColor();
        ImGui::SameLine(0, 8);

        // Step buttons
        for (int s = 0; s < showSteps; ++s) {
            Step& st = pat.grid[(size_t) ch][(size_t) s];
            bool isCur = app.engine.isPlaying() && s == curStep;
            ImGui::SetCursorScreenPos(ImGui::GetCursorScreenPos());
            auto [lc, rc] = stepButton(s, &st.velocity, color, stepW, isCur, true);
            if (lc || rc) {
                st.on = st.velocity > 0.0f;
                if (st.on && st.velocity <= 0.0f) st.velocity = 0.85f;
                app.publish();
            }
            if (s + 1 < showSteps) ImGui::SameLine(0, (s % 4 == 3) ? 6 : 2);
        }
        ImGui::PopID();
    }
}

// ============================================================================
// MIXER — Vertical strips with peak meters + FX rack
// ============================================================================

static void drawMixer(App& app) {
    float availW = ImGui::GetContentRegionAvail().x;
    float availH = ImGui::GetContentRegionAvail().y;
    float fxRackW = std::min(300.0f, availW * 0.28f);
    float stripsW = availW - fxRackW - 8;

    // Channel strips
    ImGui::BeginChild("##mixer_strips", ImVec2(stripsW, availH), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    float stripW = 80.0f;

    for (int ch = 0; ch < app.engine.channelCount(); ++ch) {
        ChannelState& cs = app.engine.channel(ch);
        bool sel = (ch == app.selectedChannel);
        ImGui::PushID(ch);
        if (ImGui::BeginChild("##strip", ImVec2(stripW, 0), ImGuiChildFlags_Borders)) {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, sel ? toVec4(withAlpha(kChanColors[ch], 0.1f)) : toVec4(BG_ELEVATED_1));

            // Name button
            ImGui::PushStyleColor(ImGuiCol_Button, sel ? toVec4(kChanColors[ch]) : toVec4(BG_ELEVATED_2));
            ImGui::PushStyleColor(ImGuiCol_Text, sel ? ImVec4(0.08f, 0.08f, 0.09f, 1.0f) : toVec4(TEXT));
            if (ImGui::Button(cs.name.c_str(), ImVec2(stripW - 12, 20))) app.selectedChannel = ch;
            ImGui::PopStyleColor(2);

            // Mute/Solo
            bool m = !cs.mute;
            if (toggle("m", &m, ToggleStyle::LED, ACCENT_EMERALD, 12)) cs.mute = !m;
            ImGui::SameLine(0, 4);
            bool s = cs.solo;
            if (toggle("s", &s, ToggleStyle::LED, ACCENT_AMBER, 12)) cs.solo = s;
            ImGui::SameLine(0, 4);

            // Pan
            float pan = cs.pan;
            knob("pan", &pan, -1, 1, 8, ACCENT_CYAN, 0);
            cs.pan = pan;

            // Fader
            float meterH = ImGui::GetContentRegionAvail().y - 40;
            float gain = cs.gain;
            if (ImGui::VSliderFloat("##fader", ImVec2(24, meterH), &gain, 0, 1.5f, "")) { app.pushUndo(); cs.gain = gain; }
            ImGui::SameLine(0, 6);

            // Meter
            float peak = app.engine.channelMeter(ch).peak.load(std::memory_order_relaxed);
            float rms = app.engine.channelMeter(ch).rms.load(std::memory_order_relaxed);
            meter("", peak, rms, ImVec2(14, meterH), kChanColors[ch], MeterBallistics::Digital, 1.5f, false);

            ImGui::PopStyleColor();
        }
        ImGui::EndChild();
        ImGui::PopID();
        ImGui::SameLine(0, 4);
    }
    ImGui::EndChild();

    // FX Rack (right side)
    ImGui::SameLine(0, 8);
    ImGui::BeginChild("##mixer_fx", ImVec2(fxRackW, 0), ImGuiChildFlags_Borders);
    if (beginPanel("fx_rack", "FX RACK", PanelVariant::Default, Elevation::Level1)) {
        int selCh = std::clamp(app.selectedChannel, 0, app.engine.channelCount() - 1);
        ChannelState& scs = app.engine.channel(selCh);

        for (int slot = 0; slot < kMaxFxSlots; ++slot) {
            ImGui::PushID(slot);
            FxParams fp = scs.fx[slot];
            int fk = app.fxKind[selCh][slot];

            bool on = fp.on;
            if (toggle("on", &on, ToggleStyle::LED, ACCENT_CYAN, 12)) {
                fp.on = on;
                scs.fx[slot] = fp;
                app.engine.setFx(selCh, slot, (FxKind)fk, fp);
            }
            ImGui::SameLine(0, 6);
            ImGui::Text("%d: %s", slot + 1, kFxNames[fk]);
            ImGui::SameLine(fxRackW - 60);

            float amt = fp.a;
            if (knob("amt", &amt, 0, 1, 8, ACCENT_ORANGE, 0.5f, false, "", 2)) {
                fp.a = amt;
                scs.fx[slot] = fp;
                app.engine.setFx(selCh, slot, (FxKind)fk, fp);
            }
            ImGui::PopID();
        }
        endPanel("FX RACK");
    }
    ImGui::EndChild();
}

// ============================================================================
// INSPECTOR PANEL (Right sidebar in Piano Roll view)
// ============================================================================

static void drawInspector(App& app) {
    int ch = app.selectedChannel;
    ChannelState& cs = app.engine.channel(ch);

    if (beginPanel("inspector", "CHANNEL INSPECTOR", PanelVariant::Default, Elevation::Level1)) {
        // Name
        if (app.nameBufForChannel != ch) {
            app.nameBufForChannel = ch;
            std::snprintf(app.nameBuf, sizeof(app.nameBuf), "%s", cs.name.c_str());
        }
        if (textInput("Name", app.nameBuf, sizeof(app.nameBuf), nullptr, nullptr, "Channel name", true, "✏️")) {
            cs.name = app.nameBuf;
        }

        // Instrument type
        int kind = (int)cs.kind;
        ImGui::SetNextItemWidth(-1);
        if (ImGui::Combo("Instrument", &kind, kKindNames, 4)) {
            if (kind == (int)InstKind::Synth) {
                int preset = 0;
                if (auto* si = dynamic_cast<SynthInstrument*>(app.engine.instrument(ch))) preset = si->presetIndex();
                app.pushUndo(); app.engine.loadSynth(ch, preset);
            } else if (kind == (int)InstKind::Drum) {
                app.pushUndo(); app.engine.loadDrums(ch);
            }
        }

        // Mode
        int mode = (int)cs.mode.load(std::memory_order_relaxed);
        ImGui::SetNextItemWidth(-1);
        if (ImGui::Combo("Mode", &mode, "Steps\0Notes\0")) cs.mode = (ChannelMode)mode;

        // Base pitch
        int base = cs.basePitch;
        ImGui::SetNextItemWidth(-1);
        if (ImGui::SliderInt("Base Pitch", &base, 0, 127)) cs.basePitch = base;
        ImGui::SameLine();
        ImGui::TextDisabled("%s", noteName(cs.basePitch).c_str());

        // Gain/Pan
        float gain = cs.gain;
        if (slider("Gain", &gain, 0, 1.5f, "%.2f", false, 0, ACCENT_ORANGE)) { app.pushUndo(); cs.gain = gain; }
        float pan = cs.pan;
        if (slider("Pan", &pan, -1, 1, "%.2f", false, 0, ACCENT_CYAN)) { app.pushUndo(); cs.pan = pan; }

        // Synth presets
        if (cs.kind == InstKind::Synth) {
            ImGui::SeparatorText("NEURON-X Presets");
            const auto& presets = neuronx::factoryPresets();
            int cur = 0;
            if (auto* si = dynamic_cast<SynthInstrument*>(app.engine.instrument(ch))) cur = si->presetIndex();
            const char* curName = presets.empty() ? "?" : std::string(presets[(size_t)std::clamp(cur, 0, (int)presets.size() - 1)].name).c_str();
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("Preset", curName)) {
                for (int i = 0; i < (int)presets.size(); ++i) {
                    char buf[160];
                    std::snprintf(buf, sizeof(buf), "%s  [%s]", std::string(presets[(size_t)i].name).c_str(),
                                  std::string(presets[(size_t)i].category).c_str());
                    if (ImGui::Selectable(buf, i == cur)) {
                        if (auto* si = dynamic_cast<SynthInstrument*>(app.engine.instrument(ch))) si->loadPreset(i);
                        else { app.pushUndo(); app.engine.loadSynth(ch, i); }
                    }
                    if (i == cur) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
        }

        // Sampler
        if (cs.kind == InstKind::Sampler) {
            ImGui::SeparatorText("Sampler");
            ImGui::TextDisabled("%s", cs.vstPath.empty() ? "(no sample)" : cs.vstPath.c_str());
            ImGui::InputText("Sample", app.samplePath, sizeof(app.samplePath));
            if (ImGui::Button("Load Sample")) {
                std::string err;
                if (app.engine.loadSampler(ch, app.samplePath, err)) app.setStatus("Loaded: " + std::string(app.samplePath));
                else app.setStatus("Error: " + err);
            }
        }

        // FX Slots
        ImGui::SeparatorText("Insert FX");
        for (int s = 0; s < kMaxFxSlots; ++s) {
            ImGui::PushID(s);
            FxParams& p = cs.fx[s];
            bool on = p.on;
            if (ImGui::Checkbox("##fx_on", &on)) { app.pushUndo(); p.on = on; app.engine.setFx(ch, s, (FxKind)app.fxKind[ch][s], p); }
            ImGui::SameLine();
            int fk = app.fxKind[ch][s];
            ImGui::SetNextItemWidth(-1);
            if (ImGui::Combo("##fx_kind", &fk, kFxNames, 6)) { app.pushUndo(); app.fxKind[ch][s] = fk; p.on = true; app.engine.setFx(ch, s, (FxKind)fk, p); }

            // Param sliders
            float v;
            char id[32];
            std::snprintf(id, sizeof(id), "%s##a%d", kFxLabels[fk][0], s);
            v = p.a; if (slider(id, &v, 0, 1, "%.2f", false, 0, ACCENT_CYAN)) { app.pushUndo(); p.a = v; app.engine.setFx(ch, s, (FxKind)fk, p); }
            ImGui::SameLine();
            std::snprintf(id, sizeof(id), "%s##b%d", kFxLabels[fk][1], s);
            v = p.b; if (slider(id, &v, 0, 1, "%.2f", false, 0, ACCENT_CYAN)) { app.pushUndo(); p.b = v; app.engine.setFx(ch, s, (FxKind)fk, p); }

            std::snprintf(id, sizeof(id), "%s##c%d", kFxLabels[fk][2], s);
            v = p.c; if (slider(id, &v, 0, 1, "%.2f", false, 0, ACCENT_CYAN)) { app.pushUndo(); p.c = v; app.engine.setFx(ch, s, (FxKind)fk, p); }
            if (kFxLabels[fk][3][0]) {
                ImGui::SameLine();
                std::snprintf(id, sizeof(id), "%s##d%d", kFxLabels[fk][3], s);
                v = p.d; if (slider(id, &v, 0, 1, "%.2f", false, 0, ACCENT_CYAN)) { app.pushUndo(); p.d = v; app.engine.setFx(ch, s, (FxKind)fk, p); }
            }
            ImGui::PopID();
        }

        // VST3 Editor
        if (VstInstrument* vi = app.vstFor(ch)) {
            ImGui::SeparatorText("VST3");
            ImGui::Text("%s", vi->displayName().c_str());
            bool hasEd = vi->vst()->hasEditor();
            bool edOpen = app.vstWindows.count(ch);
            if (edOpen) {
                if (button("Close Editor", ButtonVariant::Secondary)) app.closeVstEditor(ch);
            } else if (hasEd && button("Open Editor", ButtonVariant::Primary)) {
                std::string err;
                if (!app.openVstEditor(ch, err)) app.setStatus("Editor: " + err);
            }
        }

        endPanel("CHANNEL INSPECTOR");
    }
}

// ============================================================================
// BROWSER PANEL (Left sidebar)
// ============================================================================

static void drawBrowser(App& app) {
    if (beginPanel("browser", "BROWSER", PanelVariant::Default, Elevation::Level1)) {
        ImGui::InputTextWithHint("##vst_filter", "Filter VST3...", app.vstFilter, sizeof(app.vstFilter));
        ImGui::SameLine();
        if (button("Rescan", ButtonVariant::Secondary, ImVec2(60, 0))) {
            app.vstPlugins = vst3::scanRoots();
            app.setStatus("VST3 scan: " + std::to_string(app.vstPlugins.size()) + " plugins");
        }

        ImGui::Separator();

        for (size_t i = 0; i < app.vstPlugins.size(); ++i) {
            const auto& pi = app.vstPlugins[i];
            if (app.vstFilter[0]) {
                std::string hay = pi.name + " " + pi.vendor;
                std::string needle = app.vstFilter;
                std::transform(hay.begin(), hay.end(), hay.begin(), ::tolower);
                std::transform(needle.begin(), needle.end(), needle.begin(), ::tolower);
                if (hay.find(needle) == std::string::npos) continue;
            }

            ImGui::PushID((int)i);
            ImGui::Text("%s", pi.name.c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("%s%s", pi.vendor.c_str(), pi.isInstrument ? " · Instrument" : "");
            if (button("Load", ButtonVariant::Primary, ImVec2(60, 20))) {
                std::string err;
                if (app.loadVst(app.selectedChannel, pi, err)) app.setStatus("Loaded: " + pi.name);
                else app.setStatus("Failed: " + err);
            }
            ImGui::PopID();
        }

        if (app.vstPlugins.empty()) {
            ImGui::TextDisabled("No VST3 found in ~/.vst3, /usr/lib/vst3, /usr/local/lib/vst3");
        }

        endPanel("BROWSER");
    }
}

// ============================================================================
// VIRTUAL KEYBOARD (Bottom panel)
// ============================================================================

static void drawVirtualKeyboard(App& app) {
    int ch = app.selectedChannel;
    int lo = 48, hi = 72;

    ImGui::Text("KEYBOARD  ·  Ch %d: %s", ch + 1, app.engine.channel(ch).name.c_str());

    float availW = ImGui::GetContentRegionAvail().x;
    int whites = 0;
    for (int n = lo; n <= hi; ++n) {
        int pc = n % 12;
        if (!(pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10)) ++whites;
    }
    float ww = availW / std::max(whites, 1);
    float wh = 80.0f;

    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // White keys
    int wi = 0;
    for (int n = lo; n <= hi; ++n) {
        int pc = n % 12;
        bool black = (pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10);
        if (black) continue;

        ImVec2 a(origin.x + wi * ww, origin.y);
        ImVec2 b(origin.x + (wi + 1) * ww, origin.y + wh);
        ImU32 col = (app.heldPianoNote == n) ? kChanColors[ch] : 0xFFEDEFF2;
        dl->AddRectFilled(a, b, col, 3.0f, ImDrawFlags_RoundCornersBottom);
        dl->AddRect(a, b, 0xFF9AA1AD, 3.0f, ImDrawFlags_RoundCornersBottom, 1.0f);

        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(n);
        ImGui::InvisibleButton("##wk", ImVec2(ww, wh));
        if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(0)) {
            app.heldPianoNote = n;
            app.engine.queueLiveNote(ch, n, true, 0.9f);
        }
        ImGui::PopID();
        ++wi;
    }

    // Black keys
    wi = 0;
    for (int n = lo; n <= hi; ++n) {
        int pc = n % 12;
        bool black = (pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10);
        if (!black) { ++wi; continue; }

        float bw = ww * 0.6f;
        ImVec2 a(origin.x + wi * ww - bw * 0.5f, origin.y);
        ImU32 col = (app.heldPianoNote == n) ? kChanColors[ch] : 0xFF17191F;
        dl->AddRectFilled(a, ImVec2(a.x + bw, origin.y + wh * 0.62f), col, 3.0f);
        dl->AddRect(a, ImVec2(a.x + bw, origin.y + wh * 0.62f), 0xFF33333A, 3.0f, 0, 1.0f);

        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(n);
        ImGui::InvisibleButton("##bk", ImVec2(bw, wh * 0.62f));
        if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(0)) {
            app.heldPianoNote = n;
            app.engine.queueLiveNote(ch, n, true, 0.9f);
        }
        ImGui::PopID();
        ++wi;
    }

    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + wh + 8));
    if (app.heldPianoNote >= 0 && !ImGui::IsMouseDown(0)) {
        app.engine.queueLiveNote(ch, app.heldPianoNote, false, 0.0f);
        app.heldPianoNote = -1;
    }
}

// ============================================================================
// COMMAND PALETTE (Ctrl/Cmd+K)
// ============================================================================

static void drawCommandPalette(App& app) {
    static const CommandItem commands[] = {
        { "New Project", "Ctrl+N", "File", true },
        { "Open Project", "Ctrl+O", "File", true },
        { "Save Project", "Ctrl+S", "File", true },
        { "Export WAV", "Ctrl+E", "File", true },
        { "---", "", "", false },
        { "Play / Stop", "Space", "Transport", true },
        { "Record", "R", "Transport", true },
        { "Loop Toggle", "L", "Transport", true },
        { "Metronome", "M", "Transport", true },
        { "---", "", "", false },
        { "Arranger View", "F5", "View", true },
        { "Drum Sequencer", "F6", "View", true },
        { "Piano Roll", "F7", "View", true },
        { "Synth Lab", "F8", "View", true },
        { "Mixer", "F9", "View", true },
        { "Browser", "B", "View", true },
        { "---", "", "", false },
        { "Undo", "Ctrl+Z", "Edit", true },
        { "Redo", "Ctrl+Y", "Edit", true },
        { "Quantize", "Q", "Edit", true },
        { "Clear Pattern", "Delete", "Edit", true },
        { "---", "", "", false },
        { "Add Synth Channel", "Ctrl+Shift+S", "Channel", true },
        { "Add Drum Channel", "Ctrl+Shift+D", "Channel", true },
        { "Load VST", "Ctrl+Shift+V", "Channel", true },
        { "---", "", "", false },
        { "AI Groove", "G", "AI", true },
        { "AI Melody", "Shift+G", "AI", true },
        { "AI Sound Design", "Alt+G", "AI", true },
    };

    if (ImGui::BeginPopupModal("##cmd_palette", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        static char searchBuf[256] = "";
        ImGui::SetKeyboardFocusHere();
        ImGui::InputTextWithHint("##search", "Type a command... (Ctrl+K)", searchBuf, sizeof(searchBuf));
        ImGui::Separator();

        ImGui::BeginChild("##cmd_list", ImVec2(480, 360));
        const char* currentCat = nullptr;
        for (int i = 0; i < (int)(sizeof(commands)/sizeof(commands[0])); ++i) {
            const auto& cmd = commands[i];
            if (!cmd.enabled) continue;
            if (cmd.label[0] == '-') { ImGui::Separator(); continue; }

            if (searchBuf[0]) {
                std::string hay = std::string(cmd.label) + " " + (cmd.category ? cmd.category : "");
                std::transform(hay.begin(), hay.end(), hay.begin(), ::tolower);
                std::string needle = searchBuf;
                std::transform(needle.begin(), needle.end(), needle.begin(), ::tolower);
                if (hay.find(needle) == std::string::npos) continue;
            }

            if (cmd.category && currentCat != cmd.category) {
                currentCat = cmd.category;
                ImGui::TextDisabled("%s", currentCat);
                ImGui::Separator();
            }

            if (ImGui::Selectable(cmd.label)) {
                app.commandPaletteSelection = i;
                ImGui::CloseCurrentPopup();
            }
            if (cmd.shortcut && cmd.shortcut[0]) {
                ImGui::SameLine(ImGui::GetWindowWidth() - 120);
                ImGui::TextDisabled("%s", cmd.shortcut);
            }
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }
}

// ============================================================================
// MAIN ENTRY
// ============================================================================

int main(int argc, char** argv) {
    (void) argc; (void) argv;

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);

    SDL_Window* window = SDL_CreateWindow("AXON — DAW", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                          1600, 1000, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
    if (!window) { std::fprintf(stderr, "window: %s\n", SDL_GetError()); return 1; }
    SDL_GLContext gl = SDL_GL_CreateContext(window);
    SDL_GL_SetSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = "imgui.ini";

    // Apply Gemini style ONCE at startup (canonical default)
    applyGeminiStyle();

    ImGui_ImplSDL2_InitForOpenGL(window, gl);
    ImGui_ImplOpenGL2_Init();

    App app;
    {
        auto snap = app.engine.snapshot();
        if (snap) app.song = *snap;
        app.selectedPattern = app.song.currentPattern;

        // Default session: drums + synths
        app.engine.loadDrums(0); app.engine.channel(0).name = "Kick"; app.engine.channel(0).basePitch = 36;
        app.engine.loadDrums(1); app.engine.channel(1).name = "Snare"; app.engine.channel(1).basePitch = 38;
        app.engine.loadDrums(2); app.engine.channel(2).name = "Hat"; app.engine.channel(2).basePitch = 42;
        app.engine.loadSynth(3, 0); app.engine.channel(3).name = "Bass"; app.engine.channel(3).basePitch = 36;
        app.engine.loadSynth(4, 0); app.engine.channel(4).name = "Lead"; app.engine.channel(4).basePitch = 60;
        app.engine.loadSynth(5, 1); app.engine.channel(5).name = "Pad"; app.engine.channel(5).basePitch = 60;
        app.engine.loadSynth(6, 2); app.engine.channel(6).name = "Pluck"; app.engine.channel(6).basePitch = 60;
        app.engine.loadSynth(7, 3); app.engine.channel(7).name = "Keys"; app.engine.channel(7).basePitch = 60;

        // Default FX on Pad (Reverb) and Bass (Delay)
        FxParams rev; rev.on = true; rev.a = 0.55f; rev.b = 0.35f; rev.c = 0.45f;
        app.fxKind[5][2] = (int)FxKind::Reverb;
        app.engine.setFx(5, 2, FxKind::Reverb, rev);
        app.engine.channel(5).fx[2] = rev;

        FxParams dly; dly.on = true; dly.a = 0.35f; dly.b = 0.35f; dly.c = 0.25f;
        app.fxKind[3][3] = (int)FxKind::Delay;
        app.engine.setFx(3, 3, FxKind::Delay, dly);
        app.engine.channel(3).fx[3] = dly;
    }

    std::string audioErr;
    const bool alsaOk = app.startAudio(audioErr);
    if (alsaOk) {
        app.setStatus("audio: " + app.audio.deviceName() + " @ " +
                      std::to_string((int)app.audio.sampleRate()) + " Hz, period " +
                      std::to_string(app.audio.periodFrames()));
    } else {
        app.setStatus(audioErr);
    }

    app.vstPlugins = vst3::scanRoots();
    if (!app.vstPlugins.empty())
        app.setStatus(std::string(app.status) + " · VST3: " + std::to_string(app.vstPlugins.size()) + " found");

    static const SDL_Scancode kComputerKeys[] = {
        SDL_SCANCODE_A, SDL_SCANCODE_W, SDL_SCANCODE_S, SDL_SCANCODE_E, SDL_SCANCODE_D,
        SDL_SCANCODE_F, SDL_SCANCODE_T, SDL_SCANCODE_G, SDL_SCANCODE_Y, SDL_SCANCODE_H,
        SDL_SCANCODE_U, SDL_SCANCODE_J, SDL_SCANCODE_K, SDL_SCANCODE_O, SDL_SCANCODE_L,
        SDL_SCANCODE_P, SDL_SCANCODE_SEMICOLON, SDL_SCANCODE_APOSTROPHE,
    };
    constexpr int kComputerBase = 60;

    bool quit = false;
    while (!quit) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            // VST editor window events
            bool handledEditor = false;
            for (auto& kv : app.vstWindows) {
                if (ev.type == SDL_WINDOWEVENT && ev.window.windowID == SDL_GetWindowID(kv.second)) {
                    if (ev.window.event == SDL_WINDOWEVENT_CLOSE) {
                        app.closeVstEditor(kv.first);
                        handledEditor = true;
                    } else if (ev.window.event == SDL_WINDOWEVENT_RESIZED) {
                        if (VstInstrument* vi = app.vstFor(kv.first))
                            if (vi->vst()) vi->vst()->updateEditorSize(ev.window.data1, ev.window.data2);
                    }
                    break;
                }
            }
            if (handledEditor) continue;

            ImGui_ImplSDL2_ProcessEvent(&ev);
            if (ev.type == SDL_QUIT) quit = true;
            else if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_CLOSE &&
                     ev.window.windowID == SDL_GetWindowID(window)) quit = true;
            else if (ev.type == SDL_KEYDOWN && !ev.key.repeat && !io.WantTextInput) {
                bool ctrl = io.KeyCtrl;
                bool shift = io.KeyShift;
                bool alt = io.KeyAlt;

                // View switches
                if (ev.key.keysym.scancode == SDL_SCANCODE_F5) app.currentView = App::View::Arranger;
                else if (ev.key.keysym.scancode == SDL_SCANCODE_F6) app.currentView = App::View::DrumSequencer;
                else if (ev.key.keysym.scancode == SDL_SCANCODE_F7) app.currentView = App::View::PianoRoll;
                else if (ev.key.keysym.scancode == SDL_SCANCODE_F8) app.currentView = App::View::SynthLab;
                else if (ev.key.keysym.scancode == SDL_SCANCODE_F9) app.showMixer = !app.showMixer;
                else if (ev.key.keysym.scancode == SDL_SCANCODE_B) app.showBrowser = !app.showBrowser;
                else if (ev.key.keysym.scancode == SDL_SCANCODE_F10) app.songMode = !app.songMode;

                // Transport
                else if (ev.key.keysym.scancode == SDL_SCANCODE_SPACE) {
                    if (app.engine.isPlaying()) app.engine.stop(); else app.engine.play();
                }
                else if (ev.key.keysym.scancode == SDL_SCANCODE_R && !ctrl) {
                    app.engine.toggleRecord(!app.engine.recording());
                }
                else if (ev.key.keysym.scancode == SDL_SCANCODE_L) app.loopEnabled = !app.loopEnabled;
                else if (ev.key.keysym.scancode == SDL_SCANCODE_M) app.metronomeEnabled = !app.metronomeEnabled;

                // File ops
                else if (ev.key.keysym.scancode == SDL_SCANCODE_S && ctrl) {
                    std::string err; app.saveProject(app.projectPath, err);
                    app.setStatus(err.empty() ? "Saved" : "Save failed: " + err);
                }
                else if (ev.key.keysym.scancode == SDL_SCANCODE_O && ctrl) {
                    std::string err; app.loadProject(app.projectPath, err);
                    app.setStatus(err.empty() ? "Loaded" : "Load failed: " + err);
                }
                else if (ev.key.keysym.scancode == SDL_SCANCODE_E && ctrl) {
                    std::string err; app.exportWav(app.exportPath, err);
                    app.setStatus(err.empty() ? "Exported" : "Export failed: " + err);
                }
                // Undo / Redo
                else if (ev.key.keysym.scancode == SDL_SCANCODE_Z && ctrl && !shift) app.undo();
                else if (ev.key.keysym.scancode == SDL_SCANCODE_Z && ctrl && shift) app.redo();

                // Command palette
                else if (ev.key.keysym.scancode == SDL_SCANCODE_K && ctrl) {
                    app.showCommandPalette = true;
                    ImGui::OpenPopup("##cmd_palette");
                }

                // Computer keyboard piano
                else {
                    for (int i = 0; i < (int)(sizeof(kComputerKeys)/sizeof(kComputerKeys[0])); ++i) {
                        if (ev.key.keysym.scancode == kComputerKeys[i]) {
                            int note = kComputerBase + i;
                            app.heldComputerNotes[(int)ev.key.keysym.scancode] = note;
                            app.engine.queueLiveNote(app.selectedChannel, note, true, 0.9f);
                            break;
                        }
                    }
                }
            }
            else if (ev.type == SDL_KEYUP) {
                auto it = app.heldComputerNotes.find((int)ev.key.keysym.scancode);
                if (it != app.heldComputerNotes.end()) {
                    app.engine.queueLiveNote(app.selectedChannel, it->second, false, 0.0f);
                    app.heldComputerNotes.erase(it);
                }
            }
        }

        // Apply pending VST editor resizes
        {
            std::map<int, std::pair<int, int>> pending;
            { std::lock_guard<std::mutex> lk(app.resizeMutex); pending = std::move(app.pendingResizes); app.pendingResizes.clear(); }
            for (auto& [ch, sz] : pending) {
                auto it = app.vstWindows.find(ch);
                if (it != app.vstWindows.end()) {
                    SDL_SetWindowSize(it->second, std::clamp(sz.first, 160, 2000), std::clamp(sz.second, 120, 1400));
                    if (VstInstrument* vi = app.vstFor(ch))
                        if (vi->vst()) vi->vst()->updateEditorSize(sz.first, sz.second);
                }
            }
        }

        ImGui_ImplOpenGL2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        const ImVec2 disp = ImGui::GetIO().DisplaySize;
        const bool playing = app.engine.isPlaying();
        const bool rec = app.engine.recording();

        // Update arranger playhead
        double posBeats = app.engine.positionBeats();
        int totalSteps = app.song.loopBars * 16;
        int curGlobalStep = (int)std::floor(posBeats * 4.0);
        app.arrangerPlayhead = (totalSteps > 0) ? (float)(curGlobalStep % totalSteps) / totalSteps : 0.0f;

        // =============== MAIN WINDOW ===============
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(disp);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::Begin("AXON", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_MenuBar);

        // ========== MENU BAR ==========
        if (ImGui::BeginMenuBar()) {
            if (ImGui::BeginMenu("File")) {
                if (ImGui::MenuItem("New", "Ctrl+N")) { app.song = Snapshot{}; app.song.patternCount = 1; app.publish(); }
                if (ImGui::MenuItem("Open...", "Ctrl+O")) { std::string err; app.loadProject(app.projectPath, err); }
                if (ImGui::MenuItem("Save", "Ctrl+S")) { std::string err; app.saveProject(app.projectPath, err); }
                if (ImGui::MenuItem("Export WAV...", "Ctrl+E")) { std::string err; app.exportWav(app.exportPath, err); }
                ImGui::Separator();
                if (ImGui::MenuItem("Quit")) quit = true;
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Edit")) {
                if (ImGui::MenuItem("Undo", "Ctrl+Z")) { /* TODO */ }
                if (ImGui::MenuItem("Redo", "Ctrl+Y")) { /* TODO */ }
                ImGui::Separator();
                if (ImGui::MenuItem("Quantize", "Q")) { /* TODO */ }
                if (ImGui::MenuItem("Clear Pattern", "Del")) { /* TODO */ }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("View")) {
                ImGui::MenuItem("Arranger", "F5", (bool*)&(int&)app.currentView, (int)App::View::Arranger);
                ImGui::MenuItem("Drum Sequencer", "F6", (bool*)&(int&)app.currentView, (int)App::View::DrumSequencer);
                ImGui::MenuItem("Piano Roll", "F7", (bool*)&(int&)app.currentView, (int)App::View::PianoRoll);
                ImGui::MenuItem("Synth Lab", "F8", (bool*)&(int&)app.currentView, (int)App::View::SynthLab);
                ImGui::Separator();
                ImGui::MenuItem("Mixer", "F9", &app.showMixer);
                ImGui::MenuItem("Browser", "B", &app.showBrowser);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("AI")) {
                if (ImGui::MenuItem("Generate Groove", "G")) { /* TODO */ }
                if (ImGui::MenuItem("Generate Melody", "Shift+G")) { /* TODO */ }
                if (ImGui::MenuItem("Design Sound", "Alt+G")) { /* TODO */ }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Help")) {
                if (ImGui::MenuItem("Command Palette...", "Ctrl+K")) { app.showCommandPalette = true; ImGui::OpenPopup("##cmd_palette"); }
                if (ImGui::MenuItem("Keyboard Shortcuts")) { /* TODO */ }
                if (ImGui::MenuItem("About AXON")) { /* TODO */ }
                ImGui::EndMenu();
            }
            ImGui::EndMenuBar();
        }

        // ========== TOP TRANSPORT BAR ==========
        {
            ImGui::BeginChild("##transport", ImVec2(0, 56), ImGuiChildFlags_Borders);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(BG_ELEVATED_2));

            // Left: Brand + Transport
            ImGui::BeginGroup();
            {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                ImVec2 bp = ImGui::GetCursorScreenPos();
                dl->AddRectFilled(bp, ImVec2(bp.x + 36, bp.y + 36), ACCENT_CYAN, 8.0f);
                ImGui::Dummy(ImVec2(36, 36));
                ImGui::SameLine(0, 8);

                ImGui::BeginGroup();
                ImGui::TextColored(toVec4(ACCENT_CYAN), "AXON");
                ImGui::SameLine();
                ImGui::TextColored(toVec4(ACCENT_AMBER), "GODLIKE");
                ImGui::TextDisabled("%s", app.projectPath);
                ImGui::EndGroup();
            }
            ImGui::EndGroup();

            ImGui::SameLine(0, 20);

            // Transport controls
            ImGui::BeginGroup();
            {
                ImGui::PushStyleColor(ImGuiCol_Button, toVec4(BG_ELEVATED_3));
                if (ImGui::Button("■", ImVec2(36, 36))) app.engine.stop();
                ImGui::PopStyleColor();
                ImGui::SameLine(0, 4);

                ImGui::PushStyleColor(ImGuiCol_Button, playing ? toVec4(ACCENT_EMERALD) : toVec4(ACCENT_CYAN));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, playing ? toVec4(ACCENT_EMERALD) : toVec4(ACCENT_CYAN));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, playing ? toVec4(ACCENT_EMERALD) : toVec4(ACCENT_CYAN));
                if (ImGui::Button(playing ? "❚❚" : "▶", ImVec2(44, 36))) {
                    if (playing) app.engine.stop(); else app.engine.play();
                }
                ImGui::PopStyleColor(3);
                ImGui::SameLine(0, 4);

                ImGui::PushStyleColor(ImGuiCol_Button, rec ? toVec4(ACCENT_ROSE) : toVec4(BG_ELEVATED_3));
                if (ImGui::Button("●", ImVec2(36, 36))) app.engine.toggleRecord(!rec);
                ImGui::PopStyleColor();
                ImGui::SameLine(0, 4);

                ImGui::PushStyleColor(ImGuiCol_Button, app.loopEnabled ? toVec4(ACCENT_CYAN) : toVec4(BG_ELEVATED_3));
                if (ImGui::Button("↻", ImVec2(36, 36))) app.loopEnabled = !app.loopEnabled;
                ImGui::PopStyleColor();
                ImGui::SameLine(0, 4);

                ImGui::PushStyleColor(ImGuiCol_Button, app.metronomeEnabled ? toVec4(ACCENT_AMBER) : toVec4(BG_ELEVATED_3));
                if (ImGui::Button("♪", ImVec2(36, 36))) app.metronomeEnabled = !app.metronomeEnabled;
                ImGui::PopStyleColor();
            }
            ImGui::EndGroup();

            ImGui::SameLine(0, 16);

            // Position display
            {
                int bars = (int)(posBeats / 4.0) + 1;
                int beats = ((int)std::floor(posBeats) % 4) + 1;
                int step = (curGlobalStep % 16) + 1;

                ImGui::BeginGroup();
                ImGui::TextColored(toVec4(ACCENT_CYAN), "%02d:%02d.%02d", bars, beats, step);
                ImGui::SameLine(0, 8);
                ImGui::PushItemWidth(60);
                int patSel = app.selectedPattern + 1;
                if (ImGui::InputInt("##pat", &patSel)) {
                    app.selectedPattern = std::clamp(patSel - 1, 0, kMaxPatterns - 1);
                    app.publish();
                }
                ImGui::PopItemWidth();
                ImGui::EndGroup();
            }

            ImGui::SameLine(0, 16);

            // BPM
            {
                float bpm = (float)app.song.bpm;
                ImGui::BeginGroup();
                ImGui::TextDisabled("BPM");
                ImGui::PushItemWidth(70);
                if (ImGui::DragFloat("##bpm", &bpm, 0.5f, 20, 320, "%.0f")) {
                    app.song.bpm = bpm; app.publish();
                }
                ImGui::PopItemWidth();
                ImGui::SameLine(0, 4);
                static std::vector<double> tapTimes;
                if (ImGui::Button("Tap", ImVec2(36, 0))) {
                    double now = ImGui::GetTime();
                    tapTimes.push_back(now);
                    if (tapTimes.size() > 4) tapTimes.erase(tapTimes.begin());
                    if (tapTimes.size() >= 2) {
                        double sum = 0;
                        for (size_t i = 1; i < tapTimes.size(); ++i) sum += tapTimes[i] - tapTimes[i-1];
                        double avg = sum / (tapTimes.size() - 1);
                        app.song.bpm = (float)std::clamp(60.0 / avg, 40.0, 300.0);
                        app.publish();
                    }
                }
                ImGui::EndGroup();
            }

            ImGui::SameLine(0, 24);

            // Master volume + meter
            {
                float master = app.engine.masterGain();
                ImGui::BeginGroup();
                if (knob("master", &master, 0, 2, 28, ACCENT_ORANGE, 0.85f, false, "", 2)) app.engine.setMasterGain(master);
                ImGui::SameLine(0, 6);
                float mPeak = app.engine.masterMeter().peak.load(std::memory_order_relaxed);
                float mRms = app.engine.masterMeter().rms.load(std::memory_order_relaxed);
                meter("", mPeak, mRms, ImVec2(10, 28), ACCENT_CYAN, MeterBallistics::Digital, 1.5f, false);
                ImGui::EndGroup();
            }

            ImGui::SameLine(0, 16);

            // Right: AI Copilot, Export, Save/Load
            ImGui::BeginGroup();
            {
                ImGui::PushStyleColor(ImGuiCol_Button, toVec4(ACCENT_PURPLE));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, toVec4(ACCENT_PURPLE));
                if (ImGui::Button("✨ Copilot", ImVec2(80, 32))) { /* TODO */ }
                ImGui::PopStyleColor(2);
                ImGui::SameLine(0, 6);

                if (button("Export WAV", ButtonVariant::Secondary, ImVec2(90, 32))) {
                    std::string err; app.exportWav(app.exportPath, err);
                    app.setStatus(err.empty() ? "Exported" : "Failed: " + err);
                }
                ImGui::SameLine(0, 6);

                if (button("Save", ButtonVariant::Secondary, ImVec2(50, 32))) {
                    std::string err; app.saveProject(app.projectPath, err);
                    app.setStatus(err.empty() ? "Saved" : "Failed: " + err);
                }
                ImGui::SameLine(0, 4);
                if (button("Load", ButtonVariant::Ghost, ImVec2(50, 32))) {
                    std::string err; app.loadProject(app.projectPath, err);
                    app.setStatus(err.empty() ? "Loaded" : "Failed: " + err);
                }
            }
            ImGui::EndGroup();

            ImGui::PopStyleColor();
            ImGui::EndChild();
        }

        // ========== SUB-HEADER: VIEW TABS ==========
        {
            ImGui::BeginChild("##subheader", ImVec2(0, 40), ImGuiChildFlags_Borders);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(BG_ELEVATED_2));

            static const char* viewNames[] = { "Arranger", "Drums", "Piano Roll", "Synth Lab" };
            static const ImU32 viewColors[] = { ACCENT_CYAN, ACCENT_ROSE, ACCENT_INDIGO, ACCENT_PURPLE };
            static const App::View viewEnums[] = { App::View::Arranger, App::View::DrumSequencer, App::View::PianoRoll, App::View::SynthLab };

            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4, 2));
            for (int i = 0; i < 4; ++i) {
                bool sel = (app.currentView == viewEnums[i]);
                ImGui::PushStyleColor(ImGuiCol_Button, sel ? toVec4(viewColors[i]) : toVec4(BG_ELEVATED_3));
                ImGui::PushStyleColor(ImGuiCol_Text, sel ? ImVec4(0.08f, 0.08f, 0.09f, 1.0f) : toVec4(TEXT_DIM));
                if (ImGui::Button(viewNames[i], ImVec2(0, 30))) app.currentView = viewEnums[i];
                ImGui::PopStyleColor(2);
                if (i < 3) ImGui::SameLine(0, 4);
            }
            ImGui::PopStyleVar();

            ImGui::SameLine(0, 20);

            // Active track indicator
            ImGui::BeginGroup();
            ChannelState& cs = app.engine.channel(app.selectedChannel);
            ImVec2 cp = ImGui::GetCursorScreenPos();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddCircleFilled(ImVec2(cp.x + 6, cp.y + 16), 6, kChanColors[app.selectedChannel]);
            ImGui::SameLine(0, 10);
            ImGui::Text("%s", cs.name.c_str());
            ImGui::SameLine(0, 8);
            ImGui::TextDisabled("[Ch %d]", app.selectedChannel + 1);
            ImGui::EndGroup();

            ImGui::PopStyleColor();
            ImGui::EndChild();
        }

        // ========== MAIN WORKSPACE ==========
        {
            float mainH = disp.y - 56 - 40 - (app.showMixer ? 140 : 0) - 4;
            float browserW = app.showBrowser ? 280.0f : 0.0f;
            float rightSidebarW = (app.currentView == App::View::PianoRoll) ? 320.0f : 0.0f;
            float centerW = disp.x - browserW - rightSidebarW - 12;

            ImGui::BeginChild("##workspace", ImVec2(0, mainH), ImGuiChildFlags_None);

            // Left: Browser
            if (app.showBrowser) {
                ImGui::BeginChild("##browser", ImVec2(browserW, 0), ImGuiChildFlags_Borders);
                drawBrowser(app);
                ImGui::EndChild();
                ImGui::SameLine(0, 4);
            }

            // Center: Current View
            ImGui::BeginChild("##center_view", ImVec2(centerW, 0), ImGuiChildFlags_None);
            switch (app.currentView) {
                case App::View::Arranger: drawArrangerView(app); break;
                case App::View::DrumSequencer: drawDrumSequencerView(app); break;
                case App::View::PianoRoll: drawPianoRollView(app); break;
                case App::View::SynthLab: drawSynthLabView(app); break;
            }
            ImGui::EndChild();

            // Right sidebar (Inspector for Piano Roll)
            if (rightSidebarW > 0) {
                ImGui::SameLine(0, 4);
                ImGui::BeginChild("##right_sidebar", ImVec2(rightSidebarW, 0), ImGuiChildFlags_Borders);
                drawInspector(app);
                ImGui::EndChild();
            }

            ImGui::EndChild();
        }

        // ========== BOTTOM: MIXER / KEYBOARD ==========
        if (app.showMixer) {
            ImGui::BeginChild("##bottom_mixer", ImVec2(0, 140), ImGuiChildFlags_Borders);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(BG_ELEVATED_2));
            drawMixer(app);
            ImGui::PopStyleColor();
            ImGui::EndChild();
        }

        // Virtual keyboard (always visible, compact)
        ImGui::BeginChild("##keyboard", ImVec2(0, 100), ImGuiChildFlags_Borders);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(BG_ELEVATED_2));
        drawVirtualKeyboard(app);
        ImGui::PopStyleColor();
        ImGui::EndChild();

        // Status bar
        ImGui::Separator();
        ImGui::TextDisabled("%s | audio: %s%s @ %d Hz period %d | Space=Play/Stop  F5-F8 Views  F9 Mixer  F10 Song/Pattern  B Browser  Ctrl+K Commands",
                            app.status,
                            app.audio.running() ? app.audio.deviceName().c_str() : "(silent pump)",
                            app.audioAlive() ? "" : " [OFF]",
                            (int)app.engine.sampleRate(), app.audio.periodFrames());

        ImGui::PopStyleVar();
        ImGui::End();

        // Command Palette
        if (app.showCommandPalette) {
            ImGui::OpenPopup("##cmd_palette");
            app.showCommandPalette = false;
        }
        drawCommandPalette(app);

        ImGui::Render();
        glViewport(0, 0, (GLsizei)disp.x, (GLsizei)disp.y);
        glClearColor(0.027f, 0.035f, 0.051f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
        SDL_GL_SwapWindow(window);
    }

    app.closeAllVstEditors();
    app.stopAudio();
    ImGui_ImplOpenGL2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_GL_DeleteContext(gl);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
