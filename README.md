# Auralyze v2

[![CI](https://github.com/AnantSharmaDev768/auralyze-v2/actions/workflows/ci.yml/badge.svg)](https://github.com/AnantSharmaDev768/auralyze-v2/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/AnantSharmaDev768/auralyze-v2)](https://github.com/AnantSharmaDev768/auralyze-v2/releases/latest)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](CMakeLists.txt)
[![C11 SDK](https://img.shields.io/badge/C%20ABI-C11%20DLL%20(74%20KB)-informational.svg)](docs/SDK_INTEGRATION.md)
[![License: MIT](https://img.shields.io/badge/License-MIT-green.svg)](LICENSE)

High-precision, real-time audio calibration and spatial DSP engine written in strict, zero-dependency C++20 with a stable pure-C11 shared ABI (`auralyze_c.dll`), native audio plugins (`CLAP`, `VST3`, standalone WASAPI), an offline CLI processor/benchmark suite, a system-wide Windows WASAPI audio bridge, and an interactive Dear ImGui Studio.

![Auralyze Studio v2.0 Live](docs/studio_live.png)

## Architecture & Signal Flow

Auralyze v2 strictly isolates platform-independent DSP inside `/core` from OS audio I/O, UI, IPC, and plugin wrappers:

```text
+------------------------------------------------------------------------------+
|  /core  (Zero-Dependency C++20 Static DSP Engine: auralyze_core)             |
|                                                                              |
|  AudioIn -> [Headphone AutoEQ] -> [8/32-Band Personal EQ] -> [TPT Crossfeed] |
|          -> [Lookahead Limiter] -> [Loudness-Matched A/B] -> AudioOut        |
+--------------------------------------+---------------------------------------+
                                       |
      +--------------------+-----------+-----------+--------------------+
      v                    v                       v                    v
+-----------+   +---------------------+   +------------------+   +-------------+
| hosts/cli |   | hosts/clap          |   | hosts/studio     |   | auralyze_c  |
| Offline   |   | CLAP / VST3 /       |   | Dear ImGui +     |   | Pure-C11    |
| WAV &     |   | WASAPI Standalone   |   | 2048-pt Lock-    |   | OEM DLL     |
| Benchmark |   | (clap-wrapper)      |   | Free FFT +       |   | (74 KB ABI) |
+-----------+   +---------------------+   | Wizard/Blind A/B |   +------+------+
                                          +--------+---------+          |
                                                   |                    |
                  Wait-Free Shared Memory IPC      |                    |
                  (Local\AuralyzeV2ControlV4:      |                    |
                   UB-Free Triple-Buffer + Init    |                    v
                   Sentinel + 8192 SPSC Ring)      +---------> +-----------------+
                                                               | hosts/bridge    |
                  [Windows Apps] -> [VB-Cable] -> WASAPI In -> | Duplex WASAPI   |
                                                               | + --soak Logger |
                                                               | -> Headphones   |
                                                               +-----------------+
```

```text
auralyze-v2/
├── core/                  # Zero-dependency C++20 DSP engine & pure-C11 ABI (auralyze_core, auralyze_c)
├── hosts/
│   ├── cli/               # Offline WAV processor & DSP benchmark runner (dr_libs)
│   ├── clap/              # CLAP, VST3, and WASAPI standalone host (clap-wrapper)
│   ├── bridge/            # System-wide WASAPI duplex audio bridge & wait-free TripleBuffer/ring IPC
│   └── studio/            # Interactive Desktop Studio (Dear ImGui + GLFW + miniaudio WASAPI)
├── tests/                 # GoogleTest suite + RtZeroAllocTest + pure-C11 ABI test (63/63 tests)
└── docs/                  # OEM/B2B SDK integration guide & live Studio preview
```

### Core Engineering Guarantees
- **Zero Dependencies in `/core`**: `auralyze_core` depends solely on C++20 and compiler intrinsics (no `windows.h`, Win32, COM, JUCE, or third-party headers).
- **Hard Real-Time Safety (Proven via `RtZeroAllocTest`)**: Audio `process()` paths execute with zero heap allocations (verified by overriding global `operator new` / `operator new[]` across 200 modulated blocks), zero locks/mutexes, zero exceptions, zero I/O, and portable FTZ denormal protection (`ScopedDenormalGuard`: MXCSR FTZ/DAZ on x86/x64, FPCR FZ bit 24 on AArch64, documented no-op elsewhere).
- **C11 ABI Firewall**: `auralyze_c` exports `auralyze_abi_version()` (`AURALYZE_C_ABI_VERSION = 0x00020100u`) and guards every `extern "C"` boundary with `noexcept` + `try / catch (...)` returning `AURALYZE_ERR_INTERNAL` so C++ exceptions never unwind into C hosts.
- **Compiler Hygiene & Cross-Platform CI**: Built cleanly with `/W4 /WX` (MSVC) and `-Wall -Wextra -Wpedantic -Werror` (Clang/GCC), verified on Windows MSVC Release plus Linux Clang (`ubuntu-24.04`) ASan/UBSan, TSan, and standalone Release `RtZeroAllocTest`.

## Verified DSP Pipeline & Benchmarks

All **63 / 63** CTest targets (`auralyze_tests`, `CliBenchSmokeTest`, `CApiPureC11Test`, `RtZeroAllocTest`, and `BridgeSelfTest`) pass on Windows MSVC Release under `/W4 /WX`.

Measured on `Intel(R) Core(TM) i5-7300HQ CPU @ 2.50GHz`, Windows x64 (`win-msvc-release`, `48 kHz` / `128-sample` buffer):

| Workload | CPU Load | Real-Time Speedup | Notes |
| --- | --- | --- | --- |
| 10-Band Stereo AutoEQ | **1.03% CPU** | **97.52x RT** | Typical headphone correction profile |
| Full Chain (EQ + Crossfeed + Limiter) | **1.16% CPU** | **86.56x RT** | Production end-to-end signal path |
| 32-Band Stereo PEQ (Worst-Case) | **2.94% CPU** | **33.96x RT** | All 32 bands active & modulated |
| Signal Integrity (Sine Fidelity) | — | **-153.04 dB THD+N** | 64-bit internal DSP pipeline (prior to float32 / 24-bit DAC quantization) |
| Automated Test Suite (`ctest`) | — | **63 / 63 Passing** | Math, zero-alloc trap, C11 ABI, PDC, CLI, CLAP, Studio & IPC stress |

### 2-Hour Hardware Soak Test Results

Measured live with `auralyze_bridge.exe` (`v2.1.1`) routing `CABLE Output (VB-Audio Virtual Cable)` → `Speakers (Realtek High Definition Audio(SST))` at **48 kHz stereo / 20 ms period** (`960` frames/callback, logged every 10 s across `730` intervals to `soak_2h.csv`):

| Metric | Measured Value | Notes |
| --- | --- | --- |
| Total Duration | **7,300 s (2h 01m 40s)** | Continuous real-time full-duplex WASAPI run (`730` intervals) |
| Total Callbacks | **365,001** | Live IPC updates received (`control_seq = 8,126`) |
| Total Capture / Render Frames | **350,400,960 / 350,400,960** | Exact end-of-run frame balance |
| Final Clock Drift | **0 frames (0.000 ppm)** | Single mid-callback read snapshot at `t=7130s` showed `-960` frames (`-2.805 ppm`, 1 period) with `0` underruns/overruns |
| Total Underruns / Overruns | **0 / 0** | Zero xruns across the entire 2-hour run |
| Per-Interval `max_cb_us` | **292 µs (p50) / 1,049 µs (p95) / 3,040 µs (p99)** | Typical callback duration well under 1.5 ms |
| Peak `max_cb_us` | **7,038 µs (7.04 ms)** | Occurred at `t=6370s` during concurrent 1080p60 software x264 OBS screen recording — well within the 20 ms period budget |

### DSP Modules
1. **Cytomic 64-bit TPT State-Variable Filter (`TptSvf`)** — Topology-preserving linear trapezoidal integration in IEEE-754 double precision supporting Bell, Low/High Shelf, Low/High Pass, Notch, BandPass, and AllPass topologies, verified within `< 0.01 dB` of analytical RBJ transfer functions.
2. **32-Band Stereo Parametric EQ (`ParametricEq`)** — Lock-free SPSC parameter updates, exponential frequency/Q/gain smoothing, zero-trig steady state, and click-free bypass crossfade (Headphone AutoEQ stage + Personal EQ stage).
3. **Zero-Alloc AutoEQ Parser (`parse_autoeq_text`)** — Locale-independent parser for EqualizerAPO / AutoEQ profiles (`Preamp`, `Filter N: ON/OFF ...`) handling UTF-8 BOM, CRLF, comments, and up to 32 bands without allocating memory.
4. **Clean-Room TPT Bauer Crossfeed (`Crossfeed`)** — Complementary 64-bit 1-pole TPT crossfeed on `(L - R)` with `Subtle`, `Medium`, and `Strong` presets while remaining bit-exact transparent on mono signals.
5. **Sample-Peak Lookahead Limiter (`LookaheadLimiter`)** — Circular O(1) amortized monotonic min-deque envelope with boxcar smoothing aligned to the audio delay line, enforcing strict sample-peak ceilings. Inter-sample true peaks require ~1 dB DAC headroom or future 4x oversampling.
6. **Loudness-Matched A/B & Personal Sound Calibrator** — Latency-aligned dry/wet RMS loudness matching plus a multi-axis perceptual calibrator (`sub_bass_db`, `warmth_db`, `presence_db`, `air_db`, crossfeed, loudness compensation) and exact binomial blind A/B testing (`PreferenceCalibrator`, `BlindAbSession`).

## Download & Quick Start

### Option A — Portable Windows x64 Release
Download the latest prebuilt Windows x64 suite (Studio, Bridge, CLI, CLAP/VST3/Standalone plugins, and C11 OEM SDK) from:
- **[Latest Release (`auralyze-v2.1.1-win64.zip`)](https://github.com/AnantSharmaDev768/auralyze-v2/releases/latest)**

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
- **Interactive 8-Band Parametric EQ Canvas**: Drag nodes directly on the log-frequency plot (left-drag frequency/gain, right-click enable/disable, scroll wheel Q-factor) alongside an AutoEQ `.txt` loader and editor.
- **Native Win32 File Dialogs & Drag-and-Drop**: Pick `.wav` / `.mp3` / `.flac` audio tracks or AutoEQ `.txt` profiles via native Windows Open File dialogs (`comdlg32`) or drag-and-drop directly onto the Studio window.
- **2048-Point Lock-Free FFT Spectrum Analyzer**: Audio-thread samples stream through a lock-free `SpscQueue` (or directly from the live WASAPI bridge) to a Hann-windowed 2048-point FFT overlaid behind the EQ curve, paired with peak input/output meters, limiter gain-reduction meters, and dry/wet RMS readouts.
- **10-Step Personal Sound Wizard**: Guided A/B preference calibration across sub-bass, warmth, presence, air, crossfeed, and loudness compensation, applying the personalized profile while preserving the loaded headphone AutoEQ stage.
- **8-Trial Blind Loudness-Matched A/B Test**: Randomized X/Y blind comparison with loudness matching enabled and exact one-sided binomial `p`-value statistical evaluation.
- **System-Wide Sync & Live Bridge FFT**: Toggle **System-Wide Sync** in the top strip to publish live EQ, AutoEQ, crossfeed, bypass, and limiter changes over wait-free shared memory (`Local\AuralyzeV2ControlV4`), display live bridge telemetry (`[Bridge Live]` or `[Bridge Live - Read Only]` when a second Studio instance attaches), and stream post-processed system audio into Studio's 2048-pt FFT spectrum analyzer.

### System-Wide WASAPI Bridge (`hosts/bridge/auralyze_bridge.exe`)
- **Wait-Free UB-Free Triple-Buffer & Audio Ring IPC (`SharedControlChannel`)**: Transfers `ControlPayload` (Studio → Bridge) and `TelemetrySnapshot` (Bridge → Studio) using cache-line-isolated, wait-free O(1) `TripleBuffer<T>` slots (`Local\AuralyzeV2ControlV4`), guarded on open/create by an init sentinel (`init_state == 2u`, `Local\AuralyzeV2InitMutex`) and non-blocking single-writer Studio lock (`Local\AuralyzeV2StudioWriterMutex`), alongside an 8192-sample power-of-two SPSC ring buffer for live post-processed mono FFT audio.
- **Ear-Safety Clamps & Non-Finite Protection**: Sanitizes incoming control payloads (`sanitize_control_payload`: preamp `[-24, 12] dB`, frequency `[20, 20000] Hz`, Q `[0.1, 20]`, gain `[-24, 24] dB`, ceiling `[-12, -0.1] dB`, release `[5, 500] ms`, crossfeed preset bounds) and clamps/zeros output buffers before WASAPI render (`sanitize_output_block`, resetting the engine if any `NaN`/`Inf` is caught).
- **Pure-C11 DSP Execution via `auralyze_c.dll`**: The WASAPI duplex audio callback reads capture frames, polls triple-buffer updates, invokes `auralyze_process_f32_interleaved(...)` inside `auralyze_c.dll`, and writes processed stereo frames directly to the output playback device.
- **Soak Diagnostics (`--soak`)**: Tracks lock-free `std::atomic<uint64_t>` callback counters (`callbacks_total`, `capture_frames_total`, `render_frames_total`, `underrun_count`, `overrun_count`, `max_callback_us`, `last_control_seq`) and reports periodic clock-drift telemetry to stdout and optional CSV (`--soak-log`).
- **CLI Usage**:
  - `auralyze_bridge --list` — List available WASAPI capture (`--in`) and playback (`--out`) devices.
  - `auralyze_bridge --self-test` — Verify triple-buffer IPC and `auralyze_c.dll` sample-peak limiting offline.
  - `auralyze_bridge --in "<capture>" --out "<playback>" [--sr 48000] [--period-ms 20] [--soak] [--soak-interval 10] [--soak-log soak.csv]` — Run the live WASAPI duplex bridge with optional drift logging.

### 4-Step VB-Cable System-Wide Windows Setup
Route all Windows desktop audio (browsers, Spotify, games, media players) through Auralyze v2 in real time:

1. **Install VB-Audio Virtual Cable** (from VB-Audio) so Windows exposes `CABLE Input` (playback) and `CABLE Output` (capture).
2. **Set Windows Default Output to `CABLE Input`**: Open Windows Sound settings and select **CABLE Input (VB-Audio Virtual Cable)** as your default output device (48 kHz stereo recommended).
3. **Launch the Bridge & Studio**: Run `Launch_Auralyze_SystemWide.bat` (or run `auralyze_bridge.exe --in "CABLE Output" --out "<Your Headphones>" --period-ms 20` alongside `auralyze_studio.exe`). Optionally pass your headphone device substring as an argument: `Launch_Auralyze_SystemWide.bat "HD 650"`.
4. **Enable System-Wide Sync in Studio**: Check **System-Wide Sync** in Auralyze Studio's top bar, verify the status reads **`[Bridge Live]`**, and adjust your AutoEQ, personal EQ, crossfeed, and limiter in real time across all system audio.

## Built Targets (`build/win-msvc-release/`)

| Target Artifact | Output Location | Purpose |
| --- | --- | --- |
| `auralyze_core.lib` | `core/auralyze_core.lib` | Zero-dependency C++20 static DSP library |
| `auralyze_c.dll` | `core/auralyze_c.dll` | Pure-C11 shared ABI SDK (+ `core/auralyze_c.lib`) |
| `auralyze_cli.exe` | `hosts/cli/auralyze_cli.exe` | Offline WAV processor & DSP benchmark tool |
| `auralyze_bridge.exe` | `hosts/bridge/auralyze_bridge.exe` | System-wide WASAPI duplex audio bridge |
| `Auralyze DSP.clap` | `hosts/clap/CLAP/Auralyze DSP.clap` | Native CLAP audio plugin |
| `Auralyze DSP.vst3` | `hosts/clap/Auralyze DSP.vst3` | Wrapped VST3 plugin via `clap-wrapper` |
| `Auralyze DSP.exe` | `hosts/clap/Auralyze DSP.exe` | Standalone WASAPI plugin host |
| `auralyze_studio.exe` | `hosts/studio/auralyze_studio.exe` | Interactive Dear ImGui Studio with live FFT, calibration & IPC sync |

## Documentation & Licensing

- [OEM / B2B C11 SDK Integration Guide](docs/SDK_INTEGRATION.md)
- [Public C11 Header](core/include/auralyze/auralyze_c_api.h)
- [Changelog](CHANGELOG.md)
- [MIT License](LICENSE)
- [Licensing Overview](LICENSING.md)
- [Third-Party Notices](THIRD_PARTY_NOTICES.md)
