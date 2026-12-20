# Changelog

All notable changes to Auralyze v2 are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [2.1.1] - 2026-12-20

### Fixed
- Enabled `POSITION_INDEPENDENT_CODE ON` on `auralyze_core` in `core/CMakeLists.txt`, fixing `linux-clang-asan-ubsan` shared-library linking of `core/libauralyze_c.so`.
- Re-initialize shared memory if `Local\AuralyzeV2InitMutex` is acquired as `WAIT_ABANDONED` while `init_state != kIpcInitStateReady` (crash recovery mid-init).
- Packaged `auralyze-v2.1.1-win64.zip` with a clean top-level `auralyze-v2.1.1-win64/` folder and removed the stray `imgui.ini` file.

## [2.1.0] - 2026-12-20

### Added
- Portable `ScopedDenormalGuard` supporting AArch64 `FPCR` Flush-to-Zero (`FZ` bit 24) via `mrs`/`msr` (Clang/GCC) and `_ReadStatusReg`/`_WriteStatusReg` (MSVC ARM64), alongside x86/x64 MXCSR FTZ/DAZ and a documented no-op fallback.
- Standalone zero-allocation trap test `RtZeroAllocTest` (`tests/test_rt_zero_alloc.cpp`) overriding global `operator new` / `operator new[]` (aligned and unaligned) to prove 0 heap allocations across 200 modulated `AuralyzeEngine::process()` blocks.
- C11 ABI version export `auralyze_abi_version()` (`AURALYZE_C_ABI_VERSION = 0x00020100u`), `AURALYZE_ERR_INTERNAL`, `AURALYZE_NOEXCEPT` exception-firewall annotations, and thread-safety documentation in `core/include/auralyze/auralyze_c_api.h`.
- Shared-memory init sentinel (`init_magic`, `ipc_version`, `layout_bytes`, `init_state == 2u`, `Local\AuralyzeV2InitMutex`), `alignas(64)` cache-line isolation for `TripleBuffer<T>` and `audio_ring`, and non-blocking single-writer Studio guard (`Local\AuralyzeV2StudioWriterMutex`, degrading secondary instances to `[Bridge Live - Read Only]`) (`kIpcVersion = 4u`, `Local\AuralyzeV2ControlV4`).
- Ear-safety helpers `sanitize_control_payload` and `sanitize_output_block` wired into `hosts/bridge/main.cpp` with unit tests `IpcBridgeTest.SanitizePayloadRejectsNanInfAndExtremeValues` and `IpcBridgeTest.SanitizeOutputClampsNanInfAndHardCeiling`.
- `CLAP_EXT_LATENCY` plugin delay compensation (PDC) assertion in `ClapHostTest`.
- Linux Clang (`ubuntu-24.04`) CI jobs in `.github/workflows/ci.yml`: `linux-clang-asan-ubsan` (plus clean Release `RtZeroAllocTest`) and `linux-clang-tsan`.

### Changed
- Clarified limiter terminology in [`README.md`](README.md) as a **sample-peak lookahead limiter** (O(1) amortized monotonic min-deque; inter-sample true peaks require ~1 dB DAC headroom or future 4x oversampling).
- Updated version metadata to `2.1.0` (**63 / 63** CTest targets passing under MSVC `/W4 /WX`).

## [2.0.2] - 2026-12-13

### Added
- Wait-free, UB-free templated `TripleBuffer<T>` IPC (`kIpcVersion = 3u`, `Local\AuralyzeV2ControlV3`) for `ControlPayload` and `TelemetrySnapshot`, guaranteeing zero concurrent slot access and O(1) wait-free execution on both audio and UI threads while retaining the 8192-sample lock-free SPSC audio ring.
- Lock-free `--soak`, `--soak-interval <sec>`, and `--soak-log <filepath>` clock-drift, underrun/overrun, and max callback duration logger in `auralyze_bridge.exe` (`std::atomic<uint64_t>` callback counters with non-RT main-thread console/CSV logging).
- Concurrent 50,000-snapshot stress test `IpcBridgeTest.TripleBufferConcurrentStressZeroTearing` validating strict monotonicity and zero torn reads (**60 / 60** CTest targets passing).
- [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) (including Steinberg VST 3 SDK `v3.8.0_build_66` MIT + trademark notice) and [`LICENSING.md`](LICENSING.md).

