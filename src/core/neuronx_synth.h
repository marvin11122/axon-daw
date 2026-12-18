#pragma once
// NEURON-X native DSP core: faithful C++ port of the web synth
// (src/audioEngine.ts + src/presets.ts in the parent web project).
// Pure C++17, no JUCE / no Web Audio dependencies, so it can be
// unit-tested standalone (see Tests/SynthCoreTest.cpp).
//
// Signal flow per voice (same as the web engine):
//   osc1 / osc2 / noise -> osc gains -> amp ADSR -> biquad filter -> master bus
// Filter has its own ADSR that sweeps the cutoff around the base cutoff.
// A per-voice LFO modulates pitch (cents), cutoff (Hz) or amplitude
// (added to the envelope gain), exactly like the Web Audio connections.
//
// Master bus (same as web): dry + distortion wet/dry + mono delay wet
//   + cross-feedback stereo reverb delays (35 ms / 48 ms, wet summed)
//   -> master volume.

#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace neuronx {

// Waveform order used everywhere (UI panels list them in this order):
//   0 = sine, 1 = triangle, 2 = sawtooth, 3 = square, 4 = sine FM, 5 = hard-sync
inline constexpr int kWaveSine = 0;
inline constexpr int kWaveTriangle = 1;
inline constexpr int kWaveSaw = 2;
inline constexpr int kWaveSquare = 3;
inline constexpr int kWaveSineFM = 4;     // FM saw/square carrier + modulator
inline constexpr int kWaveHardSync = 5;   // hard-sync saw carrier

// Filter types: 0 = lowpass, 1 = highpass, 2 = bandpass (Web Audio BiquadFilterType)
inline constexpr int kFilterLowpass = 0;
inline constexpr int kFilterHighpass = 1;
inline constexpr int kFilterBandpass = 2;

// LFO targets: 0 = none, 1 = pitch, 2 = cutoff, 3 = amplitude
inline constexpr int kLfoNone = 0;
inline constexpr int kLfoPitch = 1;
inline constexpr int kLfoCutoff = 2;
inline constexpr int kLfoAmplitude = 3;

inline constexpr double kPi = 3.14159265358979323846;

struct SynthParams {
    // Oscillator 1 / 2
    int   osc1Wave = kWaveSaw;
    float osc1Semi = 0.0f;      // -24..24 semitones
    float osc1Detune = -5.0f;   // -50..50 cents (panel range)
    float osc1Level = 0.7f;     // 0..1
    bool  osc1On = true;

    int   osc2Wave = kWaveSaw;
    float osc2Semi = 12.0f;
    float osc2Detune = 12.0f;
    float osc2Level = 0.5f;
    bool  osc2On = true;

    float noiseLevel = 0.1f;    // 0..1 (gain in engine: level * 0.15)

    // Amplifier ADSR (seconds / 0..1)
    float ampAttack = 0.05f, ampDecay = 0.25f, ampSustain = 0.7f, ampRelease = 0.35f;

    // Filter + filter-sweep ADSR
    int   filterType = kFilterLowpass;
    float cutoff = 1400.0f;       // Hz, 20..15000
    float resonanceQ = 2.5f;      // 0.1..20
    float filterEnvFollow = 4000.0f; // Hz added at envelope peak, -10000..10000
    float filtAttack = 0.1f, filtDecay = 0.3f, filtSustain = 0.4f, filtRelease = 0.4f;

    // LFO
    bool  lfoOn = true;
    int   lfoWave = kWaveSine;
    float lfoRate = 5.5f;         // Hz, 0.1..25
    float lfoDepth = 12.0f;       // 0..100 (cents for pitch, % otherwise)
    int   lfoTarget = kLfoPitch;

    // Distortion (soft-clipping waveshaper formula from the web engine)
    bool  distOn = false;
    float distDrive = 15.0f;      // 0..100 ("k" in the curve)
    float distMix = 0.1f;         // 0..1

    // FM / Hard Sync
    float osc1FMDepth = 0.0f;     // FM depth in cents for osc1
    float osc2FMDepth = 0.0f;     // FM depth in cents for osc2
    bool  osc1HardSync = false;   // hard-sync sync osc1 to osc2
    bool  osc2HardSync = false;   // hard-sync sync osc2 to osc1

