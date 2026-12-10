# AXON

**AXON** is a minimal but real FL Studio–style digital audio workstation written in
C++20 from scratch — no JUCE, no Qt, no RtAudio/PortAudio. It features a lock-free
audio engine, a direct ALSA backend, a raw VST3 host (dlopen → Steinberg interfaces),
and an FL Studio–inspired SDL2/OpenGL + Dear ImGui interface.

> **Status:** Working prototype. Loads and plays VST3 instruments (verified with
> NEURON-X and Aureus Imperial II), step sequencer, piano roll, playlist, mixer,
> project save/load, WAV export. All engine tests pass (34/34). Real-time factor
> ≈83× on a single thread.

![AXON screenshot — FL Studio–style layout](docs/axon-screenshot.png)

---

## Features

| Area | What's included |
|------|-----------------|
| **Engine** | Immutable `Snapshot` song model published atomically; audio thread never locks or allocates |
| **Instruments** | NEURON-X synth (ported), 4-voice drum kit, sampler, VST3 instrument adapter |
| **Effects** | 6 insert FX slots per channel: Filter, Drive, Chorus, Delay, Reverb, Comp |
| **VST3 Host** | Raw dlopen host against Steinberg VST3 SDK (`IComponent`/`IAudioProcessor`/`IEditController`/`IPlugView`), X11 XEmbed editor embedding |
| **Sequencer** | FL Studio–style step rack (F6), piano roll (F7), playlist/arrangement (F5) |
| **Mixer** | Per-channel faders, pan, mute/solo, peak/RMS meters, master tanh soft-clip limiter |
| **Audio** | Own ALSA backend (48 kHz, 256-frame quantum, XRUN recovery) on top of PipeWire/ALSA |
| **UI** | SDL2 + OpenGL2 + Dear ImGui 1.91.5, FL color scheme, F5–F10 shortcuts |
| **IO** | Project save/load (text + base64 VST state), WAV export (offline render) |
| **Performance** | SSE2-optimized stereo mixing; ≈83× real-time on 1 thread |

---

## Quick Start

### Prerequisites (Debian/Ubuntu)

```bash
sudo apt-get install -y \
  build-essential cmake ninja-build \
  libsdl2-dev libgl1-mesa-dev libglu1-mesa-dev \
  libasound2-dev libx11-dev libxcursor-dev libxrandr-dev libxinerama-dev \
  libxi-dev libxfixes-dev libxext-dev
```

### Build

```bash
git clone <your-fork>/axon-daw.git
cd axon-daw

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DAXON_BUILD_UI=ON
cmake --build build -j $(nproc)
```

### Run

```bash
# Needs an X11 display
export DISPLAY=:0
./build/axon
```

**Keyboard shortcuts (FL Studio style):**

| Key | Action |
|-----|--------|
| `Space` | Play / Stop |
| `F5` | Toggle Playlist |
| `F6` | Toggle Channel Rack (step sequencer) |
| `F7` | Toggle Piano Roll |
| `F8` | Toggle Browser |
| `F9` | Toggle Mixer |
| `F10` | Toggle Song mode / Pattern mode |
| `F2` | Toggle AXON / FL layout |

### Run the test suite

```bash
./build/axon_tests              # 34 checks — DSP, instruments, FX, determinism, concurrency
AXON_VST3_PATH=$HOME/.vst3 ./build/axon_vst3_test   # VST3 scan + NEURON-X process + state round-trip
AXON_VST3_PATH=$HOME/.vst3 ./build/axon_integration_test  # VST3 instrument inside the engine channel
```

All tests pass (0 failures).

---

## Architecture

