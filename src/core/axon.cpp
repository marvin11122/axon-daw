// AXON — core implementation: instruments, effects, scheduler, WAV I/O.
#include "axon.h"

#include <cstdio>
#include <cstring>
#include <fstream>

namespace axon {

// ============================================================ SynthInstrument

SynthInstrument::SynthInstrument() {
    loadPreset(0);
}

void SynthInstrument::prepare(double sampleRate, int maxBlock) {
    engine_.prepare(sampleRate, maxBlock);
    engine_.setMonoOutput(false);
}

void SynthInstrument::reset() { engine_.panic(); }
void SynthInstrument::noteOn(int pitch, float velocity) { engine_.noteOn(pitch, velocity); }
void SynthInstrument::noteOff(int pitch) { engine_.noteOff(pitch); }
void SynthInstrument::allNotesOff() { engine_.panic(); }

void SynthInstrument::render(float* l, float* r, int n) {
    engine_.render(l, r, n);
}

void SynthInstrument::loadPreset(int index) {
    const auto& presets = neuronx::factoryPresets();
    if (presets.empty()) return;
    presetIndex_ = (int) clampd(index, 0, (double) presets.size() - 1);
    engine_.setParams(presets[(size_t) presetIndex_].params);
}

// ============================================================= DrumInstrument

namespace {
constexpr int kKick = 36, kSnare = 38, kClap = 39, kHat = 42, kOpenHat = 46, kTom = 45, kRim = 37;
int drumKindForPitch(int pitch) {
    switch (pitch) {
        case kKick: return 0;
        case kSnare: return 1;
        case kClap: return 2;
        case kHat: return 3;
        case kOpenHat: return 4;
        case kTom: return 5;
        case kRim: return 6;
        default: return pitch < 40 ? 0 : 3;
    }
}
} // namespace

void DrumInstrument::prepare(double sampleRate, int /*maxBlock*/) {
    sr_ = sampleRate;
    for (auto& v : voices_) {
        v.shortLine.prepare((int) (sampleRate * 0.05));
        v.hp.setCutoff(sampleRate, 6000.0f, 0.7f);
    }
    rng_.s = 0xC0FFEE11u;
}

void DrumInstrument::reset() { for (auto& v : voices_) v.active = false; }

void DrumInstrument::allNotesOff() { reset(); }

void DrumInstrument::noteOn(int pitch, float velocity) {
    const int kind = drumKindForPitch(pitch);
    Voice* slot = nullptr;
    for (auto& v : voices_) if (!v.active) { slot = &v; break; }
    if (slot == nullptr) slot = &voices_[(size_t) kind % voices_.size()];
    slot->active = true;
    slot->kind = kind;
    slot->velocity = velocity;
    slot->t = 0.0f;
    slot->phase = 0.0f;
    slot->env = 1.0f;
    slot->pitchEnv = 1.0f;
    slot->hp.reset();
    slot->shortLine.clear();
    slot->shortRead = 0.0f;
    switch (kind) {
        case 1: slot->hp.setCutoff(sr_, 1800.0f, 0.8f); break;
        case 3: slot->hp.setCutoff(sr_, 7800.0f, 1.1f); break;
        case 4: slot->hp.setCutoff(sr_, 7200.0f, 1.0f); break;
        default: slot->hp.setCutoff(sr_, 6000.0f, 0.7f); break;
    }
}

void DrumInstrument::render(float* l, float* r, int n) {
    const float sr = (float) sr_;
    for (int i = 0; i < n; ++i) {
        float mix = 0.0f;
        for (auto& v : voices_) {
            if (!v.active) continue;
            const float dt = 1.0f / sr;
            v.t += dt;
            float s = 0.0f;
            switch (v.kind) {
                case 0: { // kick: pitched sine sweep + click
                    const float f = 48.0f + 150.0f * std::exp(-v.t * 34.0f);
                    v.phase += f * dt;
                    if (v.phase >= 1.0f) v.phase -= 1.0f;
                    const float body = std::sin((float) kTwoPi * v.phase);
                    const float click = std::exp(-v.t * 420.0f) * rng_.bipolar() * 0.5f;
                    s = body * std::exp(-v.t * 6.2f) + click;
                    if (v.t > 0.75f) v.active = false;
                    break;
                }
                case 1: { // snare: tone + band-limited noise
                    v.phase += 186.0f * dt;
                    if (v.phase >= 1.0f) v.phase -= 1.0f;
                    const float tone = std::sin((float) kTwoPi * v.phase) * 0.55f;
                    const float noise = rng_.bipolar();
                    float lp, bp, hp;
                    v.hp.tick(noise, lp, bp, hp);
                    s = (tone + bp * 0.9f) * std::exp(-v.t * 15.0f);
                    if (v.t > 0.32f) v.active = false;
                    break;
                }
                case 2: { // clap: three noise bursts through a short comb
                    const float rate = 0.011f;
                    float burst = 0.0f;
                    for (int k = 0; k < 3; ++k) {
                        const float t0 = rate * (float) k;
                        if (v.t >= t0) burst += std::exp(-(v.t - t0) * 120.0f);
                    }
                    burst += std::exp(-std::max(0.0f, v.t - 0.033f) * 9.0f) * 0.6f;
                    v.shortLine.push(rng_.bipolar() * burst);
                    const float d = v.shortLine.readFrac(sr_ * 0.008f);
                    s = (burst * 0.5f + d * 0.6f) * (v.t < 0.5f ? 1.0f : 0.0f);
                    if (v.t > 0.5f) v.active = false;
                    break;
                }
                case 3: { // closed hat
                    float lp, bp, hp;
                    v.hp.tick(rng_.bipolar(), lp, bp, hp);
                    s = hp * std::exp(-v.t * 62.0f);
                    if (v.t > 0.14f) v.active = false;
                    break;
                }
                case 4: { // open hat
                    float lp, bp, hp;
                    v.hp.tick(rng_.bipolar(), lp, bp, hp);
                    s = hp * std::exp(-v.t * 6.5f);
                    if (v.t > 0.9f) v.active = false;
                    break;
                }
                case 5: { // tom
                    const float f = 120.0f + 70.0f * std::exp(-v.t * 18.0f);
                    v.phase += f * dt;
                    if (v.phase >= 1.0f) v.phase -= 1.0f;
                    s = std::sin((float) kTwoPi * v.phase) * std::exp(-v.t * 9.0f);
                    if (v.t > 0.45f) v.active = false;
                    break;
                }
                default: { // rim
                    v.phase += 1720.0f * dt;
                    if (v.phase >= 1.0f) v.phase -= 1.0f;
                    s = std::sin((float) kTwoPi * v.phase) * std::exp(-v.t * 55.0f);
                    if (v.t > 0.12f) v.active = false;
                    break;
                }
            }
            mix += s * v.velocity * 0.7f;
        }
        mix = std::tanh(mix * 1.2f);
        l[i] += mix;
        r[i] += mix;
    }
}

// ========================================================== SamplerInstrument

void SamplerInstrument::prepare(double sampleRate, int /*maxBlock*/) { sr_ = sampleRate; }
void SamplerInstrument::reset() { for (auto& p : plays_) p.active = false; }
void SamplerInstrument::allNotesOff() { reset(); }

bool SamplerInstrument::loadWav(const std::string& path, std::string& error) {
    std::vector<float> mono;
    int sr = 44100;
    if (!readWavMono(path, mono, sr, error)) return false;
    if (mono.empty()) { error = "wav has no frames"; return false; }
    frames_ = std::move(mono);
    path_ = path;
    srcRate_ = sr > 0 ? (double) sr : 44100.0;
    return true;
}

void SamplerInstrument::noteOn(int pitch, float velocity) {
    if (frames_.empty()) return;
    Play* slot = nullptr;
    for (auto& p : plays_) if (!p.active) { slot = &p; break; }
    if (slot == nullptr) slot = &plays_[0];
    slot->active = true;
    slot->pitch = pitch;
    slot->pos = 0.0;
    slot->vel = velocity;
}

void SamplerInstrument::render(float* l, float* r, int n) {
    if (frames_.empty()) return;
    for (auto& p : plays_) {
        if (!p.active) continue;
        const double semis = (double) (p.pitch - rootNote_);
        const double step = std::pow(2.0, semis / 12.0) * (srcRate_ / sr_);
        for (int i = 0; i < n; ++i) {
            const size_t i0 = (size_t) p.pos;
            if (i0 + 1 >= frames_.size()) { p.active = false; break; }
            const float frac = (float) (p.pos - (double) i0);
            const float s = frames_[i0] + (frames_[i0 + 1] - frames_[i0]) * frac;
            l[i] += s * p.vel;
            r[i] += s * p.vel;
            p.pos += step;
        }
    }
}

// ==================================================================== FxChain

void FxChain::prepare(double sampleRate, int /*maxBlock*/) {
    sr_ = sampleRate;
    for (auto& s : slots_) {
        s.svfL.setCutoff(sampleRate, 4000.0f, 0.8f);
        s.svfR.setCutoff(sampleRate, 4000.0f, 0.8f);
        s.dlL.prepare((int) (sampleRate * 1.2));
        s.dlR.prepare((int) (sampleRate * 1.2));
        s.chorusL.prepare((int) (sampleRate * 0.06));
        s.chorusR.prepare((int) (sampleRate * 0.06));
        s.rev.prepare(sampleRate, 0.6f, 0.3f);
        s.lastCutoff = -1.0f;
        s.lastQ = -1.0f;
    }
    rng_.s = 0x1BADB002u;
}

void FxChain::reset() {
    for (auto& s : slots_) {
        s.svfL.reset();
        s.svfR.reset();
        s.dlL.clear();
        s.dlR.clear();
        s.chorusL.clear();
        s.chorusR.clear();
        s.rev.clear();
        s.compEnv = 0.0f;
        s.chorusPhase = 0.0f;
        s.phasel = 0.0f; s.phaserR = 0.0f;
        s.phDelL = 0.0f; s.phDelR = 0.0f;
    }
}

void FxChain::setSlot(int slot, FxKind kind, const FxParams& p) {
    if (slot < 0 || slot >= kMaxFxSlots) return;
    auto& s = slots_[(size_t) slot];
    const bool kindChanged = (s.kind != kind);
    s.kind = kind;
    s.p = p;
    if (kindChanged) {
        s.svfL.reset();
        s.svfR.reset();
        s.dlL.clear();
        s.dlR.clear();
        s.rev.clear();
        s.compEnv = 0.0f;
        s.phasel = 0.0f; s.phaserR = 0.0f;
        s.phDelL = 0.0f; s.phDelR = 0.0f;
    }
}

FxParams FxChain::slotParams(int slot) const {
    if (slot < 0 || slot >= kMaxFxSlots) return {};
    return slots_[(size_t) slot].p;
}

void FxChain::process(float* l, float* r, int n) {
    // Process in kMaxBlockSize chunks so the dry scratch buffers stay
    // stack-allocated (RT-safe: no heap in the audio thread). Engine caps
    // blocks at kMaxBlockSize, but direct callers (e.g. unit tests) may pass
    // larger blocks; chunking keeps the scratch buffers in bounds either way.
    const int chunk = kMaxBlockSize;
    for (int offset = 0; offset < n; offset += chunk) {
        const int m = std::min(chunk, n - offset);
        float* ll = l + offset;
        float* rr = r + offset;
        for (auto& s : slots_) {
            if (!s.p.on) continue;
            switch (s.kind) {
                case FxKind::Filter: {
                    const float cutoff = 20.0f * std::pow(900.0f, clampf(s.p.a, 0.0f, 1.0f));
                    const float q = 0.4f + 9.0f * clampf(s.p.b, 0.0f, 1.0f);
                    if (std::abs(cutoff - s.lastCutoff) > 2.0f || std::abs(q - s.lastQ) > 0.01f) {
                        s.svfL.setCutoff(sr_, cutoff, q);
                        s.svfR.setCutoff(sr_, cutoff, q);
                        s.lastCutoff = cutoff;
                        s.lastQ = q;
                    }
                    const int mode = (int) (clampf(s.p.c, 0.0f, 1.0f) * 2.0f + 0.5f);
                    const float mix = clampf(s.p.mix, 0.0f, 1.0f);
                    float* dryL = dryL_.data();
                    float* dryR = dryR_.data();
                    for (int i = 0; i < m; ++i) { dryL[i] = ll[i]; dryR[i] = rr[i]; }
                    for (int i = 0; i < m; ++i) {
                        float lp, bp, hp;
                        s.svfL.tick(dryL[i], lp, bp, hp);
                        float yl = mode == 0 ? lp : (mode == 1 ? hp : bp);
                        s.svfR.tick(dryR[i], lp, bp, hp);
                        float yr = mode == 0 ? lp : (mode == 1 ? hp : bp);
                        ll[i] = dryL[i] * (1.0f - mix) + yl * mix;
                        rr[i] = dryR[i] * (1.0f - mix) + yr * mix;
                    }
                    break;
                }
                case FxKind::Drive: {
                    const float drive = 1.0f + 18.0f * clampf(s.p.a, 0.0f, 1.0f);
                    const float tone = clampf(s.p.b, 0.0f, 1.0f);
                    const float mix = clampf(s.p.c, 0.0f, 1.0f);
                    s.eqL = Biquad::highShelf(sr_, 3200.0f, (tone - 0.5f) * 18.0f);
                    s.eqR = Biquad::highShelf(sr_, 3200.0f, (tone - 0.5f) * 18.0f);
                    for (int i = 0; i < m; ++i) {
                        float xl = std::tanh(ll[i] * drive) * (1.0f / std::sqrt(drive));
                        float xr = std::tanh(rr[i] * drive) * (1.0f / std::sqrt(drive));
                        xl = s.eqL.tick(xl);
                        xr = s.eqR.tick(xr);
                        ll[i] += (xl - ll[i]) * mix;
                        rr[i] += (xr - rr[i]) * mix;
                    }
                    break;
                }
                case FxKind::Chorus: {
                    const float rateHz = 0.05f + 4.0f * clampf(s.p.a, 0.0f, 1.0f);
                    const float depth = 0.0006f + 0.004f * clampf(s.p.b, 0.0f, 1.0f);
                    const float mix = clampf(s.p.c, 0.0f, 1.0f);
                    const float inc = rateHz / (float) sr_;
                    for (int i = 0; i < m; ++i) {
                        s.chorusPhase += inc;
                        if (s.chorusPhase >= 1.0f) s.chorusPhase -= 1.0f;
                        const float lfo = std::sin((float) kTwoPi * s.chorusPhase);
                        s.chorusL.push(ll[i]);
                        s.chorusR.push(rr[i]);
                        const float dl = ((float) sr_ * 0.012f) * (1.0f + depth * lfo * 60.0f);
                        const float dr = ((float) sr_ * 0.014f) * (1.0f - depth * lfo * 60.0f);
                        const float wl = s.chorusL.readFrac(dl);
                        const float wr = s.chorusR.readFrac(dr);
                        ll[i] += (wl - ll[i]) * mix * 0.7f;
                        rr[i] += (wr - rr[i]) * mix * 0.7f;
                    }
                    break;
                }
                case FxKind::Delay: {
                    const float timeMs = 20.0f + 880.0f * clampf(s.p.a, 0.0f, 1.0f);
                    const float fb = clampf(s.p.b, 0.0f, 0.95f);
                    const float mix = clampf(s.p.c, 0.0f, 1.0f);
                    const bool pingpong = s.p.d > 0.5f;
                    const float dly = (float) sr_ * timeMs * 0.001f;
                    s.eqL = Biquad::lowShelf(sr_, 400.0f, -2.0f);
                    s.eqR = Biquad::lowShelf(sr_, 400.0f, -2.0f);
                    for (int i = 0; i < m; ++i) {
                        const float wl = s.dlL.readFrac(dly);
                        const float wr = s.dlR.readFrac(dly);
                        const float inL = ll[i], inR = rr[i];
                        if (pingpong) {
                            s.dlL.push(s.eqL.tick(inL + wr * fb));
                            s.dlR.push(s.eqR.tick(inR + wl * fb));
                            ll[i] = inL + wl * mix;
                            rr[i] = inR + wr * mix;
                        } else {
                            s.dlL.push(s.eqL.tick(inL + wl * fb));
                            s.dlR.push(s.eqR.tick(inR + wr * fb));
                            ll[i] = inL + wl * mix;
                            rr[i] = inR + wr * mix;
                        }
                    }
                    break;
                }
                case FxKind::Reverb: {
                    const float size = clampf(s.p.a, 0.0f, 1.0f);
                    const float damp = clampf(s.p.b, 0.0f, 1.0f);
                    const float mix = clampf(s.p.c, 0.0f, 1.0f);
                    if (std::abs(size - s.lastCutoff) > 0.02f || std::abs(damp - s.lastQ) > 0.02f) {
                        s.rev.prepare(sr_, size, damp);
                        s.lastCutoff = size;
                        s.lastQ = damp;
                    }
                    for (int i = 0; i < m; ++i) {
                        float wl, wr;
                        s.rev.tick((ll[i] + rr[i]) * 0.5f, wl, wr);
                        ll[i] += (wl - ll[i] * 0.0f) * mix * 0.8f;
                        rr[i] += (wr - rr[i] * 0.0f) * mix * 0.8f;
                    }
                    break;
                }
                case FxKind::Comp: {
                    const float thrDb = -40.0f + 38.0f * clampf(s.p.a, 0.0f, 1.0f);
                    const float ratio = 1.0f + 19.0f * clampf(s.p.b, 0.0f, 1.0f);
                    const float attMs = 0.5f + 100.0f * clampf(s.p.c, 0.0f, 1.0f);
                    const float relMs = 20.0f + 800.0f * clampf(s.p.d, 0.0f, 1.0f);
                    const float att = 1.0f - std::exp(-1.0f / (attMs * 0.001f * (float) sr_));
                    const float rel = 1.0f - std::exp(-1.0f / (relMs * 0.001f * (float) sr_));
                    const float thr = dbToGain(thrDb);
                    for (int i = 0; i < m; ++i) {
                        const float peak = std::max(std::abs(ll[i]), std::abs(rr[i]));
                        s.compEnv += (peak - s.compEnv) * (peak > s.compEnv ? att : rel);
                        float g = 1.0f;
                        if (s.compEnv > thr && s.compEnv > 1.0e-6f) {
                            const float overDb = gainToDb(s.compEnv) - thrDb;
                            const float reduceDb = overDb - overDb / ratio;
                            g = dbToGain(-reduceDb);
                        }
                        ll[i] *= g;
                        rr[i] *= g;
                    }
                    break;
                }
                case FxKind::Bitcrush: {
                    const int bits = (int) clampf(s.p.a * 16.0f, 1.0f, 16.0f);
                    const float hold = clampf(s.p.b, 0.0f, 1.0f);     // 0 = no decimation, 1 = max hold
                    const float mix = clampf(s.p.mix, 0.0f, 1.0f);     // wet amount
                    const float crushFactor = std::pow(2.0f, 16.0f / std::max(1.0f, (float) bits));
                    const int holdN = (int) std::lround(std::pow(2.0f, hold * 8.0f)); // 1..256-sample hold
                    float* dryL = dryL_.data();
                    float* dryR = dryR_.data();
                    for (int i = 0; i < m; ++i) { dryL[i] = ll[i]; dryR[i] = rr[i]; }
                    int holdCount = 0;
                    float lastL = 0.0f, lastR = 0.0f;
                    for (int i = 0; i < m; ++i) {
                        if (holdCount >= holdN) { holdCount = 0; lastL = dryL[i]; lastR = dryR[i]; }
                        const float xl = std::round(lastL * crushFactor) / crushFactor;
                        const float xr = std::round(lastR * crushFactor) / crushFactor;
                        ll[i] = dryL[i] * (1.0f - mix) + xl * mix;
                        rr[i] = dryR[i] * (1.0f - mix) + xr * mix;
                        ++holdCount;
                    }
                    break;
                }
                case FxKind::Phaser: {
                    const float rateHz = 0.5f + 2.0f * clampf(s.p.a, 0.0f, 1.0f);
                    const float depth = 0.5f + 0.5f * clampf(s.p.b, 0.0f, 1.0f);
                    const float mix = clampf(s.p.mix, 0.0f, 1.0f); // wet amount
                    const float freq = 1.0f / std::max(0.05f, std::min(0.95f, depth));
                    const float g0 = std::sin(freq * (float) kTwoPi);
                    float* dryL = dryL_.data();
                    float* dryR = dryR_.data();
                    for (int i = 0; i < m; ++i) { dryL[i] = ll[i]; dryR[i] = rr[i]; }
                    for (int i = 0; i < m; ++i) {
                        s.phasel += rateHz / (float) sr_;
                        s.phaserR += rateHz / (float) sr_;
                        if (s.phasel >= 1.0f) s.phasel -= 1.0f;
                        if (s.phaserR >= 1.0f) s.phaserR -= 1.0f;
                        const float lfo = std::sin((float) kTwoPi * s.phasel) * depth;
                        const float gl = g0 * (1.0f + lfo) * 0.5f;
                        const float gr = g0 * (1.0f - lfo) * 0.5f;
                        const float dL = s.phDelL, dR = s.phDelR;
                        const float wL = dryL[i] + gl * dL;
                        const float wR = dryR[i] + gr * dR;
                        s.phDelL = wL;
                        s.phDelR = wR;
                        const float yL = -gl * dryL[i] + gl * dL;
                        const float yR = -gr * dryR[i] + gr * dR;
                        ll[i] = dryL[i] * (1.0f - mix) + yL * mix;
                        rr[i] = dryR[i] * (1.0f - mix) + yR * mix;
                    }
                    break;
                }
                case FxKind::EQ: {
                    // Peaking EQ: gain, frequency, q
                    const float gainDb = s.p.a * 20.0f; // -20..+20 dB
                    const float freqHz = 200.0f * std::pow(10.0f, s.p.b * 2.0f); // 200Hz..20kHz
                    const float q = 0.5f + 5.0f * clampf(s.p.c, 0.0f, 1.0f); // q 0.5..5.5
                    if (std::abs(freqHz - s.lastEQFreq) > 100.0f || std::abs(gainDb - s.lastEQGain) > 1.0f) {
                        s.eqL = Biquad::peaking(sr_, freqHz, q, gainDb);
                        s.eqR = Biquad::peaking(sr_, freqHz, q, gainDb);
                        s.lastEQFreq = freqHz;
                        s.lastEQGain = gainDb;
                    }
                    const float mix = clampf(s.p.mix, 0.0f, 1.0f);
                    float* dryL = dryL_.data();
                    float* dryR = dryR_.data();
                    for (int i = 0; i < m; ++i) { dryL[i] = ll[i]; dryR[i] = rr[i]; }
                    for (int i = 0; i < m; ++i) {
                        const float yl = s.eqL.tick(dryL[i]);
                        const float yr = s.eqR.tick(dryR[i]);
                        ll[i] = dryL[i] * (1.0f - mix) + yl * mix;
                        rr[i] = dryR[i] * (1.0f - mix) + yr * mix;
                    }
                    break;
                }
                case FxKind::Width: {
                    // Stereo width via mid/side; mix = wet amount.
                    const float width = clampf(s.p.a, 0.0f, 1.0f); // 0=mono, 1=full width
                    const float mix = clampf(s.p.mix, 0.0f, 1.0f); // wet amount
                    float* dryL = dryL_.data();
                    float* dryR = dryR_.data();
                    for (int i = 0; i < m; ++i) { dryL[i] = ll[i]; dryR[i] = rr[i]; }
                    for (int i = 0; i < m; ++i) {
                        const float mid = (dryL[i] + dryR[i]) * 0.5f;
                        const float side = (dryL[i] - dryR[i]) * 0.5f * width;
                        const float wl = mid + side;
                        const float wr = mid - side;
                        ll[i] = dryL[i] * (1.0f - mix) + wl * mix;
                        rr[i] = dryR[i] * (1.0f - mix) + wr * mix;
                    }
                    break;
                }
            }
        }
    }
}

// ==================================================================== Engine

Engine::Engine() {
    int channels = 8;
    auto song = makeDefaultSong(channels);
    publish(std::shared_ptr<Snapshot>(song.release()));
}

Engine::~Engine() = default;

void Engine::prepare(double sampleRate, int maxBlock) {
    sampleRate_ = sampleRate > 0 ? sampleRate : 48000.0;
    maxBlock_ = std::min(maxBlock > 0 ? maxBlock : 512, kMaxBlockSize);
    heldCount_ = 0;
    heldOverflow_ = 0;
    for (int i = 0; i < kMaxChannels; ++i) {
        auto inst = instruments_[(size_t) i].load();
        if (inst) inst->prepare(sampleRate_, maxBlock_);
        auto fx = fx_[(size_t) i].load();
        if (fx) fx->prepare(sampleRate_, maxBlock_);
    }
    prepared_ = true;
    sampleClock_ = 0;
    nextStepSample_ = 0;
    currentStep_ = 0;
    lastPattern_ = -1;
}

double Engine::stepSamples() const {
    auto s = snapshot();
    const double bpm = s ? s->bpm : 130.0;
    return sampleRate_ * 60.0 / (bpm * 4.0);
}

void Engine::play() {
    if (!isPlaying()) {
        sampleClock_ = 0;
        nextStepSample_ = 0;
        currentStep_ = 0;
        lastPattern_ = -1;
        heldCount_ = 0;
    }
    playing_.store(true);
}

void Engine::stop() {
    playing_.store(false);
    playheadBeats_.store(0.0);
    for (int i = 0; i < kMaxChannels; ++i) {
        auto inst = instruments_[(size_t) i].load();
        if (inst) inst->allNotesOff();
    }
    heldCount_ = 0;
}

void Engine::setPosition(double beats) { playheadBeats_.store(beats); }

void Engine::setLoop(bool on, int barsStart, int barsEnd) {
    loopOn_ = on;
    loopStartStep_ = barsStart * 16.0;
    loopLengthSteps_ = std::max(16.0, (barsEnd - barsStart) * 16.0);
}

void Engine::setBpm(double bpm) {
    auto cur = snapshot();
    auto next = std::make_shared<Snapshot>(cur ? *cur : Snapshot {});
    next->bpm = clampd(bpm, 20.0, 300.0);
    publish(next);
}

void Engine::setChannelCount(int n) {
    channelCount_.store((int) clampd(n, 1, kMaxChannels));
}

void Engine::setChannelInstrument(int ch, std::shared_ptr<Instrument> inst) {
    if (ch < 0 || ch >= kMaxChannels) return;
    if (inst) inst->prepare(sampleRate_, maxBlock_);
    auto oldInst = instrumentOwners_[(size_t) ch];
    instrumentOwners_[(size_t) ch] = std::move(inst);
    instruments_[(size_t) ch].store(instrumentOwners_[(size_t) ch].get(), std::memory_order_release);
    if (oldInst) retireInstrument(std::move(oldInst));   // F7: alte Instanz nicht im RT-Thread zerstören
    if (!fxOwners_[(size_t) ch]) {
        auto chain = std::make_shared<FxChain>();
        chain->prepare(sampleRate_, maxBlock_);
        fxOwners_[(size_t) ch] = chain;
        fx_[(size_t) ch].store(chain.get(), std::memory_order_release);
    }
    drainRetired();
}

void Engine::loadSynth(int ch, int preset) {
    auto s = std::make_shared<SynthInstrument>();
    s->loadPreset(preset);
    channels_[(size_t) ch].kind = InstKind::Synth;
    setChannelInstrument(ch, s);
}

void Engine::loadDrums(int ch) {
    auto d = std::make_shared<DrumInstrument>();
    channels_[(size_t) ch].kind = InstKind::Drum;
    channels_[(size_t) ch].isDrumKit = true;
    channels_[(size_t) ch].basePitch = 36;
    setChannelInstrument(ch, d);
}

bool Engine::loadSampler(int ch, const std::string& wavPath, std::string& err) {
    auto s = std::make_shared<SamplerInstrument>();
    if (!s->loadWav(wavPath, err)) return false;
    channels_[(size_t) ch].kind = InstKind::Sampler;
    channels_[(size_t) ch].vstPath = wavPath;
    setChannelInstrument(ch, s);
    return true;
}

Instrument* Engine::instrument(int ch) const {
    if (ch < 0 || ch >= kMaxChannels) return nullptr;
    return instruments_[(size_t) ch].load(std::memory_order_acquire);
}

void Engine::setFx(int ch, int slot, FxKind kind, const FxParams& p) {
    if (ch < 0 || ch >= kMaxChannels) return;
    auto chain = fxOwners_[(size_t) ch];
    if (!chain) {
        chain = std::make_shared<FxChain>();
        chain->prepare(sampleRate_, maxBlock_);
        fxOwners_[(size_t) ch] = chain;
        fx_[(size_t) ch].store(chain.get(), std::memory_order_release);
    }
    chain->setSlot(slot, kind, p);
    channels_[(size_t) ch].fx[(size_t) slot] = p;
}

FxChain* Engine::fxChain(int ch) const {
    if (ch < 0 || ch >= kMaxChannels) return nullptr;
    return fx_[(size_t) ch].load(std::memory_order_acquire);
}

void Engine::queueMidi(int /*channel*/, const MidiEventOut& ev) {
    const uint32_t w = midiWrite_.load(std::memory_order_relaxed);
    const uint32_t next = (w + 1) % kMidiCap;
    if (next == midiRead_.load(std::memory_order_acquire)) return; // full
    midiCap_[w].ev = ev;
    midiCap_[w].frame = (uint64_t) sampleClock_;
    midiWrite_.store(next, std::memory_order_release);
}

void Engine::queueLiveNote(int ch, int pitch, bool noteOn, float velocity) {
    const uint32_t w = liveWrite_.load(std::memory_order_relaxed);
    const uint32_t next = (w + 1) % kLiveCap;
    if (next == liveRead_.load(std::memory_order_acquire)) return;
    liveNotes_[w] = LiveNote { (int16_t) ch, (uint8_t) clampf((float) pitch, 0.0f, 127.0f),
                               (uint8_t) (noteOn ? 1 : 0), velocity };
    liveWrite_.store(next, std::memory_order_release);
}

std::vector<Engine::CapturedMidi> Engine::takeMidiCapture() {
    std::vector<CapturedMidi> out;
    uint32_t r = midiRead_.load(std::memory_order_relaxed);
    const uint32_t w = midiWrite_.load(std::memory_order_acquire);
    while (r != w) {
        out.push_back(midiCap_[r]);
        r = (r + 1) % kMidiCap;
    }
    midiRead_.store(r, std::memory_order_release);
    return out;
}

void Engine::holdNote(int ch, int pitch, int64_t offAtSample) {
    if (heldCount_ >= kHeldCap) { ++heldOverflow_; return; } // RT-safe drop when full
    held_[(size_t) heldCount_] = Held { ch, pitch, offAtSample };
    ++heldCount_;
}

void Engine::triggerChannel(int ch, const Snapshot& /*s*/, const PatternData& pat, int step, int sampleOffset) {
    auto inst = instruments_[(size_t) ch].load();
    if (!inst) return;
    const auto& st = pat.grid[(size_t) ch][(size_t) step];
    if (!st.on) return;
    const int pitch = clampf((float) (channels_[(size_t) ch].basePitch + st.pitch), 0.0f, 127.0f);
    inst->noteOn(pitch, st.velocity);
    holdNote(ch, pitch, sampleClock_ + (int64_t) (stepSamples() * 0.9));
}

void Engine::releaseChannel(int ch, int pitch) {
    auto inst = instruments_[(size_t) ch].load();
    if (inst) inst->noteOff(pitch);
}

void Engine::process(float* outL, float* outR, int numSamples) {
    const int64_t t0 = 0; // timing handled by caller-level measurement
    (void) t0;
    std::memset(outL, 0, sizeof(float) * (size_t) numSamples);
    std::memset(outR, 0, sizeof(float) * (size_t) numSamples);
    if (!prepared_.load()) return; // not prepared yet

    auto snapHolder = snapshot();
    static const Snapshot kFallback {};
    const Snapshot& song = snapHolder ? *snapHolder : kFallback;

    int done = 0;
    while (done < numSamples) {
        const int n = std::min(kControlBlock, numSamples - done);
        // --- live keyboard notes (from the UI thread) ---
        {
            uint32_t r = liveRead_.load(std::memory_order_relaxed);
            const uint32_t w = liveWrite_.load(std::memory_order_acquire);
            while (r != w) {
                const LiveNote& ln = liveNotes_[r];
                if (ln.ch >= 0 && ln.ch < kMaxChannels) {
                    auto inst = instruments_[(size_t) ln.ch].load();
                    if (inst) {
                        if (ln.on) {
                            inst->noteOn(ln.pitch, ln.vel);
                            holdNote(ln.ch, ln.pitch,
                                     sampleClock_ + (int64_t) (sampleRate_ * 3.0));
                        } else {
                            inst->noteOff(ln.pitch);
                            for (uint32_t i = 0; i < heldCount_; ++i) {
                                if (held_[(size_t) i].ch == ln.ch && held_[(size_t) i].pitch == ln.pitch) {
                                    held_[(size_t) i] = held_[(size_t) (heldCount_ - 1)];
                                    --heldCount_;
                                    break;
                                }
                            }
                        }
                    }
                }
                r = (r + 1) % kLiveCap;
            }
            liveRead_.store(r, std::memory_order_release);
        }

        // --- step scheduling ---
        if (isPlaying()) {
            const double spStep = stepSamples();
            while (nextStepSample_ <= sampleClock_ + n) {
                // compute the pattern for this global step
                const int64_t gStep = (int64_t) std::floor((double) nextStepSample_ / spStep);
                int patternIndex = song.currentPattern;
                int patStep = (int) (gStep % std::max(16, song.patterns[(size_t) clampd(patternIndex, 0, kMaxPatterns - 1)].length));
                if (!song.playlist.empty()) {
                    const int bar = (int) (gStep / 16);
                    for (const auto& c : song.playlist) {
                        if (bar >= c.startBar && bar < c.startBar + c.lengthBars) {
                            patternIndex = c.pattern;
                            break;
                        }
                    }
                    const auto& p = song.patterns[(size_t) clampd(patternIndex, 0, kMaxPatterns - 1)];
                    patStep = (int) (gStep % std::max(16, p.length));
                }
                patternIndex = (int) clampd((double) patternIndex, 0, (double) kMaxPatterns - 1);
                const PatternData& pat = song.patterns[(size_t) patternIndex];
                const int chCount = channelCount();
                for (int ch = 0; ch < chCount; ++ch) {
                    // step triggers
                    triggerChannel(ch, song, pat, patStep, 0);
                    // piano-roll notes starting at this step
                    if (channels_[(size_t) ch].mode.load(std::memory_order_relaxed) == ChannelMode::Notes) {
                        auto inst = instruments_[(size_t) ch].load();
                        for (const auto& nt : pat.notes[(size_t) ch]) {
                            if (nt.start == (uint16_t) patStep) {
                                if (inst) inst->noteOn(nt.pitch, nt.vel / 127.0f);
                                holdNote(ch, nt.pitch,
                                         sampleClock_ + (int64_t) ((double) nt.length * spStep * 0.95));
                            }
                        }
                    }
                }
                currentStep_ = patStep;
                nextStepSample_ += (int64_t) spStep;
                if (loopOn_ && loopLengthSteps_ > 0.0) {
                    const double loopEnd = (loopStartStep_ + loopLengthSteps_) * spStep;
                    if ((double) nextStepSample_ >= loopEnd) {
                        nextStepSample_ = (int64_t) (loopStartStep_ * spStep);
                    }
                }
            }
            playheadBeats_.store((double) sampleClock_ / sampleRate_ * (song.bpm / 60.0),
                                 std::memory_order_relaxed);
        }

        // --- note offs ---
        for (uint32_t i = 0; i < heldCount_;) {
            if (held_[(size_t) i].offAtSample <= sampleClock_ + n) {
                releaseChannel(held_[(size_t) i].ch, held_[(size_t) i].pitch);
                held_[(size_t) i] = held_[(size_t) (heldCount_ - 1)];
                --heldCount_;
            } else {
                ++i;
            }
        }

        // --- render channels (SSE-optimized mixing) ---
        float* l = outL + done;
        float* r = outR + done;
        const bool anySolo = [&] {
            for (int ch = 0; ch < channelCount(); ++ch)
                if (channels_[(size_t) ch].solo) return true;
            return false;
        }();
        for (int ch = 0; ch < channelCount(); ++ch) {
            const auto& cs = channels_[(size_t) ch];
            const bool audible = !cs.mute && (!anySolo || cs.solo);
            if (!audible) continue;
            auto inst = instruments_[(size_t) ch].load();
            if (!inst) continue;
            simd::clearBuf(tmpL_.data(), n);
            simd::clearBuf(tmpR_.data(), n);
            inst->render(tmpL_.data(), tmpR_.data(), n);
            if (auto fx = fx_[(size_t) ch].load()) {
                fx->process(tmpL_.data(), tmpR_.data(), n);
            }
            const float gain = clampf(cs.gain, 0.0f, 2.0f);
            const float pan = clampf(cs.pan, -1.0f, 1.0f);
            const float gl = gain * std::cos((pan + 1.0f) * 0.25f * (float) kPi) * 1.4142f;
            const float gr = gain * std::sin((pan + 1.0f) * 0.25f * (float) kPi) * 1.4142f;
            // SSE mix into main bus
            for (int i = 0; i < n; ++i) {
                l[i] += tmpL_[(size_t) i] * gl;
                r[i] += tmpR_[(size_t) i] * gr;
            }
            float peakL = simd::peakStereo(tmpL_.data(), tmpR_.data(), n);
            float peakR = peakL; // peakStereo already returns max across both
            channelMeters_[(size_t) ch].push(peakL, peakR);
        }

        // --- master (SSE tanh soft-clip) ---
        const float mg = masterGain_.load(std::memory_order_relaxed);
        simd::masterTanh(l, r, n, mg);
        float mPeak = simd::peakStereo(l, r, n);
        float mRms = simd::rmsStereo(l, r, n);
        masterMeter_.push(mPeak, mRms);

        sampleClock_ += n;
        done += n;
    }
    gcEpoch_.store(gcEpoch_.load(std::memory_order_relaxed) + 1, std::memory_order_release); // F7: Epoche pro Block
}

void Engine::retireSnapshot(std::shared_ptr<const Snapshot> snap) {
    retiredSnapshots_.push_back({gcEpoch_.load(std::memory_order_acquire), std::move(snap)});
}

void Engine::retireInstrument(std::shared_ptr<Instrument> inst) {
    retiredInstruments_.push_back({gcEpoch_.load(std::memory_order_acquire), std::move(inst)});
}

void Engine::retireFxChain(std::shared_ptr<FxChain> fx) {
    retiredFxChains_.push_back({gcEpoch_.load(std::memory_order_acquire), std::move(fx)});
}

void Engine::drainRetired() {
    const uint64_t cur = gcEpoch_.load(std::memory_order_acquire);
    auto drain = [&](auto& vec) {
        size_t w = 0;
        for (size_t i = 0; i < vec.size(); ++i) {
            if (vec[i].first < cur) {
                vec[i].second.reset();   // zerstört auf UI/non-RT-Thread
            } else {
                vec[w++] = std::move(vec[i]);
            }
        }
        vec.resize(w);
    };
    drain(retiredSnapshots_);
    drain(retiredInstruments_);
    drain(retiredFxChains_);
}

std::vector<float> Engine::renderOffline(double seconds, bool fromStart) {
    const double sr = sampleRate_;
    const int total = (int) (seconds * sr);
    std::vector<float> out;
    if (total <= 0) return out;
    out.assign((size_t) total * 2, 0.0f);
    if (fromStart) {
        sampleClock_ = 0;
        nextStepSample_ = 0;
        currentStep_ = 0;
        heldCount_ = 0;
    }
    playing_.store(true);
    int done = 0;
    std::array<float, kMaxBlockSize> l {}, r {};
    while (done < total) {
        const int n = std::min(512, total - done);
        process(l.data(), r.data(), n);
        for (int i = 0; i < n; ++i) {
            out[(size_t) (done + i) * 2 + 0] = l[(size_t) i];
            out[(size_t) (done + i) * 2 + 1] = r[(size_t) i];
        }
        done += n;
    }
    playing_.store(false);
    return out;
}

// ================================================================ helpers

double midiToFreq(double note) { return 440.0 * std::pow(2.0, (note - 69.0) / 12.0); }

int midiNoteFromName(const std::string& s) {
    static const int base[12] = { 9, 11, 0, 2, 4, 5, 7, 9, 11, 0, 2, 4 };
    static const char* names = "C C#D D#E F F#G G#A A#B ";
    (void) names;
    if (s.empty()) return 60;
    int n = -1;
    switch (s[0]) {
        case 'C': n = 0; break; case 'D': n = 2; break; case 'E': n = 4; break;
        case 'F': n = 5; break; case 'G': n = 7; break; case 'A': n = 9; break;
        case 'B': n = 11; break;
        default: return 60;
    }
    size_t i = 1;
    if (i < s.size() && s[i] == '#') { n++; i++; }
    int oct = 4;
    if (i < s.size()) oct = s[i] - '0';
    return (oct + 1) * 12 + n;
}

std::unique_ptr<Snapshot> makeDefaultSong(int& outChannels) {
    auto s = std::make_unique<Snapshot>();
    s->bpm = 130.0;
    s->loopBars = 4;
    s->patternCount = 2;
    s->currentPattern = 0;
    for (int p = 0; p < s->patternCount; ++p) {
        s->patterns[(size_t) p].length = 16;
        for (int ch = 0; ch < 8; ++ch) s->patterns[(size_t) p].names[(size_t) ch] = "";
    }
    // A usable 16-step groove so the default project makes sound immediately.
    auto& pat = s->patterns[0];
    const int kickSteps[] = { 0, 4, 8, 12 };
    for (int st : kickSteps) pat.grid[0][(size_t) st] = Step { true, 0, 0.95f };
    const int snareSteps[] = { 4, 12 };
    for (int st : snareSteps) pat.grid[1][(size_t) st] = Step { true, 0, 0.85f };
    for (int st = 0; st < 16; st += 2) pat.grid[2][(size_t) st] = Step { true, 0, 0.5f };
    // Bass line on channel 3 (steps mode, base pitch C2)
    const int bassPitch[] = { 0, 0, 12, 0, 7, 0, 3, 0, 0, 0, 10, 0, 7, 0, 3, 0 };
    for (int st = 0; st < 16; ++st)
        if (bassPitch[st] >= 0) pat.grid[3][(size_t) st] = Step { true, (int8_t) bassPitch[st], 0.8f };

    // Playlist: 4 bars of pattern 0, then 4 bars of pattern 1.
    s->playlist.push_back(Clip { 0, 0, 4 });

    outChannels = 8;
    return s;
}

// ================================================================== WAV I/O

namespace {
struct WavHeader {
    char riff[4] = { 'R', 'I', 'F', 'F' };
    uint32_t size = 0;
    char wave[4] = { 'W', 'A', 'V', 'E' };
};
uint32_t le32(const uint8_t* p) { return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24); }
uint16_t le16(const uint8_t* p) { return (uint16_t) (p[0] | (p[1] << 8)); }
} // namespace