    // Delay
    bool  delayOn = true;
    float delayTime = 0.35f;      // s, 0.05..1.5
    float delayFeedback = 0.4f;   // 0..0.95
    float delayMix = 0.25f;       // 0..1

    // Reverb (cross-feedback delay network, as in web)
    bool  revOn = true;
    float revDecay = 2.2f;        // s, 0.2..6
    float revMix = 0.3f;          // 0..1

    float masterVolume = 0.8f;    // 0..1
    int   octave = 0;             // -2..+2 from panel (-3..+3 in types.ts)
};

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

inline float clampFloat(float v, float lo, float hi) {
    return std::max(lo, std::min(hi, v));
}

inline int clampInt(int v, int lo, int hi) {
    return std::max(lo, std::min(hi, v));
}

// MIDI note -> frequency (A4 = 69 = 440 Hz)
inline float midiNoteToFreq(float note) {
    return 440.0f * std::pow(2.0f, (note - 69.0f) / 12.0f);
}

// Classic polyBLEP discontinuity correction (used for saw/square/triangle LFO).
inline float polyBlep(float t, float dt) {
    if (t < dt) {
        float u = t / dt;
        return u + u - u * u - 1.0f;
    }
    if (t > 1.0f - dt) {
        float u = (t - 1.0f) / dt;
        return u * u + u + u + 1.0f;
    }
    return 0.0f;
}

// One oscillator sample for a given phase in [0,1).
// Hard sync: carrier phase resets to modulator phase when phase wraps.
// FM: phase modulates the carrier frequency via instantaneous frequency.
// FM: freqMod = modulator phase (0..1); fmIndex = modulation index (0..1).
// Returns the carrier sample via phase modulation (equivalent to FM for a sine).
inline float oscSampleFM(float phase, float modPhase, float fmIndex) {
    const float dev = fmIndex * std::sin(6.283185307179586f * modPhase);
    return std::sin(6.283185307179586f * phase + dev);
}

// Hard sync: snap carrier phase to the modulator phase whenever the carrier
// crosses the modulator period (ratio). modPhase in [0,1), ratio in (0,1].
inline float oscSampleHardSync(float carrierPhase, float modPhase, float ratio) {
    const float modPeriod = std::min(1.0f, std::max(0.05f, ratio));
    float c = carrierPhase;
    if (c >= modPeriod) c = c - std::floor(c / modPeriod) * modPeriod;
    if (carrierPhase >= modPeriod) c = modPhase;
    return std::sin(6.283185307179586f * c);
}

inline float oscSample(int waveform, float phase, float dt, float freqMod = 0.0f, float fmIndex = 0.0f) {
    switch (waveform) {
        case kWaveSine:
            return std::sin(2.0f * static_cast<float>(kPi) * phase);
        case kWaveTriangle: {
            return phase < 0.5f ? (4.0f * phase - 1.0f) : (3.0f - 4.0f * phase);
        }
        case kWaveSquare: {
            float s = phase < 0.5f ? 1.0f : -1.0f;
            float t2 = phase + 0.5f;
            if (t2 >= 1.0f) t2 -= 1.0f;
            if (dt > 0.0f) s -= polyBlep(phase, dt);
            if (dt > 0.0f) s += polyBlep(t2, dt);
            return s;
        }
        case kWaveSaw:
        default: {
            float s = 2.0f * phase - 1.0f;
            if (dt > 0.0f) s -= polyBlep(phase, dt);
            return s;
        }
        case kWaveSineFM: {
            return oscSampleFM(phase, freqMod, fmIndex);
        }
        case kWaveHardSync: {
            return oscSampleHardSync(phase, freqMod, 0.5f);
        }
    }
}

// The exact distortion curve from audioEngine.ts updateDistortionCurve():
//   curve[i] = ((3 + k) * x * 20 * deg) / (PI + k * |x|), deg = PI/180
inline float distortionCurve(float x, float drive) {
    const float k = drive;
    const float deg = static_cast<float>(kPi) / 180.0f;
    return ((3.0f + k) * x * 20.0f * deg) / (static_cast<float>(kPi) + k * std::abs(x));
}

// ---------------------------------------------------------------------------
// Envelope: linear attack, exponential decay/release — mirroring the web
// engine's linearRampToValueAtTime / exponentialRampToValueAtTime behaviour.
// Normalised output 0..1 (1 = peak, sustain = sustain level).
// ---------------------------------------------------------------------------
struct AdsrEnvelope {
    enum Stage { Idle, Attack, Decay, Sustain, Release, Done };

