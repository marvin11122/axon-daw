# AXON_ENGINE_AUDIT — Evidence-Baseline (Milestone Ω)

**Projekt:** AXON — C++20 nativer Audio-Engine / DAW  
**Branch:** `stabilization/axon-1.0` (abzweigt von `feature/ux-fork` / `main`)  
**Stand:** 2026-12-18  
**Umgebung:** Intel Xeon X5650 (12 Threads), g++ 14.2.0, cmake 3.31.6, ninja, CMAKE_BUILD_TYPE=Release  
**Status:** VERIFIED (Build + Tests grün, siehe §7) — keine grossen Refactorings vor diesem Dokument (siehe §8).

---

## 1. First-Party-Dateiliste

Alle Eigenimplementierungen (ohne `third_party/{imgui,vst3sdk}`):

### `src/core/` — Audio-Engine
| Datei | Inhalt |
|-------|--------|
| `axon.h` | Song-Modell, `ChannelState`, `FxChain`, `Engine`, Instrument-Abstraktion, DSP-Primitiven-Deklarationen |
| `axon.cpp` | `Engine::process` (Audio-Callback), `FxChain::process`, Instrument-Render, WAV-I/O, Snapshot-Publishing |
| `dsp.h` | DSP-Primitiven: `Svf`, `Biquad`, `Adsr`, `DelayLine`, `AlgoReverb`, `Meter`, `FastRng`, Oscillatoren |
| `dsp_simd.h` | SSE-SIMD-Helfer (`load4/store4`, `masterTanh`, `peakStereo`, `rmsStereo`, `clearBuf`, `mixMonoToStereo`, …) |
| `neuronx_synth.h` | NEURON-X Synth-Engine (`neuronx::SynthEngine`, `oscSample`) |
| `neuronx_presets.h` | NEURON-X Preset-Definitionen |
| `vst3_host.h` / `vst3_host.cpp` | VST3-Host: Plugin-Scan, `Instance` (`process`, `setParam`, `getParam`), `ParamQueue`, `ParamChanges` |
| `vst_instrument.h` | VST-Instrument-Wrapper |
| `audio_alsa.h` / `audio_alsa.cpp` | ALSA-Audio-Backend (Callback → `Engine::process`) |

### `src/ui/` — GUI
| Datei | Inhalt |
|-------|--------|
| `main.cpp` | SDL2/ImGui-Oberfläche, Transport, Kanal-Strip, FX-Rack, Projekt-Laden/Speichern, `ChannelState`-Schreibzugriffe |
| `fl_theme.h` | Farb-Theme (FL-Studio/Gemini-Style) |
| `fl_layout.h` | ImGui-Layout-Helfer (Panels, Slider, Meter) |

### `tests/`
| Datei | Inhalt |
|-------|--------|
| `engine_test.cpp` | DSP-, Instrument-, FX-, Engine-, Concurrency-Tests (52 Checks) |
| `integration_test.cpp` | Headless VST3-Host-Test |
| `vst3_host_test.cpp` | VST3-Host-Test (Plugin-Instantiierung, Parameter, Prozess, State) |

### Build-Konfiguration
| Datei | Inhalt |
|-------|--------|
| `CMakeLists.txt` | C++20, `axon_core`, `axon_tests`, optionale GUI (`axon`, `axon_imgui`, `axon_vst3`), ALSA, SDL2, OpenGL |

---

## 2. Call-Graph des Audio-Callbacks

Eintritt: ALSA-Audio-Thread ruft `Engine::process(outL, outR, n)` (axon.cpp, ca. Zeile 668).