```
AXON
├── src/core/
│   ├── axon.h/.cpp          # Song model, engine, instruments, FX chain, scheduler, WAV I/O
│   ├── dsp.h                # Scalar DSP primitives (Svf, Biquad, Adsr, Reverb, Meter)
│   ├── dsp_simd.h           # SSE2-optimized stereo mixing + master limiter
│   ├── audio_alsa.h/.cpp    # Direct ALSA backend (no RtAudio/PortAudio)
│   ├── neuronx_synth.h      # NEURON-X synth engine (first-class AXON instrument)
│   ├── neuronx_presets.h    # Factory presets
│   ├── vst3_host.h/.cpp     # Raw VST3 host: dlopen, factory, component/controller, X11 XEmbed
│   └── vst_instrument.h     # VST3 → Instrument adapter
├── src/ui/
│   ├── main.cpp             # SDL2 + OpenGL + ImGui frontend, FL Studio–style layout
│   └── fl_layout.h          # FL theme colors, step buttons, knobs, meters
├── third_party/
│   ├── imgui/               # Dear ImGui 1.91.5 (vendored)
│   └── vst3sdk/             # Steinberg VST3 SDK pluginterfaces + base sources
├── tests/
│   ├── engine_test.cpp      # 34 engine/DSP checks
│   ├── vst3_host_test.cpp   # VST3 host verification
│   └── integration_test.cpp # VST3 inside engine channel
└── CMakeLists.txt
```

### Concurrency model (first principles)

- **Immutable `Snapshot`** (patterns, notes, playlist, BPM) is built on the UI thread and
  published with one `std::atomic_store`; the audio thread does one `std::atomic_load`
  per 64-sample control block.
- **Instruments and FX chains** are `shared_ptr`-swapped per channel, so a channel can be
  re-loaded while audio keeps running.
- **Audio thread never locks, never allocates, never calls into the GUI.**
- **SIMD mixing** (`dsp_simd.h`) processes 4 stereo samples per SSE `__m128` chunk.

---

## VST3 Hosting

AXON loads VST3 plugins natively — no wrapper, no JUCE hosting layer:

1. `dlopen` the `.vst3/Contents/x86_64-linux/*.so`
2. Query `GetPluginFactory()` → `IPluginFactory`
3. `createInstance(IComponent::iid)` → component
4. `createInstance(IEditController::iid)` → controller (parameter UI + automation)
5. `IPlugView::attached(X11 window ID, "X11EmbedWindowID")` → embed editor in an SDL2 window

Verified with NEURON-X (2121 parameters, editor embeds, state round-trip 1869 bytes) and
Aureus Imperial II (2150 parameters).

---

## Design Philosophy

- **No frameworks in the audio path.** Only the C++ standard library, ALSA, and SSE
  intrinsics touch audio.
- **Lock-free realtime.** The audio thread reads one atomic snapshot per block and never
  blocks.
- **Own everything.** DSP, WAV I/O, ALSA backend, VST3 host, ImGui bindings — all written
  or vendored directly, no transitive dependency risk.
- **FL Studio workflow.** Step rack → piano roll → playlist → mixer, with F5–F9 panel
  toggles and Song/Pattern mode (F10).

---

## License

Apache License 2.0 — see [LICENSE](LICENSE).

---

## Contributing

AXON is an early-stage prototype. Contributions are welcome — please open an issue first to
discuss larger changes.

1. Fork the repo
2. Create a feature branch (`git checkout -b feature/your-feature`)
3. Commit your changes (`git commit -m "Add ..."`)
4. Push to the branch (`git push origin feature/your-feature`)
5. Open a Pull Request

Please run `./build/axon_tests` and ensure all 34 checks pass before submitting.

---

## Acknowledgments

- **Steinberg** — VST3 SDK headers (vendored under `third_party/vst3sdk/`)
- **Dear ImGui** — Omar Cornut and contributors (vendored under `third_party/imgui/`)
- **SDL2** — Simple DirectMedia Layer
- **ALSA / PipeWire** — Linux audio stack
- **Image-Line FL Studio** — UI/UX design inspiration

---

*AXON — built from first principles, for people who want their DAW to be their own.*