    Stage stage = Idle;
    float value = 0.0f;
    float sustainLevel = 0.0f;
    double sampleRate = 48000.0;

    // Current segment bookkeeping
    float segStart = 0.0f;
    float segTarget = 0.0f;
    double segLength = 1.0;   // in samples
    double segPos = 0.0;
    double segMul = 1.0;      // per-sample multiplier (exponential segments)

    void prepare(double newSampleRate) { sampleRate = newSampleRate; }

    void reset() {
        stage = Idle;
        value = 0.0f;
        segPos = 0.0;
    }

    void noteOn(float attack, float decay, float sustain, float /*release*/) {
        sustainLevel = sustain;
        stage = Attack;
        segStart = 0.0f;
        segTarget = 1.0f;
        segLength = std::max(1.0, static_cast<double>(attack) * sampleRate);
        segPos = 0.0;
        value = 0.0f;
        (void)decay;
    }

    void noteOff(float release) {
        if (stage == Idle || stage == Done || stage == Release) return;
        stage = Release;
        segStart = std::max(value, 0.0001f);
        segTarget = 0.0001f;
        segLength = std::max(1.0, static_cast<double>(release) * sampleRate);
        segPos = 0.0;
        segMul = std::pow(static_cast<double>(segTarget) / static_cast<double>(segStart),
                          1.0 / segLength);
    }

    bool isDone() const { return stage == Done || stage == Idle; }

    float next(float decayTime) {
        switch (stage) {
            case Attack: {
                ++segPos;
                float t = static_cast<float>(segPos / segLength);
                if (t >= 1.0f) {
                    value = 1.0f;
                    enterDecay(decayTime);
                } else {
                    value = segStart + (segTarget - segStart) * t;
                }
                break;
            }
            case Decay: {
                if (segPos == 0.0) {
                    float target = std::max(sustainLevel, 0.0001f);
                    segMul = std::pow(static_cast<double>(target) /
                                          static_cast<double>(std::max(segStart, 0.0001f)),
                                      1.0 / segLength);
                }
                value = static_cast<float>(value * segMul);
                ++segPos;
                if (segPos >= segLength) {
                    value = sustainLevel;
                    stage = Sustain;
                }
                break;
            }
            case Sustain:
                value = sustainLevel;
                break;
            case Release: {
                value = static_cast<float>(value * segMul);
                ++segPos;
                if (segPos >= segLength) {
                    value = 0.0f;
                    stage = Done;
                }
                break;
            }
            case Idle:
            case Done:
                value = 0.0f;
                break;
        }
        return value;
    }

private:
    void enterDecay(float decayTime) {
        stage = Decay;
        segStart = 1.0f;
        segTarget = std::max(sustainLevel, 0.0001f);
        segLength = std::max(1.0, static_cast<double>(decayTime) * sampleRate);
        segPos = 0.0;
    }
};

// ---------------------------------------------------------------------------
// RBJ biquad coefficients (same family as Web Audio BiquadFilterNode).
// Bandpass = constant 0 dB peak gain, as in the Web Audio spec.
// ---------------------------------------------------------------------------
struct BiquadCoeffs {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;

    void compute(int type, float cutoffHz, float q, double sampleRate) {
        const float freq = clampFloat(cutoffHz, 20.0f,
                                      std::min(20000.0f, static_cast<float>(sampleRate) * 0.49f));
        const float qq = std::max(0.1f, q);
        const float w0 = 2.0f * static_cast<float>(kPi) * freq / static_cast<float>(sampleRate);
        const float cosW = std::cos(w0);
        const float sinW = std::sin(w0);
        const float alpha = sinW / (2.0f * qq);

        float nb0 = 1.0f, nb1 = 0.0f, nb2 = 0.0f, na0 = 1.0f, na1 = 0.0f, na2 = 0.0f;
        switch (type) {
            case kFilterHighpass:
                nb0 = (1.0f + cosW) * 0.5f;
                nb1 = -(1.0f + cosW);
                nb2 = (1.0f + cosW) * 0.5f;
                na0 = 1.0f + alpha;
                na1 = -2.0f * cosW;
                na2 = 1.0f - alpha;
                break;
            case kFilterBandpass: // constant 0 dB peak gain
                nb0 = alpha;
                nb1 = 0.0f;
                nb2 = -alpha;
                na0 = 1.0f + alpha;
                na1 = -2.0f * cosW;
                na2 = 1.0f - alpha;
                break;
            case kFilterLowpass:
            default:
                nb0 = (1.0f - cosW) * 0.5f;
                nb1 = 1.0f - cosW;
                nb2 = (1.0f - cosW) * 0.5f;
                na0 = 1.0f + alpha;
                na1 = -2.0f * cosW;
                na2 = 1.0f - alpha;
                break;
        }
        const float inv = 1.0f / na0;
        b0 = nb0 * inv; b1 = nb1 * inv; b2 = nb2 * inv;
        a1 = na1 * inv; a2 = na2 * inv;
    }
};

