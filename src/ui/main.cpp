// AXON — SDL2 + OpenGL + ImGui frontend.
// The audio engine (axon.h) is realtime-safe and lock-free; this file only
// ever touches it through queueLiveNote/setFx/publish. Editing works on a
// local Snapshot copy that is published atomically after each change.

#include <SDL.h>
#include <SDL_opengl.h>

#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_opengl2.h"

#include "axon.h"
#include "audio_alsa.h"
#include "vst3_host.h"
#include "vst_instrument.h"
#include "fl_layout.h"

namespace fl = axon::gemini;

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

namespace fs = std::filesystem;
using namespace axon;

// ------------------------------------------------------------------ helpers ---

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

// ---------------------------------------------------------------------- app ---

struct App {
    Engine engine;
    AudioDevice audio;

    Snapshot song;                    // local editable copy, published on change
    int selectedChannel = 0;
    int selectedPattern = 0;
    char status[512] = "ready";

    char projectPath[512] = "axon-project.axon";
    char exportPath[512] = "axon_export.wav";
    char samplePath[512] = "";
    char nameBuf[128] = "";
    int nameBufForChannel = -1;
    char vstFilter[128] = "";

    std::vector<vst3::PluginInfo> vstPlugins;
    int fxKind[kMaxChannels][kMaxFxSlots] = {};

    // step painting
    bool painting = false;
    bool paintValue = true;

    // piano widget / computer keyboard
    int heldPianoNote = -1;
    std::map<int, int> heldComputerNotes;   // scancode -> midi

    // VST editor windows (X11 embed)
    std::map<int, SDL_Window*> vstWindows;
    std::mutex resizeMutex;
    std::map<int, std::pair<int, int>> pendingResizes;

    // fallback dummy audio thread (when ALSA unavailable)
    std::thread fallbackThread;
    std::atomic<bool> fallbackRunning { false };

    void publish() { engine.publish(std::make_shared<Snapshot>(song)); }

    void setStatus(const std::string& s) { std::snprintf(status, sizeof(status), "%s", s.c_str()); }

    bool startAudio(std::string& err) {
        engine.prepare(48000.0, 512);
        if (audio.start(engine, 48000.0, 256, 4, "", err)) return true;
        // Fallback: software pump thread so transport/UI still work silently.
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

    // ------------------------------------------------------------ project ---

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
              << " kind=" << (int) cs.kind << " mode=" << (int) cs.mode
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
            engine.channel(ch) = cfg.cs;   // loadXxx may have touched fields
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
        for (const auto& c : song.playlist) bars = std::max(bars, (int) c.startBar + (int) c.lengthBars);
        if (bars <= 0) {
            bars = std::max(1, song.loopBars);
        }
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

// ------------------------------------------------------------------ styling ---

static const ImU32 kChanColors[kMaxChannels] = {
    0xFFE5484D, 0xFFFF8A3D, 0xFFFFC53D, 0xFF46A758, 0xFF30A46C, 0xFF00A36C,
    0xFF12A594, 0xFF00B4D8, 0xFF0090FF, 0xFF3E63DD, 0xFF6E56CF, 0xFF9E8CF2,
    0xFFD93D82, 0xFFE93D82, 0xFFEC5D8F, 0xFFE54476, 0xFF8E4EC6, 0xFFB9A6EB,
    0xFF5B5BD6, 0xFF4F7DF0, 0xFF2FA8A0, 0xFF6FCF97, 0xFFB5CC18, 0xFFD9C021,
    0xFFD92D20, 0xFFF79009, 0xFFFDBA74, 0xFFFDA29B, 0xFF84CAFF, 0xFFAAE3F5,
    0xFFB8F1CC, 0xFFF5D0FE,
};

static void setupStyle() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 6.0f;
    s.ChildRounding = 6.0f;
    s.FrameRounding = 4.0f;
    s.PopupRounding = 6.0f;
    s.GrabRounding = 4.0f;
    s.TabRounding = 4.0f;
    s.ItemSpacing = ImVec2(6, 5);
    s.FramePadding = ImVec2(6, 4);

    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.06f, 0.07f, 1.0f);
    c[ImGuiCol_ChildBg] = ImVec4(0.075f, 0.08f, 0.095f, 1.0f);
    c[ImGuiCol_FrameBg] = ImVec4(0.11f, 0.12f, 0.14f, 1.0f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.16f, 0.17f, 0.20f, 1.0f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.20f, 0.21f, 0.25f, 1.0f);
    c[ImGuiCol_TitleBg] = ImVec4(0.07f, 0.075f, 0.09f, 1.0f);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.09f, 0.10f, 0.12f, 1.0f);
    c[ImGuiCol_Button] = ImVec4(0.14f, 0.15f, 0.18f, 1.0f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.20f, 0.22f, 0.27f, 1.0f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.10f, 0.55f, 0.52f, 1.0f);
    c[ImGuiCol_Header] = ImVec4(0.12f, 0.30f, 0.28f, 1.0f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.16f, 0.38f, 0.35f, 1.0f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.10f, 0.55f, 0.52f, 1.0f);
    c[ImGuiCol_SliderGrab] = ImVec4(0.15f, 0.80f, 0.74f, 1.0f);
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.45f, 0.95f, 0.90f, 1.0f);
    c[ImGuiCol_CheckMark] = ImVec4(0.15f, 0.85f, 0.78f, 1.0f);
    c[ImGuiCol_Border] = ImVec4(0.16f, 0.17f, 0.20f, 1.0f);
    c[ImGuiCol_Text] = ImVec4(0.88f, 0.89f, 0.91f, 1.0f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.45f, 0.47f, 0.52f, 1.0f);
    c[ImGuiCol_Separator] = ImVec4(0.16f, 0.17f, 0.20f, 1.0f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.07f, 0.075f, 0.09f, 1.0f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.20f, 0.21f, 0.25f, 1.0f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.26f, 0.27f, 0.32f, 1.0f);
    c[ImGuiCol_PopupBg] = ImVec4(0.08f, 0.085f, 0.10f, 0.98f);
}
static void setFLStyle() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 6.0f;
    s.ChildRounding = 6.0f;
    s.FrameRounding = 4.0f;
    s.PopupRounding = 6.0f;
    s.GrabRounding = 4.0f;
    s.TabRounding = 4.0f;
    s.ItemSpacing = ImVec2(6, 5);
    s.FramePadding = ImVec2(6, 4);
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.06f, 0.07f, 1.0f);
    c[ImGuiCol_ChildBg] = ImVec4(0.075f, 0.08f, 0.095f, 1.0f);
    c[ImGuiCol_FrameBg] = ImVec4(0.11f, 0.12f, 0.14f, 1.0f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.16f, 0.17f, 0.20f, 1.0f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.20f, 0.21f, 0.25f, 1.0f);
    c[ImGuiCol_TitleBg] = ImVec4(0.07f, 0.075f, 0.09f, 1.0f);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.09f, 0.10f, 0.12f, 1.0f);
    c[ImGuiCol_Button] = ImVec4(0.11f, 0.12f, 0.14f, 1.0f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.16f, 0.17f, 0.20f, 1.0f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.20f, 0.25f, 0.27f, 1.0f);
    c[ImGuiCol_Header] = ImVec4(0.12f, 0.30f, 0.28f, 1.0f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.16f, 0.38f, 0.35f, 1.0f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.10f, 0.55f, 0.52f, 1.0f);
    c[ImGuiCol_SliderGrab] = ImVec4(0.95f, 0.45f, 0.15f, 1.0f);
    c[ImGuiCol_SliderGrabActive] = ImVec4(1.0f, 0.65f, 0.15f, 1.0f);
    c[ImGuiCol_CheckMark] = ImVec4(0.15f, 0.85f, 0.78f, 1.0f);
    c[ImGuiCol_Border] = ImVec4(0.16f, 0.17f, 0.20f, 1.0f);
    c[ImGuiCol_Text] = ImVec4(0.95f, 0.95f, 0.97f, 1.0f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.50f, 0.50f, 0.55f, 1.0f);
    c[ImGuiCol_Separator] = ImVec4(0.16f, 0.17f, 0.20f, 1.0f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.08f, 0.08f, 0.09f, 1.0f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.20f, 0.21f, 0.25f, 1.0f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.26f, 0.27f, 0.32f, 1.0f);
    c[ImGuiCol_PopupBg] = ImVec4(0.10f, 0.10f, 0.12f, 0.98f);
}