### Changed
- Updated [`README.md`](README.md) benchmark table to specify the exact host CPU (`Intel(R) Core(TM) i5-7300HQ CPU @ 2.50GHz`) and clarify `-153.04 dB THD+N` as the 64-bit internal DSP pipeline result prior to float32 / 24-bit DAC quantization.

## [2.0.1] - 2026-12-13

### Added
- Live system-wide 2048-point FFT spectrum streaming from `auralyze_bridge.exe` into `auralyze_studio.exe` over an 8192-sample lock-free shared-memory SPSC audio ring buffer (`Local\AuralyzeV2ControlV2`) with graceful overrun clamping on UI stalls.
- Unit test `IpcBridgeTest.AudioRingStreamsMonoSamplesAcrossWrapAround` validating bit-exact wrap-around across 12,000 samples (59/59 CTest targets passing).
- Live Studio preview screenshot ([`docs/studio_live.png`](docs/studio_live.png)) and portable release archive `auralyze-v2.0.1-win64.zip`.
- MIT [`LICENSE`](LICENSE) and project [`CHANGELOG.md`](CHANGELOG.md).

### Changed
- Bumped shared-memory IPC layout to `kIpcVersion = 2u` (`Local\AuralyzeV2ControlV2`) while keeping `core/` (`auralyze_core` and `auralyze_c`) 100% untouched.

## [2.0.0] - 2026-12-13

### Added
- **Zero-Dependency C++20 DSP Core (`auralyze_core`)**:
  - 64-bit IEEE-754 Cytomic TPT State-Variable Filter (`TptSvf`) supporting Bell, Low/High Shelf, Low/High Pass, Notch, BandPass, and AllPass topologies (`< 0.01 dB` vs analytical RBJ).
  - 32-band stereo `ParametricEq` with lock-free SPSC updates, exponential parameter smoothing, zero-trig steady state, and click-free bypass crossfade.
  - Zero-alloc, locale-independent EqualizerAPO / AutoEQ profile parser (`parse_autoeq_text`) handling UTF-8 BOM, CRLF, comments, and `Preamp`.
  - Clean-room 64-bit TPT Bauer spatial `Crossfeed` (`Subtle`, `Medium`, `Strong`, bit-exact mono transparency).
  - Zero-overshoot `LookaheadLimiter` with monotonic min-deque envelope and latency-aligned delay line.
  - Unified `AuralyzeEngine` with latency-aligned dry/wet RMS loudness-matched A/B, 10-step `PreferenceCalibrator`, and exact binomial `BlindAbSession`.
- **Pure-C11 Shared ABI OEM SDK (`auralyze_c.dll`)**: 74 KB zero-OS-dependency shared library with pure-C11 test (`CApiPureC11Test`) and [`docs/SDK_INTEGRATION.md`](docs/SDK_INTEGRATION.md).
- **Audio Plugins & CLI (`hosts/clap`, `hosts/cli`)**: Native `CLAP`, wrapped `VST3`, and WASAPI standalone plugin (`Auralyze DSP`) via `clap-wrapper`, plus offline WAV processor and DSP benchmark runner (`auralyze_cli.exe`).
- **Auralyze Studio (`hosts/studio/auralyze_studio.exe`)**: Interactive Dear ImGui desktop studio with draggable 8-band EQ canvas, native Win32 file dialogs (`comdlg32`), drag-and-drop (`.wav`/`.mp3`/`.flac`/`.txt`), 2048-point lock-free FFT spectrum analyzer, peak/GR/RMS meters, Personal Sound Wizard, and 8-trial Blind A/B testing.
- **System-Wide WASAPI Bridge (`hosts/bridge/auralyze_bridge.exe`)**: Full-duplex WASAPI audio bridge powered by `auralyze_c.dll` with lock-free IPC and one-click `Launch_Auralyze_SystemWide.bat` launcher.
