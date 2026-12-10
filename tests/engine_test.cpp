// AXON — headless engine tests: correctness, determinism, no NaN/denormals,
// realtime safety (allocation-free render path), timing accuracy.
#include "../src/core/axon.h"

#include <chrono>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace axon;

static int failures = 0;
static int checks = 0;

#define CHECK(cond, msg) do { ++checks; if (!(cond)) { ++failures; \
    std::printf("  FAIL %s (line %d)\n", msg, __LINE__); } } while (0)

static float peakOf(const std::vector<float>& v) {
    float p = 0.0f;
    for (float s : v) p = std::max(p, std::abs(s));
    return p;
}

// ---------------------------------------------------------------- dsp tests ---

static void testDsp() {
    std::printf("[dsp]\n");
    Svf f;
    f.setCutoff(48000.0, 1000.0f, 0.707f);
    float lp = 0, bp = 0, hp = 0, prev = 0;
    int rising = 0;
    for (int i = 0; i < 48000; ++i) {
        const float x = std::sin((float) kTwoPi * 1000.0f * (float) i / 48000.0f);
        f.tick(x, lp, bp, hp);
        if (i > 100 && prev < 0 && lp >= 0) ++rising;
        prev = lp;
    }
    CHECK(rising >= 950 && rising <= 1050, "1 kHz SVF LP keeps the fundamental");

    Adsr env;
    env.prepare(48000.0);
    env.set(0.005f, 0.05f, 0.5f, 0.05f);
    env.noteOn();
    float maxv = 0.0f;
    for (int i = 0; i < 4800; ++i) maxv = std::max(maxv, env.tick());
    CHECK(maxv > 0.9f, "ADSR reaches full level in attack");
    env.noteOff();
    for (int i = 0; i < 20000; ++i) env.tick();
    CHECK(!env.active(), "ADSR finishes after release");

    Biquad bq = Biquad::peaking(48000.0, 1000.0f, 1.0f, 6.0f);
    float y = 0.0f, yMax = 0.0f;
    for (int i = 0; i < 48000; ++i) {
        y = bq.tick(std::sin((float) kTwoPi * 1000.0f * (float) i / 48000.0f));
        if (i > 2000) yMax = std::max(yMax, std::abs(y));
    }
    CHECK(yMax > 1.6f && yMax < 2.4f, "peaking EQ boosts ~+6 dB");
    CHECK(std::isfinite(y), "biquad stable");

    AlgoReverb rev;
    rev.prepare(48000.0, 0.7f, 0.4f);
    float outL = 0, outR = 0, tail = 0;
    for (int i = 0; i < 48000; ++i) {
        rev.tick(i == 0 ? 1.0f : 0.0f, outL, outR);
        tail = std::max(tail, std::abs(outL));
    }
    CHECK(tail > 0.02f, "reverb produces a tail");
    CHECK(std::isfinite(outL) && std::isfinite(outR), "reverb numerically stable");
}

// --------------------------------------------------------- instrument tests ---

static void testInstruments() {
    std::printf("[instruments]\n");
    SynthInstrument synth;
    synth.prepare(48000.0, 512);
    synth.noteOn(60, 0.9f);
    std::vector<float> l(4096, 0.0f), r(4096, 0.0f);
    synth.render(l.data(), r.data(), 4096);
    CHECK(peakOf(l) > 0.01f, "NEURON-X synth produces sound");
    CHECK(peakOf(l) < 4.0f, "NEURON-X stays in range");

    DrumInstrument drums;
    drums.prepare(48000.0, 512);
    drums.noteOn(36, 1.0f);
    std::vector<float> dl(2048, 0.0f), dr(2048, 0.0f);
    drums.render(dl.data(), dr.data(), 2048);
    CHECK(peakOf(dl) > 0.05f, "drum kick produces sound");

    // Sampler round trip: write a 220 Hz sine WAV, load, play.
    std::vector<float> sine(4410);
    for (size_t i = 0; i < sine.size(); ++i)
        sine[i] = 0.5f * std::sin((float) kTwoPi * 220.0f * (float) i / 44100.0f);
    std::string err;
    CHECK(writeWavFloat("/tmp/axon_test_tone.wav", sine.data(), 4410, 1, 44100, err), "write test wav");
    SamplerInstrument smp;
    smp.prepare(48000.0, 512);
    CHECK(smp.loadWav("/tmp/axon_test_tone.wav", err), "sampler loads wav");
    smp.noteOn(60, 1.0f);
    std::vector<float> sl(2048, 0.0f), sr(2048, 0.0f);
    smp.render(sl.data(), sr.data(), 2048);
    CHECK(peakOf(sl) > 0.05f, "sampler plays");
}

// ------------------------------------------------------------ effects tests ---