```
audio_alsa thread
└─ Engine::process(outL, outR, numSamples)                 axon.cpp
   ├─ memset(outL/outR, 0)                                 [RT-safe]
   ├─ snapshot()          [1× atomic_load pro Callback]    axon.h / axon.cpp
   │   └─ const Snapshot& song (immutable)
   ├─ liveNotes_ Ring drain (SPSC, fest 512)               axon.cpp
   │   ├─ instruments_[ch].load()                          [F6 FIXED: atomic member]
   │   ├─ inst->noteOn/noteOff
   │   └─ holdNote(ch, pitch, offAtSample)                 [F2 FIXED: fixed array]
   ├─ Step-Scheduling                                       axon.cpp
   │   └─ triggerChannel(ch, ...)                          axon.cpp
   │       ├─ instruments_[ch].load()                      [F6 FIXED]
   │       ├─ inst->noteOn(pitch, velocity)
   │       └─ holdNote(...)                                [F2 FIXED]
   ├─ Note-Off Sweep (held_)                                axon.cpp
   │   ├─ releaseChannel → inst->noteOff
   │   └─ swap-with-last Entfernung (keine Reallokation)    [F2 FIXED]
   ├─ Pro-Kanal-Render                                      axon.cpp
   │   ├─ instruments_[ch].load()                          [F6 FIXED]
   │   ├─ inst->render(tmpL_, tmpR_, n)                    [instrument-spezifisch, allokationsfrei nach prepare]
   │   ├─ fx_[ch].load()                                   [F6 FIXED]
   │   ├─ fx->process(tmpL_, tmpR_, n)                     → FxChain::process (axon.cpp)
   │   │   ├─ Filter / Bitcrush / Phaser / EQ / Width      [F1 FIXED: std::array-Scratch + Chunking]
   │   │   │   └─ dryL_/dryR_ (std::array<float, kMaxBlockSize>)
   │   │   ├─ Drive / Chorus / Delay / Reverb / Comp       [kein Dry-Puffer, direkt auf L/R]
   │   └─ Gain/Pan-Mix (channels_.gain/.pan/.mute/.solo)   [F5 FIXED: atomare Skalare]
   │   └─ channelMeters_[ch].push(peak, rms)               [allokationsfrei]
   └─ Master                                                axon.cpp
       ├─ simd::masterTanh(l, r, n, mg)                    [SSE, allokationsfrei]
       ├─ simd::peakStereo / rmsStereo                     [allokationsfrei]
       └─ masterMeter_.push(peak, rms)
```

Kern-Garantie: `Engine::process` schreibt absolut in den Ausgabebuffer, allokiert nicht, sperrt nicht, ruft keine GUI auf.

---

## 3. Allocation-Map

| Stelle | Datei:Zeile | Wann | RT-sicher? | Status |
|--------|-------------|------|------------|--------|
| `held_.reserve(256)` | axon.cpp:prepare | Startup | n/a (vor RT) | e9ae397 |
| `held_` push_back (alt) | axon.cpp (vor F2) | pro Note | **NEIN** (realloc >256) | **F2 FIXED** → `std::array<Held,256]+heldCount_` |
| `dryL/dryR` `std::vector` (alt) | axon.cpp:FxChain::process | pro FX-Block | **NEIN** (malloc/free pro Aufruf) | **F1 FIXED** → `std::array`-Scratch + Chunking |
| `im.events.events.reserve(numEvents)` | vst3_host.cpp:Instance::process | pro VST3-Block | Grenzfall (klein, aber nicht garantiert vermieden) | **F3 FIXED** (a51264a) → Kapazität in `create()` vorreserviert, `process()` capped |
| `renderOffline: out.assign(total*2, 0.0f)` | axon.cpp:renderOffline | Offline-Export | n/a (nicht RT) | e9ae397 |
| `std::make_shared<Snapshot>` | main.cpp / Engine::publish | UI-Thread | n/a (nicht RT) | e9ae397 |
| `std::make_shared<Instrument/FxChain>` | axon.cpp:setChannelInstrument/setFx | UI-Thread (Laden) | n/a (nicht RT) | e9ae397 |
| `im.silence.assign(...)` | vst3_host.cpp:setup | Startup | n/a | e9ae397 |

**RT-Allokationen: 0** (nach F1+F2+F3) im Audio-Callback-Pfad. F7 entfernt RT-Zerstörung (kein `shared_ptr`-Destruktor im Callback).

---

## 4. Thread-Ownership-Map

| Objekt | Besitzer (Schreiber) | Leser | Synchronisation |
|--------|---------------------|-------|-----------------|
| `snapshotPtr_`/`snapshotOwner_` | UI (`publish`, `atomic_store` release + Owner) | Audio (`atomic_load` acquire, 1×/Callback) | Roh-Zeiger `atomic<const Snapshot*>` (lock-free) + Besitz via `snapshotOwner_`, alte Snapshots via `drainRetired` [F6/F7 DONE] |
| `instruments_[ch]` / `instrumentOwners_` | UI (`setChannelInstrument`) | Audio (`load`) | Roh-Zeiger `atomic<Instrument*>` (lock-free) + Besitz via `instrumentOwners_` [F6/F7 DONE] |
| `fx_[ch]` / `fxOwners_` | UI (`setFx`) | Audio (`load`) | Roh-Zeiger `atomic<FxChain*>` (lock-free) + Besitz via `fxOwners_` [F6/F7 DONE] |
| `channels_[ch]` (mode, basePitch, gain, pan, mute, solo) | UI (`main.cpp`) | Audio (`process`) | atomare Skalare [F5 FIXED] |
| `channels_[ch]` (name, kind, isDrumKit, vstPath, fx) | UI (`main.cpp`) | UI nur (nicht im Audio-Pfad gelesen) | UI-seitig, kein Audio-Race |
| `held_` | Audio nur | Audio nur | audio-thread-lokal, kein Cross-Thread-Zugriff |
| `liveNotes_` / `midiCap_` | UI (Schreiber) | Audio (Leser) | SPSC-Ring, fest 512/256 |
| `pendingParams` / `changes_[2]` (VST3) | UI (`onEdit`/`setParam`) | Audio (`process`) | lock-free SPSC Double-Buffer [F4 FIXED] |
| VST3 `processor`/`controller` | VST3-Plugin-Thread | Audio (`process`) | Plugin-intern (Blackbox, nicht verifiziert) |

