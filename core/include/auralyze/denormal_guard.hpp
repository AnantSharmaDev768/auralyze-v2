#pragma once

#if defined(_M_X64) || defined(_M_AMD64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
    #define AURALYZE_ARCH_X86 1
    #include <xmmintrin.h>
#else
    #define AURALYZE_ARCH_X86 0
#endif

namespace auralyze
{

/**
 * @brief Non-copyable RAII guard enabling Flush-To-Zero (FTZ) and
 * Denormals-Are-Zeros (DAZ) in MXCSR on x86/x64, restoring the previous
 * MXCSR value on destruction. Safe no-op on non-x86 architectures.
 */
class ScopedDenormalGuard
{
public:
    static constexpr unsigned int kFtzMask = 0x8000u;
    static constexpr unsigned int kDazMask = 0x0040u;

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
#else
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
#endif
};

} // namespace auralyze