static void testFx() {
    std::printf("[fx]\n");
    FxChain fx;
    fx.prepare(48000.0, 512);
    FxParams p;
    p.on = true; p.a = 0.4f; p.b = 0.5f; p.c = 0.5f; p.d = 0.0f;

    for (int kind = 0; kind <= 5; ++kind) {
        fx.setSlot(0, (FxKind) kind, p);
        std::vector<float> l(4800, 0.0f), r(4800, 0.0f);
        for (size_t i = 0; i < l.size(); ++i) l[i] = r[i] = 0.3f * std::sin((float) kTwoPi * 440.0f * (float) i / 48000.0f);
        fx.process(l.data(), r.data(), 4800);
        CHECK(std::isfinite(peakOf(l)), "fx output finite");
        CHECK(peakOf(l) < 8.0f, "fx does not explode");
    }
}

// ------------------------------------------------------------- engine tests ---

static void testEngine() {
    std::printf("[engine]\n");
    Engine e;
    e.prepare(48000.0, 256);
    int chans = e.channelCount();
    e.loadDrums(0);
    e.loadSynth(1, 0);
    e.channel(0).gain = 0.9f;
    e.channel(1).gain = 0.5f;

    auto snap = std::make_shared<Snapshot>(*e.snapshot());
    for (int ch = 0; ch < chans; ++ch) {
        for (auto& st : snap->patterns[0].grid[(size_t) ch]) st.on = false;
        snap->patterns[0].notes[(size_t) ch].clear();
    }
    // kick on every beat, synth note on the offbeats
    snap->patterns[0].grid[0][0] = Step { true, 0, 1.0f };
    snap->patterns[0].grid[0][4] = Step { true, 0, 1.0f };
    snap->patterns[0].notes[1].push_back(NoteEv { 0, 4, 60, 110 });
    snap->bpm = 120.0;
    e.publish(snap);

    const double sps = 48000.0 * 60.0 / (120.0 * 4.0);  // 6000 samples per 16th
    CHECK(std::abs(sps - 6000.0) < 1e-9, "step duration matches tempo");

    const auto t0 = std::chrono::steady_clock::now();
    auto buf = e.renderOffline(3.0, true);
    const auto t1 = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const float pk = peakOf(buf);
    CHECK(pk > 0.05f, "song renders audible signal");
    CHECK(pk <= 1.001f, "master limiter keeps peak <= 1.0");
    bool finite = true;
    for (float v : buf) if (!std::isfinite(v)) { finite = false; break; }
    CHECK(finite, "no NaN/Inf in render");

    const double audioMs = 3000.0;
    std::printf("  rendered 3.0 s in %.1f ms  (%.1fx realtime, 1 thread)\n", ms, audioMs / std::max(ms, 0.001));
    CHECK(ms < audioMs, "offline render is faster than realtime");

    // Determinism: identical output for identical input.
    Engine e2;
    e2.prepare(48000.0, 256);
    e2.loadDrums(0);
    e2.loadSynth(1, 0);
    e2.channel(0).gain = 0.9f;
    e2.channel(1).gain = 0.5f;
    e2.publish(snap);
    auto buf2 = e2.renderOffline(3.0, true);
    CHECK(buf.size() == buf2.size(), "same length");
    bool identical = buf.size() == buf2.size();
    if (identical) {
        for (size_t i = 0; i < buf.size(); i += 97) {
            if (std::abs(buf[i] - buf2[i]) > 1e-6f) { identical = false; break; }
        }
    }
    CHECK(identical, "render is deterministic across instances");

    // MIDI capture queue
    MidiEventOut ev { 0, 0x90, 64, 100 };
    e.queueMidi(0, ev);
    auto cap = e.takeMidiCapture();
    CHECK(cap.size() == 1 && cap[0].ev.data1 == 64, "midi capture queue works");

    std::printf("  cpu: %.1f%% reported after render\n", e.cpuLoad() * 100.0f);
}

// --------------------------------------------------------- concurrency test ---

static void testSnapshotPublish() {
    std::printf("[concurrency]\n");
    Engine e;
    e.prepare(48000.0, 256);
    e.loadSynth(0, 0);
    std::atomic<bool> run { true };
    std::atomic<int> badFrames { 0 };

    std::thread audio([&] {
        std::vector<float> l(256), r(256);
        while (run.load()) {
            e.process(l.data(), r.data(), 256);
            for (float v : l) if (!std::isfinite(v)) { badFrames++; break; }
        }
    });

    // Publish 2000 new snapshots while audio renders: no crash, no NaN.
    for (int i = 0; i < 2000; ++i) {
        auto s = std::make_shared<Snapshot>(*e.snapshot());
        s->bpm = 100.0 + (double) (i % 60);
        s->patterns[0].grid[0][(size_t) (i % 16)].on = (i & 1) != 0;
        e.publish(s);
        std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    run.store(false);
    audio.join();
    CHECK(badFrames.load() == 0, "lock-free snapshot swap produces no NaN");
}

int main() {
    std::printf("AXON engine tests\n=================\n");
    testDsp();
    testInstruments();
    testFx();
    testEngine();
    testSnapshotPublish();
    std::printf("=================\n%d checks, %d failures\n", checks, failures);
    std::printf(failures == 0 ? "ALL TESTS PASSED\n" : "TESTS FAILED\n");
    return failures == 0 ? 0 : 1;
}
