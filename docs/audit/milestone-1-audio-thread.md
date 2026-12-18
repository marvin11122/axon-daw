# MILESTONE 1 — Audio-Thread & Allokationsaudit

**Status:** VERIFIED (read-only audit; keine Codeänderungen in diesem Meilenstein)
**Datum:** 2026-12-18
**Scope:** `Engine::process` (RT-Callback) und alles, was es pro Block aufruft.
**Methode:** statische Code-Inspektion + Minimal-Compiles. Keine runtime-Profiling-
Behauptungen in diesem Dokument (siehe „Nicht geprüft").

---

## RT-Callback-Pfad (Aufrufkette)

```
audio_alsa thread
  └─ Engine::process(outL, outR, n)            axon.cpp:668
       ├─ snapshot()  [1× atomic_load]          axon.cpp:675 / axon.h:265
       ├─ liveNotes_ ring drain                  axon.cpp:684-705
       │    └─ std::atomic_load(&instruments_[ch])   axon.cpp:689
       │    └─ held_.push_back(...)                    axon.cpp:693
       ├─ step scheduling                        axon.cpp:708-755
       │    └─ triggerChannel()                   axon.cpp:653
       │         ├─ std::atomic_load(&instruments_[ch])  axon.cpp:654
       │         └─ held_.push_back(...)                axon.cpp:660
       ├─ note-off sweep (held_)                 axon.cpp:758-766
       └─ per-channel render                     axon.cpp:776-800
            ├─ std::atomic_load(&instruments_[ch])     axon.cpp:780
            ├─ inst->render(tmpL, tmpR, n)             axon.cpp:784
            ├─ std::atomic_load(&fx_[ch])              axon.cpp:785
            ├─ fx->process(tmpL, tmpR, n)              axon.cpp:786  → FxChain::process
            └─ channelMeters_[ch].push(...)            axon.cpp:799
```

---

## P0 — Allokationen im RT-Pfad  (verletzt §1.1)

### F1 — FX wet/dry Dry-Copy-Puffer  **[REGRESSION, selbst eingeführt]**
- **Ort:** `FxChain::process`, `std::vector<float> dryL(l, l+n), dryR(r, r+n)` in
  **5** FX-Zweigen: `Filter`, `Bitcrush`, `Phaser`, `EQ`, `Width`.
- **Problem:** `FxChain::process` wird im Audio-Callback aufgerufen
  (`Engine::process:786`). `std::vector`-Konstruktion allokiert **pro Aufruf**.
  Diese Zeilen wurden im Baseline-Meilenstein (0483dae) als Teil des
  wet/dry-Mix-Fixes eingeführt.
- **Schwere:** P0. malloc/free im Audio-Callback → nichtdeterministische Latenz,
  XRUN-Risiko, Priority-Inversion-Quelle.
- **Fix-Richtung:** vorallozierte Scratch-Puffer als `FxChain`-Member
  (`std::array<float, kMaxBlockSize>` oder reservierter Puffer), keine
  Container-Kopie im Callback.

### F2 — `held_`-Vektor kann reallocieren
- **Ort:** `std::vector<Held> held_` (axon.h:344), `reserve(256)` (axon.cpp:504),
  `push_back` bei axon.cpp:660, 693, 738.
- **Problem:** `reserve` ist eine **Kapazitätsvorlage, keine Obergrenze**. Bei
  > 256 gleichzeitig geplanten Notes reallociert `push_back` → Allokation im
  RT-Pfad. Nicht bounded durch Polyphonie-Zusicherung.
- **Schwere:** P0 (unbounded → Allokation).
- **Fix-Richtung:** festes Kapazitäts-Pool/Ring mit explizitem Overflow-Zähler
  (analog `liveNotes_`/`midiCap_`), deterministisches Drop-Verhalten bei Volle.

### F3 — VST3 `events.reserve(numEvents)`
- **Ort:** `vst3_host.cpp:593` `im.events.events.reserve((size_t) numEvents)`.
- **Problem:** `reserve` allokiert beim ersten Aufruf bzw. bei Wachstum.
  Event-Zahl ist i.d.R. klein, aber die Allokation ist nicht garantiert
  vermieden.
- **Schwere:** P1 (bounded in der Praxis, aber unsauber).
- **Fix-Richtung:** vorallozierter Event-Puffer mit fester Kapazität.

---

## P0 — Blockierende Locks im RT-Pfad  (verletzt §1.2, §3)

### F4 — VST3 `Instance::process()` nimmt `std::mutex`
- **Ort:** `vst3_host.cpp:623` `std::lock_guard<std::mutex> lock(im.pendingMutex)`
  inside `process()`. Derselbe Mutex wird von `setParam()` (UI-Thread) bei
  `vst3_host.cpp:677` gehalten.
- **Problem:** Hält der UI-Thread `pendingMutex` (in `setParam`) während der
  Audio-Thread `process()` aufruft, **blockiert der Audio-Thread**. Das ist eine
  blockierende Lock im Echtzeitpfad → Priority-Inversion / XRUN.
- **Schwere:** P0. Directive §3: „`Instance::process()` darf nicht unkontrolliert
  mutex-geschützt sein."
- **Fix-Richtung:** lock-freie SPSC-Parameter-Queue (UI → Audio), kein Mutex im
  Callback. Nur ein Producer (UI) / ein Consumer (Audio) → SPSC legitim.

---

## P0/P1 — Data Races  (verletzt §1.4, §2)

### F5 — `channels_` ungesynchronisiert UI-write / audio-read
- **Ort:** `std::array<ChannelState, kMaxChannels> channels_` (axon.h:327),
  **plain, nicht-atomic**.
  - UI schreibt: `.kind`, `.isDrumKit`, `.basePitch`, `.vstPath`, `.fx[slot]`,
    `.gain`, `.pan`, `.mute`, `.solo` (main.cpp + `loadSynth`/`loadDrums`/`setFx`).
  - Audio liest: `.mode` (axon.cpp:733), `.solo` (773), `.mute`/`.solo` (778),
    `.gain`/`.pan` (788-789), `.basePitch` (658).
- **Problem:** kein Atomik-/Snapshot-/Command-Mechanismus. Nach C++-Standard
  **UB (data race)**. Auf x86-64 sind ausgerichtete Skalar-Lese-/Schreibzugriffe
  hardware-seitig atomar, daher sind gerissene Reads unlikely — aber es bleibt
  UB und die Directive §1.4 verlangt begründete Atomik/Snapshot/Kommando.
- **Schwere:** P0 (Korrektheits-/UB-Befund), praktische Severity mittel.
- **Fix-Richtung:** atomare Skalar-Parameter ODER Snapshot-/Command-Übernahme an
  Blockgrenze. **Keine pauschale `std::atomic`-Umbauung** (Directive §1.4):
  Typ/Konsistenz/Speicherordnung einzeln begründen.

### F6 — Instrument-/FX-Pointer via deprecated `std::atomic_load/store`
- **Ort:** `instruments_`/`fx_` sind `std::array<std::shared_ptr<...>>`
  (plain, axon.h:328-329). Zugriff über **freistehende** `std::atomic_load/store`
  (axon.cpp:567, 601, 607, 619, 654, 664, 689, 734, 780, 785).
- **Problem:**
  1. Freistehende `std::atomic_load/store` auf `shared_ptr` sind in **C++20
     deprecated** (Projekt ist C++20).
  2. **Inkonsistent** zu `snapshot_`, das `std::atomic<std::shared_ptr<Snapshot>>`
     (axon.h:318) mit Member-`.load()/.store()` nutzt.
  3. Lock-free auf libstdc++/x86-64 (atomare Refcount), aber **nicht
     standard-garantiert** wait-free.
- **Schwere:** P1 (Konsistenz/Portabilität), kein akuter Crash.
- **Fix-Richtung:** vereinheitlichen auf `std::atomic<std::shared_ptr<...>>`
  ODER explizite Command-Queue für Instrument-/FX-Wechsel.

---

## P1 — RT-Destruktions-Risiko  (verletzt §1.3)

### F7 — Instrument-/Snapshot-Destruktion kann im RT-Thread laufen
- **Ort:** Audio-Thread hält lokale `shared_ptr`-Kopien via `atomic_load`
  (axon.cpp:689, 734, 780, 785; `snapHolder` axon.cpp:675).
- **Problem:** Swappt der UI-Thread ein Instrument (`atomic_store` neues Objekt),
  ist die lokale Kopie des Audio-Threads ggf. die **letzte Referenz** → Destruktor
  läuft **im Audio-Callback**. Instrument-Destruktoren (Synth/Drum/Sampler/VST,
 内含 Vektoren/Strings) können deallozieren. Analog für `Snapshot`
  (`playlist`/`notes`-Vektoren).
- **Schwere:** P1 (tritt nur auf, wenn UI-Referenz bereits frei ist).
- **Fix-Richtung:** „retired instruments"-Liste, die der **UI-/Non-RT-Thread**
  bereinigt, oder Double-Buffering mit definiertem Freigabezeitpunkt. Keine
  unkontrollierte Freigabe im Callback.

---

## Dokumentationspflicht  (§1.2: „lock-free ≠ wait-free")

### F8 — Tatsentliche Synchronisations-Garantien dokumentieren
- `std::atomic<std::shared_ptr>` und freistehende `atomic_load/store`: auf
  libstdc++/x86-64 **lock-free**, aber die Garantie „wait-free" ist
  implementationsabhängig und wird vom Standard nicht zugesichert.
- **Aktion:** tatsächliche Garantien + getestete Annahmen in Doku festhalten,
  bevor auf „lock-free" im RT-Pfad vertraut wird.

---

## Clean — keine Verletzung gefunden

- `Meter::push` (dsp.h:318): nur Atomics + Arithmetik, **allokationsfrei**.
- `liveNotes_`: fest `std::array<LiveNote, 512>` Ring (axon.h:354). **Gut.**
- `queueMidi`/`queueLiveNote`: fest-Kapazitäts-Ringe mit Overflow-Drop
  (axon.cpp:623-633). **Gutes Muster** — Vorlage für F2/F4-Fix.
- Instrument-`render()`-Pfade (Synth/Drum/Sampler/neuronx): keine Allokationen
  im Scan gefunden (tiefe pro-Funktions-Verifikation = Follow-up).
- `snapshot()`: **ein** `atomic_load` pro Callback (nicht pro Block). Akzeptabel.

---

## Nicht geprüft (offenlegung)

- **Kein** runtime-Profiling, kein perf/VTune, kein XRUN-Zählen in diesemlauf.
- **Kein** ThreadSanitizer-/ASAN-Lauf (MILESTONE 6).
- Tiefe Allokations-Verifikation der Instrument-`render()`-Inneren nur per
  grep-Stichprobe, nicht vollständig.
- VST3-Plugin-Verhalten hinter `im.processor->process(data)` (Blackbox).

---

## Fix-Reihenfolge (Vorschlag, separate Commits)

1. **F1** (Regression, P0): FX-Scratch-Puffer vorallozieren. *Am dringendsten,
   da selbst eingeführt.*
2. **F4** (P0): VST3 SPSC-Param-Queue, Mutex aus `process()` entfernen.
3. **F2** (P0): `held_` → festes Pool/Ring + Overflow-Zähler.
4. **F5** (P0/P1): `channels_`-Synchronisation (begründete Atomik/Snapshot).
5. **F6+F7** (P1): Instrument-Lifecycle vereinheitlichen + deferred retirement.
6. **F3** (P1): VST3-Event-Puffer vorallozieren.
7. **F8**: Garantien dokumentieren.

Jeder Fix = eigener, reviewbarer Commit mit Test.
