#pragma once
// AXON — direct ALSA audio backend (works on top of PipeWire's ALSA plugin,
// plain ALSA, or a real hw: device). No RtAudio/PortAudio in the path.

#include <atomic>
#include <string>
#include <thread>

namespace axon {

class Engine;

class AudioDevice {
public:
    AudioDevice() = default;
    ~AudioDevice();

    // Opens `deviceName` (empty = "default", or set AXON_ALSA_DEVICE).
    // rate: requested sample rate (0 = 48000). Prefers FLOAT32, falls back to
    // S16_LE. Returns false and fills `err` when the PCM cannot be prepared.
    bool start(Engine& engine, double rate, int periodFrames, int numPeriods,
               const std::string& deviceName, std::string& err);
    void stop();

    bool   running() const { return running_.load(std::memory_order_relaxed); }
    double sampleRate() const { return sampleRate_; }
    int    periodFrames() const { return periodFrames_; }
    double cpuLoad() const { return cpu_.load(std::memory_order_relaxed); }
    unsigned xruns() const { return xruns_.load(std::memory_order_relaxed); }
    const std::string& deviceName() const { return deviceName_; }
    const std::string& lastError() const { return lastError_; }

private:
    void threadMain();
    bool recover(int err);

    Engine* engine_ = nullptr;
    void* pcm_ = nullptr;
    std::thread thread_;
    std::atomic<bool> running_ { false };
    std::atomic<double> cpu_ { 0.0 };
    std::atomic<unsigned> xruns_ { 0 };
    double sampleRate_ = 48000.0;
    int periodFrames_ = 256;
    bool floatFormat_ = true;
    std::string deviceName_ {"default"};
    std::string lastError_;
};

} // namespace axon
