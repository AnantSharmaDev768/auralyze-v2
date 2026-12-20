#pragma once

#include <cstdint>

#if defined(_M_X64) || defined(_M_AMD64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
    #define AURALYZE_ARCH_X86 1
    #define AURALYZE_ARCH_ARM64 0
    #include <xmmintrin.h>
#elif defined(__aarch64__) || defined(_M_ARM64)
    #define AURALYZE_ARCH_X86 0
    #define AURALYZE_ARCH_ARM64 1
    #if defined(_MSC_VER)
        #include <intrin.h>
    #endif
#else
    #define AURALYZE_ARCH_X86 0
    #define AURALYZE_ARCH_ARM64 0
#endif

namespace auralyze
{

/**
 * @brief Non-copyable RAII guard enabling Flush-To-Zero (FTZ) on the calling
 * thread and restoring the previous floating-point control register on exit.
 *
 * - x86/x64: sets MXCSR FTZ (0x8000) and DAZ (0x0040) via _mm_getcsr/_mm_setcsr.
 * - AArch64: sets FPCR FZ (bit 24, 1ULL << 24) via mrs/msr (Clang/GCC) or
 *   _ReadStatusReg/_WriteStatusReg (MSVC ARM64 when ARM64_FPCR is defined).
 * - Other architectures: documented safe no-op guard with zero runtime overhead.
 */
class ScopedDenormalGuard
{
public:
    static constexpr unsigned int kFtzMask = 0x8000u;
    static constexpr unsigned int kDazMask = 0x0040u;
    static constexpr std::uint64_t kArm64FzMask = 1ULL << 24;

#if AURALYZE_ARCH_X86
    ScopedDenormalGuard() noexcept
        : prev_mxcsr_(_mm_getcsr())
    {
        _mm_setcsr(prev_mxcsr_ | kFtzMask | kDazMask);
    }

    ~ScopedDenormalGuard() noexcept
    {
        _mm_setcsr(prev_mxcsr_);
    }
#elif AURALYZE_ARCH_ARM64
    #if defined(__clang__) || defined(__GNUC__)
    ScopedDenormalGuard() noexcept
    {
        __asm__ __volatile__("mrs %0, fpcr" : "=r"(prev_fpcr_));
        const std::uint64_t next_fpcr = prev_fpcr_ | kArm64FzMask;
        __asm__ __volatile__("msr fpcr, %0" : : "r"(next_fpcr));
    }

    ~ScopedDenormalGuard() noexcept
    {
        __asm__ __volatile__("msr fpcr, %0" : : "r"(prev_fpcr_));
    }
    #elif defined(_MSC_VER) && defined(ARM64_FPCR)
    ScopedDenormalGuard() noexcept
        : prev_fpcr_(static_cast<std::uint64_t>(_ReadStatusReg(ARM64_FPCR)))
    {
        _WriteStatusReg(ARM64_FPCR, static_cast<__int64>(prev_fpcr_ | kArm64FzMask));
    }

    ~ScopedDenormalGuard() noexcept
    {
        _WriteStatusReg(ARM64_FPCR, static_cast<__int64>(prev_fpcr_));
    }
    #else
    // Guarded fallback for toolchains without FPCR intrinsic definitions.
    ScopedDenormalGuard() noexcept = default;
    ~ScopedDenormalGuard() noexcept = default;
    #endif
#else
    // Documented no-op guard on architectures without MXCSR/FPCR FTZ control.
    ScopedDenormalGuard() noexcept = default;
    ~ScopedDenormalGuard() noexcept = default;
#endif

    ScopedDenormalGuard(const ScopedDenormalGuard&) = delete;
    ScopedDenormalGuard& operator=(const ScopedDenormalGuard&) = delete;
    ScopedDenormalGuard(ScopedDenormalGuard&&) = delete;
    ScopedDenormalGuard& operator=(ScopedDenormalGuard&&) = delete;

#if AURALYZE_ARCH_X86
private:
    unsigned int prev_mxcsr_{0};
#elif AURALYZE_ARCH_ARM64 && (defined(__clang__) || defined(__GNUC__) || (defined(_MSC_VER) && defined(ARM64_FPCR)))
private:
    std::uint64_t prev_fpcr_{0};
#endif
};

} // namespace auralyze
