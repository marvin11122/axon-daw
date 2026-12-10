#pragma once
// AXON — DSP primitives.
// Everything in this file is allocation-free after prepare() and safe to call
// from the audio thread. No dependency on any framework.

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace axon {

inline constexpr double kPi  = 3.14159265358979323846;
inline constexpr double kTwoPi = 6.28318530717958647692;

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

inline float dbToGain(float db) { return std::pow(10.0f, db * 0.05f); }
inline float gainToDb(float g) { return 20.0f * std::log10(std::max(g, 1.0e-9f)); }

// ---------------------------------------------------------------- helpers ---

struct FastRng {
    uint32_t s = 0x9E3779B9u;
    inline uint32_t next() {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        return s;
    }
    inline float bipolar() { return (float) (int32_t) next() * (1.0f / 2147483648.0f); }
    inline float unipolar() { return (float) next() * (1.0f / 4294967296.0f); }
};

// Smoothed value with one-pole ramp (per-sample), used for gains/params.
struct SmoothedValue {
    float current = 0.0f, target = 0.0f, coeff = 0.01f;
    void prepare(double sr, float ms) {
        coeff = 1.0f - std::exp(-1.0f / (float) (sr * ms * 0.001f));
    }
    void setTarget(float v) { target = v; }
    void snap(float v) { current = target = v; }
    inline float next() {
        current += (target - current) * coeff;
        return current;
    }
};

// ------------------------------------------------------------- oscillators ---

enum Wave { WAVE_SINE = 0, WAVE_TRI = 1, WAVE_SAW = 2, WAVE_SQUARE = 3 };

// PolyBLEP band-limited saw/square. phase in [0,1).
inline float polyBlep(float t, float dt) {
    if (t < dt) { t /= dt; return t + t - t * t - 1.0f; }
    if (t > 1.0f - dt) { t = (t - 1.0f) / dt; return t * t + t + t + 1.0f; }
    return 0.0f;
}

inline float oscSample(int wave, float phase, float dt) {
    switch (wave) {
        case WAVE_SINE:   return std::sin((float) kTwoPi * phase);
        case WAVE_TRI: {
            float t = phase < 0.5f ? phase * 2.0f : 2.0f - phase * 2.0f;
            return t * 2.0f - 1.0f;
        }
        case WAVE_SAW: {
            float v = phase * 2.0f - 1.0f;
            v -= polyBlep(phase, dt);
            return v;
        }
        case WAVE_SQUARE: {
            float v = phase < 0.5f ? 1.0f : -1.0f;
            v += polyBlep(phase, dt);
            v -= polyBlep(phase < 0.5f ? phase + 0.5f : phase - 0.5f, dt);
            return v;
        }
        default: return 0.0f;
    }
}

// ---------------------------------------------------------------- filters ---

// Topology-preserving state variable filter (Zavalishin / Simper). Stable on
// modulation, cheap: one tanh-free 2-pole, outputs LP/BP/HP simultaneously.
struct Svf {
    float ic1 = 0.0f, ic2 = 0.0f;
    float g = 0.0f, k = 1.0f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;

    void setCutoff(double sr, float hz, float q) {
        hz = clampf(hz, 15.0f, (float) sr * 0.48f);
        const float wd = (float) kTwoPi * hz;
        const float t  = std::tan(wd / (float) (2.0 * sr));
        g  = t / (1.0f + t);
        k  = 1.0f / clampf(q, 0.30f, 24.0f);
        a1 = 1.0f / (1.0f + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }
    inline void tick(float x, float& lp, float& bp, float& hp) {
        const float v3 = x - ic2;
        const float v1 = a1 * ic1 + a2 * v3;
        const float v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.0f * v1 - ic1;
        ic2 = 2.0f * v2 - ic2;
        lp = v2;
        bp = v1;
        hp = x - k * v1 - v2;
    }
    void reset() { ic1 = ic2 = 0.0f; }
};

// Direct-form-I biquad for fixed EQ / shelving.
struct Biquad {
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float x1 = 0, x2 = 0, y1 = 0, y2 = 0;

    static Biquad peaking(double sr, float hz, float q, float gainDb) {
        Biquad b;
        const float A  = std::pow(10.0f, gainDb / 40.0f);
        const float w0 = (float) (kTwoPi * hz / sr);
        const float cw = std::cos(w0), sw = std::sin(w0);
        const float alpha = sw / (2.0f * clampf(q, 0.1f, 20.0f));
        const float a0 = 1 + alpha / A;
        b.b0 = (1 + alpha * A) / a0;
        b.b1 = (-2 * cw) / a0;
        b.b2 = (1 - alpha * A) / a0;
        b.a1 = (-2 * cw) / a0;
        b.a2 = (1 - alpha / A) / a0;
        return b;
    }
    static Biquad highShelf(double sr, float hz, float gainDb) {
        Biquad b;
        const float A  = std::pow(10.0f, gainDb / 40.0f);
        const float w0 = (float) (kTwoPi * hz / sr);
        const float cw = std::cos(w0), sw = std::sin(w0);
        const float alpha = sw / 2.0f * std::sqrt(2.0f);
        const float twoSqrtAalpha = 2.0f * std::sqrt(A) * alpha;
        const float a0 = (A + 1) - (A - 1) * cw + twoSqrtAalpha;
        b.b0 = (A * ((A + 1) + (A - 1) * cw + twoSqrtAalpha)) / a0;
        b.b1 = (-2 * A * ((A - 1) + (A + 1) * cw)) / a0;
        b.b2 = (A * ((A + 1) + (A - 1) * cw - twoSqrtAalpha)) / a0;
        b.a1 = (2 * ((A - 1) - (A + 1) * cw)) / a0;
        b.a2 = ((A + 1) - (A - 1) * cw - twoSqrtAalpha) / a0;
        return b;
    }
    static Biquad lowShelf(double sr, float hz, float gainDb) {
        Biquad b;
        const float A  = std::pow(10.0f, gainDb / 40.0f);
        const float w0 = (float) (kTwoPi * hz / sr);
        const float cw = std::cos(w0), sw = std::sin(w0);
        const float alpha = sw / 2.0f * std::sqrt(2.0f);
        const float twoSqrtAalpha = 2.0f * std::sqrt(A) * alpha;
        const float a0 = (A + 1) + (A - 1) * cw + twoSqrtAalpha;
        b.b0 = (A * ((A + 1) - (A - 1) * cw + twoSqrtAalpha)) / a0;
        b.b1 = (2 * A * ((A - 1) - (A + 1) * cw)) / a0;
        b.b2 = (A * ((A + 1) - (A - 1) * cw - twoSqrtAalpha)) / a0;
        b.a1 = (-2 * ((A - 1) + (A + 1) * cw)) / a0;
        b.a2 = ((A + 1) + (A - 1) * cw - twoSqrtAalpha) / a0;
        return b;
    }
    inline float tick(float x) {
        const float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1; x1 = x;
        y2 = y1; y1 = y;
        return y;
    }
    void reset() { x1 = x2 = y1 = y2 = 0; }
};

// --------------------------------------------------------------- envelopes ---

// Analog-style ADSR with exponential segments, sample accurate, click-free.
struct Adsr {
    enum Stage { Idle, Attack, Decay, Sustain, Release };
    Stage stage = Idle;
    float level = 0.0f, out = 0.0f;
    float attack = 0.01f, decay = 0.2f, sustain = 0.7f, release = 0.3f;
    float aCoef = 0.0f, dCoef = 0.0f, rCoef = 0.0f;
    double sr = 48000.0;

    void prepare(double sampleRate) { sr = sampleRate; set(attack, decay, sustain, release); }
    void set(float a, float d, float s, float r) {
        attack = std::max(a, 0.0005f);
        decay  = std::max(d, 0.0005f);
        sustain = clampf(s, 0.0f, 1.0f);
        release = std::max(r, 0.0005f);
        // 1 - exp(-1/(t*sr)) => ~63% after t seconds.
        aCoef = 1.0f - std::exp(-1.0f / (float) (attack * sr));
        dCoef = 1.0f - std::exp(-1.0f / (float) (decay * sr));
        rCoef = 1.0f - std::exp(-1.0f / (float) (release * sr));
    }
    void noteOn() { stage = Attack; }
    void noteOff() { if (stage != Idle) stage = Release; }
    void kill() { stage = Idle; level = 0.0f; }
    inline float tick() {
        switch (stage) {
            case Attack:
                level += (1.0f - level) * aCoef;
                if (level >= 0.999f) { level = 1.0f; stage = Decay; }
                break;
            case Decay:
                level += (sustain - level) * dCoef;
                if (std::abs(level - sustain) < 0.0005f) { level = sustain; stage = Sustain; }
                break;
            case Sustain:
                level = sustain;
                break;
            case Release:
                level -= level * rCoef;
                if (level < 0.0002f) { level = 0.0f; stage = Idle; }
                break;
            case Idle:
            default:
                level = 0.0f;
                break;
        }
        out = level;
        return out;
    }
    bool active() const { return stage != Idle; }
};

// ------------------------------------------------------------- delay lines ---

struct DelayLine {
    std::vector<float> buf;
    size_t write = 0;
    void prepare(int samples) { buf.assign((size_t) std::max(samples, 4), 0.0f); write = 0; }
    void clear() { std::fill(buf.begin(), buf.end(), 0.0f); write = 0; }
    inline void push(float x) {
        buf[write] = x;
        if (++write >= buf.size()) write = 0;
    }
    inline float readFrac(float delaySamples) const {
        delaySamples = clampf(delaySamples, 1.0f, (float) buf.size() - 2.0f);
        float readPos = (float) write - delaySamples;
        while (readPos < 0.0f) readPos += (float) buf.size();
        const size_t i0 = (size_t) readPos;
        const float frac = readPos - (float) i0;
        const size_t i1 = (i0 + 1) % buf.size();
        return buf[i0] + (buf[i1] - buf[i0]) * frac;
    }
};

// --------------------------------------------------------------- effects ---

// Schroeder/Freeverb-style stereo reverb: 4 damped combs + 2 allpasses per
// side, with a small L/R offset for width. Cheap, stable, no allocations.
struct AlgoReverb {
    struct Comb {
        DelayLine dl;
        float lp = 0.0f;
        inline float tick(float in, float feedback, float damp) {
            const float out = dl.readFrac((float) dl.buf.size() - 1.0f);
            lp = out * (1.0f - damp) + lp * damp;
            dl.push(in + lp * feedback);
            return out;
        }
    };
    std::array<Comb, 4> combL {}, combR {};
    DelayLine apL[2], apR[2];
    float feedback = 0.84f, damp = 0.25f;
    double sr = 48000.0;

    void prepare(double sampleRate, float size, float damping) {
        sr = sampleRate;
        const float s = (float) (sampleRate / 44100.0) * (0.7f + 0.6f * clampf(size, 0.0f, 1.0f));
        static const int base[4] = { 1116, 1188, 1277, 1356 };
        static const int apb[2]  = { 556, 441 };
        for (int i = 0; i < 4; ++i) {
            combL[(size_t) i].dl.prepare((int) (base[i] * s));
            combR[(size_t) i].dl.prepare((int) (base[i] * s) + 23);
        }
        for (int i = 0; i < 2; ++i) {
            apL[i].prepare((int) (apb[i] * s));
            apR[i].prepare((int) (apb[i] * s) + 17);
        }
        feedback = 0.70f + 0.28f * clampf(size, 0.0f, 1.0f);
        damp = clampf(damping, 0.0f, 0.95f) * 0.5f;
    }
    void clear() {
        for (auto& c : combL) { c.dl.clear(); c.lp = 0; }
        for (auto& c : combR) { c.dl.clear(); c.lp = 0; }
        for (auto& a : apL) a.clear();
        for (auto& a : apR) a.clear();
    }
    inline void tick(float in, float& outL, float& outR) {
        const float x = in * 0.18f;
        float l = 0.0f, r = 0.0f;
        for (int i = 0; i < 4; ++i) {
            l += combL[(size_t) i].tick(x, feedback, damp);
            r += combR[(size_t) i].tick(x, feedback, damp);
        }
        for (int i = 0; i < 2; ++i) {
            auto allpass = [](DelayLine& dl, float v) {
                const float d = dl.readFrac((float) dl.buf.size() - 1.0f);
                dl.push(v + d * 0.5f);
                return d - v;
            };
            l = allpass(apL[i], l);
            r = allpass(apR[i], r);
        }
        outL = l;
        outR = r;
    }
};

// --------------------------------------------------------------- analysis ---

// Peak + RMS meter with decay, for UI (written by audio thread, read by UI).
struct Meter {
    std::atomic<float> peak { 0.0f };
    std::atomic<float> rms  { 0.0f };
    float p = 0.0f, r = 0.0f, sum = 0.0f;
    int n = 0;
    void push(float l, float rIn) {
        const float v = std::max(std::abs(l), std::abs(rIn));
        p = std::max(p * 0.9995f, v);
        sum += v * v;
        if (++n >= 128) {
            r = std::sqrt(sum / (float) n);
            sum = 0.0f; n = 0;
            peak.store(p, std::memory_order_relaxed);
            rms.store(r, std::memory_order_relaxed);
        }
    }
};

} // namespace axon
