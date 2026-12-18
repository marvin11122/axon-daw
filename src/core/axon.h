#pragma once
// AXON — song model + realtime engine.
//
// Concurrency model (deliberate, first-principles):
//   * The audio thread never allocates, never locks, never calls into the GUI.
//   * Sequencing data (patterns, notes, playlist, tempo) lives in immutable
//     Snapshots. The UI builds a new Snapshot and publishes it with one atomic
//     store; the audio thread does one atomic load per control block.
//   * Instruments and effect chains are shared_ptr-swapped per channel, so a
//     channel can be re-loaded (preset / VST) while audio keeps running.
//   * Mixer values are atomics (gains/pan/mute/solo) read per block.

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "dsp.h"
#include "dsp_simd.h"
#include "neuronx_synth.h"
#include "neuronx_presets.h"

namespace axon {

inline constexpr int kMaxChannels   = 32;
inline constexpr int kMaxSteps      = 32;
inline constexpr int kMaxPatterns   = 16;
inline constexpr int kMaxFxSlots    = 6;
inline constexpr int kControlBlock  = 64;   // internal timing granularity
inline constexpr int kMaxBlockSize  = 2048;

// ------------------------------------------------------------------- model ---

struct Step {
    bool  on = false;
    int8_t pitch = 0;        // semitone offset from the channel base pitch
    float velocity = 0.8f;
};

struct NoteEv {
    uint16_t start = 0;      // in 16th steps
    uint16_t length = 1;     // in 16th steps
    uint8_t  pitch = 60;     // absolute MIDI note
    uint8_t  vel = 100;
};

struct PatternData {
    int length = 16;   // in 16th steps (16 = one bar, 32 = two bars)
    std::array<std::array<Step, kMaxSteps>, kMaxChannels> grid {};
    std::array<std::vector<NoteEv>, kMaxChannels> notes {};
    std::array<std::string, kMaxChannels> names {};   // per-pattern channel label
};

struct Clip {
    int16_t pattern = 0;
    int16_t startBar = 0;
    int16_t lengthBars = 1;
};

struct Snapshot {
    double bpm = 130.0;
    int loopBars = 4;
    int currentPattern = 0;
    int patternCount = 1;
    std::array<PatternData, kMaxPatterns> patterns {};
    std::vector<Clip> playlist;
};

enum class InstKind : int { Synth = 0, Drum = 1, Sampler = 2, Vst = 3 };
enum class ChannelMode : int { Steps = 0, Notes = 1 };
enum class FxKind : int { 
    Filter = 0, 
    Drive = 1, 
    Chorus = 2, 
    Delay = 3, 
    Reverb = 4, 
    Comp = 5,
    Bitcrush = 6,
    Phaser = 7,
    EQ = 8,
    Width = 9
};

struct FxParams {
    bool  on = false;
    float a = 0.5f;   // kind specific 0..1 (see FxChain docs)
    float b = 0.5f;
    float c = 0.5f;
    float d = 0.5f;
    float mix = 0.5f; // global mix wet/dry 0..1
};

// -------------------------------------------------------------- instruments ---

class Instrument {
public:
    virtual ~Instrument() = default;
    virtual void prepare(double sampleRate, int maxBlock) = 0;
    virtual void reset() = 0;
    virtual void noteOn(int pitch, float velocity) = 0;
    virtual void noteOff(int pitch) = 0;
    virtual void allNotesOff() = 0;
    // Renders *additively* into l/r.
    virtual void render(float* l, float* r, int n) = 0;
    virtual const char* typeName() const = 0;
    virtual bool isFinished() const { return false; }
};

// NEURON-X engine as a first-class AXON generator.
class SynthInstrument final : public Instrument {
public:
    SynthInstrument();
    void prepare(double sampleRate, int maxBlock) override;
    void reset() override;
    void noteOn(int pitch, float velocity) override;
    void noteOff(int pitch) override;
    void allNotesOff() override;
    void render(float* l, float* r, int n) override;
    const char* typeName() const override { return "NEURON-X"; }
    void loadPreset(int index);
    int presetIndex() const { return presetIndex_; }
    void setParams(const neuronx::SynthParams& p) { engine_.setParams(p); }
    const neuronx::SynthParams& params() const { return engine_.params(); }

private:
    neuronx::SynthEngine engine_;
    int presetIndex_ = 0;
};

// Four-voice analog drum kit (kick / snare / clap / hat) on fixed keys.
class DrumInstrument final : public Instrument {
public:
    void prepare(double sampleRate, int maxBlock) override;
    void reset() override;
    void noteOn(int pitch, float velocity) override;
    void noteOff(int pitch) override {}
    void allNotesOff() override;
    void render(float* l, float* r, int n) override;
    const char* typeName() const override { return "AXON Drums"; }

private:
    struct Voice {
        bool active = false;
        int kind = 0;
        float velocity = 1.0f, phase = 0.0f, t = 0.0f;
        float env = 0.0f, pitchEnv = 0.0f;
        Svf hp {};
        DelayLine shortLine {};
        float shortRead = 0.0f;
    };
    std::array<Voice, 8> voices_ {};
    FastRng rng_ {};
    double sr_ = 48000.0;
};

// One-shot sampler with linear-interpolated pitch and equal-power pan.
class SamplerInstrument final : public Instrument {
public:
    void prepare(double sampleRate, int maxBlock) override;
    void reset() override;
    void noteOn(int pitch, float velocity) override;
    void noteOff(int pitch) override {}
    void allNotesOff() override;
    void render(float* l, float* r, int n) override;
    const char* typeName() const override { return "Sampler"; }
    bool loadWav(const std::string& path, std::string& error);
    void setRootNote(int note) { rootNote_ = note; }
    bool loaded() const { return !frames_.empty(); }
    const std::string& path() const { return path_; }

private:
    std::vector<float> frames_;   // mono
    std::string path_;
    int rootNote_ = 60;
    double sr_ = 48000.0;
    double srcRate_ = 44100.0;
    struct Play { bool active = false; int pitch = 0; double pos = 0.0; float vel = 1.0f; };
    std::array<Play, 8> plays_ {};
};

// ------------------------------------------------------------------ effects ---

// Stereo insert chain. Each slot is one FxKind; params map to a/b/c/d:
//   Filter : a=cutoff 0..1 (exp 20 Hz..18 kHz), b=resonance, c=mode(0 LP,1 HP,2 BP)
//   Drive  : a=drive, b=tone, c=mix
//   Chorus : a=rate, b=depth, c=mix
//   Delay  : a=time (0..1 -> 20..900 ms), b=feedback, c=mix, d=ping-pong
//   Reverb : a=size, b=damp, c=mix
//   Comp   : a=threshold, b=ratio, c=attack, d=release
class FxChain {
public:
    void prepare(double sampleRate, int maxBlock);
    void reset();
    void setSlot(int slot, FxKind kind, const FxParams& p);
    FxParams slotParams(int slot) const;
    void process(float* l, float* r, int n);

private:
    struct Slot {
        FxKind kind = FxKind::Filter;
        FxParams p {};
        Svf svfL {}, svfR {};
        DelayLine dlL {}, dlR {}, chorusL {}, chorusR {};
        AlgoReverb rev {};
        float chorusPhase = 0.0f, compEnv = 0.0f;
        Biquad eqL {}, eqR {};
        float lastCutoff = -1.0f, lastQ = -1.0f;
        float lastEQFreq = 0.0f, lastEQGain = 0.0f;
        // Phaser state (per-slot, thread-local to the audio thread via Slot)
        float phasel = 0.0f, phaserR = 0.0f;
        float phDelL = 0.0f, phDelR = 0.0f;
    };
    std::array<Slot, kMaxFxSlots> slots_ {};
    double sr_ = 48000.0;
    FastRng rng_ {};
    // Pre-allocated scratch for wet/dry crossfade. Avoids heap allocation in
    // the audio callback (RT-safe). Sized to kMaxBlockSize; Engine caps every
    // process() block at kMaxBlockSize, so n never exceeds this capacity.
    std::array<float, kMaxBlockSize> dryL_ {};
    std::array<float, kMaxBlockSize> dryR_ {};
};

// --------------------------------------------------------------- channels ---

struct ChannelState {
    std::string name {"Channel"};
    InstKind kind = InstKind::Synth;
    std::atomic<ChannelMode> mode { ChannelMode::Steps };   // audio-read (step trigger)
    std::atomic<int> basePitch { 36 };                      // audio-read (note pitch)
    std::atomic<float> gain { 0.8f };                       // audio-read (mix gain)
    std::atomic<float> pan { 0.0f };                        // audio-read (pan)
    std::atomic<bool> mute { false };                       // audio-read
    std::atomic<bool> solo { false };                       // audio-read (solo override)
    bool isDrumKit = false;                                 // bookkeeping only
    std::string vstPath;                                    // bookkeeping only
    std::array<FxParams, kMaxFxSlots> fx {};                // bookkeeping only

