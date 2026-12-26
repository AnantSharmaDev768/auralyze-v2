# Auralyze v2

[![CI](https://github.com/AnantSharmaDev768/auralyze-v2/actions/workflows/ci.yml/badge.svg)](https://github.com/AnantSharmaDev768/auralyze-v2/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/AnantSharmaDev768/auralyze-v2)](https://github.com/AnantSharmaDev768/auralyze-v2/releases/latest)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](CMakeLists.txt)
[![C11 SDK](https://img.shields.io/badge/C%20ABI-C11%20DLL%20(74%20KB)-informational.svg)](docs/SDK_INTEGRATION.md)
[![License: MIT](https://img.shields.io/badge/License-MIT-green.svg)](LICENSE)

High-precision, real-time audio calibration and spatial DSP engine written in strict, zero-dependency C++20 with a stable pure-C11 shared ABI (`auralyze_c.dll`), native audio plugins (`CLAP`, `VST3`, standalone WASAPI), an offline CLI processor/benchmark suite, a native Windows WASAPI duplex system-wide bridge, and an interactive Dear ImGui Studio.

![Auralyze Studio v2.0 Live](docs/studio_live.png)

## Architecture & Signal Flow

Auralyze v2 strictly isolates platform-independent DSP inside `/core` from OS audio I/O, UI, IPC, and plugin wrappers:

```text
+------------------------------------------------------------------------------+
|  /core  (Zero-Dependency C++20 Static DSP Engine: auralyze_core)             |
|                                                                              |
|  AudioIn -> [Headphone AutoEQ] -> [8/32-Band Personal EQ] -> [TPT Crossfeed] |
|          -> [Loudness-Matched A/B] -> [Sample-Peak Limiter] -> AudioOut      |
+--------------------------------------+---------------------------------------+
                                       |
      +--------------------+-----------+-----------+--------------------+
      v                    v                       v                    v
+-----------+   +---------------------+   +------------------+   +-------------+
| hosts/cli |   | hosts/clap          |   | hosts/studio     |   | auralyze_c  |
| Offline   |   | CLAP / VST3 /       |   | Dear ImGui +     |   | Pure-C11    |
| WAV &     |   | WASAPI Standalone   |   | 60 FPS Pacer +   |   | OEM DLL     |
| Benchmark |   | (clap-wrapper)      |   | 2048-pt FFT      |   | (74 KB ABI) |
+-----------+   +---------------------+   +--------+---------+   +------+------+
                                                   |                    |
                  Crash-Safe Shared Memory IPC     |                    |
                  (Local\AuralyzeV2ControlV5 /     |                    |
                   AUR3: Packed TripleBuffer<T> +  |                    v
                   Drop-on-Full SPSC FFT Ring)     +---------> +-----------------+
                                                               | hosts/bridge    |
                  [Windows Apps] -> [VB-Cable] -> WASAPI In -> | Native WASAPI   |
                                                               | Duplex + MMCSS  |
                                                               | "Pro Audio" +   |
                                                               | IAudioClock     |
                                                               | -> Headphones   |
                                                               +-----------------+
```

```text
auralyze-v2/
├── core/                  # Zero-dependency C++20 DSP engine & pure-C11 ABI (auralyze_core, auralyze_c)
├── hosts/
│   ├── cli/               # Offline WAV processor & DSP benchmark runner (dr_libs)
│   ├── clap/              # CLAP, VST3, and WASAPI standalone host (clap-wrapper)
│   ├── bridge/            # Native Windows WASAPI duplex bridge, MMCSS "Pro Audio", IAudioClock & IPC
│   └── studio/            # Interactive Desktop Studio (Dear ImGui + GLFW + miniaudio WASAPI)
├── tests/                 # GoogleTest suite + RtZeroAllocTest + pure-C11 ABI + TSan IPC/soak tests (81/81)
└── docs/                  # OEM/B2B SDK integration guide & live Studio preview
```

### Core Engineering Guarantees
- **Zero Dependencies in `/core`**: `auralyze_core` depends solely on C++20 and compiler intrinsics (no `windows.h`, Win32, COM, JUCE, or third-party headers).
- **Hard Real-Time Safety (Proven via `RtZeroAllocTest`)**: Audio `process()` paths execute with zero heap allocations (verified by overriding global `operator new` / `operator new[]` across 200 modulated blocks), zero locks/mutexes, zero exceptions, zero I/O, and portable FTZ denormal protection (`ScopedDenormalGuard`: MXCSR FTZ/DAZ on x86/x64, FPCR FZ bit 24 on AArch64, documented no-op elsewhere). Non-finite input samples are sanitized at entry to `process()` and the sample-peak limiter runs **after** the loudness-matched A/B mix.
- **C11 ABI Firewall**: `auralyze_c` exports `auralyze_abi_version()` (`AURALYZE_C_ABI_VERSION = 0x00020102u`) and zero-parsing direct headphone EQ setters (`auralyze_set_headphone_preamp_db`, `auralyze_set_headphone_band`, `auralyze_clear_headphone_eq`). Audio `process()` paths are non-throwing (`noexcept`) by construction; `try / catch (...)` guards lifecycle/configuration boundaries returning `AURALYZE_ERR_INTERNAL`.
- **Compiler Hygiene & Cross-Platform CI**: Built cleanly with `/W4 /WX` (MSVC) and `-Wall -Wextra -Wpedantic -Werror` (Clang/GCC). All third-party dependencies are pinned to immutable release tags or exact Git commit SHAs (zero floating `master`/`main` branches). All 3 GitHub Actions jobs (`windows-msvc-release`, `linux-clang-asan-ubsan`, and `linux-clang-tsan`) pass.

## Verified Benchmarks & Hardware Soak (`v2.1.3`)

All **81 / 81** CTest targets (`auralyze_tests`, `CliBenchSmokeTest`, `CApiPureC11Test`, `RtZeroAllocTest`, `BridgeSelfTest`, and `BridgeFaultInjectionTest`) pass on Windows MSVC Release under `/W4 /WX`.

### DSP Throughput (`win-msvc-release`, `/O2 /W4 /WX`, 48 kHz Stereo)
Measured on `Intel(R) Core(TM) i5-7300HQ CPU @ 2.50GHz`, Windows x64 (`block=128`, `duration=30 s`, single logical core, `1.0 s` warm-up excluded):

| Workload | CPU Load | Real-Time Speedup | Notes |
| --- | --- | --- | --- |
| 10-Band AutoEQ | **1.02% CPU** | **97.78x RT** | Typical headphone correction profile |
| Full Chain (10-Band AutoEQ + Crossfeed + 1.5 ms Lookahead Limiter) | **1.06% CPU** | **94.09x RT** | Production end-to-end signal path |
| Worst-Case 32-Band EQ + Crossfeed + Limiter | **2.91% CPU** | **34.39x RT** | All 32 bands active & modulated |

### Signal Integrity (Coherent Least-Squares Residual, `f32` I/O)

| Measurement | Residual / THD+N | Notes |
| --- | --- | --- |
| Raw `float32` reference (`1 kHz`, `-6 dBFS`) | **-153.04 dB** | Input `float32` quantization floor baseline |
| Static 10-band EQ pass-through (`1 kHz`, `-6 dBFS`) | **-150.51 dB** | Linear pass-through with active 10-band EQ |
| Steady-state active limiter (`1 kHz`, `0 dBFS` → `-6 dBFS`) | **-153.05 dB** | `1.5 ms` lookahead > `0.5 ms` half-period (constant `-6.00 dB` GR) |
| Dynamic active limiter (`100 Hz`, `0 dBFS` → `-6 dBFS`, `50 ms` release) | **-48.01 dB** | `1.5 ms` lookahead < `5.0 ms` half-period (real release-envelope modulation) |

### Native Windows WASAPI Duplex Bridge & 2-Hour Hardware Soak
Measured with `auralyze_bridge.exe` (`v2.1.2`) routing `CABLE Output (VB-Audio Virtual Cable)` → `Speakers (Realtek High Definition Audio(SST))` at **48 kHz stereo `float32`**, **40 ms buffers** (`1,920` frames), **10 ms native engine period**, registered under **MMCSS `"Pro Audio"`**:

- **Duration & Continuity:** `7,260 s` (`2.017 hr`), `726` consecutive `10 s` rows (`0` timestamp gaps), `726,002` capture callbacks / `726,005` render callbacks (`348.48M` frames).
- **Fault Counters:** `cap_disc = 0`, `cap_silent = 0`, `ren_starve = 0`, `ring_overruns = 0`, and `1` ring underrun at `t = 7260 s`.
- **Callback Latency (percentiles of `10 s` interval maxima, vs `10,000 µs` native engine period):**
  - `max_cap_us`: p50 **`33.0 µs`** / p95 **`113.5 µs`** / p99 **`171.8 µs`** / global max **`255 µs`**
  - `max_ren_us`: p50 **`144.0 µs`** / p95 **`339.0 µs`** / p99 **`573.2 µs`** (`474.4 µs` excl. `t = 10 s`) / global max **`2,795 µs`** (true worst-case render callback across the run)
- **Live Hardware Fault-Injection Proof:** Verified both offline (`auralyze_bridge --self-test-faults`) and live on Windows WASAPI (`--fault-inject-stall-ms 250`): under a `250 ms` render stall, real hardware counters tripped non-zero (`ren_starve=1`, `ring_or=11`).

#### `v2.1.3` Render-Thread Ring Trim & 41.8-Minute Soak Verification
- **Lock-Free Ring Trim (`hosts/bridge`):** After pre-roll, if bridge ring fill exceeds `preroll + 2 × period` (using the active render device period), the render thread discards the oldest excess frames down to `preroll + frames_to_write` pre-pop (so post-pop fill returns cleanly to `preroll`) and applies a `5 ms` linear fade-in — zero allocations and zero locks on the real-time path. Logs `ring_fill`, `ring_trims`, and `ring_trimmed_frames` in both `[SOAK]` stdout and CSV.
- **Verified Live Hardware Stall Tests (`v2.1.3`):**
  - `250 ms` render stall: `ren_starve=1`, `ring_or=13`, `ring_trims=1`, `ring_trimmed=4352`, `ring_fill` returned to `1440` frames (`30 ms`) and held steady.
  - `60 ms` render stall: `ren_starve=1`, `ring_or=0`, `ring_trims=1`, `ring_trimmed=960`, `ring_fill` returned to `1920` frames (`40 ms`) and held steady.
- **Verified 41.8-Minute (`2,510 s`) `v2.1.3` Hardware Soak (`soak_30m_v213.csv`):**
  - `251` consecutive `10 s` rows (`0` timestamp gaps), `251,007` capture callbacks / `251,007` render callbacks (`120.48M` frames).
  - Fault counters: `cap_disc = 0`, `cap_silent = 0`, `ren_starve = 0`, `ring_underruns = 0`, `ring_overruns = 0`, `ring_trims = 0`, `ring_trimmed_frames = 0` (`0` false trims).
  - `ring_fill`: steady at `1440–1920` frames (`min = 1440`, `p50 = 1440.0`, `max = 1920`).
  - Callback latency (percentiles of `10 s` interval maxima, vs `10,000 µs` native engine period):
    - `max_cap_us`: min **`19 µs`** / p50 **`29.0 µs`** / p95 **`104.0 µs`** / p99 **`144.0 µs`** / global max **`206 µs`** (`t = 50 s`)
    - `max_ren_us`: min **`100 µs`** / p50 **`139.0 µs`** / p95 **`323.0 µs`** / p99 **`1,605.0 µs`** / global max **`2,093 µs`** (`t = 130 s`)

### DSP Modules
1. **Cytomic 64-bit TPT State-Variable Filter (`TptSvf`)** — Topology-preserving linear trapezoidal integration in IEEE-754 double precision supporting Bell, Low/High Shelf, Low/High Pass, Notch, BandPass, and AllPass topologies, verified within `< 0.01 dB` of analytical RBJ transfer functions.
2. **32-Band Stereo Parametric EQ (`ParametricEq`)** — Lock-free SPSC parameter updates, exponential frequency/Q/gain smoothing, zero-trig steady state, and click-free bypass crossfade (Headphone AutoEQ stage + Personal EQ stage).
3. **Zero-Alloc AutoEQ Parser (`parse_autoeq_text`)** — Locale-independent parser for EqualizerAPO / AutoEQ profiles (`Preamp`, `Filter N: ON/OFF ...`) handling UTF-8 BOM, CRLF, comments, and up to 32 bands without allocating memory.
4. **Clean-Room TPT Bauer Crossfeed (`Crossfeed`)** — Complementary 64-bit 1-pole TPT crossfeed on `(L - R)` with `Subtle`, `Medium`, and `Strong` presets while remaining bit-exact transparent on mono signals.
5. **Sample-Peak Lookahead Limiter (`LookaheadLimiter`)** — Circular O(1) amortized monotonic min-deque envelope with boxcar smoothing aligned to the audio delay line, enforcing strict sample-peak ceilings **after** the loudness-matched A/B mix. Inter-sample true peaks require ~1 dB DAC headroom or future 4x oversampling.
6. **Loudness-Matched A/B & Personal Sound Calibrator** — Latency-aligned dry/wet RMS loudness matching plus a multi-axis perceptual calibrator (`sub_bass_db`, `warmth_db`, `presence_db`, `air_db`, crossfeed, loudness compensation) and exact binomial blind A/B testing (`PreferenceCalibrator`, `BlindAbSession`).

## Download & Quick Start

### Option A — Portable Windows x64 Release
Download the latest prebuilt Windows x64 suite (Studio, Bridge, CLI, CLAP/VST3/Standalone plugins, and C11 OEM SDK) from:
- **[GitHub Releases](https://github.com/AnantSharmaDev768/auralyze-v2/releases/latest)**

> **Prerequisite:** The prebuilt Windows x64 binaries require the **Microsoft Visual C++ Redistributable (x64)**.

Unzip and run `auralyze_studio.exe` for standalone playback, or follow the 4-step VB-Cable setup below to process all Windows desktop audio system-wide.

### Option B — Build & Test from Source (Windows MSVC + Ninja)
Initialize an MSVC x64 Developer Command Prompt (or run `vcvars64.bat`) and use the provided CMake presets:

```powershell
cmake --preset win-msvc-release
cmake --build --preset win-msvc-release
ctest --preset win-msvc-release --output-on-failure
```

To skip optional host targets, toggle CMake options such as `-DAURALYZE_BUILD_CLI=OFF`, `-DAURALYZE_BUILD_PLUGIN_HOST=OFF`, `-DAURALYZE_BUILD_STUDIO=OFF`, `-DAURALYZE_BUILD_C_SDK=OFF`, or `-DAURALYZE_BUILD_BRIDGE=OFF`.

## Interactive Studio & System-Wide Bridge

### Auralyze Studio (`hosts/studio/auralyze_studio.exe`)
- **Low-Overhead GUI (`v2.1.2`):** 60 FPS software frame pacer paired with `glfwSwapInterval(1)`, `GLFW_ICONIFIED` idle sleep, cached EQ/spectrum curves, single per-frame IPC sample-rate read, and `/SUBSYSTEM:WINDOWS` (no console window): **0%–3.6% CPU** visible with live 2048-pt FFT, **<0.5% CPU** minimized, **~49 MB RAM**.
- **Interactive 8-Band Parametric EQ Canvas:** Drag nodes directly on the log-frequency plot (left-drag frequency/gain, right-click enable/disable, scroll wheel Q-factor) alongside an AutoEQ `.txt` loader/editor (empty/cleared text resets the bridge to flat unity response).
- **Native Win32 File Dialogs & Drag-and-Drop:** Pick `.wav` / `.mp3` / `.flac` audio tracks or AutoEQ `.txt` profiles via native Windows Open File dialogs (`comdlg32`) or drag-and-drop directly onto the Studio window.
- **2048-Point Lock-Free FFT Spectrum Analyzer:** Audio-thread samples stream through a lock-free `SpscQueue` (or directly from the live WASAPI bridge drop-on-full ring) to a Hann-windowed 2048-point radix-2 FFT overlaid behind the EQ curve.
- **10-Step Personal Sound Wizard & 8-Trial Blind A/B Test:** Guided preference calibration across sub-bass, warmth, presence, air, crossfeed, and loudness compensation, plus randomized X/Y blind loudness-matched A/B testing with exact one-sided binomial `p`-value scoring.
- **System-Wide Sync & Single-Consumer Enforcement:** Shared-memory IPC `Local\AuralyzeV2ControlV5` (`AUR3`) with crash-safe packed `TripleBuffer<T>`, single-writer Studio lock (`Local\AuralyzeV2StudioWriterMutex`), and strict non-writer read-only mode (`[Bridge Live - Read Only]`, never calling `consume()` on the SPSC audio/telemetry ring).

### Native System-Wide WASAPI Bridge (`hosts/bridge/auralyze_bridge.exe`)
- **Native Win32 WASAPI Duplex Engine:** Direct `IMMDeviceEnumerator` + `IAudioClient` + `IAudioCaptureClient` + `IAudioRenderClient` + `IAudioClock` with independent capture/render threads registered under **MMCSS `"Pro Audio"`** (`AvSetMmThreadCharacteristicsW`), zero new third-party dependencies (`ole32`, `uuid`, `mmdevapi`, `avrt`).
- **Crash-Safe IPC & Off-RT AutoEQ Parsing:** Uses `Local\AuralyzeV2ControlV5` (`AUR3`) with a single-word packed `TripleBuffer<T>` (eliminating crash-aliasing across `WAIT_ABANDONED` reattach) and a strict drop-on-full 8192-sample SPSC FFT audio ring. AutoEQ profiles are parsed **off the audio thread** on the Studio UI side into a trivially copyable 32-band POD array; clearing AutoEQ resets the bridge to flat unity response.
- **Digital Output Sanitizer and Amplitude Guard:** Sanitizes incoming control payloads (`sanitize_control_payload`) and clamps/zeros output buffers before WASAPI render (`sanitize_output_block`, resetting the engine if any `NaN`/`Inf` is caught).
- **Device-Level Soak Telemetry (`--soak`):** Independently records `AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY` (ignoring the MSDN first startup packet), `AUDCLNT_BUFFERFLAGS_SILENT` (pushing explicit zeros without reading `pData`), hardware `GetCurrentPadding() == 0` render starvation, bridge ring underruns/overruns, per-thread callback peak durations, and independent `IAudioClock::GetPosition` drift in ppm.
- **CLI Usage:**
  - `auralyze_bridge --list` — List available WASAPI capture (`--in`) and playback (`--out`) devices.
  - `auralyze_bridge --self-test` — Verify IPC and `auralyze_c.dll` sample-peak limiting offline.
  - `auralyze_bridge --self-test-faults` — Run deterministic fault-injection verification for all soak counters and `±50 ppm` drift estimation.
  - `auralyze_bridge --in "<capture>" --out "<playback>" [--sr 48000] [--period-ms 20] [--soak] [--soak-interval 10] [--soak-log soak.csv] [--fault-inject-stall-ms <N>]` — Run the live native WASAPI duplex bridge.

### 4-Step VB-Cable System-Wide Windows Setup
1. **Install VB-Audio Virtual Cable** (from VB-Audio) so Windows exposes `CABLE Input` (playback) and `CABLE Output` (capture).
2. **Set Windows Default Output to `CABLE Input`** (48 kHz stereo recommended).
3. **Launch the Bridge & Studio:** Run `auralyze_bridge.exe --in "CABLE Output" --out "<Your Headphones>" --period-ms 20` alongside `auralyze_studio.exe` (or `Launch_Auralyze_SystemWide.bat "<Your Headphones>"`).
4. **Enable System-Wide Sync in Studio:** Check **System-Wide Sync**, verify `[Bridge Live]`, and tune AutoEQ, personal EQ, crossfeed, and limiter in real time across all desktop audio.

## Known Limitations
- **Shared-mode WASAPI only:** Exclusive-mode WASAPI is not yet implemented.
- **Windows-only system-wide bridge:** The native WASAPI duplex bridge targets Windows; `/core` and `auralyze_c` are cross-platform (verified on Linux Clang ASan/UBSan + TSan).
- **Sub-threshold render stalls:** Short render stalls below the trim threshold can leave up to about 20–30 ms of added latency until restart (continuous fill regulation is planned for the `v3.0` resampler).
- **No ASRC resampler yet:** Asynchronous sample-rate conversion for independent-crystal Bluetooth/USB clock pairs is planned for `v3.0`.

## Built Targets (`build/win-msvc-release/`)

| Target Artifact | Output Location | Purpose |
| --- | --- | --- |
| `auralyze_core.lib` | `core/auralyze_core.lib` | Zero-dependency C++20 static DSP library |
| `auralyze_c.dll` | `core/auralyze_c.dll` | Pure-C11 shared ABI SDK (+ `core/auralyze_c.lib`) |
| `auralyze_cli.exe` | `hosts/cli/auralyze_cli.exe` | Offline WAV processor & DSP benchmark tool |
| `auralyze_bridge.exe` | `hosts/bridge/auralyze_bridge.exe` | Native Windows WASAPI duplex system-wide bridge |
| `Auralyze DSP.clap` | `hosts/clap/CLAP/Auralyze DSP.clap` | Native CLAP audio plugin |
| `Auralyze DSP.vst3` | `hosts/clap/Auralyze DSP.vst3` | Wrapped VST3 plugin via `clap-wrapper` |
| `Auralyze DSP.exe` | `hosts/clap/Auralyze DSP.exe` | Standalone WASAPI plugin host |
| `auralyze_studio.exe` | `hosts/studio/auralyze_studio.exe` | Interactive Dear ImGui Studio with 60 FPS pacing, live FFT & IPC sync |

## Documentation & Licensing

- [OEM / B2B C11 SDK Integration Guide](docs/SDK_INTEGRATION.md)
- [Public C11 Header](core/include/auralyze/auralyze_c_api.h)
- [Changelog](CHANGELOG.md)
- [MIT License](LICENSE)
- [Licensing Overview](LICENSING.md)
- [Third-Party Notices](THIRD_PARTY_NOTICES.md)
