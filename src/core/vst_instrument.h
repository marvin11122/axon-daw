#pragma once
// Adapter: exposes a hosted VST3 plugin as an AXON Instrument so the engine
// treats native and third-party generators identically.

#include "axon.h"
#include "vst3_host.h"

namespace axon {

class VstInstrument final : public Instrument {
public:
    VstInstrument(std::unique_ptr<vst3::Instance> inst, std::string name)
        : inst_(std::move(inst)), name_(std::move(name)) {}

    void prepare(double sampleRate, int maxBlock) override {
        (void) sampleRate;
        // Pre-allocate so per-block noteOn/note_off push_backs never allocate
        // on the audio thread (F3: RT allocation fix).
        pending_.reserve((size_t) std::max(maxBlock, 128));
    }
    void reset() override { pending_.clear(); }
    void noteOn(int pitch, float velocity) override {
        vst3::Event e;
        e.type = 0;
        e.note = (uint8_t) clampf((float) pitch, 0.0f, 127.0f);
        e.velocity = velocity;
        pending_.push_back(e);
    }
    void noteOff(int pitch) override {
        vst3::Event e;
        e.type = 1;
        e.note = (uint8_t) clampf((float) pitch, 0.0f, 127.0f);
        pending_.push_back(e);
    }
    void allNotesOff() override {
        for (int n = 0; n < 128; ++n) noteOff(n);
    }
    void render(float* l, float* r, int n) override {
        if (!inst_) return;
        // NOTE: events are block-quantised (offset 0). The engine's control
        // block is 64 samples, so worst-case MIDI jitter is 1.3 ms.
        inst_->process(l, r, n, pending_.data(), (int) pending_.size());
        pending_.clear();
        // VST output must be summed into the bus like any other instrument.
    }
    const char* typeName() const override { return "VST3"; }
    vst3::Instance* vst() const { return inst_.get(); }
    const std::string& displayName() const { return name_; }

private:
    std::unique_ptr<vst3::Instance> inst_;
    std::string name_;
    std::vector<vst3::Event> pending_;
};

} // namespace axon