// ---------------------------------------------------------------------------
// The polyphonic synth engine (voices + master FX).
// ---------------------------------------------------------------------------
class SynthEngine {
public:
    static constexpr int kMaxVoices = 16;

    SynthEngine() { setParams(SynthParams{}); }

    void prepare(double sampleRate, int /*maxBlockSize*/) {
        sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
        for (auto& v : voices_) {
            v.ampEnv.prepare(sampleRate_);
            v.filtEnv.prepare(sampleRate_);
        }
        // FX buffers
        delayBuf_.assign(static_cast<size_t>(sampleRate_ * 2.0) + 16, 0.0f); // 2 s like web
        const size_t revSamples = static_cast<size_t>(sampleRate_ * 0.1) + 16;
        revL_.assign(revSamples, 0.0f);
        revR_.assign(revSamples, 0.0f);
        delayWrite_ = revLWrite_ = revRWrite_ = 0;
    }

    void setParams(const SynthParams& p) { params_ = p; }
    const SynthParams& params() const { return params_; }

    void noteOn(int midiNote, float velocity) {
        const int note = clampInt(midiNote, 0, 127);
        const float vel = clampFloat(velocity, 0.0f, 1.0f);

        // Retrigger same note: reuse its slot (web engine stops the old voice).
        Voice* voice = nullptr;
        for (auto& v : voices_) {
            if (v.active && v.note == note) { voice = &v; break; }
        }
        if (voice == nullptr) voice = findFreeVoice();
        if (voice == nullptr) return;

        voice->active = true;
        voice->releasing = false;
        voice->note = note;
        voice->velocity = vel;
        voice->ageSamples = 0;
        voice->phase1 = 0.0f;
        voice->phase2 = 0.0f;
        voice->lfoPhase = 0.0f;
        voice->filtX1 = voice->filtX2 = voice->filtY1 = voice->filtY2 = 0.0f;
        voice->coeffCountdown = 0; // force coeff recompute on first sample
        voice->lastPitchCents = 1e9f;
        // Deterministic per-voice noise (seeded by note + slot).
        voice->noiseState = 0x9E3779B9u ^ (static_cast<uint32_t>(note + 1) * 2654435761u)
                            ^ (static_cast<uint32_t>(voice - voices_.data()) * 40503u + 1u);
        if (voice->noiseState == 0) voice->noiseState = 0x1234567u;

        voice->ampEnv.noteOn(params_.ampAttack, params_.ampDecay,
                             params_.ampSustain, params_.ampRelease);
        voice->filtEnv.noteOn(params_.filtAttack, params_.filtDecay,
                              params_.filtSustain, params_.filtRelease);
    }

    void noteOff(int midiNote) {
        for (auto& v : voices_) {
            if (v.active && !v.releasing && v.note == midiNote) {
                v.releasing = true;
                v.ampEnv.noteOff(params_.ampRelease);
                v.filtEnv.noteOff(params_.filtRelease);
            }
        }
    }

    void panic() {
        for (auto& v : voices_) {
            if (v.active) {
                v.releasing = true;
                v.ampEnv.noteOff(0.01f);
                v.filtEnv.noteOff(0.01f);
            }
        }
    }

    void allNotesOff() { panic(); }

    int activeVoiceCount() const {
        int n = 0;
        for (const auto& v : voices_) if (v.active) ++n;
        return n;
    }

    bool isNoteActive(int midiNote) const {
        for (const auto& v : voices_) if (v.active && v.note == midiNote) return true;
        return false;
    }

