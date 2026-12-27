#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KABU_SVF_BANDS 10U

typedef struct {
    float a1;
    float a2;
    float a3;
    float m1;
    bool active;
} kabu_svf_band_coeff_t;

typedef struct {
    bool enabled;
    float headroom_gain;
    uint8_t active_bands;
    kabu_svf_band_coeff_t b44k[KABU_SVF_BANDS];
    kabu_svf_band_coeff_t b48k[KABU_SVF_BANDS];
} kabu_svf_bank_t;

typedef struct {
    float ic1eq[KABU_SVF_BANDS];
    float ic2eq[KABU_SVF_BANDS];
} kabu_svf_chan_state_t;

typedef struct {
    kabu_svf_bank_t banks[2];
    volatile uint32_t active_bank; /* 0 or 1, swapped atomically by writer */
    kabu_svf_chan_state_t st_l;
    kabu_svf_chan_state_t st_r;
    uint32_t sample_rate_hz;
} kabu_eq_svf_t;

void kabu_eq_svf_init(kabu_eq_svf_t *eq, uint32_t sample_rate_hz);
void kabu_eq_svf_set_rate(kabu_eq_svf_t *eq, uint32_t sample_rate_hz);
void kabu_eq_svf_reset_state(kabu_eq_svf_t *eq);

/* Lock-free update: precomputes both 44.1 kHz & 48 kHz coefficients and publishes atomically. */
void kabu_eq_svf_update(kabu_eq_svf_t *eq, bool enabled, const float gains_db[KABU_SVF_BANDS]);

/* Process one stereo float sample pair in-place (with automatic headroom & soft limiter). */
void kabu_eq_svf_process_sample(kabu_eq_svf_t *eq, float *l, float *r);

uint8_t kabu_eq_svf_get_active_bands(const kabu_eq_svf_t *eq);

/* Smooth soft-knee limiter (passes |x|<=0.92 transparently, smoothly bounds to <1.0). */
float kabu_soft_limit(float x);

#ifdef __cplusplus
}
#endif
