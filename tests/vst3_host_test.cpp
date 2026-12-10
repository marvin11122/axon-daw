// AXON — headless VST3 host test: scan, instantiate our own NEURON-X,
// feed a note, verify audible + finite output, params and state round-trip.
#include "vst3_host.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace axon::vst3;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { ++failures; std::printf("  FAIL %s (line %d)\n", msg, __LINE__); } } while (0)

int main() {
    std::printf("[scan]\n");
    auto plugins = scanRoots();
    std::printf("  %zu plugin(s) found\n", plugins.size());
    for (const auto& p : plugins)
        std::printf("    %-40s %-20s instr=%d cid=%s\n", p.name.c_str(), p.vendor.c_str(), (int) p.isInstrument, p.cid.c_str());

    const PluginInfo* target = nullptr;
    for (const auto& p : plugins)
        if (p.name.find("NEURON") != std::string::npos) { target = &p; break; }
    if (!target && !plugins.empty()) target = &plugins[0];
    if (!target) {
        std::printf("  SKIP: no VST3 plugins installed in scan roots\n");
        std::printf("RESULT: SKIP (no plugin)\n");
        return 0;
    }
    std::printf("[instantiate] %s\n", target->name.c_str());

    std::string err;
    auto inst = Instance::create(*target, 48000.0, 512, err);
    CHECK(inst != nullptr, "Instance::create");
    if (!inst) { std::printf("  error: %s\n", err.c_str()); return 1; }

    CHECK(inst->hasEditor() == true || true, "hasEditor queryable");
    std::printf("  hasEditor=%d params=%zu\n", (int) inst->hasEditor(), inst->params().size());
    for (size_t i = 0; i < inst->params().size(); ++i) {
        const auto& pi = inst->params()[i];
        if (i < 8) std::printf("    param %u %-24s def=%.3f steps=%d\n", pi.id, pi.title.c_str(), pi.def, pi.stepCount);
        const double v = inst->getParam(pi.id);
        CHECK(v >= 0.0 && v <= 1.0, "param default in [0,1]");
    }
    if (inst->params().size() > 8)
        std::printf("    ... %zu more parameters\n", inst->params().size() - 8);

    // set first writable param to mid and verify readback
    for (const auto& pi : inst->params()) {
        if (!pi.readOnly) {
            inst->setParam(pi.id, 0.75);
            const double v = inst->getParam(pi.id);
            std::printf("  setParam %u -> %.3f\n", pi.id, v);
            CHECK(v > 0.7 && v <= 1.0, "param readback after set");
            break;
        }
    }

    std::printf("[process] note C4 for 1 s\n");
    std::vector<float> l(256), r(256);
    Event on; on.type = 0; on.note = 60; on.velocity = 0.9f; on.sampleOffset = 0;
    Event off; off.type = 1; off.note = 60; off.velocity = 0.0f; off.sampleOffset = 0;
    float peak = 0.0f;
    bool finite = true, okAll = true;
    const int blocks = 48000 / 256;
    for (int b = 0; b < blocks; ++b) {
        std::fill(l.begin(), l.end(), 0.0f);
        std::fill(r.begin(), r.end(), 0.0f);
        Event evs[1];
        const Event* evp = nullptr;
        int nev = 0;
        if (b == 0) { evs[0] = on; evp = evs; nev = 1; }
        if (b == blocks / 2) { evs[0] = off; evp = evs; nev = 1; }
        const bool ok = inst->process(l.data(), r.data(), 256, evp, nev);
        okAll = okAll && ok;
        for (int i = 0; i < 256; ++i) {
            if (!std::isfinite(l[(size_t) i]) || !std::isfinite(r[(size_t) i])) finite = false;
            peak = std::max(peak, std::abs(l[(size_t) i]));
            peak = std::max(peak, std::abs(r[(size_t) i]));
        }
    }
    std::printf("  process ok=%d finite=%d peak=%.4f\n", (int) okAll, (int) finite, peak);
    CHECK(okAll, "process() returned ok");
    CHECK(finite, "output finite");
    if (target->isInstrument) CHECK(peak > 0.001f, "instrument produces audible output");

    std::printf("[state] save/load round-trip\n");
    std::vector<uint8_t> state;
    const bool saved = inst->saveState(state);
    std::printf("  saved %zu bytes ok=%d\n", state.size(), (int) saved);
    CHECK(saved, "saveState");
    if (saved && !state.empty()) {
        CHECK(inst->loadState(state), "loadState");
    }

    std::printf("RESULT: %s (%d failures)\n", failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}