bool writeWavFloat(const std::string& path, const float* interleaved, int frames,
                   int channels, int sampleRate, std::string& err) {
    if (frames <= 0 || channels <= 0) { err = "empty buffer"; return false; }
    std::ofstream f(path, std::ios::binary);
    if (!f) { err = "cannot open " + path; return false; }
    const uint32_t dataBytes = (uint32_t) frames * (uint32_t) channels * 4u;
    auto w32 = [&](uint32_t v) { f.write((const char*) &v, 4); };
    auto w16 = [&](uint16_t v) { f.write((const char*) &v, 2); };
    f.write("RIFF", 4); w32(36 + dataBytes); f.write("WAVE", 4);
    f.write("fmt ", 4); w32(16); w16(3); w16((uint16_t) channels);
    w32((uint32_t) sampleRate); w32((uint32_t) sampleRate * (uint32_t) channels * 4u);
    w16((uint16_t) (channels * 4)); w16(32);
    f.write("data", 4); w32(dataBytes);
    f.write((const char*) interleaved, (std::streamsize) dataBytes);
    return (bool) f;
}

bool readWavMono(const std::string& path, std::vector<float>& out, int& sampleRate, std::string& err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "cannot open " + path; return false; }
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (data.size() < 44) { err = "not a wav"; return false; }
    if (std::memcmp(data.data(), "RIFF", 4) != 0 || std::memcmp(data.data() + 8, "WAVE", 4) != 0) {
        err = "not a RIFF/WAVE file";
        return false;
    }
    uint16_t fmt = 0, channels = 1, bits = 16;
    size_t pos = 12;
    int sr = 44100;
    const uint8_t* sampleData = nullptr;
    size_t sampleBytes = 0;
    while (pos + 8 <= data.size()) {
        const char* id = (const char*) data.data() + pos;
        const uint32_t len = le32(data.data() + pos + 4);
        pos += 8;
        if (std::memcmp(id, "fmt ", 4) == 0 && pos + 16 <= data.size()) {
            fmt = le16(data.data() + pos);
            channels = le16(data.data() + pos + 2);
            sr = (int) le32(data.data() + pos + 4);
            bits = le16(data.data() + pos + 14);
        } else if (std::memcmp(id, "data", 4) == 0) {
            sampleData = data.data() + pos;
            sampleBytes = std::min<size_t>(len, data.size() - pos);
        }
        pos += len + (len & 1u);
    }
    if (sampleData == nullptr) { err = "no data chunk"; return false; }
    if (channels == 0) channels = 1;
    sampleRate = sr;
    const size_t frameBytes = (size_t) channels * (bits / 8);
    const size_t frames = frameBytes > 0 ? sampleBytes / frameBytes : 0;
    out.resize(frames);
    for (size_t i = 0; i < frames; ++i) {
        const uint8_t* p = sampleData + i * frameBytes;
        float v = 0.0f;
        if (fmt == 3 && bits == 32) {
            float tmp;
            std::memcpy(&tmp, p, 4);
            v = tmp;
        } else if (fmt == 3 && bits == 64) {
            double tmp;
            std::memcpy(&tmp, p, 8);
            v = (float) tmp;
        } else if (bits == 16) {
            v = (float) (int16_t) le16(p) / 32768.0f;
        } else if (bits == 24) {
            int32_t s = (int32_t) (((uint32_t) p[0] << 8) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 24));
            v = (float) (s >> 8) / 8388608.0f;
        } else if (bits == 32) {
            v = (float) (int32_t) le32(p) / 2147483648.0f;
        } else if (bits == 8) {
            v = ((float) p[0] - 128.0f) / 128.0f;
        }
        out[i] = v;
    }
    return true;
}

} // namespace axon