---

## 5. Plugin-Lifecycle-Diagramm (VST3)

```
scanBundle()                              [Startup, UI-Thread]
   └─ resolveBinary → dlopen(GetPluginFactory)
   └─ für jedes Plugin: createInstance → IComponent + IEditController

Instance::setup()                         [Startup / UI-Thread]
   ├─ setBusArrangements, activateBus
   ├─ prepare (sampleRate, maxBlock)
   └─ silence-Buffer assign

Instance::setParam(id, value)             [UI-Thread, beliebig oft]
   ├─ controller->setParamNormalized(id, v)
   ├─ changes_[wi].queues.clear(), addPoint   [lock-free SPSC, F4 FIXED]
   ├─ changesWriteIdx.store(...) (release)
   └─ paramCache[i].store(v, relaxed)

Instance::process(l, r, n, events)        [Audio-Thread, pro Block]
   ├─ events.events.clear/reserve/push     [F3 OFFEN: reserve kann allokieren]
   ├─ changesReadIdx.load, changes_[ri] konsumieren   [lock-free SPSC]
   ├─ data.inputParameterChanges = &changes_[ri]
   ├─ processor->process(data)             [VST3-Plugin, Blackbox]
   └─ return kResultOk

Instance::~Instance / shutdown            [Shutdown, UI-Thread]
   └─ processor/controller Release, dlclose
```

---

## 6. Konkrete Race-Risiken

| ID | Ort | Risiko | Schwere | Status |
|----|-----|--------|---------|--------|
| F1 | `FxChain::process` 5× `std::vector<float>` Dry-Copy | malloc/free im Audio-Callback → XRUN/Priority-Inversion | P0 | **FIXED** (a570cee) |
| F2 | `std::vector<Held> held_` (reserve 256, unbound push_back) | Reallokation im Audio-Callback bei >256 Notes | P0 | **FIXED** (d17dd2c) |
| F3 | `vst3_host.cpp:Instance::process` `events.reserve(numEvents)` | Heap-Allokation im VST3-Prozess-Pfad (nicht garantiert vermieden) | P1 | **FIXED** (a51264a) → Kapazität in `create()` vorreserviert, `process()` capped |
| F4 | `Instance::process` `std::lock_guard(pendingMutex)` + `setParam` hält dasselbe Mutex | Audio-Thread blockiert, wenn UI Mutex hält → Priority-Inversion/XRUN | P0 | **FIXED** (198320d) → lock-free SPSC Double-Buffer |
| F5 | `channels_` plain: UI schreibt / Audio liest (mode, basePitch, gain, pan, mute, solo) | Formal Data Race (UB); auf x86-64 aligned-Scalar-Reads hardware-atomar, aber nicht standard-garantiert | P0/P1 | **FIXED** (6f8409f) → atomare Skalare + custom copy |
| F6 | `std::atomic_load/store` auf `shared_ptr` (instruments_/fx_) | C++20-deprecated Free-Functions; inkonsistent zu `snapshot_` | P1 | **FIXED** (e9ae397) → RT liest Roh-Zeiger `atomic<T*>`, `atomic<shared_ptr>` entfernt aus RT-Pfad |
| F7 | Audio-Thread hält lokale `shared_ptr`-Kopien (`snapHolder`, `inst`); UI swap kann letzte Referenz sein → Destruktor läuft im Audio-Callback (Instrument-Vektoren/Strings, Snapshot-Playlist/Notes) | Unkontrollierte Deallokation im RT-Thread (nur wenn UI bereits Referenz fallen ließ) | P1 | **DONE** (e9ae397: RT liest Roh-Zeiger `atomic<T*>`, zerstörung auf non-RT-Thread via drainRetired) |
| F8 | `std::atomic<shared_ptr>` lock-free, aber wait-free nicht standard-garantiert | Portabilität/Documentation | Doku | **DONE** (siehe §10: gemessene is_lock_free-Werte) |

**Akute Crash-Risiken:** keine mehr im Audio-Callback nach F1+F2+F4+F5+F6+F7.
**Verbleibend:** keine (alle F1-F8 abgeschlossen). Hinweis: VST3-Plugin `processor->process(data)` bleibt Blackbox (§9).

---

## 7. Build- und Testbaseline