    // Render `numSamples` mono-sum voices into stereo out (added to outL/outR).
    void render(float* outL, float* outR, int numSamples) {
        if (outL == nullptr || numSamples <= 0) return;
        if (rightIsSameAsLeft_) outR = outL;

        const float distWet = params_.distOn ? params_.distMix * 0.8f : 0.0f;
        const float distDry = params_.distOn ? (1.0f - params_.distMix * 0.5f) : 1.0f;
        const float delayWet = params_.delayOn ? params_.delayMix : 0.0f;
        const float revWet = params_.revOn ? params_.revMix : 0.0f;
        const float master = params_.masterVolume;

        // Web: feedbackCoeff = clamp(0.1 + decay/6 * 0.78, 0.1, 0.88)
        const float revFbL = clampFloat(0.1f + (params_.revDecay / 6.0f) * 0.78f, 0.1f, 0.88f);
        const float revFbR = revFbL - 0.05f;

        // Delay read offset (samples) for the current block.
        const int delaySamples = clampInt(
            static_cast<int>(params_.delayTime * sampleRate_), 1,
            static_cast<int>(delayBuf_.size()) - 1);
        const int revLSamples = std::max(1, static_cast<int>(0.035 * sampleRate_));
        const int revRSamples = std::max(1, static_cast<int>(0.048 * sampleRate_));

        for (int i = 0; i < numSamples; ++i) {
            float mono = 0.0f;
            for (auto& v : voices_) {
                if (!v.active) continue;
                mono += renderVoice(v);
                ++v.ageSamples;
                if (v.releasing && v.ampEnv.isDone() && v.filtEnv.isDone()) {
                    v.active = false;
                    v.ampEnv.reset();
                    v.filtEnv.reset();
                }
            }

            // --- Distortion (parallel wet/dry like the web routing) ---
            float bus = mono * distDry;
            if (params_.distOn && distWet > 0.0f) {
                bus += distortionCurve(mono, params_.distDrive) * distWet;
            }

            // --- Delay ---
            float delayOut = 0.0f;
            if (!delayBuf_.empty()) {
                const int readIdx = (delayWrite_ - delaySamples + static_cast<int>(delayBuf_.size()))
                                    % static_cast<int>(delayBuf_.size());
                delayOut = delayBuf_[static_cast<size_t>(readIdx)];
                delayBuf_[static_cast<size_t>(delayWrite_)] =
                    mono + delayOut * params_.delayFeedback;
                delayWrite_ = (delayWrite_ + 1) % static_cast<int>(delayBuf_.size());
            }

            // --- Reverb: cross-feedback delays, wet summed (web behaviour) ---
            float revSum = 0.0f;
            if (!revL_.empty() && !revR_.empty()) {
                const int readL = (revLWrite_ - revLSamples + static_cast<int>(revL_.size()))
                                  % static_cast<int>(revL_.size());
                const int readR = (revRWrite_ - revRSamples + static_cast<int>(revR_.size()))
                                  % static_cast<int>(revR_.size());
                const float dL = revL_[static_cast<size_t>(readL)];
                const float dR = revR_[static_cast<size_t>(readR)];
                revL_[static_cast<size_t>(revLWrite_)] = mono + dR * revFbR;
                revR_[static_cast<size_t>(revRWrite_)] = mono + dL * revFbL;
                revLWrite_ = (revLWrite_ + 1) % static_cast<int>(revL_.size());
                revRWrite_ = (revRWrite_ + 1) % static_cast<int>(revR_.size());
                revSum = dL + dR;
            }

            float sample = (bus + delayOut * delayWet + revSum * revWet) * master;
            if (!std::isfinite(sample)) sample = 0.0f;

            outL[i] += sample;
            if (outR != nullptr && outR != outL) outR[i] += sample;
            else if (outR == outL) { /* mono destination: already added once */ }
        }
    }

    void setMonoOutput(bool mono) { rightIsSameAsLeft_ = mono; }

private:
    struct Voice {
        bool active = false;
        bool releasing = false;
        int note = -1;
        float velocity = 0.8f;
        uint64_t ageSamples = 0;

        float phase1 = 0.0f, phase2 = 0.0f, lfoPhase = 0.0f;
        float modPhase1 = 0.0f, modPhase2 = 0.0f;   // FM/sync modulator phases (0..1)
        uint32_t noiseState = 0x1234567u;