static void restoreAXONStyle() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 6.0f;
    s.ChildRounding = 6.0f;
    s.FrameRounding = 4.0f;
    s.PopupRounding = 6.0f;
    s.GrabRounding = 4.0f;
    s.TabRounding = 4.0f;
    s.ItemSpacing = ImVec2(6, 5);
    s.FramePadding = ImVec2(6, 4);
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.06f, 0.07f, 1.0f);
    c[ImGuiCol_ChildBg] = ImVec4(0.075f, 0.08f, 0.095f, 1.0f);
    c[ImGuiCol_FrameBg] = ImVec4(0.11f, 0.12f, 0.14f, 1.0f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.16f, 0.17f, 0.20f, 1.0f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.20f, 0.21f, 0.25f, 1.0f);
    c[ImGuiCol_TitleBg] = ImVec4(0.07f, 0.075f, 0.09f, 1.0f);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.09f, 0.10f, 0.12f, 1.0f);
    c[ImGuiCol_Button] = ImVec4(0.14f, 0.15f, 0.18f, 1.0f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.20f, 0.22f, 0.27f, 1.0f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.10f, 0.55f, 0.52f, 1.0f);
    c[ImGuiCol_Header] = ImVec4(0.12f, 0.30f, 0.28f, 1.0f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.16f, 0.38f, 0.35f, 1.0f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.10f, 0.55f, 0.52f, 1.0f);
    c[ImGuiCol_SliderGrab] = ImVec4(0.15f, 0.80f, 0.74f, 1.0f);
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.45f, 0.95f, 0.90f, 1.0f);
    c[ImGuiCol_CheckMark] = ImVec4(0.15f, 0.85f, 0.78f, 1.0f);
    c[ImGuiCol_Border] = ImVec4(0.16f, 0.17f, 0.20f, 1.0f);
    c[ImGuiCol_Text] = ImVec4(0.88f, 0.89f, 0.91f, 1.0f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.45f, 0.47f, 0.52f, 1.0f);
    c[ImGuiCol_Separator] = ImVec4(0.16f, 0.17f, 0.20f, 1.0f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.07f, 0.075f, 0.09f, 1.0f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.20f, 0.21f, 0.25f, 1.0f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.26f, 0.27f, 0.32f, 1.0f);
    c[ImGuiCol_PopupBg] = ImVec4(0.08f, 0.085f, 0.10f, 0.98f);
}


// ---------------------------------------------------------------------- UI ---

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

struct UiState {
    int pianoRollLen = 2;
    bool showMixer = true;
    bool flLayout = true;          // default: FL-style workspace
    bool showPlaylist = true;      // F5
    bool showChannelRack = true;   // F6
    bool showPianoRoll = true;     // F7
    bool showBrowser = true;       // F8
    bool songMode = true;          // F10 Song mode vs Pattern mode
};

static void channelRack(App& app, bool& dirty) {
    ImGui::TextUnformatted("CHANNEL RACK");
    ImGui::SameLine();
    if (ImGui::SmallButton("-##chcount")) {
        app.engine.setChannelCount(std::max(1, app.engine.channelCount() - 1));
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("+##chcount")) {
        app.engine.setChannelCount(std::min(kMaxChannels, app.engine.channelCount() + 1));
    }
    ImGui::SameLine();
    ImGui::Text("%d ch", app.engine.channelCount());

    const int n = app.engine.channelCount();
    const float availW = ImGui::GetContentRegionAvail().x;
    const float rowH = 27.0f;
    for (int ch = 0; ch < n; ++ch) {
        ChannelState& cs = app.engine.channel(ch);
        const bool sel = ch == app.selectedChannel;
        ImGui::PushID(ch);
        if (sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.20f, 0.24f, 1.0f));
        }
        const float btnW = std::max(120.0f, availW * 0.20f);
        char label[96];
        std::snprintf(label, sizeof(label), "%d %s", ch + 1, cs.name.c_str());
        if (ImGui::Button(label, ImVec2(sel ? btnW : btnW, rowH))) app.selectedChannel = ch;
        if (sel) ImGui::PopStyleColor();

        // channel color dot
        ImVec2 dotPos = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddCircleFilled(
            ImVec2(dotPos.x + 7, dotPos.y + rowH * 0.5f), 4.0f, kChanColors[ch]);

        ImGui::SameLine();
        const char* modeName = cs.mode == ChannelMode::Steps ? "Steps" : "Notes";
        if (ImGui::SmallButton(modeName)) {
            cs.mode = cs.mode == ChannelMode::Steps ? ChannelMode::Notes : ChannelMode::Steps;
            app.selectedChannel = ch;
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(kKindNames[(int) cs.kind]);
        ImGui::SameLine();
        if (ImGui::SmallButton(cs.mute ? "M*" : "M")) { cs.mute = !cs.mute; }
        ImGui::SameLine();
        if (ImGui::SmallButton(cs.solo ? "S*" : "S")) { cs.solo = !cs.solo; }
        ImGui::SameLine();
        const float peak = app.engine.channelMeter(ch).peak.load(std::memory_order_relaxed);
        const float w = std::clamp(std::log10f(std::max(peak, 1e-5f)) * 0.2f + 1.0f, 0.0f, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImGui::ColorConvertU32ToFloat4(kChanColors[ch]));
        char meterLabel[32];
        std::snprintf(meterLabel, sizeof(meterLabel), "##m%d", ch);
        ImGui::ProgressBar(w, ImVec2(std::max(40.f, availW * 0.08f), rowH * 0.55f), meterLabel);
        ImGui::PopStyleColor();
        ImGui::PopID();
        (void) dirty;
    }
}

static void stepSequencer(App& app, int curStep) {
    const int p = std::clamp(app.selectedPattern, 0, kMaxPatterns - 1);
    PatternData& pat = app.song.patterns[(size_t) p];
    const int len = std::clamp(pat.length, 16, kMaxSteps);

    ImGui::Text("STEP SEQUENCER  ·  Pattern %d", p + 1);
    ImGui::SameLine();
    if (ImGui::SmallButton("<##patprev")) app.selectedPattern = std::max(0, app.selectedPattern - 1);
    ImGui::SameLine();
    if (ImGui::SmallButton(">##patnext")) app.selectedPattern = std::min(app.song.patternCount - 1, app.selectedPattern + 1);
    ImGui::SameLine();
    if (ImGui::SmallButton("+Pat")) {
        if (app.song.patternCount < kMaxPatterns) {
            app.song.patterns[(size_t) app.song.patternCount] = app.song.patterns[(size_t) std::clamp(app.selectedPattern, 0, kMaxPatterns - 1)];
            app.song.patternCount++;
        }
    }
    ImGui::SameLine();
    int lenVal = pat.length;
    ImGui::SetNextItemWidth(70);
    if (ImGui::InputInt("steps", &lenVal)) {
        pat.length = std::clamp(lenVal, 16, kMaxSteps);
        app.publish();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("click/drag paint · right-click clear · wheel = pitch");

    const float availW = ImGui::GetContentRegionAvail().x;
    const float cellW = std::max(18.0f, (availW - 130.0f) / (float) len);
    const float cellH = 24.0f;
    ImGuiIO& io = ImGui::GetIO();

    for (int ch = 0; ch < app.engine.channelCount(); ++ch) {
        ChannelState& cs = app.engine.channel(ch);
        ImGui::PushID(1000 + ch);
        const bool sel = ch == app.selectedChannel;
        ImGui::PushStyleColor(ImGuiCol_Button, sel ? ImGui::ColorConvertU32ToFloat4(kChanColors[ch]) : ImVec4(0.13f, 0.14f, 0.17f, 1.0f));
        if (ImGui::Button(cs.name.c_str(), ImVec2(92, cellH))) app.selectedChannel = ch;
        ImGui::PopStyleColor();
        ImGui::SameLine(0, 2);

        for (int s = 0; s < len; ++s) {
            Step& st = pat.grid[(size_t) ch][(size_t) s];
            const bool isCur = app.engine.isPlaying() && s == curStep;
            const bool beat = (s % 4) == 0;
            ImU32 col;
            if (st.on) col = kChanColors[ch];
            else if (isCur) col = 0xFF3A4152;
            else col = beat ? 0xFF1C2029 : 0xFF15181F;
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::ColorConvertU32ToFloat4(col));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::ColorConvertU32ToFloat4(col));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImGui::ColorConvertU32ToFloat4(col));
            char lbl[8] = "";
            if (st.on && st.pitch != 0) std::snprintf(lbl, sizeof(lbl), "%+d", (int) st.pitch);
            ImGui::PushID(s);
            if (ImGui::Button(lbl, ImVec2(cellW - 2, cellH))) {
                st.on = !st.on;
                if (st.on) st.velocity = 0.85f;
                app.painting = true;
                app.paintValue = st.on;
                if (st.on && cs.mode == ChannelMode::Notes) {
                    app.engine.queueLiveNote(ch, cs.basePitch + st.pitch, true, st.velocity);
                    app.engine.queueLiveNote(ch, cs.basePitch + st.pitch, false, 0.0f);
                }
                app.publish();
            }
            ImGui::PopStyleColor(3);
            ImGui::PopID();
            if (ImGui::IsItemHovered()) {
                const int note = cs.basePitch + st.pitch;
                ImGui::SetTooltip("%s  vel %.2f\nwheel: pitch offset", noteName(note).c_str(), st.velocity);
                if (io.MouseWheel != 0.0f) {
                    st.pitch = (int8_t) std::clamp((int) st.pitch + (io.MouseWheel > 0 ? 1 : -1), -24, 24);
                    st.on = true;
                    app.publish();
                }
                if (app.painting && ImGui::IsMouseDown(ImGuiMouseButton_Left) && st.on != app.paintValue) {
                    st.on = app.paintValue;
                    app.publish();
                }
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                    st.on = false;
                    st.pitch = 0;
                    app.publish();
                }
            }
            if (s + 1 < len) ImGui::SameLine(0, 2);
        }
        ImGui::PopID();
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) app.painting = false;
}

