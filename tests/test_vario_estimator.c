#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "domain/vario_estimator.h"

#define SEA_LEVEL_PA_X100 10132500
#define SAMPLE_US 10000

static float variance(float accel, float confidence, float vibration) {
    vario_estimator_t estimator;
    vario_estimator_diagnostics_t diagnostics;

    vario_estimator_reset(&estimator);
    assert(vario_estimator_update_imu(&estimator, accel, confidence, vibration, 1));
    assert(vario_estimator_get_diagnostics(&estimator, &diagnostics));
    return diagnostics.accel_measurement_variance_m2_s4;
}

static void test_acceleration_quality(void) {
    // Reference points from DOC/SW_spec.md, including confidence floor and cap.
    assert(fabsf(variance(0.8f, 1.0f, 0.0f) - 0.41f) < 1e-5f);
    assert(fabsf(variance(0.8f, 0.5f, 0.0f) - 1.64f) < 1e-5f);
    assert(fabsf(variance(0.0f, 0.0f, 0.0f) - 100.0f) < 1e-4f);
    assert(fabsf(variance(0.0f, 1.0f, 0.1f) - 1.211704f) < 1e-5f);
    assert(variance(20.0f, 0.0f, 1.0f) == 10000.0f);
}

static bool sample(vario_estimator_t *estimator, int64_t time_us, vario_estimate_t *out) {
    return vario_estimator_update(estimator, SEA_LEVEL_PA_X100, time_us,
                                  101325.0f, true, out);
}

static int64_t warm_up(vario_estimator_t *estimator, int64_t start_us) {
    vario_estimate_t out;

    for (int i = 0; i < 99; i++) {
        assert(!sample(estimator, start_us + i * SAMPLE_US, &out));
        assert(out.warming_up && !out.altitude_valid && !out.climb_rate_valid);
    }
    int64_t ready_us = start_us + 99 * SAMPLE_US;
    assert(sample(estimator, ready_us, &out));
    assert(!out.warming_up && out.altitude_valid && out.climb_rate_valid);
    assert(fabsf(out.climb_rate_mps) < 1e-5f);
    return ready_us;
}

static void test_pressure_and_time_recovery(void) {
    vario_estimator_t estimator;
    vario_estimate_t out;

    vario_estimator_reset(&estimator);
    int64_t now = warm_up(&estimator, SAMPLE_US);
    assert(!vario_estimator_update(&estimator, 0, now + SAMPLE_US, 101325.0f, true, &out));
    assert(!out.altitude_valid && !out.climb_rate_valid);
    now = warm_up(&estimator, now + 2 * SAMPLE_US);
    assert(sample(&estimator, now + 500000, &out));
    now += 500000;
    const int gaps_us[] = {500001, 0, -1};
    for (size_t i = 0; i < sizeof(gaps_us) / sizeof(gaps_us[0]); i++) {
        now += gaps_us[i];
        assert(!sample(&estimator, now, &out));
        assert(out.warming_up && !out.altitude_valid && !out.climb_rate_valid);
        // The valid pressure at the time discontinuity starts a new window.
        for (int j = 1; j < 99; j++) {
            assert(!sample(&estimator, now + j * SAMPLE_US, &out));
        }
        now += 99 * SAMPLE_US;
        assert(sample(&estimator, now, &out));
        assert(out.climb_rate_valid && !out.warming_up);
    }
}

static void test_imu_failure_preserves_pressure_solution(void) {
    vario_estimator_t estimator;
    vario_estimate_t out;
    vario_estimator_diagnostics_t diag;

    vario_estimator_reset(&estimator);
    int64_t now = warm_up(&estimator, SAMPLE_US);
    assert(vario_estimator_update_imu(&estimator, 0, 1, 0, now + 1));
    assert(sample(&estimator, now + SAMPLE_US, &out) && out.fusion_active);
    assert(vario_estimator_update_imu(&estimator, 0, 1, 0, now + SAMPLE_US + 1));
    assert(vario_estimator_get_diagnostics(&estimator, &diag));
    assert(diag.initialized && diag.baro_innovation_valid && diag.accel_innovation_valid);
    assert(isfinite(diag.accel_bias_mps2) && isfinite(diag.baro_innovation_m));
    assert(isfinite(diag.accel_innovation_mps2) && diag.baro_measurement_variance_m2 > 0);
    assert(!vario_estimator_update_imu(&estimator, NAN, 1, 0, now + SAMPLE_US + 2));
    assert(sample(&estimator, now + 2 * SAMPLE_US, &out));
    assert(!out.fusion_active && out.climb_rate_valid && !out.warming_up);
    assert(vario_estimator_update_imu(&estimator, 0, 1, 0, now + 2 * SAMPLE_US + 1));
    assert(sample(&estimator, now + 3 * SAMPLE_US, &out) && out.fusion_active);
    now += 3 * SAMPLE_US;
    assert(vario_estimator_update_imu(&estimator, 0, 1, 0, now + 500000));
    assert(!vario_estimator_update_imu(&estimator, 0, 1, 0, now + 1000001));
}

int main(void) {
    test_acceleration_quality();
    test_pressure_and_time_recovery();
    test_imu_failure_preserves_pressure_solution();
    puts("vario_estimator tests passed");
    return 0;
}