**Konfiguration:** `cmake ..` (GUI ON, ALSA ON), `cmake --build . --target axon_tests axon axon_vst3_test`  
**Compiler:** g++ (Debian 14.2.0-19), C++20, `-O3 -fno-math-errno -ffp-contract=fast`, Warnungen `-Wall -Wextra` (keine `atomic_load/store`-Deprecation-Warnungen mehr nach F6)

| Target | Ergebnis |
|--------|----------|
| `axon_tests` | **52 Checks, 0 Failures → ALL TESTS PASSED** (DSP, Instrumente, FX, neue FX/Oszillatoren, Engine, Concurrency) |
| `axon_vst3_test` | **PASS (0 Failures)** — lädt echtes VST3-Plugin (Aureus Imperial II), `setParam`, `process` (finite, peak=0.57), State Save/Load Round-Trip |
| `axon` (GUI) | **Build clean** (exit 0, keine Fehler); Lauf benötigt Display (nicht verifiziert in dieser Sitzung) |

**Determinismus:** `Engine::renderOffline` liefert bitidentische Outputs für identische Instanzen (engine_test determinism-Check).

---

## 8. Priorisierte P0-Fixes (Reihenfolge, separater Commit pro Fix)

| Pri | ID | Fix | Commit | Status |
|-----|----|-----|--------|--------|
| 1 | F1 | FX Dry-Scratch-Puffer vorallozieren (`std::array` + Chunking), kein `std::vector` im Callback | a570cee | DONE |
| 2 | F4 | VST3 `pendingMutex` aus `process()` entfernen → lock-free SPSC Double-Buffer | 198320d | DONE |
| 3 | F2 | `held_` → festes `std::array<Held,256]` + `heldCount_`, Drop bei Overflow | d17dd2c | DONE |
| 4 | F5 | `channels_` Audio-Read-Skalare atomar (`mode`, `basePitch`, `gain`, `pan`, `mute`, `solo`) | 6f8409f | DONE |
| 5 | F6 | `std::atomic_load/store` auf `shared_ptr` → RT liest Roh-Zeiger `atomic<T*>` + epoch-basierte deferred destruction (F7) | e9ae397 | DONE — `atomic<shared_ptr>` (nicht lock-free) entfernt aus RT-Pfad |
| 6 | F3 | VST3 `events.reserve` → vorallozierter Event-Puffer fester Kapazität | a51264a | DONE |
| 7 | F7 | Retired-Instruments-Liste / deferred destruction (UI-Thread räumt auf, kein Destruktor im Callback) | e9ae397 | DONE — `snapshotPtr_`/`instruments_`/`fx_` raw atomics + `retire*`/`drainRetired` |
| 8 | F8 | Tatsächliche Synchronisations-Garantien (lock-free vs. wait-free) dokumentieren | e9ae397 | DONE (§10 mit gemessenen Werten) |

**Regel:** Jeder Fix = eigener, reviewbarer Commit mit Test. Kein Commit/Push ohne Autorisierung.

---

## 9. Offene Fragen / Unsicherheiten

- `std::atomic<float>` / `std::atomic<bool>` / `std::atomic<int>` sind auf x86-64/libstdc++ lock-free (gemessen, siehe §10).
- `std::atomic<std::shared_ptr<T>>` ist **nicht** lock-free (gemessen `is_lock_free()==0`); daher wurde `atomic<shared_ptr>` im RT-Pfad entfernt und durch Roh-Zeiger `atomic<T*>` + deferred destruction ersetzt (F6/F7, e9ae397). Reste: nur noch historische Notiz.
- VST3-Plugin `processor->process(data)` ist Blackbox; RT-Sicherheit des Plugins selbst nicht verifiziert (audit "Nicht geprüft").
- Kein ThreadSanitizer/ASAN-Lauf in dieser Sitzung (geplante MILESTONE 6).
- GUI (`axon`) läuft nicht ohne Display; Laufzeitverhalten der Oberfläche nicht verifiziert.

## 10. Gemessene Synchronisations-Garantien (F8)

Gemessen auf Debian 13.7 (Trixie), g++ 14.2.0, x86_64, libstdc++:

| Typ | `is_lock_free()` | RT-sicher im Callback? |
|-----|-----------------|------------------------|
| `std::atomic<float>` | 1 | Ja |
| `std::atomic<bool>` | 1 | Ja |
| `std::atomic<int>` | 1 | Ja |
| `std::atomic<std::shared_ptr<T>>` | **0** | **Nein** (kann intern sperren) |

Konsequenz: `atomic<shared_ptr>` (gemessen `is_lock_free()==0`) wurde aus dem RT-Pfad entfernt; `instruments_`/`fx_`/`snapshotPtr_` lesen jetzt Roh-Zeiger `atomic<T*>` (lock-free) mit epoch-basierter deferred destruction (F6/F7, e9ae397). `snapshot_`/`snapshotOwner_` wird 1× pro Callback gelesen — geringes, aber nicht nulles Risiko.

---