static void pianoRoll(App& app, UiState& ui) {
    const int ch = app.selectedChannel;
    ChannelState& cs = app.engine.channel(ch);
    const int p = std::clamp(app.selectedPattern, 0, kMaxPatterns - 1);
    PatternData& pat = app.song.patterns[(size_t) p];
    const int len = std::clamp(pat.length, 16, kMaxSteps);

    ImGui::Text("PIANO ROLL  ·  %s (pattern %d)", cs.name.c_str(), p + 1);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(60);
    ImGui::SliderInt("len##nlen", &ui.pianoRollLen, 1, 8);

    const float rowH = 13.0f;
    const float labelW = 44.0f;
    const float availW = ImGui::GetContentRegionAvail().x;
    const float cellW = std::max(14.0f, (availW - labelW - 8) / (float) len);
    const int hi = 84, lo = 36;

    if (ImGui::BeginChild("##pianoroll", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
        for (int pitch = hi; pitch >= lo; --pitch) {
            const bool black = (pitch % 12 == 1 || pitch % 12 == 3 || pitch % 12 == 6 || pitch % 12 == 8 || pitch % 12 == 10);
            ImGui::PushID(5000 + pitch);
            ImGui::PushStyleColor(ImGuiCol_Button, black ? ImVec4(0.08f, 0.08f, 0.10f, 1.0f) : ImVec4(0.16f, 0.17f, 0.20f, 1.0f));
            if (pitch % 12 == 0) ImGui::Button(noteName(pitch).c_str(), ImVec2(labelW, rowH));
            else ImGui::Button("", ImVec2(labelW, rowH));
            ImGui::PopStyleColor();
            ImGui::SameLine(0, 1);

            for (int s = 0; s < len; ++s) {
                int noteIdx = -1;
                for (int i = 0; i < (int) pat.notes[(size_t) ch].size(); ++i) {
                    const auto& n = pat.notes[(size_t) ch][(size_t) i];
                    if (n.pitch == pitch && s >= n.start && s < n.start + n.length) noteIdx = i;
                }
                ImGui::PushID(s);
                ImGui::PushStyleColor(ImGuiCol_Button,
                    noteIdx >= 0 ? ImGui::ColorConvertU32ToFloat4(kChanColors[ch]) : ImVec4(0.11f, 0.12f, 0.145f, 1.0f));
                if (ImGui::Button("", ImVec2(cellW - 1, rowH))) {
                    if (noteIdx >= 0) {
                        pat.notes[(size_t) ch].erase(pat.notes[(size_t) ch].begin() + noteIdx);
                    } else {
                        auto& vec = pat.notes[(size_t) ch];
                        vec.erase(std::remove_if(vec.begin(), vec.end(), [&](const NoteEv& n) {
                                      return n.pitch == pitch && s >= n.start && s < n.start + n.length;
                                  }), vec.end());
                        vec.push_back(NoteEv { (uint16_t) s, (uint16_t) ui.pianoRollLen, (uint8_t) pitch, 105 });
                        app.engine.queueLiveNote(ch, pitch, true, 0.85f);
                        app.engine.queueLiveNote(ch, pitch, false, 0.0f);
                    }
                    app.publish();
                }
                ImGui::PopStyleColor();
                ImGui::PopID();
                if (s + 1 < len) ImGui::SameLine(0, 1);
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
}

static void playlistUi(App& app) {
    ImGui::TextUnformatted("PLAYLIST");
    ImGui::SameLine();
    if (ImGui::SmallButton("+ Clip##addclip")) {
        int start = 0;
        for (const auto& c : app.song.playlist) start = std::max(start, (int) c.startBar + c.lengthBars);
        app.song.playlist.push_back(Clip { (int16_t) app.selectedPattern, (int16_t) start, 4 });
        app.publish();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear##clearpl")) {
        app.song.playlist.clear();
        app.publish();
    }
    if (app.song.playlist.empty()) {
        ImGui::TextDisabled("empty = loop current pattern");
        return;
    }
    int bar = 0;
    for (int i = 0; i < (int) app.song.playlist.size(); ++i) {
        auto& c = app.song.playlist[(size_t) i];
        c.startBar = (int16_t) bar;
        ImGui::PushID(7000 + i);
        ImGui::Text("Bar %d:", bar + 1);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90);
        int pat = c.pattern;
        if (ImGui::InputInt("pat", &pat)) {
            c.pattern = (int16_t) std::clamp(pat, 0, app.song.patternCount - 1);
            app.publish();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90);
        int lenBars = c.lengthBars;
        if (ImGui::InputInt("bars", &lenBars)) {
            c.lengthBars = (int16_t) std::clamp(lenBars, 1, 64);
            app.publish();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("X##delclip")) {
            app.song.playlist.erase(app.song.playlist.begin() + i);
            app.publish();
            bar += c.lengthBars;
            ImGui::PopID();
            --i;
            continue;
        }
        ImGui::PopID();
        bar += c.lengthBars;
    }
}

static void mixerStrip(App& app) {
    const float stripW = 96.0f;
    for (int ch = 0; ch < app.engine.channelCount(); ++ch) {
        ChannelState& cs = app.engine.channel(ch);
        ImGui::PushID(8000 + ch);
        if (ImGui::BeginChild("##strip", ImVec2(stripW, 0), ImGuiChildFlags_Borders)) {
            const bool sel = ch == app.selectedChannel;
            ImGui::PushStyleColor(ImGuiCol_Button, sel ? ImGui::ColorConvertU32ToFloat4(kChanColors[ch]) : ImVec4(0.13f, 0.14f, 0.17f, 1.0f));
            if (ImGui::Button(cs.name.c_str(), ImVec2(stripW - 12, 22))) app.selectedChannel = ch;
            ImGui::PopStyleColor();

            float gain = cs.gain;
            ImGui::VSliderFloat("##gain", ImVec2(stripW - 24, 110), &gain, 0.0f, 1.5f, "");
            if (gain != cs.gain) cs.gain = gain;
            ImGui::Text("%.2f", cs.gain);

            float pan = cs.pan;
            ImGui::SetNextItemWidth(stripW - 16);
            if (ImGui::SliderFloat("pan", &pan, -1.0f, 1.0f, "%.2f")) cs.pan = pan;

            if (ImGui::SmallButton(cs.mute ? "MUTE" : "Mute")) cs.mute = !cs.mute;
            ImGui::SameLine();
            if (ImGui::SmallButton(cs.solo ? "SOLO" : "Solo")) cs.solo = !cs.solo;

            const float peak = app.engine.channelMeter(ch).peak.load(std::memory_order_relaxed);
            const float rms = app.engine.channelMeter(ch).rms.load(std::memory_order_relaxed);
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImGui::ColorConvertU32ToFloat4(kChanColors[ch]));
            char buf[32];
            std::snprintf(buf, sizeof(buf), "pk %.2f", peak);
            ImGui::ProgressBar(std::clamp(peak, 0.0f, 1.0f), ImVec2(stripW - 16, 8), buf);
            std::snprintf(buf, sizeof(buf), "rms %.2f", rms);
            ImGui::ProgressBar(std::clamp(rms, 0.0f, 1.0f), ImVec2(stripW - 16, 8), buf);
            ImGui::PopStyleColor();
        }
        ImGui::EndChild();
        ImGui::PopID();
        ImGui::SameLine();
    }
}

static void pianoWidget(App& app) {
    const int ch = app.selectedChannel;
    const int lo = 48, hi = 72;   // C3..C5
    ImGui::Text("KEYBOARD  ·  ch %d %s  (A W S E D F T G Y H U J K = C4..)", ch + 1,
                app.engine.channel(ch).name.c_str());
    const float availW = ImGui::GetContentRegionAvail().x;
    int whites = 0;
    for (int n = lo; n <= hi; ++n) {
        const int pc = n % 12;
        if (!(pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10)) ++whites;
    }
    const float ww = availW / std::max(whites, 1);
    const float wh = 74.0f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    int wi = 0;
    for (int n = lo; n <= hi; ++n) {
        const int pc = n % 12;
        const bool black = (pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10);
        if (!black) {
            const ImVec2 a(origin.x + wi * ww, origin.y);
            const ImVec2 b(origin.x + (wi + 1) * ww, origin.y + wh);
            dl->AddRectFilled(a, b, app.heldPianoNote == n ? 0xFF2DD4BF : 0xFFEDEFF2, 3.0f);
            dl->AddRect(a, b, 0xFF9AA1AD, 3.0f);
            ImGui::SetCursorScreenPos(a);
            ImGui::PushID(n);
            ImGui::InvisibleButton("##wk", ImVec2(ww, wh));
            ImGui::PopID();
            if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                app.heldPianoNote = n;
                app.engine.queueLiveNote(ch, n, true, 0.9f);
            }
            ++wi;
        }
    }
    // black keys overlay
    wi = 0;
    for (int n = lo; n <= hi; ++n) {
        const int pc = n % 12;
        const bool black = (pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10);
        if (!black) { ++wi; continue; }
        const float bw = ww * 0.62f;
        const ImVec2 a(origin.x + wi * ww - bw * 0.5f, origin.y);
        dl->AddRectFilled(a, ImVec2(a.x + bw, origin.y + wh * 0.62f),
                          app.heldPianoNote == n ? 0xFF2DD4BF : 0xFF17191F, 3.0f);
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(n);
        ImGui::InvisibleButton("##bk", ImVec2(bw, wh * 0.62f));
        ImGui::PopID();
        if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            app.heldPianoNote = n;
            app.engine.queueLiveNote(ch, n, true, 0.9f);
        }
    }
    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + wh + 4));
    if (app.heldPianoNote >= 0 && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        app.engine.queueLiveNote(ch, app.heldPianoNote, false, 0.0f);
        app.heldPianoNote = -1;
    }
}

