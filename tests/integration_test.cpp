// AXON — integration test: load NEURON-X as a VST3 Instrument into the
// real Engine channel, schedule a note offline, verify audible output.
#include "axon.h"
#include "vst3_host.h"
#include "vst_instrument.h"

#include <cmath>
#include <cstdio>

using namespace axon;
static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { ++failures; std::printf("  FAIL %s (line %d)\n", msg, __LINE__); } } while (0)

int main() {
    auto plugins = vst3::scanRoots();
    const vst3::PluginInfo* pi = nullptr;
    for (const auto& p : plugins) if (p.name == "NEURON-X") { pi = &p; break; }
    if (!pi) { std::printf("SKIP: NEURON-X not installed\n"); return 0; }

    Engine e;
    e.prepare(48000.0, 256);
    std::string err;
    auto inst = vst3::Instance::create(*pi, 48000.0, 256, err);
    CHECK(inst != nullptr, "VST3 instance created");
    if (!inst) { std::printf("  %s\n", err.c_str()); return 1; }
    e.setChannelInstrument(0, std::make_shared<VstInstrument>(std::move(inst), pi->name));
    e.channel(0).gain = 1.0f;
    e.channel(0).basePitch = 60;

    auto snap = std::make_shared<Snapshot>(*e.snapshot());
    snap->bpm = 120.0;
    for (int ch = 1; ch < snap->patternCount + 1; ++ch)
        for (auto& st : snap->patterns[0].grid[(size_t) ch]) st.on = false;
    for (int ch = 0; ch < 8; ++ch) snap->patterns[0].notes[(size_t) ch].clear();
    snap->patterns[0].grid[0][0] = Step { true, 0, 0.9f };
    snap->patterns[0].grid[0][8] = Step { true, 7, 0.9f };
    snap->playlist.clear();
    snap->playlist.push_back(Clip { 0, 0, 4 });
    e.publish(snap);

    std::printf("[integration] VST3 instrument in engine channel 0\n");
    auto buf = e.renderOffline(3.0, true);
    float peak = 0.0f;
    bool finite = true;
    for (float v : buf) { if (!std::isfinite(v)) finite = false; peak = std::max(peak, std::abs(v)); }
    std::printf("  frames=%zu peak=%.4f finite=%d\n", buf.size() / 2, peak, (int) finite);
    CHECK(buf.size() > 0, "rendered frames");
    CHECK(finite, "output finite");
    CHECK(peak > 0.01f, "VST3 channel produced audible signal");

    std::printf("RESULT: %s (%d failures)\n", failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}