        // Biquad (Direct Form I) state, mono per voice like the web engine
        float filtX1 = 0.0f, filtX2 = 0.0f, filtY1 = 0.0f, filtY2 = 0.0f;

        // Cached DSP state: recompute expensive trig only when needed.
        // coeffs are refreshed at control rate (every kCoeffStride samples)
        // or immediately when a cutoff-modulating param changes.
        BiquadCoeffs coeffs;
        int coeffCountdown = 0;
        float lastCutoffHz = -1.0f, lastQ = -1.0f;
        int lastFilterType = -1;

        // Per-voice oscillator frequencies (recomputed only on note/lfo/pitch change).
        float freq1 = 0.0f, freq2 = 0.0f;
        float lastPitchCents = 1e9f;

        AdsrEnvelope ampEnv;
        AdsrEnvelope filtEnv;
    };

    Voice* findFreeVoice() {
        for (auto& v : voices_) if (!v.active) return &v;
        // Steal a releasing voice first, then the oldest voice.
        Voice* best = nullptr;
        for (auto& v : voices_) {
            if (!v.active) continue;
            if (best == nullptr) { best = &v; continue; }
            const bool bestRel = best->releasing;
            if (v.releasing && !bestRel) best = &v;
            else if (v.releasing == bestRel && v.ageSamples > best->ageSamples) best = &v;
        }
        return best;
    }

    float nextNoise(Voice& v) {
        // xorshift32 white noise in [-1, 1)
        uint32_t x = v.noiseState;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        v.noiseState = x;
        return (static_cast<float>(x >> 8) / 16777216.0f) * 2.0f - 1.0f; // [-1, 1)
    }

