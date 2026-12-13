# Auralyze v2.0 C11 SDK Integration Guide

`auralyze_c` provides a stable, pure-C11 shared library ABI (`auralyze_c.dll` on Windows, `libauralyze_c.so` / `libauralyze_c.dylib` on POSIX) exposing the complete `AuralyzeEngine` DSP pipeline without requiring C++ ABI compatibility in the host application.

## 1. Linking `auralyze_c`

### CMake Consumer
Link against the `auralyze::c` CMake target (or import `auralyze_c.lib` + `core/include`):

```cmake
target_link_libraries(my_audio_app PRIVATE auralyze::c)
```

`auralyze::c` automatically propagates:
- Include path: `core/include` (for `#include "auralyze/auralyze_c_api.h"`)
- Preprocessor definition: `AURALYZE_C_USE_SHARED` (selects `__declspec(dllimport)` on Windows)

### Direct MSVC / C11 Compiler Usage
Compile your C11 host with `/std:c11 /DAURALYZE_C_USE_SHARED`, add `-Icore/include`, link `auralyze_c.lib`, and deploy `auralyze_c.dll` alongside your executable.

## 2. Minimal Real-Time C11 Example

```c
#include "auralyze/auralyze_c_api.h"
#include <stddef.h>

int run_audio_block(float* interleaved_stereo, size_t num_frames) {
    AuralyzeHandle* dsp = auralyze_create();
    if (!dsp) return -1;

    if (auralyze_prepare(dsp, 48000.0, 2, 1.5) != AURALYZE_OK) {
        auralyze_destroy(dsp);
        return -1;
    }

    auralyze_load_headphone_autoeq(
        dsp,
        "Preamp: -2.0 dB\nFilter 1: ON PK Fc 105 Hz Gain 2.0 dB Q 0.71\n",
        true);
    auralyze_set_crossfeed(dsp, AURALYZE_CROSSFEED_MEDIUM, true);
    auralyze_set_limiter(dsp, -0.3, 50.0, true);

    /* Real-time audio callback (zero allocations, zero locks) */
    AuralyzeStatus st = auralyze_process_f32_interleaved(dsp, interleaved_stereo, 2, num_frames);

    AuralyzeTelemetry meter = {0};
    auralyze_get_telemetry(dsp, &meter);

    auralyze_destroy(dsp);
    return (st == AURALYZE_OK) ? 0 : -1;
}
```

## 3. Threading Contract

`auralyze_c` separates setup/UI parameter mutation from the hard real-time audio thread:

| Thread Role | Safe Functions | Notes |
| --- | --- | --- |
| **Lifecycle / Non-RT** | `auralyze_create`, `auralyze_destroy`, `auralyze_prepare`, `auralyze_reset` | Call while audio stream is stopped or before starting callbacks. |
| **UI / Control Thread** | `auralyze_load_headphone_autoeq(..., false)`, `auralyze_set_* (..., false)` | Enqueues commands into lock-free cache-aligned SPSC queues; returns `AURALYZE_ERR_QUEUE_FULL` if the audio thread has not drained yet. |
| **UI Meter Polling** | `auralyze_get_telemetry`, `auralyze_latency_samples` | Wait-free `std::atomic<double>` snapshot loads; safe at 30–120 Hz UI refresh. |
| **Audio Callback Thread** | `auralyze_process_f32_planar`, `auralyze_process_f32_interleaved`, `auralyze_* (..., true)` | `immediate = true` mutates DSP state directly on the calling thread; never call `immediate = true` concurrently from a UI thread while `process()` is running. |

> **Single-Producer Rule**: Only **one** control thread should push non-immediate (`immediate = false`) commands per engine handle at a time to uphold the Single-Producer / Single-Consumer contract.

## 4. Zero-Dependency & Real-Time Guarantees

- **Zero External Runtime Dependencies**: `auralyze_c.dll` compiles strictly against `auralyze_core` using only standard C++20 and compiler intrinsics—no Win32 UI, COM, audio driver SDKs, or GPL/AGPL dependencies are embedded in the binary.
- **Zero Allocations on Audio Path**: `AuralyzeHandle` preallocates fixed planar scratch arrays (`256` frames x `8` channels) on `auralyze_create()`. Both `auralyze_process_f32_planar` and `auralyze_process_f32_interleaved` execute arbitrary frame counts in bounded 256-frame blocks without touching the heap.
- **Strict ABI Safety**: All public C entry points validate null pointers, channel bounds (`1..8`), and finite parameters, and catch any internal exceptions before returning an `AuralyzeStatus` error code.
