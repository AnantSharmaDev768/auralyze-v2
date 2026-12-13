# Auralyze v2.0

High-precision, real-time audio calibration and spatial DSP engine written in strict, zero-dependency C++20 with a stable pure-C11 shared ABI (`auralyze_c.dll`), native audio plugins (`CLAP`, `VST3`, standalone WASAPI), an offline CLI processor/benchmark suite, and an interactive Dear ImGui Studio.

## Architecture

Auralyze v2.0 strictly isolates platform-independent DSP from OS I/O, UI, and plugin wrappers:

```text
auralyze-v2/
├── core/                  # Zero-dependency C++20 DSP engine & pure-C11 ABI (auralyze_core, auralyze_c)
├── hosts/
│   ├── cli/               # Offline WAV processor & DSP benchmark runner (dr_libs)
│   ├── clap/              # CLAP, VST3, and WASAPI standalone host (clap-wrapper)
│   └── studio/            # Interactive Desktop Studio (Dear ImGui + GLFW + miniaudio WASAPI)
├── tests/                 # GoogleTest math/concurrency suite + pure-C11 ABI test
└── docs/                  # OEM/B2B SDK integration guide
```

### Core Engineering Guarantees
- **Zero Dependencies in `/core`**: `auralyze_core` depends solely on C++20 and compiler intrinsics (no `windows.h`, Win32, COM, JUCE, or third-party headers).
- **Hard Real-Time Safety**: Audio `process()` paths execute with zero heap allocations, zero locks/mutexes, zero exceptions, zero I/O, and hardware FTZ/DAZ denormal protection (`ScopedDenormalGuard`).
- **Compiler Hygiene**: Compiled with `/W4 /WX` (MSVC) and `-Wall -Wextra -Wpedantic -Werror` (Clang/GCC).

## Verified DSP Pipeline

1. **Cytomic 64-bit TPT State-Variable Filter (`TptSvf`)** — Topology-preserving linear trapezoidal integration in IEEE-754 double precision supporting Bell, Low/High Shelf, Low/High Pass, Notch, BandPass, and AllPass topologies, verified within `< 0.01 dB` of analytical RBJ transfer functions.
2. **32-Band Stereo Parametric EQ (`ParametricEq`)** — Lock-free SPSC parameter updates, exponential frequency/Q/gain smoothing, zero-trig steady state, and click-free bypass crossfade (Headphone AutoEQ stage + Personal EQ stage).
3. **Zero-Alloc AutoEQ Parser (`parse_autoeq_text`)** — Locale-independent parser for EqualizerAPO / AutoEQ profiles (`Preamp`, `Filter N: ON/OFF ...`) handling UTF-8 BOM, CRLF, comments, and up to 32 bands without allocating memory.
4. **Clean-Room TPT Bauer Crossfeed (`Crossfeed`)** — Complementary 64-bit 1-pole TPT crossfeed on `(L - R)` with `Subtle`, `Medium`, and `Strong` presets while remaining bit-exact transparent on mono signals.
5. **Zero-Overshoot Lookahead Limiter (`LookaheadLimiter`)** — Circular monotonic min-deque envelope with boxcar smoothing aligned to the audio delay line, enforcing strict brickwall ceilings with zero sample overshoot.
6. **Loudness-Matched A/B & Personal Sound Calibrator** — Latency-aligned dry/wet RMS loudness matching plus a 3-axis perceptual calibrator (`sub_bass_db`, `warmth_db`, `presence_db`) and exact two-sided binomial blind A/B testing (`PersonalCalibrator`, `BlindAbSession`).

## Measured Benchmarks

Measured on Windows x64 (`win-msvc-release`, `48 kHz` / `128-sample` buffer):

| Workload | CPU Load | Real-Time Speedup | Notes |
| --- | --- | --- | --- |
| 10-Band Stereo AutoEQ | **1.03% CPU** | **97.52x RT** | Typical headphone correction profile |
| Full Chain (EQ + Crossfeed + Limiter) | **1.16% CPU** | **86.56x RT** | Production end-to-end signal path |
| 32-Band Stereo PEQ (Worst-Case) | **2.94% CPU** | **33.96x RT** | All 32 bands active & modulated |
| Signal Integrity (Sine Fidelity) | — | **-153.04 dB THD+N** | Double-precision internal pipeline |

## Build & Test (Windows MSVC + Ninja)

Initialize an MSVC x64 Developer Command Prompt (or run `vcvars64.bat`) and use the provided CMake presets:

```powershell
cmake --preset win-msvc-release
cmake --build --preset win-msvc-release
ctest --preset win-msvc-release --output-on-failure
```

To skip optional host targets, toggle CMake options such as `-DAURALYZE_BUILD_CLI=OFF`, `-DAURALYZE_BUILD_PLUGIN_HOST=OFF`, `-DAURALYZE_BUILD_STUDIO=OFF`, or `-DAURALYZE_BUILD_C_SDK=OFF`.

## Built Targets (`build/win-msvc-release/`)

| Target Artifact | Output Location | Purpose |
| --- | --- | --- |
| `auralyze_core.lib` | `core/auralyze_core.lib` | Zero-dependency C++20 static DSP library |
| `auralyze_c.dll` | `core/auralyze_c.dll` | Pure-C11 shared ABI SDK (+ `core/auralyze_c.lib`) |
| `auralyze_cli.exe` | `hosts/cli/auralyze_cli.exe` | Offline WAV processor & DSP benchmark tool |
| `Auralyze DSP.clap` | `hosts/clap/auralyze_plugin_clap.clap` / `Auralyze DSP.clap` | Native CLAP audio plugin |
| `Auralyze DSP.vst3` | `hosts/clap/.../Auralyze DSP.vst3` | Wrapped VST3 plugin via `clap-wrapper` |
| `Auralyze DSP.exe` | `hosts/clap/.../Auralyze DSP.exe` | Standalone WASAPI plugin host |
| `auralyze_studio.exe` | `hosts/studio/auralyze_studio.exe` | Interactive Dear ImGui Studio with live FFT & calibration |

## Documentation

- [OEM / B2B C11 SDK Integration Guide](docs/SDK_INTEGRATION.md)
- [Public C11 Header](core/include/auralyze/auralyze_c_api.h)