    // Custom copy ops: std::atomic members are non-copyable. UI thread copies
    // whole ChannelState objects wholesale (engine.channel(i) = cs2[i]); the
    // audio thread only reads the atomic scalars, so store()/load() gives a
    // race-free, well-defined handoff per field.
    ChannelState() = default;
    ChannelState(const ChannelState& o) {
        *this = o;
    }
    ChannelState& operator=(const ChannelState& o) {
        if (this == &o) return *this;
        name = o.name;
        kind = o.kind;
        mode.store(o.mode.load(std::memory_order_relaxed), std::memory_order_relaxed);
        basePitch.store(o.basePitch.load(std::memory_order_relaxed), std::memory_order_relaxed);
        gain.store(o.gain.load(std::memory_order_relaxed), std::memory_order_relaxed);
        pan.store(o.pan.load(std::memory_order_relaxed), std::memory_order_relaxed);
        mute.store(o.mute.load(std::memory_order_relaxed), std::memory_order_relaxed);
        solo.store(o.solo.load(std::memory_order_relaxed), std::memory_order_relaxed);
        isDrumKit = o.isDrumKit;
        vstPath = o.vstPath;
        fx = o.fx;
        return *this;
    }
};

// ---------------------------------------------------------------- playback ---

struct MidiEventOut {
    int sampleOffset = 0;
    uint8_t status = 0x90;   // note on/off, CC
    uint8_t data1 = 60;
    uint8_t data2 = 100;
};

class Engine {
public:
    Engine();
    ~Engine();

