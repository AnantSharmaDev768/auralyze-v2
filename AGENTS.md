# Auralyze v2.0 — Strict Engineering & Real-Time Audio Rules

1. Zero Dependencies in `/core`: The static library target `auralyze_core` MUST use only standard C++20 and compiler intrinsics. Never include `windows.h`, COM, Win32, JUCE, or any GPL/AGPL code in `/core`.
2. Hard Real-Time Safety: Inside `process()`, filter ticks, smoothers, and buffer views:
   - NO heap allocations (`new`, `malloc`, `std::vector` resizing, `std::string`).
   - NO locks (`std::mutex`, `std::condition_variable`).
   - NO exceptions thrown, NO file I/O, NO console logging.
3. Strict Compiler Hygiene: Compile `/core` with `/W4 /WX` (MSVC) or `-Wall -Wextra -Wpedantic -Werror` (Clang/GCC). Fix warnings; never suppress them blindly.
4. Math Verification Rule: Every DSP filter or effect MUST have a GoogleTest suite checking stability (rapid sweeps with zero NaN/Inf), silence/denormal behavior, and numerical accuracy against analytical or Python `scipy` reference data (within 0.05 dB).
5. Small Verified Steps: Never modify more than one module at a time. Always run `cmake --build` and `ctest --output-on-failure` after edits and report the exact output.
