#ifndef AURALYZE_C_API_H
#define AURALYZE_C_API_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AURALYZE_C_ABI_VERSION 0x00020102u

#if defined(_WIN32) || defined(__CYGWIN__)
    #if defined(AURALYZE_C_BUILD_SHARED)
        #define AURALYZE_C_API __declspec(dllexport)
    #elif defined(AURALYZE_C_USE_SHARED)
        #define AURALYZE_C_API __declspec(dllimport)
    #else
        #define AURALYZE_C_API
    #endif
#elif defined(__GNUC__) || defined(__clang__)
    #if defined(AURALYZE_C_BUILD_SHARED)
        #define AURALYZE_C_API __attribute__((visibility("default")))
    #else
        #define AURALYZE_C_API
    #endif
#else
    #define AURALYZE_C_API
#endif

#ifdef __cplusplus
    #define AURALYZE_NOEXCEPT noexcept
extern "C" {
#else
    #define AURALYZE_NOEXCEPT
#endif

typedef struct AuralyzeHandle AuralyzeHandle;

typedef enum AuralyzeStatus
{
    AURALYZE_OK = 0,
    AURALYZE_ERR_NULL_ARG = -1,
    AURALYZE_ERR_INVALID_ARG = -2,
    AURALYZE_ERR_PARSE_FAILED = -3,
    AURALYZE_ERR_QUEUE_FULL = -4,
    AURALYZE_ERR_INTERNAL = -5
} AuralyzeStatus;

typedef enum AuralyzeFilterType
{
    AURALYZE_FILTER_BYPASS = 0,
    AURALYZE_FILTER_BELL = 1,
    AURALYZE_FILTER_LOW_SHELF = 2,
    AURALYZE_FILTER_HIGH_SHELF = 3,
    AURALYZE_FILTER_LOW_PASS = 4,
    AURALYZE_FILTER_HIGH_PASS = 5,
    AURALYZE_FILTER_NOTCH = 6,
    AURALYZE_FILTER_BAND_PASS = 7,
    AURALYZE_FILTER_ALL_PASS = 8
} AuralyzeFilterType;

typedef enum AuralyzeCrossfeedPreset
{
    AURALYZE_CROSSFEED_OFF = 0,
    AURALYZE_CROSSFEED_SUBTLE = 1,
    AURALYZE_CROSSFEED_MEDIUM = 2,
    AURALYZE_CROSSFEED_STRONG = 3
} AuralyzeCrossfeedPreset;

typedef struct AuralyzeBandParams
{
    bool enabled;
    AuralyzeFilterType type;
    double freq_hz;
    double q;
    double gain_db;
} AuralyzeBandParams;

typedef struct AuralyzeTelemetry
{
    double input_peak_dbfs;
    double output_peak_dbfs;
    double limiter_gr_db;
    double dry_rms_dbfs;
    double wet_rms_dbfs;
    double ab_match_gain_db;
} AuralyzeTelemetry;

/* Version & ABI queries (thread-safe, lock-free, RT-safe). */
AURALYZE_C_API uint32_t auralyze_abi_version(void) AURALYZE_NOEXCEPT;
AURALYZE_C_API const char* auralyze_version_string(void) AURALYZE_NOEXCEPT;

/* Lifecycle & configuration (non-RT; call while audio stream is stopped). */
AURALYZE_C_API AuralyzeHandle* auralyze_create(void) AURALYZE_NOEXCEPT;
AURALYZE_C_API void auralyze_destroy(AuralyzeHandle* handle) AURALYZE_NOEXCEPT;

AURALYZE_C_API AuralyzeStatus auralyze_prepare(AuralyzeHandle* handle,
                                               double sample_rate,
                                               size_t num_channels,
                                               double limiter_lookahead_ms) AURALYZE_NOEXCEPT;
AURALYZE_C_API AuralyzeStatus auralyze_reset(AuralyzeHandle* handle) AURALYZE_NOEXCEPT;
AURALYZE_C_API size_t auralyze_latency_samples(const AuralyzeHandle* handle) AURALYZE_NOEXCEPT;

/*
 * Parameter mutation:
 * - immediate = false: safe from a SINGLE control/UI thread (lock-free SPSC queue).
 * - immediate = true : call ONLY from the audio thread or while processing is stopped.
 */
AURALYZE_C_API AuralyzeStatus auralyze_load_headphone_autoeq(AuralyzeHandle* handle,
                                                             const char* autoeq_text,
                                                             bool immediate) AURALYZE_NOEXCEPT;
AURALYZE_C_API AuralyzeStatus auralyze_set_headphone_preamp_db(AuralyzeHandle* handle,
                                                               double preamp_db,
                                                               bool immediate) AURALYZE_NOEXCEPT;
AURALYZE_C_API AuralyzeStatus auralyze_set_headphone_band(AuralyzeHandle* handle,
                                                          size_t band_index,
                                                          const AuralyzeBandParams* params,
                                                          bool immediate) AURALYZE_NOEXCEPT;
AURALYZE_C_API AuralyzeStatus auralyze_clear_headphone_eq(AuralyzeHandle* handle,
                                                          bool immediate) AURALYZE_NOEXCEPT;
AURALYZE_C_API AuralyzeStatus auralyze_set_personal_band(AuralyzeHandle* handle,
                                                         size_t band_index,
                                                         const AuralyzeBandParams* params,
                                                         bool immediate) AURALYZE_NOEXCEPT;
AURALYZE_C_API AuralyzeStatus auralyze_set_personal_preamp_db(AuralyzeHandle* handle,
                                                              double preamp_db,
                                                              bool immediate) AURALYZE_NOEXCEPT;
AURALYZE_C_API AuralyzeStatus auralyze_set_crossfeed(AuralyzeHandle* handle,
                                                     AuralyzeCrossfeedPreset preset,
                                                     bool immediate) AURALYZE_NOEXCEPT;
AURALYZE_C_API AuralyzeStatus auralyze_set_limiter(AuralyzeHandle* handle,
                                                   double ceiling_db,
                                                   double release_ms,
                                                   bool immediate) AURALYZE_NOEXCEPT;
AURALYZE_C_API AuralyzeStatus auralyze_set_master_bypass(AuralyzeHandle* handle,
                                                         bool bypassed,
                                                         bool immediate) AURALYZE_NOEXCEPT;
AURALYZE_C_API AuralyzeStatus auralyze_set_loudness_match_bypass(AuralyzeHandle* handle,
                                                                 bool enabled,
                                                                 bool immediate) AURALYZE_NOEXCEPT;

/*
 * Hard real-time audio processing (audio thread only; zero allocations, zero locks).
 * Non-throwing by construction: /core audio paths are noexcept and never throw.
 * Note: catch(...) guards lifecycle/configuration boundaries above; inside noexcept
 * paths C++ calls std::terminate() before an outer catch(...) can run.
 */
AURALYZE_C_API AuralyzeStatus auralyze_process_f32_planar(AuralyzeHandle* handle,
                                                          float* const* channels,
                                                          size_t num_channels,
                                                          size_t num_frames) AURALYZE_NOEXCEPT;
AURALYZE_C_API AuralyzeStatus auralyze_process_f32_interleaved(AuralyzeHandle* handle,
                                                               float* interleaved,
                                                               size_t num_channels,
                                                               size_t num_frames) AURALYZE_NOEXCEPT;

/* Lock-free telemetry polling (safe from UI/monitoring thread at 30-120 Hz). */
AURALYZE_C_API AuralyzeStatus auralyze_get_telemetry(const AuralyzeHandle* handle,
                                                     AuralyzeTelemetry* out_telemetry) AURALYZE_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* AURALYZE_C_API_H */