    float renderVoice(Voice& v) {
        const SynthParams& p = params_;
        const float sr = static_cast<float>(sampleRate_);

        // Envelopes (filter env decay time must be passed each sample)
        const float ampNorm = v.ampEnv.next(p.ampDecay);
        const float filtNorm = v.filtEnv.next(p.filtDecay);

        // LFO (per voice, phase reset at noteOn like the web local LFO)
        float lfoVal = 0.0f;
        const float lfoDt = p.lfoRate / sr;
        if (p.lfoOn && p.lfoTarget != kLfoNone && p.lfoDepth > 0.0f) {
            lfoVal = oscSample(p.lfoWave, v.lfoPhase, lfoDt);
        }
        // Branchless phase advance (avoids repeated std::floor).
        v.lfoPhase += lfoDt;
        if (v.lfoPhase >= 1.0f) v.lfoPhase -= 1.0f;

        // Base frequency incl. web octave shift (-2..+2 buttons => *12 semitones)
        const float semitoneNote = static_cast<float>(v.note + clampInt(p.octave, -3, 3) * 12);
        const float baseFreq = midiNoteToFreq(semitoneNote);

        float pitchCents = 0.0f;
        if (p.lfoOn && p.lfoTarget == kLfoPitch) pitchCents = lfoVal * p.lfoDepth;

        // Web: peak gain = velocity * 0.45 to avoid clipping with many voices
        float ampGain = ampNorm * v.velocity * 0.45f;
        if (p.lfoOn && p.lfoTarget == kLfoAmplitude) {
            // Web connects the LFO gain node straight into envelopeGain.gain,
            // i.e. it is *added* to the envelope value.
            ampGain += lfoVal * (p.lfoDepth / 100.0f) * 0.7f;
            if (ampGain < 0.0f) ampGain = 0.0f;
        }

        float sum = 0.0f;

        // Frequencies are constant unless pitch modulation is active:
        // cache them and skip both pow() calls in the common case.
        if (pitchCents != v.lastPitchCents) {
            v.lastPitchCents = pitchCents;
            const float s1 = p.osc1Semi + p.osc1Detune / 100.0f + pitchCents / 100.0f;
            const float s2 = p.osc2Semi + p.osc2Detune / 100.0f + pitchCents / 100.0f;
            v.freq1 = clampFloat(baseFreq * std::pow(2.0f, s1 / 12.0f), 1.0f, sr * 0.45f);
            v.freq2 = clampFloat(baseFreq * std::pow(2.0f, s2 / 12.0f), 1.0f, sr * 0.45f);
        }
        if (p.osc1On && p.osc1Level > 0.0f) {
            const float dt = v.freq1 / sr;
            // FM/sync: modPhase advances at carrier rate; index from FM depth param.
            const float fmIndex1 = (p.osc1Wave == kWaveSineFM || p.osc1Wave == kWaveHardSync)
                ? (p.osc1FMDepth < 0.0f ? 0.0f : (p.osc1FMDepth > 100.0f ? 1.0f : p.osc1FMDepth / 100.0f)) : 0.0f;
            const float mod1 = (p.osc1Wave == kWaveSineFM || p.osc1Wave == kWaveHardSync)
                ? v.modPhase1 : 0.0f;
            sum += oscSample(p.osc1Wave, v.phase1, dt, mod1, fmIndex1) * p.osc1Level;
            v.phase1 += dt;
            if (v.phase1 >= 1.0f) v.phase1 -= 1.0f;
            if (p.osc1Wave == kWaveSineFM || p.osc1Wave == kWaveHardSync) {
                v.modPhase1 += dt;
                if (v.modPhase1 >= 1.0f) v.modPhase1 -= 1.0f;
            }
        }
        if (p.osc2On && p.osc2Level > 0.0f) {
            const float dt = v.freq2 / sr;
            const float fmIndex2 = (p.osc2Wave == kWaveSineFM || p.osc2Wave == kWaveHardSync)
                ? (p.osc2FMDepth < 0.0f ? 0.0f : (p.osc2FMDepth > 100.0f ? 1.0f : p.osc2FMDepth / 100.0f)) : 0.0f;
            const float mod2 = (p.osc2Wave == kWaveSineFM || p.osc2Wave == kWaveHardSync)
                ? v.modPhase2 : 0.0f;
            sum += oscSample(p.osc2Wave, v.phase2, dt, mod2, fmIndex2) * p.osc2Level;
            v.phase2 += dt;
            if (v.phase2 >= 1.0f) v.phase2 -= 1.0f;
            if (p.osc2Wave == kWaveSineFM || p.osc2Wave == kWaveHardSync) {
                v.modPhase2 += dt;
                if (v.modPhase2 >= 1.0f) v.modPhase2 -= 1.0f;
            }
        }
        if (p.noiseLevel > 0.0f) {
            sum += nextNoise(v) * p.noiseLevel * 0.15f; // web scales noise by 0.15
        }

        float x = sum * ampGain;

        // Filter cutoff: base + envFollow * filtEnv (+ LFO Hz for cutoff target)
        float cutoffHz = p.cutoff + p.filterEnvFollow * filtNorm;
        if (p.lfoOn && p.lfoTarget == kLfoCutoff) {
            cutoffHz += lfoVal * (p.lfoDepth / 100.0f) * 3500.0f;
        }
        cutoffHz = clampFloat(cutoffHz, 20.0f, 20000.0f);

        // Biquad coefficients: update at control rate, not sample rate.
        // cos/sin/div are ~50x more expensive than the biquad MAC itself.
        // With an active filter sweep, 48kHz -> 1.5kHz updates is inaudible.
        if (--v.coeffCountdown <= 0 ||
            p.filterType != v.lastFilterType ||
            std::abs(cutoffHz - v.lastCutoffHz) > 20.0f ||
            p.resonanceQ != v.lastQ) {
            v.coeffs.compute(p.filterType, cutoffHz, p.resonanceQ, sampleRate_);
            v.lastFilterType = p.filterType;
            v.lastCutoffHz = cutoffHz;
            v.lastQ = p.resonanceQ;
            v.coeffCountdown = 32; // ~1.5 kHz coefficient update rate
        }
        const BiquadCoeffs& c = v.coeffs;
        const float y = c.b0 * x + c.b1 * v.filtX1 + c.b2 * v.filtX2
                      - c.a1 * v.filtY1 - c.a2 * v.filtY2;
        v.filtX2 = v.filtX1; v.filtX1 = x;
        v.filtY2 = v.filtY1; v.filtY1 = y;
        return std::isfinite(y) ? y : 0.0f;
    }

    SynthParams params_;
    double sampleRate_ = 48000.0;
    bool rightIsSameAsLeft_ = false;

    std::array<Voice, kMaxVoices> voices_;

    std::vector<float> delayBuf_, revL_, revR_;
    int delayWrite_ = 0, revLWrite_ = 0, revRWrite_ = 0;
};

} // namespace neuronx