    void prepare(double sampleRate, int maxBlock);
    void setSampleRate(double sr) { sampleRate_ = sr; }
    double sampleRate() const { return sampleRate_; }

    // --- transport ---
    void play();
    void stop();
    void setPosition(double beats);
    bool isPlaying() const { return playing_.load(std::memory_order_relaxed); }
    double positionBeats() const { return playheadBeats_.load(std::memory_order_relaxed); }
    void setLoop(bool on, int barsStart, int barsEnd);
    void toggleRecord(bool on) { recording_.store(on); }
    bool recording() const { return recording_.load(); }

    // --- song / snapshot ---
    void publish(std::shared_ptr<Snapshot> snap) {
        auto old = snapshotOwner_;
        snapshotOwner_ = std::move(snap);
        snapshotPtr_.store(snapshotOwner_.get(), std::memory_order_release);
        if (old) retireSnapshot(std::move(old));   // F7: alte Snapshot nicht im RT-Thread zerstören
        drainRetired();
    }
    const Snapshot* snapshot() const {
        return snapshotPtr_.load(std::memory_order_acquire);
    }
    void setBpm(double bpm);   // convenience: clone + bump tempo

    // --- channels ---
    int channelCount() const { return channelCount_.load(std::memory_order_relaxed); }
    void setChannelCount(int n);
    ChannelState& channel(int i) { return channels_[(size_t) i]; }
    const ChannelState& channel(int i) const { return channels_[(size_t) i]; }

    void loadSynth(int ch, int preset);
    void loadDrums(int ch);
    bool loadSampler(int ch, const std::string& wavPath, std::string& err);
    void setChannelInstrument(int ch, std::shared_ptr<Instrument> inst);
    Instrument* instrument(int ch) const;
    void setFx(int ch, int slot, FxKind kind, const FxParams& p);
    FxChain* fxChain(int ch) const;

    // --- events for VST channels / recording (UI thread polls) ---
    void setMasterGain(float g) { masterGain_.store(clampf(g, 0.0f, 2.0f)); }
    float masterGain() const { return masterGain_.load(); }

    Meter& masterMeter() { return masterMeter_; }
    Meter& channelMeter(int ch) { return channelMeters_[(size_t) ch]; }
    float cpuLoad() const { return cpuLoad_.load(std::memory_order_relaxed); }

    // Audio thread entry point. Adds nothing: writes absolute output.
    void process(float* outL, float* outR, int numSamples);

    // Offline render of the whole song to interleaved stereo (for WAV export).
    // Returns number of frames rendered.
    std::vector<float> renderOffline(double seconds, bool fromStart = true);

    // Live MIDI input (from ALSA sequencer / keyboard) — queued to audio thread.
    void queueMidi(int channel, const MidiEventOut& ev);

    // Live keyboard preview: thread-safe, applied on the audio thread at the
    // next control block. This is how the UI plays notes without touching
    // instrument state from the GUI thread.
    void queueLiveNote(int ch, int pitch, bool noteOn, float velocity = 0.9f);

    // Snapshot of the most recent VST-bound MIDI (UI/host thread reads).
    struct CapturedMidi { uint64_t frame; MidiEventOut ev; };
    std::vector<CapturedMidi> takeMidiCapture();

