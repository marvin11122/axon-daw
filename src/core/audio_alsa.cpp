// AXON — ALSA backend. Deliberate design choices:
//  * No callback-into-library: we own the thread, so we control priority and
//    can measure DSP time per period precisely.
//  * XRUN recovery is explicit (snd_pcm_prepare), never an abort.
//  * Buffer sizing is honest: period = internal control block (64) * k, so the
//    sequencer's timing granularity never exceeds one period.
#include "audio_alsa.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <vector>

#include "axon.h"

namespace axon {

AudioDevice::~AudioDevice() { stop(); }

bool AudioDevice::recover(int err) {
    if (err == -EPIPE || err == -ESTRPIPE || err == -EIO) {
        snd_pcm_prepare(static_cast<snd_pcm_t*>(pcm_));
        xruns_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    return false;
}

bool AudioDevice::start(Engine& engine, double rate, int periodFrames, int numPeriods,
                        const std::string& deviceName, std::string& err) {
    stop();
    engine_ = &engine;
    sampleRate_ = rate > 0 ? rate : 48000.0;
    periodFrames_ = std::clamp(periodFrames > 0 ? periodFrames : 256, 32, 2048);
    numPeriods = std::clamp(numPeriods, 2, 8);

    std::string want = deviceName;
    if (want.empty()) {
        const char* env = std::getenv("AXON_ALSA_DEVICE");
        want = env ? env : "default";
    }

    snd_pcm_t* pcm = nullptr;
    int rc = snd_pcm_open(&pcm, want.c_str(), SND_PCM_STREAM_PLAYBACK, 0);
    if (rc < 0) {
        // Fall back to the hw device behind the default sink, then "pipewire".
        for (const char* alt : { "pipewire", "plughw:0,0", "sysdefault" }) {
            rc = snd_pcm_open(&pcm, alt, SND_PCM_STREAM_PLAYBACK, 0);
            if (rc == 0) { want = alt; break; }
        }
        if (rc < 0) {
            err = std::string("cannot open ALSA device '") + want + "': " + snd_strerror(rc);
            return false;
        }
    }
    pcm_ = pcm;
    deviceName_ = want;

    snd_pcm_hw_params_t* hw = nullptr;
    snd_pcm_hw_params_alloca(&hw);
    snd_pcm_hw_params_any(pcm, hw);
    snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED);

    if (snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_FLOAT_LE) == 0) {
        floatFormat_ = true;
    } else if (snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE) == 0) {
        floatFormat_ = false;
    } else {
        err = "ALSA device supports neither FLOAT32 nor S16 stereo";
        stop();
        return false;
    }
    snd_pcm_hw_params_set_channels(pcm, hw, 2);

    unsigned int sr = (unsigned int) sampleRate_;
    snd_pcm_hw_params_set_rate_near(pcm, hw, &sr, nullptr);
    sampleRate_ = sr;

    snd_pcm_uframes_t period = (snd_pcm_uframes_t) periodFrames_;
    snd_pcm_hw_params_set_period_size_near(pcm, hw, &period, nullptr);
    snd_pcm_uframes_t buffer = period * (snd_pcm_uframes_t) numPeriods;
    snd_pcm_hw_params_set_buffer_size_near(pcm, hw, &buffer);

    rc = snd_pcm_hw_params(pcm, hw);
    if (rc < 0) {
        err = std::string("snd_pcm_hw_params: ") + snd_strerror(rc);
        stop();
        return false;
    }
    snd_pcm_sw_params_t* sw = nullptr;
    snd_pcm_sw_params_alloca(&sw);
    snd_pcm_sw_params_current(pcm, sw);
    snd_pcm_sw_params_set_start_threshold(pcm, sw, buffer / 2);
    snd_pcm_sw_params(pcm, sw);

    periodFrames_ = (int) period;
    snd_pcm_prepare(pcm);
    running_.store(true);
    thread_ = std::thread(&AudioDevice::threadMain, this);
    return true;
}

void AudioDevice::stop() {
    running_.store(false, std::memory_order_relaxed);
    if (thread_.joinable()) thread_.join();
    if (pcm_ != nullptr) {
        snd_pcm_drop(static_cast<snd_pcm_t*>(pcm_));
        snd_pcm_close(static_cast<snd_pcm_t*>(pcm_));
        pcm_ = nullptr;
    }
    engine_ = nullptr;
}

void AudioDevice::threadMain() {
    snd_pcm_t* pcm = static_cast<snd_pcm_t*>(pcm_);
    const int n = periodFrames_;
    std::vector<float> l((size_t) n), r((size_t) n);
    std::vector<float> inter((size_t) n * 2);
    std::vector<int16_t> inter16((size_t) n * 2);

    // Prime the device so the first period is not an underrun.
    for (int i = 0; i < 2; ++i) {
        engine_->process(l.data(), r.data(), n);
        for (int k = 0; k < n; ++k) {
            inter[(size_t) k * 2 + 0] = l[(size_t) k];
            inter[(size_t) k * 2 + 1] = r[(size_t) k];
            inter16[(size_t) k * 2 + 0] = (int16_t) (clampf(l[(size_t) k], -1.0f, 1.0f) * 32767.0f);
            inter16[(size_t) k * 2 + 1] = (int16_t) (clampf(r[(size_t) k], -1.0f, 1.0f) * 32767.0f);
        }
        const void* p = floatFormat_ ? (const void*) inter.data() : (const void*) inter16.data();
        const snd_pcm_sframes_t w = snd_pcm_writei(pcm, p, (snd_pcm_uframes_t) n);
        if (w < 0) recover((int) w);
    }

    double sr = sampleRate_;
    while (running_.load(std::memory_order_relaxed)) {
        const auto t0 = std::chrono::steady_clock::now();
        engine_->process(l.data(), r.data(), n);
        const auto t1 = std::chrono::steady_clock::now();

        if (floatFormat_) {
            for (int k = 0; k < n; ++k) {
                inter[(size_t) k * 2 + 0] = l[(size_t) k];
                inter[(size_t) k * 2 + 1] = r[(size_t) k];
            }
        } else {
            for (int k = 0; k < n; ++k) {
                inter16[(size_t) k * 2 + 0] = (int16_t) (clampf(l[(size_t) k], -1.0f, 1.0f) * 32767.0f);
                inter16[(size_t) k * 2 + 1] = (int16_t) (clampf(r[(size_t) k], -1.0f, 1.0f) * 32767.0f);
            }
        }
        const void* p = floatFormat_ ? (const void*) inter.data() : (const void*) inter16.data();
        snd_pcm_sframes_t w = snd_pcm_writei(pcm, p, (snd_pcm_uframes_t) n);
        if (w < 0) {
            if (!recover((int) w)) {
                lastError_ = snd_strerror((int) w);
                break;
            }
            // After a recover, refill this period so the stream stays contiguous.
            w = snd_pcm_writei(pcm, p, (snd_pcm_uframes_t) n);
            if (w < 0) continue;
        }
        const auto t2 = std::chrono::steady_clock::now();
        const double dsp = std::chrono::duration<double>(t1 - t0).count();
        const double blocked = std::chrono::duration<double>(t2 - t1).count();
        const double periodDur = (double) n / sr;
        (void) blocked;
        cpu_.store(std::min(1.0, dsp / std::max(periodDur, 1e-9)), std::memory_order_relaxed);
    }
    running_.store(false, std::memory_order_relaxed);
}

} // namespace axon