static void inspector(App& app) {
    const int ch = app.selectedChannel;
    ChannelState& cs = app.engine.channel(ch);
    ImGui::Text("CHANNEL %d", ch + 1);
    ImGui::Separator();

    if (app.nameBufForChannel != ch) {
        app.nameBufForChannel = ch;
        std::snprintf(app.nameBuf, sizeof(app.nameBuf), "%s", cs.name.c_str());
    }
    if (ImGui::InputText("name", app.nameBuf, sizeof(app.nameBuf))) {
        cs.name = app.nameBuf;
    }

    int kind = (int) cs.kind;
    ImGui::SetNextItemWidth(170);
    if (ImGui::Combo("instrument", &kind, kKindNames, 4)) {
        if (kind == (int) InstKind::Synth) {
            int preset = 0;
            if (auto* si = dynamic_cast<SynthInstrument*>(app.engine.instrument(ch))) preset = si->presetIndex();
            app.engine.loadSynth(ch, preset);
        } else if (kind == (int) InstKind::Drum) {
            app.engine.loadDrums(ch);
        }
        // Sampler/VST need explicit load actions below; keep kind label in sync only if loaded:
        if (kind != (int) InstKind::Sampler && kind != (int) InstKind::Vst) {
            // loadSynth/loadDrums already set kind
        }
    }

    int mode = (int) cs.mode;
    ImGui::SetNextItemWidth(170);
    if (ImGui::Combo("mode", &mode, "Steps\0Notes\0")) cs.mode = (ChannelMode) mode;

    int base = cs.basePitch;
    ImGui::SetNextItemWidth(170);
    if (ImGui::SliderInt("base pitch", &base, 0, 127)) cs.basePitch = base;
    ImGui::SameLine();
    ImGui::TextUnformatted(noteName(cs.basePitch).c_str());

    float gain = cs.gain;
    ImGui::SetNextItemWidth(220);
    if (ImGui::SliderFloat("gain", &gain, 0.0f, 1.5f, "%.2f")) cs.gain = gain;
    float pan = cs.pan;
    ImGui::SetNextItemWidth(220);
    if (ImGui::SliderFloat("pan", &pan, -1.0f, 1.0f, "%.2f")) cs.pan = pan;

    // --- synth presets
    if (cs.kind == InstKind::Synth) {
        const auto& presets = neuronx::factoryPresets();
        int cur = 0;
        if (auto* si = dynamic_cast<SynthInstrument*>(app.engine.instrument(ch))) cur = si->presetIndex();
        const char* curName = presets.empty() ? "?" : presets[(size_t) std::clamp(cur, 0, (int) presets.size() - 1)].name.data();
        ImGui::SetNextItemWidth(220);
        if (ImGui::BeginCombo("NEURON-X preset", curName)) {
            for (int i = 0; i < (int) presets.size(); ++i) {
                const bool sel = i == cur;
                char buf[160];
                std::snprintf(buf, sizeof(buf), "%s  [%.*s]", std::string(presets[(size_t) i].name).c_str(),
                              (int) presets[(size_t) i].category.size(), presets[(size_t) i].category.data());
                if (ImGui::Selectable(buf, sel)) {
                    if (auto* si = dynamic_cast<SynthInstrument*>(app.engine.instrument(ch))) si->loadPreset(i);
                    else app.engine.loadSynth(ch, i);
                }
                if (sel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
    }

    // --- sampler
    if (cs.kind == InstKind::Sampler) {
        ImGui::TextDisabled("%s", cs.vstPath.empty() ? "(no sample)" : cs.vstPath.c_str());
    }
    ImGui::InputText("sample.wav", app.samplePath, sizeof(app.samplePath));
    if (ImGui::Button("Load sampler")) {
        std::string err;
        if (app.engine.loadSampler(ch, app.samplePath, err)) app.setStatus("sampler loaded: " + std::string(app.samplePath));
        else app.setStatus("sampler: " + err);
    }

    // --- FX slots
    ImGui::Separator();
    ImGui::TextUnformatted("INSERT FX");
    for (int s = 0; s < kMaxFxSlots; ++s) {
        FxParams& p = cs.fx[(size_t) s];
        ImGui::PushID(9000 + s);
        bool on = p.on;
        if (ImGui::Checkbox("##on", &on)) {
            p.on = on;
            app.engine.setFx(ch, s, (FxKind) app.fxKind[ch][s], p);
        }
        ImGui::SameLine();
        int kind = app.fxKind[ch][s];
        ImGui::SetNextItemWidth(150);
        if (ImGui::Combo("##kind", &kind, kFxNames, 6)) {
            app.fxKind[ch][s] = kind;
            p.on = true;
            app.engine.setFx(ch, s, (FxKind) kind, p);
        }
        float v;
        char idbuf[32];
        // Row 1: a, b
        std::snprintf(idbuf, sizeof(idbuf), "%s##a%d", kFxLabels[kind][0], s);
        v = p.a;
        ImGui::SetNextItemWidth(170);
        if (ImGui::SliderFloat(idbuf, &v, 0.0f, 1.0f, "%.2f")) { p.a = v; app.engine.setFx(ch, s, (FxKind) kind, p); }
        ImGui::SameLine();
        std::snprintf(idbuf, sizeof(idbuf), "%s##b%d", kFxLabels[kind][1], s);
        v = p.b;
        ImGui::SetNextItemWidth(170);
        if (ImGui::SliderFloat(idbuf, &v, 0.0f, 1.0f, "%.2f")) { p.b = v; app.engine.setFx(ch, s, (FxKind) kind, p); }
        // Row 2: c, d (only when the effect uses d)
        std::snprintf(idbuf, sizeof(idbuf), "%s##c%d", kFxLabels[kind][2], s);
        v = p.c;
        ImGui::SetNextItemWidth(170);
        if (ImGui::SliderFloat(idbuf, &v, 0.0f, 1.0f, "%.2f")) { p.c = v; app.engine.setFx(ch, s, (FxKind) kind, p); }
        if (kFxLabels[kind][3][0] != '\0') {
            ImGui::SameLine();
            std::snprintf(idbuf, sizeof(idbuf), "%s##d%d", kFxLabels[kind][3], s);
            v = p.d;
            ImGui::SetNextItemWidth(170);
            if (ImGui::SliderFloat(idbuf, &v, 0.0f, 1.0f, "%.2f")) { p.d = v; app.engine.setFx(ch, s, (FxKind) kind, p); }
        }
        ImGui::PopID();
    }

    // --- VST params + editor
    if (VstInstrument* vi = app.vstFor(ch)) {
        ImGui::Separator();
        ImGui::Text("VST3: %s", vi->displayName().c_str());
        const bool hasEd = vi->vst()->hasEditor();
        const bool edOpen = app.vstWindows.count(ch) != 0;
        if (edOpen) {
            if (ImGui::Button("Close editor")) app.closeVstEditor(ch);
        } else if (hasEd && ImGui::Button("Open editor")) {
            std::string err;
            if (!app.openVstEditor(ch, err)) app.setStatus("editor: " + err);
        }
        auto& params = vi->vst()->params();
        if (ImGui::CollapsingHeader("Parameters")) {
            if (params.empty()) ImGui::TextDisabled("(no parameters reported)");
            for (const auto& pi : params) {
                char idbuf[96];
                std::snprintf(idbuf, sizeof(idbuf), "##vp%u", pi.id);
                double v = vi->vst()->getParam(pi.id);
                ImGui::PushID((int) pi.id);
                char label[160];
                if (!pi.units.empty()) std::snprintf(label, sizeof(label), "%s (%s)", pi.title.c_str(), pi.units.c_str());
                else std::snprintf(label, sizeof(label), "%s", pi.title.c_str());
                ImGui::SetNextItemWidth(150);
                bool changed = false;
                float fv = (float) v;
                changed = ImGui::SliderFloat(label, &fv, 0.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
                if (changed) {
                    if (pi.stepCount > 0) {
                        const double steps = (double) (pi.stepCount + 1);
                        v = std::round(fv * (steps - 1.0)) / std::max(steps - 1.0, 1.0);
                    } else {
                        v = fv;
                    }
                }
                if (changed) vi->vst()->setParam(pi.id, v);
                ImGui::PopID();
                (void) idbuf;
            }
            if (ImGui::Button("Refresh params")) vi->vst()->refreshParams();
        }
    }
}

static void browser(App& app) {
    ImGui::TextUnformatted("VST3 BROWSER");
    ImGui::SetNextItemWidth(190);
    ImGui::InputTextWithHint("##filter", "filter...", app.vstFilter, sizeof(app.vstFilter));
    ImGui::SameLine();
    if (ImGui::SmallButton("Rescan")) {
        app.vstPlugins = vst3::scanRoots();
        app.setStatus("VST3 scan: " + std::to_string(app.vstPlugins.size()) + " plugin(s)");
    }
    if (app.vstPlugins.empty()) {
        ImGui::TextDisabled("no VST3 found in ~/.vst3, /usr/lib/vst3 ...");
    }
    int idx = 0;
    for (const auto& pi : app.vstPlugins) {
        if (app.vstFilter[0] != '\0') {
            std::string hay = pi.name + " " + pi.vendor + " " + pi.bundle;
            std::string needle = app.vstFilter;
            std::transform(hay.begin(), hay.end(), hay.begin(), ::tolower);
            std::transform(needle.begin(), needle.end(), needle.begin(), ::tolower);
            if (hay.find(needle) == std::string::npos) { ++idx; continue; }
        }
        ImGui::PushID(idx);
        ImGui::TextUnformatted(pi.name.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s%s", pi.vendor.c_str(), pi.isInstrument ? " · instr" : "");
        if (ImGui::SmallButton("Load->sel")) {
            std::string err;
            if (app.loadVst(app.selectedChannel, pi, err)) {
                app.setStatus("loaded VST3: " + pi.name);
            } else {
                app.setStatus("VST load failed: " + err);
            }
        }
        ImGui::PopID();
        ++idx;
    }
}

// -------------------------------------------------------------------- main ---

// Unified FL-Studio-style Channel Rack + Step Sequencer (mute LED, pan/vol knobs, channel button, beat-grouped steps).
static void flChannelRack(App& app, int curStep) {
    const fl::Theme ft{};
    const int p = std::clamp(app.selectedPattern, 0, kMaxPatterns - 1);
    PatternData& pat = app.song.patterns[(size_t) p];
    const int len = std::clamp(pat.length, 16, kMaxSteps);

    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ft.orange), "CHANNEL RACK");
    ImGui::SameLine();
    if (ImGui::SmallButton("<##flpat")) app.selectedPattern = std::max(0, app.selectedPattern - 1);
    ImGui::SameLine();
    ImGui::Text("Pat %d", p + 1);
    ImGui::SameLine();
    if (ImGui::SmallButton(">##flpat")) app.selectedPattern = std::min(kMaxPatterns - 1, app.selectedPattern + 1);
    ImGui::SameLine();
    if (ImGui::SmallButton("-##flch")) app.engine.setChannelCount(std::max(1, app.engine.channelCount() - 1));
    ImGui::SameLine();
    if (ImGui::SmallButton("+##flch")) app.engine.setChannelCount(std::min(kMaxChannels, app.engine.channelCount() + 1));
    ImGui::SameLine();
    if (ImGui::SmallButton(len == 16 ? "16st" : (len == 32 ? "32st" : "64st"))) {
        pat.length = (len == 16) ? 32 : (len == 32 ? 64 : 16);
        app.publish();
    }
    ImGui::SameLine();
    static int aiSeed = 1337;
    static int aiScale = 0;
    static int euclidK = 5;
    static int euclidRot = 0;
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.42f, 0.38f, 1.0f));
    if (ImGui::SmallButton("AI GROOVE")) {
        uint32_t rng = (uint32_t) (++aiSeed * 2654435761u);
        const int nCh = app.engine.channelCount();
        for (int c = 0; c < nCh; ++c) {
            const int k = (c == 0) ? 4 : (c == 1) ? 2 : (c == 2) ? 11 : (3 + (int)(fl::xorshift32(rng) % 5));
            const int rot = (c == 1) ? 4 : (int)(fl::xorshift32(rng) % 4);
            const uint64_t mask = fl::bjorklundMask(k, len, rot);
            for (int s = 0; s < len; ++s) {
                Step& st = pat.grid[(size_t) c][(size_t) s];
                st.on = ((mask >> (s % 64)) & 1ULL) != 0;
                st.velocity = st.on ? (0.65f + 0.35f * ((float)(fl::xorshift32(rng) % 100) / 100.0f)) : 0.0f;
                if (c >= 3 && st.on) {
                    const int raw = (int)(fl::xorshift32(rng) % 15) - 3;
                    st.pitch = (int8_t) fl::quantizeScale(raw, aiScale);
                }
            }
        }
        app.publish();
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::SmallButton("EUCLID")) {
        const int sel = std::clamp(app.selectedChannel, 0, app.engine.channelCount() - 1);
        const uint64_t mask = fl::bjorklundMask(euclidK, len, euclidRot);
        for (int s = 0; s < len; ++s) {
            Step& st = pat.grid[(size_t) sel][(size_t) s];
            st.on = ((mask >> (s % 64)) & 1ULL) != 0;
            if (st.on && st.velocity <= 0.0f) st.velocity = 0.85f;
        }
        euclidK = (euclidK % 13) + 1;
        app.publish();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("MUTATE")) {
        const int sel = std::clamp(app.selectedChannel, 0, app.engine.channelCount() - 1);
        uint32_t rng = (uint32_t) (++aiSeed * 2246822519u);
        for (int s = 0; s < len; ++s) {
            Step& st = pat.grid[(size_t) sel][(size_t) s];
            if ((fl::xorshift32(rng) % 100) < 22) st.on = !st.on;
            if (st.on) {
                st.velocity = std::clamp(st.velocity + (((float)(fl::xorshift32(rng) % 40) - 20.0f) / 100.0f), 0.35f, 1.0f);
                if (sel >= 3) st.pitch = (int8_t) fl::quantizeScale((int)(fl::xorshift32(rng) % 15) - 3, aiScale);
            }
        }
        app.publish();
    }
    ImGui::SameLine();
    static const char* kScaleNames[] = { "Min", "Dor", "Phr", "Lyd", "Hir" };
    if (ImGui::SmallButton(kScaleNames[aiScale])) aiScale = (aiScale + 1) % 5;
    ImGui::SameLine();
    if (ImGui::SmallButton("CLR")) {
        for (int c = 0; c < app.engine.channelCount(); ++c) {
            for (int s = 0; s < kMaxSteps; ++s) pat.grid[(size_t) c][(size_t) s] = Step{};
        }
        app.publish();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("DUP") && p + 1 < kMaxPatterns) {
        app.song.patterns[(size_t) (p + 1)] = pat;
        app.selectedPattern = p + 1;
        app.publish();
    }
    ImGui::Separator();

    const int n = app.engine.channelCount();
    const float availW = ImGui::GetContentRegionAvail().x;
    const int showSteps = std::min(len, 16);
    const float leftControlsW = 196.0f;
    const float stepW = std::max(14.0f, (availW - leftControlsW - (showSteps * 2.0f)) / (float) showSteps);

    for (int ch = 0; ch < n; ++ch) {
        ChannelState& cs = app.engine.channel(ch);
        const bool sel = (ch == app.selectedChannel);
        ImU32 chColor = kChanColors[ch];
        ImGui::PushID(4000 + ch);

        // Mute LED (red = muted, green = active)
        if (fl::ledToggle(std::string("m" + std::to_string(ch)).c_str(), &cs.mute, ft.red, 10.0f)) {}
        ImGui::SameLine(0, 3);

        // Solo LED (orange)
        bool solo = cs.solo;
        if (fl::ledToggle(std::string("s" + std::to_string(ch)).c_str(), &solo, ft.orange, 10.0f)) cs.solo = solo;
        ImGui::SameLine(0, 3);

        // Pan knob
        float pan = cs.pan;
        if (fl::knob(std::string("pan" + std::to_string(ch)).c_str(), &pan, -1.0f, 1.0f, 10.0f, ft.aqua, 0.0f)) cs.pan = pan;
        ImGui::SameLine(0, 3);

        // Volume knob
        float gain = cs.gain;
        if (fl::knob(std::string("vol" + std::to_string(ch)).c_str(), &gain, 0.0f, 1.5f, 10.0f, ft.orange, 0.8f)) cs.gain = gain;
        ImGui::SameLine(0, 6);

        // Channel name button (colored = selected)
        ImGui::PushStyleColor(ImGuiCol_Button, sel ? ImGui::ColorConvertU32ToFloat4(chColor) : ImVec4(0.20f, 0.21f, 0.24f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, sel ? ImVec4(0.08f, 0.08f, 0.09f, 1.0f) : ImVec4(0.88f, 0.88f, 0.90f, 1.0f));
        if (ImGui::Button(cs.name.c_str(), ImVec2(110.0f, 18.0f))) app.selectedChannel = ch;
        ImGui::PopStyleColor(2);
        ImGui::SameLine(0, 8);

        // Step sequencer grid (FL style)
        ImGui::BeginGroup();
        for (int s = 0; s < showSteps; ++s) {
            Step& st = pat.grid[(size_t) ch][(size_t) s];
            const bool on = st.on;
            const bool isCur = app.engine.isPlaying() && (s == (curStep % showSteps));
            const bool altGroup = ((s / 4) % 2) == 1;
            ImU32 baseCol = on ? chColor : (altGroup ? 0xFF3A3A42 : 0xFF2A2A32);
            if (isCur && !on) baseCol = 0xFF555560;

            // Use FL-style step button
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImVec2 sp = ImGui::GetCursorScreenPos();
            ImVec2 ss(stepW, 20.0f);
            ImGui::InvisibleButton(std::string("flstep" + std::to_string(ch) + "_" + std::to_string(s)).c_str(), ss);
            bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
            bool rightClicked = ImGui::IsItemClicked(ImGuiMouseButton_Right);

            // Draw step button
            ImU32 col = baseCol;
            if (on) {
                // Lit step with top highlight
                dl->AddRectFilled(sp, ImVec2(sp.x + ss.x, sp.y + ss.y), col, 2.0f);
                dl->AddRectFilled(sp, ImVec2(sp.x + ss.x, sp.y + ss.y * 0.4f), 0xFF4A4A52, 2.0f);  // top shine
                // velocity indicator (small dot at bottom)
                if (st.velocity > 0.0f) {
                    int velH = (int)(ss.y * 0.5f * st.velocity);
                    dl->AddRectFilled(ImVec2(sp.x + 2, sp.y + ss.y - velH - 1),
                                      ImVec2(sp.x + ss.x - 2, sp.y + ss.y - 1), col, 1.0f);
                }
            } else {
                dl->AddRectFilled(sp, ImVec2(sp.x + ss.x, sp.y + ss.y), col, 2.0f);
            }
            dl->AddRect(sp, ImVec2(sp.x + ss.x, sp.y + ss.y), 0xFF111113, 2.0f, 0, 1.0f);

            // Current step indicator
            if (isCur) {
                dl->AddRect(sp, ImVec2(sp.x + ss.x, sp.y + ss.y), ft.aqua, 2.0f, 0, 2.0f);
            }

            if (clicked) {
                st.on = !on;
                if (st.on && st.velocity <= 0.0f) st.velocity = 0.85f;
                app.publish();
            }
            if (rightClicked) {
                st.on = false;
                st.pitch = 0;
                st.velocity = 0.0f;
                app.publish();
            }

            if (s + 1 < showSteps) ImGui::SameLine(0, (s % 4 == 3) ? 6.0f : 2.0f);
        }
        ImGui::EndGroup();
        ImGui::PopID();
    }
}

// FL-Studio-style Mixer: vertical channel strips with peak meters + right-side FX Rack for selected channel.
static void flMixer(App& app) {
    const fl::Theme ft{};
    const float availW = ImGui::GetContentRegionAvail().x;
    const float fxRackW = std::min(300.0f, availW * 0.28f);
    const float stripsW = std::max(200.0f, availW - fxRackW - 8.0f);

    ImGui::BeginChild("##flmix_strips", ImVec2(stripsW, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    const float stripW = 72.0f;
    for (int ch = 0; ch < app.engine.channelCount(); ++ch) {
        ChannelState& cs = app.engine.channel(ch);
        const bool sel = (ch == app.selectedChannel);
        ImGui::PushID(9000 + ch);
        if (ImGui::BeginChild("##fstrip", ImVec2(stripW, 0), ImGuiChildFlags_Borders)) {
            ImGui::PushStyleColor(ImGuiCol_Button, sel ? ImGui::ColorConvertU32ToFloat4(kChanColors[ch]) : ImVec4(0.16f, 0.17f, 0.20f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, sel ? ImVec4(0.08f, 0.08f, 0.09f, 1.0f) : ImVec4(0.86f, 0.86f, 0.88f, 1.0f));
            if (ImGui::Button(cs.name.c_str(), ImVec2(stripW - 12, 18))) app.selectedChannel = ch;
            ImGui::PopStyleColor(2);

            bool active = !cs.mute;
            if (fl::ledToggle("m", &active, ft.green, 9.0f)) cs.mute = !active;
            ImGui::SameLine(0, 6);
            bool solo = cs.solo;
            if (fl::ledToggle("s", &solo, ft.orange, 9.0f)) cs.solo = solo;
            ImGui::SameLine(0, 6);
            float pan = cs.pan;
            if (fl::knob("pan", &pan, -1.0f, 1.0f, 8.0f, ft.aqua, 0.0f)) cs.pan = pan;

            const float meterH = std::max(50.0f, ImGui::GetContentRegionAvail().y - 4.0f);
            float gain = cs.gain;
            if (ImGui::VSliderFloat("##fader", ImVec2(24, meterH), &gain, 0.0f, 1.5f, "")) cs.gain = gain;
            ImGui::SameLine(0, 6);
            const float peak = app.engine.channelMeter(ch).peak.load(std::memory_order_relaxed);
            const float rms = app.engine.channelMeter(ch).rms.load(std::memory_order_relaxed);
            fl::peakMeterV(ImVec2(14, meterH), peak, rms, ft.cyan);
        }
        ImGui::EndChild();
        ImGui::PopID();
        ImGui::SameLine(0, 4);
    }
    ImGui::EndChild();

    ImGui::SameLine(0, 8);
    ImGui::BeginChild("##flmix_fx", ImVec2(fxRackW, 0), ImGuiChildFlags_Borders);
    const int selCh = std::clamp(app.selectedChannel, 0, app.engine.channelCount() - 1);
    ChannelState& scs = app.engine.channel(selCh);
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ft.orange), "FX RACK: %s", scs.name.c_str());
    ImGui::Separator();
    for (int slot = 0; slot < kMaxFxSlots; ++slot) {
        ImGui::PushID(9500 + slot);
        FxParams fp = scs.fx[slot];
        const int fk = app.fxKind[selCh][slot];
        if (fl::ledToggle("fxon", &fp.on, ft.aqua, 9.0f)) {
            scs.fx[slot] = fp;
            app.engine.setFx(selCh, slot, (FxKind) fk, fp);
        }
        ImGui::SameLine(0, 6);
        ImGui::Text("%d: %s", slot + 1, kFxNames[fk]);
        ImGui::SameLine(fxRackW - 44.0f);
        if (fl::knob("amt", &fp.a, 0.0f, 1.0f, 8.0f, ft.orange, 0.5f)) {
            scs.fx[slot] = fp;
            app.engine.setFx(selCh, slot, (FxKind) fk, fp);
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
}

int main(int argc, char** argv) {
    (void) argc; (void) argv;

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) != 0) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);

    SDL_Window* window = SDL_CreateWindow("AXON — DAW", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                          1440, 900, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
    if (!window) { std::fprintf(stderr, "window: %s\n", SDL_GetError()); return 1; }
    SDL_GLContext gl = SDL_GL_CreateContext(window);
    SDL_GL_SetSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    setupStyle();
    ImGui_ImplSDL2_InitForOpenGL(window, gl);
    ImGui_ImplOpenGL2_Init();

    App app;
    {
        auto snap = app.engine.snapshot();
        if (snap) app.song = *snap;
        app.selectedPattern = app.song.currentPattern;

        app.engine.loadDrums(0);
        app.engine.channel(0).name = "Kick";
        app.engine.channel(0).basePitch = 36;
        app.engine.loadDrums(1);
        app.engine.channel(1).name = "Snare";
        app.engine.channel(1).basePitch = 38;
        app.engine.loadDrums(2);
        app.engine.channel(2).name = "Hat";
        app.engine.channel(2).basePitch = 42;
        app.engine.loadSynth(3, 0);
        app.engine.channel(3).name = "Bass";
        app.engine.channel(3).basePitch = 36;
        app.engine.loadSynth(4, 0);
        app.engine.channel(4).name = "Lead";
        app.engine.channel(4).basePitch = 60;
        app.engine.loadSynth(5, 1);
        app.engine.channel(5).name = "Pad";
        app.engine.channel(5).basePitch = 60;
        app.engine.loadSynth(6, 2);
        app.engine.channel(6).name = "Pluck";
        app.engine.channel(6).basePitch = 60;
        app.engine.loadSynth(7, 3);
        app.engine.channel(7).name = "Keys";
        app.engine.channel(7).basePitch = 60;

        // A default FX taste on Pad (slot 2 = Reverb) so the groove is audible.
        FxParams rev; rev.on = true; rev.a = 0.55f; rev.b = 0.35f; rev.c = 0.45f;
        app.fxKind[5][2] = (int) FxKind::Reverb;
        app.engine.setFx(5, 2, FxKind::Reverb, rev);
        app.engine.channel(5).fx[2] = rev;
        FxParams dly; dly.on = true; dly.a = 0.35f; dly.b = 0.35f; dly.c = 0.25f;
        app.fxKind[3][3] = (int) FxKind::Delay;
        app.engine.setFx(3, 3, FxKind::Delay, dly);
        app.engine.channel(3).fx[3] = dly;
    }

    std::string audioErr;
    const bool alsaOk = app.startAudio(audioErr);
    if (alsaOk) {
        app.setStatus("audio: " + app.audio.deviceName() + " @ " +
                      std::to_string((int) app.audio.sampleRate()) + " Hz, period " +
                      std::to_string(app.audio.periodFrames()));
    } else {
        app.setStatus(audioErr);
    }

    app.vstPlugins = vst3::scanRoots();
    if (!app.vstPlugins.empty())
        app.setStatus(std::string(app.status) + " · VST3: " + std::to_string(app.vstPlugins.size()) + " found");

    UiState ui;
    bool quit = false;
    static const SDL_Scancode kComputerKeys[] = {
        SDL_SCANCODE_A, SDL_SCANCODE_W, SDL_SCANCODE_S, SDL_SCANCODE_E, SDL_SCANCODE_D,
        SDL_SCANCODE_F, SDL_SCANCODE_T, SDL_SCANCODE_G, SDL_SCANCODE_Y, SDL_SCANCODE_H,
        SDL_SCANCODE_U, SDL_SCANCODE_J, SDL_SCANCODE_K, SDL_SCANCODE_O, SDL_SCANCODE_L,
        SDL_SCANCODE_P, SDL_SCANCODE_SEMICOLON, SDL_SCANCODE_APOSTROPHE,
    };
    constexpr int kComputerBase = 60;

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
                if (ev.key.keysym.scancode == SDL_SCANCODE_F2) {
                    ui.flLayout = !ui.flLayout;
                    app.setStatus(ui.flLayout ? "layout: FL Studio style" : "layout: AXON style");
                }
                else if (ev.key.keysym.scancode == SDL_SCANCODE_F5) ui.showPlaylist = !ui.showPlaylist;
                else if (ev.key.keysym.scancode == SDL_SCANCODE_F6) ui.showChannelRack = !ui.showChannelRack;
                else if (ev.key.keysym.scancode == SDL_SCANCODE_F7) ui.showPianoRoll = !ui.showPianoRoll;
                else if (ev.key.keysym.scancode == SDL_SCANCODE_F8) ui.showBrowser = !ui.showBrowser;
                else if (ev.key.keysym.scancode == SDL_SCANCODE_F9) ui.showMixer = !ui.showMixer;
                else if (ev.key.keysym.scancode == SDL_SCANCODE_SPACE) {
                    if (app.engine.isPlaying()) app.engine.stop();
                    else app.engine.play();
                } else {
                    for (int i = 0; i < (int) (sizeof(kComputerKeys) / sizeof(kComputerKeys[0])); ++i) {
                        if (ev.key.keysym.scancode == kComputerKeys[i]) {
                            const int note = kComputerBase + i;
                            app.heldComputerNotes[(int) ev.key.keysym.scancode] = note;
                            app.engine.queueLiveNote(app.selectedChannel, note, true, 0.9f);
                            break;
                        }
                    }
                }
            } else if (ev.type == SDL_KEYUP) {
                auto it = app.heldComputerNotes.find((int) ev.key.keysym.scancode);
                if (it != app.heldComputerNotes.end()) {
                    app.engine.queueLiveNote(app.selectedChannel, it->second, false, 0.0f);
                    app.heldComputerNotes.erase(it);
                }
            }
        }

        // Apply pending VST editor resizes (from plugin UI thread)
        {
            std::map<int, std::pair<int, int>> pending;
            {
                std::lock_guard<std::mutex> lk(app.resizeMutex);
                pending = std::move(app.pendingResizes);
                app.pendingResizes.clear();
            }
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
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(disp);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::Begin("AXON", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);

        const fl::Theme ft{};
        const bool playing = app.engine.isPlaying();
        const bool rec = app.engine.recording();

        // ================= TOP TRANSPORT BAR (Gemini style) =================
        {
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6, 4));
            ImGui::BeginChild("##transport", ImVec2(0, 56), ImGuiChildFlags_Borders);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, fl::toVec4(ft.panelAlt));

            // Left: Branding + transport
            ImGui::BeginGroup();
            {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                ImVec2 bp = ImGui::GetCursorScreenPos();
                dl->AddRectFilled(bp, ImVec2(bp.x + 30, bp.y + 30), ft.cyan, 6.0f);
                ImGui::Dummy(ImVec2(30, 30));
                ImGui::SameLine(0, 8);

                ImGui::BeginGroup();
                ImGui::TextColored(fl::toVec4(ft.cyan), "AXON");
                ImGui::SameLine();
                ImGui::TextColored(fl::toVec4(ft.amber), "GODLIKE");
                ImGui::TextDisabled((std::string("v0.2  ·  ") + app.projectPath).c_str());
                ImGui::EndGroup();
            }
            ImGui::EndGroup();

            ImGui::SameLine(0, 20);

            // Transport controls
            ImGui::BeginGroup();
            {
                ImGui::PushStyleColor(ImGuiCol_Button, fl::toVec4(ft.panelDeep));
                if (ImGui::Button("■", ImVec2(32, 32))) app.engine.stop();
                ImGui::PopStyleColor();
                ImGui::SameLine(0, 4);

                ImGui::PushStyleColor(ImGuiCol_Button, playing ? fl::toVec4(ft.emerald) : fl::toVec4(ft.cyan));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, playing ? fl::toVec4(ft.emerald) : fl::toVec4(ft.cyan));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, playing ? fl::toVec4(ft.emerald) : fl::toVec4(ft.cyan));
                if (ImGui::Button(playing ? "❚❚" : "▶", ImVec2(40, 32))) {
                    if (playing) app.engine.stop(); else app.engine.play();
                }
                ImGui::PopStyleColor(3);
                ImGui::SameLine(0, 4);

                ImGui::PushStyleColor(ImGuiCol_Button, rec ? fl::toVec4(ft.rose) : fl::toVec4(ft.panelDeep));
                if (ImGui::Button("●", ImVec2(32, 32))) app.engine.toggleRecord(!rec);
                ImGui::PopStyleColor();
                ImGui::SameLine(0, 8);

                ImGui::PushStyleColor(ImGuiCol_Button, ui.songMode ? fl::toVec4(ft.cyan) : fl::toVec4(ft.panelDeep));
                if (ImGui::Button("↻", ImVec2(32, 32))) { ui.songMode = !ui.songMode; }
                ImGui::PopStyleColor();
            }
            ImGui::EndGroup();

            ImGui::SameLine(0, 16);

            // Position: Bar:Beat:Step
            {
                const double posBeats = app.engine.positionBeats();
                const int bars = (int)(posBeats / 4.0) + 1;
                const int beats = ((int)std::floor(posBeats) % 4) + 1;
                const int curGlobalStep = (int)std::floor(posBeats * 4.0);
                const PatternData& curPat = app.song.patterns[(size_t) std::clamp(app.song.currentPattern, 0, kMaxPatterns - 1)];
                const int patLen = std::max(16, curPat.length);
                const int curStep = playing && ui.songMode ? (curGlobalStep % patLen) : -1;

                ImGui::BeginGroup();
                ImGui::TextColored(fl::toVec4(ft.cyan), "%02d:%02d.%02d", bars, beats, curStep >= 0 ? (curStep % 16) + 1 : 0);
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

            // BPM + Tap
            {
                float bpm = (float) app.song.bpm;
                ImGui::BeginGroup();
                ImGui::TextDisabled("BPM");
                ImGui::PushItemWidth(70);
                if (ImGui::DragFloat("##bpm", &bpm, 0.5f, 20.0f, 320.0f, "%.0f")) {
                    app.song.bpm = bpm;
                    app.publish();
                }
                ImGui::PopItemWidth();
                ImGui::SameLine(0, 4);
                if (ImGui::Button("Tap", ImVec2(34, 0))) {
                    // tap tempo placeholder
                }
                ImGui::EndGroup();
            }

            ImGui::SameLine(0, 24);

            // Master volume knob + meter (right side)
            {
                float master = app.engine.masterGain();
                ImGui::BeginGroup();
                if (fl::knob("master", &master, 0.0f, 2.0f, 26.0f, ft.orange, 0.85f)) app.engine.setMasterGain(master);
                ImGui::SameLine(0, 6);
                const float mPeak = app.engine.masterMeter().peak.load(std::memory_order_relaxed);
                const float mRms = app.engine.masterMeter().rms.load(std::memory_order_relaxed);
                fl::peakMeterV(ImVec2(10, 26), mPeak, mRms, ft.cyan);
                ImGui::EndGroup();
            }

            ImGui::SameLine(0, 16);

            // Right: AI Copilot + Export + Save/Load
            ImGui::BeginGroup();
            {
                ImGui::PushStyleColor(ImGuiCol_Button, fl::toVec4(ft.purple));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, fl::toVec4(ft.purple));
                if (ImGui::Button("✨ Copilot", ImVec2(72, 30))) {
                    // copilot placeholder
                }
                ImGui::PopStyleColor(2);
                ImGui::SameLine(0, 6);

                if (ImGui::Button("Export WAV", ImVec2(64, 30))) {
                    std::string err;
                    app.setStatus(app.exportWav(app.exportPath, err) ? "exported " + std::string(app.exportPath)
                                                                     : "export failed: " + err);
                }
                ImGui::SameLine(0, 6);

                if (ImGui::Button("Save", ImVec2(44, 30))) {
                    std::string err;
                    app.setStatus(app.saveProject(app.projectPath, err) ? "saved " + std::string(app.projectPath)
                                                                        : "save failed: " + err);
                }
                ImGui::SameLine(0, 4);
                if (ImGui::Button("Load", ImVec2(44, 30))) {
                    std::string err;
                    app.setStatus(app.loadProject(app.projectPath, err) ? "loaded " + std::string(app.projectPath)
                                                                        : "load failed: " + err);
                }
            }
            ImGui::EndGroup();

            ImGui::PopStyleColor();
            ImGui::EndChild();
            ImGui::PopStyleVar();
        }

        // ================= SUB-HEADER: VIEW TABS =================
        {
            ImGui::BeginChild("##subheader", ImVec2(0, 34), ImGuiChildFlags_Borders);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, fl::toVec4(ft.panelAlt));

            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4, 2));
            const char* tabs[] = { "Arranger", "Piano Roll", "Drums", "Synth" };
            ImU32 tabColors[] = { ft.cyan, ft.indigo, ft.rose, ft.purple };
            int activeView = ui.showPianoRoll ? 1 : (ui.showChannelRack ? 0 : 0);
            for (int i = 0; i < 4; ++i) {
                bool sel = (i == activeView);
                ImGui::PushStyleColor(ImGuiCol_Button, sel ? fl::toVec4(tabColors[i]) : fl::toVec4(ft.panelDeep));
                ImGui::PushStyleColor(ImGuiCol_Text, sel ? ImVec4(0.08f, 0.08f, 0.09f, 1.0f) : fl::toVec4(ft.textDim));
                if (ImGui::Button(tabs[i], ImVec2(0, 0))) {
                    if (i == 0) { ui.showChannelRack = true; ui.showPianoRoll = false; }
                    if (i == 1) { ui.showPianoRoll = true; ui.showChannelRack = false; }
                }
                ImGui::PopStyleColor(2);
                if (i < 3) ImGui::SameLine(0, 6);
            }
            ImGui::PopStyleVar();

            ImGui::SameLine(0, 20);

            // Active track info (right side)
            ImGui::BeginGroup();
            {
                const ChannelState& cs = app.engine.channel(app.selectedChannel);
                ImVec2 cp = ImGui::GetCursorScreenPos();
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddCircleFilled(ImVec2(cp.x + 4, cp.y + 10), 4, kChanColors[app.selectedChannel]);
                ImGui::SameLine(0, 6);
                ImGui::Text("%s", cs.name.c_str());
                ImGui::SameLine(0, 8);
                ImGui::TextDisabled("[%d]", app.selectedChannel + 1);
            }
            ImGui::EndGroup();

            ImGui::PopStyleColor();
            ImGui::EndChild();
        }

        // ================= MAIN WORKSPACE =================
        {
            const float mainH = disp.y - 56 - 34 - 90;
            const float browserW = ui.showBrowser ? 220.0f : 0.0f;
            const float pianoW = ui.showPianoRoll ? std::max(340.0f, disp.x * 0.28f) : 0.0f;
            const float centerW = std::max(300.0f, disp.x - browserW - pianoW - 24.0f);

            ImGui::BeginChild("##workspace", ImVec2(0, mainH), ImGuiChildFlags_None);

            if (ui.showBrowser) {
                ImGui::BeginChild("##browser", ImVec2(browserW, 0), ImGuiChildFlags_Borders);
                fl::sectionHeader("BROWSER", ft.orange);
                browser(app);
                ImGui::EndChild();
                ImGui::SameLine(0, 6);
            }

            if (ui.showPlaylist || ui.showChannelRack) {
                ImGui::BeginChild("##center", ImVec2(centerW, 0), ImGuiChildFlags_None);
                {
                    if (ui.showPlaylist) {
                        const float plH = ui.showChannelRack ? mainH * 0.40f : mainH;
                        ImGui::BeginChild("##playlist", ImVec2(0, plH), ImGuiChildFlags_Borders);
                        fl::sectionHeader("PLAYLIST", ft.cyan);
                        playlistUi(app);
                        ImGui::EndChild();
                    }
                    if (ui.showChannelRack) {
                        ImGui::BeginChild("##rack", ImVec2(0, 0), ImGuiChildFlags_Borders);
                        fl::sectionHeader("CHANNEL RACK", ft.orange);
                        flChannelRack(app, -1);
                        ImGui::EndChild();
                    }
                }
                ImGui::EndChild();
                if (ui.showPianoRoll) ImGui::SameLine(0, 6);
            }

            if (ui.showPianoRoll) {
                ImGui::BeginChild("##pianoroll", ImVec2(pianoW, 0), ImGuiChildFlags_Borders);
                if (ImGui::BeginTabBar("##righttabs")) {
                    if (ImGui::BeginTabItem("Piano Roll")) {
                        pianoRoll(app, ui);
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem("Inspector")) {
                        inspector(app);
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem("Keys")) {
                        pianoWidget(app);
                        ImGui::EndTabItem();
                    }
                    ImGui::EndTabBar();
                }
                ImGui::EndChild();
            }

            ImGui::EndChild();
        }

        // ================= BOTTOM: KEYBOARD + MIXER =================
        {
            ImGui::BeginChild("##bottom", ImVec2(0, 90), ImGuiChildFlags_Borders);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, fl::toVec4(ft.panelAlt));

            ImGui::BeginChild("##keyboard", ImVec2(std::min(520.0f, disp.x * 0.36f), 0), ImGuiChildFlags_Borders);
            pianoWidget(app);
            ImGui::EndChild();
            ImGui::SameLine();

            float mixerAvail = ImGui::GetContentRegionAvail().x;
            ImGui::BeginChild("##mixer", ImVec2(mixerAvail, 0), ImGuiChildFlags_Borders);
            fl::sectionHeader("MIXER", ft.aqua);
            ImGui::SameLine();
            if (ImGui::SmallButton(ui.showMixer ? "hide" : "show")) ui.showMixer = !ui.showMixer;
            if (ui.showMixer) mixerStrip(app);
            ImGui::EndChild();

            ImGui::PopStyleColor();
            ImGui::EndChild();
        }

        ImGui::Separator();
        ImGui::TextDisabled("%s | audio: %s%s @ %d Hz period %d | space = play/stop  F5-F9 panels  F10 Song/Pattern",
                            app.status,
                            app.audio.running() ? app.audio.deviceName().c_str() : "(silent pump)",
                            app.audioAlive() ? "" : " [OFF]",
                            (int) app.engine.sampleRate(), app.audio.periodFrames());

        ImGui::PopStyleVar();
        ImGui::End();
        ImGui::Render();
        glViewport(0, 0, (GLsizei) disp.x, (GLsizei) disp.y);
        glClearColor(0.045f, 0.05f, 0.06f, 1.0f);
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