    double stepSamples() const;   // samples per 16th at current bpm

private:
    void renderControlBlock(float* l, float* r, int n);
    void triggerChannel(int ch, const Snapshot& s, const PatternData& pat, int step, int sampleOffset);
    void releaseChannel(int ch, int pitch);
    void holdNote(int ch, int pitch, int64_t offAtSample);
    // F7: deferred destruction (aufgerufen vom UI/non-RT-Thread).
    void retireSnapshot(std::shared_ptr<const Snapshot> snap);
    void retireInstrument(std::shared_ptr<Instrument> inst);
    void retireFxChain(std::shared_ptr<FxChain> fx);
    void drainRetired();   // gibt Objekte frei, deren Epoche hinter der Audio-Epoche liegt

    std::atomic<const Snapshot*> snapshotPtr_ { nullptr };
    std::shared_ptr<const Snapshot> snapshotOwner_ {};   // UI-Thread hält Besitz (F7)
    std::atomic<bool> playing_ { false };

    std::atomic<double> playheadBeats_ { 0.0 };
    std::atomic<bool> recording_ { false };
    std::atomic<float> masterGain_ { 0.85f };
    std::atomic<float> cpuLoad_ { 0.0f };

    std::atomic<int> channelCount_ { 8 };
    std::array<ChannelState, kMaxChannels> channels_ {};
    std::array<std::atomic<Instrument*>, kMaxChannels> instruments_ {};   // RT liest Roh-Zeiger (lock-free)
    std::array<std::atomic<FxChain*>, kMaxChannels> fx_ {};               // RT liest Roh-Zeiger (lock-free)
    std::array<std::shared_ptr<Instrument>, kMaxChannels> instrumentOwners_ {}; // Besitz (UI-Thread, keine RT-Zerstörung)
    std::array<std::shared_ptr<FxChain>, kMaxChannels> fxOwners_ {};      // Besitz (UI-Thread)
    std::atomic<uint64_t> gcEpoch_ { 0 };                                 // Audio-Block-Epoche (F7)
    // Zurückgegebene Objekte: Zerstörung auf nicht-RT-Thread verschoben.
    std::vector<std::pair<uint64_t, std::shared_ptr<const Snapshot>>> retiredSnapshots_ {};
    std::vector<std::pair<uint64_t, std::shared_ptr<Instrument>>> retiredInstruments_ {};
    std::vector<std::pair<uint64_t, std::shared_ptr<FxChain>>> retiredFxChains_ {};
    std::array<Meter, kMaxChannels> channelMeters_ {};
    Meter masterMeter_ {};

    // playback bookkeeping (audio thread only)
    double sampleRate_ = 48000.0;
    int maxBlock_ = 512;
    std::atomic<bool> prepared_ { false };
    int64_t sampleClock_ = 0;
    double loopStartStep_ = 0.0, loopLengthSteps_ = 64.0;
    bool loopOn_ = false;
    int64_t nextStepSample_ = 0;
    int currentStep_ = 0;
    int lastPattern_ = -1;
    struct Held { int ch; int pitch; int64_t offAtSample; };
    static constexpr int kHeldCap = 256;       // hard cap: no RT reallocation
    std::array<Held, kHeldCap> held_{};
    uint32_t heldCount_ = 0;    // active held notes
    uint32_t heldOverflow_ = 0; // notes dropped when the cap is exceeded
    std::array<float, kMaxBlockSize> tmpL_ {}, tmpR_ {};

    // MIDI capture ring (SPSC)
    static constexpr int kMidiCap = 256;
    std::array<CapturedMidi, kMidiCap> midiCap_ {};
    std::atomic<uint32_t> midiWrite_ { 0 }, midiRead_ { 0 };

    struct LiveNote { int16_t ch; uint8_t pitch; uint8_t on; float vel; };
    static constexpr int kLiveCap = 512;
    std::array<LiveNote, kLiveCap> liveNotes_ {};
    std::atomic<uint32_t> liveWrite_ { 0 }, liveRead_ { 0 };
};

// ------------------------------------------------------------------ helpers ---

std::unique_ptr<Snapshot> makeDefaultSong(int& outChannels);
double midiToFreq(double note);
int midiNoteFromName(const std::string& s);

// WAV I/O (own implementation, no libsndfile)
bool writeWavFloat(const std::string& path, const float* interleaved, int frames,
                   int channels, int sampleRate, std::string& err);
bool readWavMono(const std::string& path, std::vector<float>& out, int& sampleRate, std::string& err);

} // namespace axon
