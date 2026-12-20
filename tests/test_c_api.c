#include "auralyze/auralyze_c_api.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                                                \
    do                                                                                             \
    {                                                                                              \
        if (!(cond))                                                                               \
        {                                                                                          \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

static int verify_buffer_ceiling(const float* data, size_t count, float ceiling_lin)
{
    for (size_t i = 0; i < count; ++i)
    {
        const float v = data[i];
        if (!isfinite(v))
        {
            fprintf(stderr, "Non-finite sample at index %zu\n", i);
            return 1;
        }
        if (fabsf(v) > ceiling_lin)
        {
            fprintf(stderr,
                    "Ceiling exceeded at index %zu: |%.6f| > %.6f\n",
                    i,
                    (double)v,
                    (double)ceiling_lin);
            return 1;
        }
    }
    return 0;
}

int main(void)
{
    const char* version = auralyze_version_string();
    CHECK(version != NULL);
    CHECK(strlen(version) > 0);
    CHECK(auralyze_abi_version() == AURALYZE_C_ABI_VERSION);

    /* Null handle & invalid argument checks */
    CHECK(auralyze_prepare(NULL, 48000.0, 2, 1.5) == AURALYZE_ERR_NULL_ARG);
    CHECK(auralyze_reset(NULL) == AURALYZE_ERR_NULL_ARG);
    CHECK(auralyze_latency_samples(NULL) == 0);
    CHECK(auralyze_load_headphone_autoeq(NULL, "Preamp: 0 dB", true) == AURALYZE_ERR_NULL_ARG);
    CHECK(auralyze_set_crossfeed(NULL, AURALYZE_CROSSFEED_MEDIUM, true) == AURALYZE_ERR_NULL_ARG);
    CHECK(auralyze_set_limiter(NULL, -1.0, 50.0, true) == AURALYZE_ERR_NULL_ARG);
    CHECK(auralyze_process_f32_interleaved(NULL, NULL, 2, 16) == AURALYZE_ERR_NULL_ARG);
    CHECK(auralyze_get_telemetry(NULL, NULL) == AURALYZE_ERR_NULL_ARG);
    auralyze_destroy(NULL);

    AuralyzeHandle* handle = auralyze_create();
    CHECK(handle != NULL);

    CHECK(auralyze_prepare(handle, 0.0, 2, 1.5) == AURALYZE_ERR_INVALID_ARG);
    CHECK(auralyze_prepare(handle, 48000.0, 0, 1.5) == AURALYZE_ERR_INVALID_ARG);
    CHECK(auralyze_prepare(handle, 48000.0, 99, 1.5) == AURALYZE_ERR_INVALID_ARG);
    CHECK(auralyze_prepare(handle, 48000.0, 2, -1.0) == AURALYZE_ERR_INVALID_ARG);

    CHECK(auralyze_load_headphone_autoeq(handle, NULL, true) == AURALYZE_ERR_NULL_ARG);
    CHECK(auralyze_load_headphone_autoeq(handle, "not a valid autoeq file", true) ==
          AURALYZE_ERR_PARSE_FAILED);

    AuralyzeTelemetry telemetry_null_check = {0};
    CHECK(auralyze_get_telemetry(handle, NULL) == AURALYZE_ERR_NULL_ARG);
    CHECK(auralyze_get_telemetry(NULL, &telemetry_null_check) == AURALYZE_ERR_NULL_ARG);

    /* Valid configuration & DSP setup */
    CHECK(auralyze_prepare(handle, 48000.0, 2, 1.5) == AURALYZE_OK);
    CHECK(auralyze_latency_samples(handle) == 72);

    const char* autoeq =
        "Preamp: -1.5 dB\n"
        "Filter 1: ON PK Fc 105 Hz Gain 1.5 dB Q 0.70\n"
        "Filter 2: ON PK Fc 4000 Hz Gain 1.0 dB Q 1.40\n";
    CHECK(auralyze_load_headphone_autoeq(handle, autoeq, true) == AURALYZE_OK);

    AuralyzeBandParams band = {0};
    band.enabled = true;
    band.type = AURALYZE_FILTER_BELL;
    band.freq_hz = 1000.0;
    band.q = 1.0;
    band.gain_db = 1.5;

    CHECK(auralyze_set_personal_band(handle, 999, &band, true) == AURALYZE_ERR_INVALID_ARG);
    CHECK(auralyze_set_personal_band(handle, 0, NULL, true) == AURALYZE_ERR_NULL_ARG);
    CHECK(auralyze_set_personal_band(handle, 0, &band, true) == AURALYZE_OK);
    CHECK(auralyze_set_personal_preamp_db(handle, 0.0, true) == AURALYZE_OK);

    CHECK(auralyze_set_crossfeed(handle, AURALYZE_CROSSFEED_MEDIUM, true) == AURALYZE_OK);
    CHECK(auralyze_set_limiter(handle, -1.0, 50.0, true) == AURALYZE_OK);
    CHECK(auralyze_set_master_bypass(handle, false, true) == AURALYZE_OK);
    CHECK(auralyze_set_loudness_match_bypass(handle, false, true) == AURALYZE_OK);

    /* Process hot +6 dBFS stereo buffers in both planar and interleaved layouts */
    enum
    {
        kNumFrames = 1024,
        kNumChannels = 2
    };
    const double kTwoPi = 6.28318530717958647692;
    const double hot_amp = 1.9952623149688795; /* +6.0 dBFS */
    const float ceiling_lin = 0.8913f;         /* slightly above 10^(-1/20) = 0.891251 */

    float planar_l[kNumFrames];
    float planar_r[kNumFrames];
    for (size_t i = 0; i < kNumFrames; ++i)
    {
        const double phase = kTwoPi * 997.0 * (double)i / 48000.0;
        planar_l[i] = (float)(hot_amp * sin(phase));
        planar_r[i] = (float)(hot_amp * sin(phase + 0.35));
    }
    float* planar_ptrs[kNumChannels] = {planar_l, planar_r};
    CHECK(auralyze_process_f32_planar(handle, planar_ptrs, kNumChannels, kNumFrames) == AURALYZE_OK);
    CHECK(verify_buffer_ceiling(planar_l, kNumFrames, ceiling_lin) == 0);
    CHECK(verify_buffer_ceiling(planar_r, kNumFrames, ceiling_lin) == 0);

    CHECK(auralyze_reset(handle) == AURALYZE_OK);

    float interleaved[kNumFrames * kNumChannels];
    for (size_t i = 0; i < kNumFrames; ++i)
    {
        const double phase = kTwoPi * 997.0 * (double)i / 48000.0;
        interleaved[i * 2 + 0] = (float)(hot_amp * sin(phase));
        interleaved[i * 2 + 1] = (float)(hot_amp * sin(phase + 0.35));
    }
    CHECK(auralyze_process_f32_interleaved(handle, interleaved, kNumChannels, kNumFrames) ==
          AURALYZE_OK);
    CHECK(verify_buffer_ceiling(interleaved, kNumFrames * kNumChannels, ceiling_lin) == 0);

    AuralyzeTelemetry telemetry = {0};
    CHECK(auralyze_get_telemetry(handle, &telemetry) == AURALYZE_OK);
    CHECK(isfinite(telemetry.input_peak_dbfs));
    CHECK(isfinite(telemetry.output_peak_dbfs));
    CHECK(isfinite(telemetry.limiter_gr_db));
    CHECK(telemetry.input_peak_dbfs > 5.0);
    CHECK(telemetry.output_peak_dbfs <= -0.99);
    CHECK(telemetry.limiter_gr_db < -1.0);

    auralyze_destroy(handle);
    return 0;
}
