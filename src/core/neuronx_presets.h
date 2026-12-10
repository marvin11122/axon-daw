#pragma once
// Factory presets: 1:1 transcription of src/presets.ts (DEFAULT_PRESET + PRESETS).
// Values are in web-engine units (seconds, Hz, cents, 0..1 levels, ...).

#include "neuronx_synth.h"

#include <string_view>
#include <vector>

namespace neuronx {

struct FactoryPreset {
    std::string_view id;
    std::string_view name;
    std::string_view category;
    SynthParams params;
};

inline const std::vector<FactoryPreset>& factoryPresets() {
    static const std::vector<FactoryPreset> presets = {
        // ---- Jupiter Poly Lead (DEFAULT_PRESET) ----
        { "poly-jupiter-lead", "Jupiter Poly Lead", "Lead",
          SynthParams{
              /*osc1*/ kWaveSaw, 0.0f, -5.0f, 0.7f, true,
              /*osc2*/ kWaveSaw, 12.0f, 12.0f, 0.5f, true,
              /*noise*/ 0.1f,
              /*amp ADSR*/ 0.05f, 0.25f, 0.7f, 0.35f,
              /*filter*/ kFilterLowpass, 1400.0f, 2.5f, 4000.0f,
              0.1f, 0.3f, 0.4f, 0.4f,
              /*lfo*/ true, kWaveSine, 5.5f, 12.0f, kLfoPitch,
              /*dist*/ false, 15.0f, 0.1f,
              /*delay*/ true, 0.35f, 0.4f, 0.25f,
              /*reverb*/ true, 2.2f, 0.3f,
              /*master, octave*/ 0.8f, 0 } },

        // ---- Cosmic Aurora Pad ----
        { "cosmic-aurora-pad", "Cosmic Aurora Pad", "Pad",
          SynthParams{
              kWaveTriangle, 0.0f, -12.0f, 0.8f, true,
              kWaveTriangle, 7.0f, 15.0f, 0.6f, true,
              0.15f,
              1.2f, 2.0f, 0.85f, 1.8f,
              kFilterLowpass, 650.0f, 1.5f, 1800.0f,
              1.5f, 2.5f, 0.8f, 1.5f,
              true, kWaveTriangle, 1.2f, 35.0f, kLfoCutoff,
              false, 0.0f, 0.0f,
              true, 0.45f, 0.6f, 0.35f,
              true, 4.5f, 0.5f,
              0.95f, 0 } },

        // ---- Neon Grid Bass ----
        { "neon-sub-bass", "Neon Grid Bass", "Bass",
          SynthParams{
              kWaveSaw, 0.0f, 0.0f, 0.9f, true,
              kWaveSquare, -12.0f, -10.0f, 0.85f, true,
              0.05f,
              0.005f, 0.2f, 0.5f, 0.15f,
              kFilterLowpass, 280.0f, 4.5f, 1200.0f,
              0.02f, 0.18f, 0.2f, 0.15f,
              false, kWaveSine, 4.0f, 0.0f, kLfoNone,
              true, 45.0f, 0.35f,
              false, 0.25f, 0.2f, 0.1f,
              true, 0.8f, 0.12f,
              0.85f, -1 } },

        // ---- Classic Brass Keys ----
        { "analog-brass-keys", "Classic Brass Keys", "Keys",
          SynthParams{
              kWaveSaw, 0.0f, -8.0f, 0.75f, true,
              kWaveSaw, 0.0f, 8.0f, 0.75f, true,
              0.02f,
              0.08f, 0.35f, 0.6f, 0.25f,
              kFilterLowpass, 800.0f, 1.8f, 3200.0f,
              0.12f, 0.4f, 0.5f, 0.25f,
              true, kWaveSine, 0.8f, 6.0f, kLfoPitch,
              false, 10.0f, 0.05f,
              true, 0.28f, 0.3f, 0.15f,
              true, 1.8f, 0.22f,
              0.85f, 0 } },

        // ---- Retro Arcade Arp ----
        { "retro-arcade-arp", "Retro Arcade Arp", "Arp",
          SynthParams{
              kWaveSquare, 0.0f, 0.0f, 0.8f, true,
              kWaveTriangle, 12.0f, 10.0f, 0.4f, true,
              0.0f,
              0.002f, 0.08f, 0.0f, 0.08f,
              kFilterLowpass, 2200.0f, 1.0f, 0.0f,
              0.01f, 0.1f, 0.0f, 0.08f,
              true, kWaveSquare, 8.0f, 45.0f, kLfoAmplitude,
              true, 5.0f, 0.08f,
              true, 0.15f, 0.5f, 0.3f,
              false, 1.0f, 0.1f,
              0.75f, 1 } },

        // ---- Annihilator Wave FX ----
        { "industrial-noise-fx", "Annihilator Wave FX", "FX",
          SynthParams{
              kWaveSquare, -7.0f, -50.0f, 0.6f, true,
              kWaveSaw, 11.0f, 50.0f, 0.6f, true,
              0.9f,
              0.3f, 1.5f, 0.2f, 1.2f,
              kFilterBandpass, 400.0f, 8.0f, -8000.0f,
              0.8f, 1.4f, 0.1f, 1.2f,
              true, kWaveSaw, 15.0f, 80.0f, kLfoPitch,
              true, 95.0f, 0.75f,
              true, 0.6f, 0.8f, 0.45f,
              true, 5.5f, 0.4f,
              0.6f, 0 } },
    };
    return presets;
}

} // namespace neuronx
