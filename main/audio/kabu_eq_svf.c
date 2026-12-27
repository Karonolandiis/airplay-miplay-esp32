#include "audio/kabu_eq_svf.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const float s_band_freqs[KABU_SVF_BANDS] = {
    31.0f, 62.0f, 125.0f, 250.0f, 500.0f,
    1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f
};

/* Cytomic TPT trapezoidal SVF bell peaking filter coefficients. */
static void design_bell(kabu_svf_band_coeff_t *c, float fc, float fs, float gain_db, float q)
{
    if (!isfinite(gain_db) || fabsf(gain_db) < 0.05f || fc >= fs * 0.45f) {
        c->a1 = 0.0f;
        c->a2 = 0.0f;
        c->a3 = 0.0f;
        c->m1 = 0.0f;
        c->active = false;
        return;
    }
    if (gain_db < -12.0f) gain_db = -12.0f;
    if (gain_db > 12.0f) gain_db = 12.0f;

    /* Bell peaking: A = 10^(dB/40), k = 1/(Q*A), m1 = k*(A^2 - 1), vout = vin + m1*v1 */
    float A = powf(10.0f, gain_db / 40.0f);
    float g = tanf((float)M_PI * fc / fs);
    float k = 1.0f / (q * A);
    float a1 = 1.0f / (1.0f + g * (g + k));
    float a2 = g * a1;
    float a3 = g * a2;

    c->a1 = a1;
    c->a2 = a2;
    c->a3 = a3;
    c->m1 = k * (A * A - 1.0f);
    c->active = true;
}

static void populate_bank(kabu_svf_bank_t *bank, bool enabled, const float gains_db[KABU_SVF_BANDS])
{
    memset(bank, 0, sizeof(*bank));
    bank->enabled = enabled;
    bank->headroom_gain = 1.0f;
    bank->active_bands = 0;

    if (!enabled || !gains_db) {
        return;
    }

    float max_boost = 0.0f;
    const float q = 1.41421356f; /* 1-octave ISO graphic EQ Q */
    for (size_t i = 0; i < KABU_SVF_BANDS; i++) {
        float g = gains_db[i];
        if (!isfinite(g)) g = 0.0f;
        if (g < -12.0f) g = -12.0f;
        if (g > 12.0f) g = 12.0f;

        design_bell(&bank->b44k[i], s_band_freqs[i], 44100.0f, g, q);
        design_bell(&bank->b48k[i], s_band_freqs[i], 48000.0f, g, q);
        if (bank->b48k[i].active) {
            bank->active_bands++;
        }
        if (g > max_boost) {
            max_boost = g;
        }
    }

    /*
     * Automatic headroom: pull down modestly when bands are boosted so full-scale
     * tracks do not slam into the limiter, while keeping single-band gains clean.
     */
    if (max_boost > 0.5f) {
        bank->headroom_gain = powf(10.0f, -max_boost / 20.0f);
    }
}

void kabu_eq_svf_init(kabu_eq_svf_t *eq, uint32_t sample_rate_hz)
{
    if (!eq) return;
    memset(eq, 0, sizeof(*eq));
    eq->sample_rate_hz = (sample_rate_hz == 44100U) ? 44100U : 48000U;
    eq->banks[0].headroom_gain = 1.0f;
    eq->banks[1].headroom_gain = 1.0f;
}

void kabu_eq_svf_reset_state(kabu_eq_svf_t *eq)
{
    if (!eq) return;
    memset(&eq->st_l, 0, sizeof(eq->st_l));
    memset(&eq->st_r, 0, sizeof(eq->st_r));
}

void kabu_eq_svf_set_rate(kabu_eq_svf_t *eq, uint32_t sample_rate_hz)
{
    if (!eq) return;
    uint32_t sr = (sample_rate_hz == 44100U) ? 44100U : 48000U;
    if (eq->sample_rate_hz != sr) {
        eq->sample_rate_hz = sr;
        kabu_eq_svf_reset_state(eq);
    }
}

void kabu_eq_svf_update(kabu_eq_svf_t *eq, bool enabled, const float gains_db[KABU_SVF_BANDS])
{
    if (!eq) return;
    uint32_t cur = __atomic_load_n(&eq->active_bank, __ATOMIC_ACQUIRE);
    uint32_t next = 1U - (cur & 1U);
    populate_bank(&eq->banks[next], enabled, gains_db);
    __atomic_store_n(&eq->active_bank, next, __ATOMIC_RELEASE);
}

float kabu_soft_limit(float x)
{
    const float knee = 0.92f;
    float ax = fabsf(x);
    if (ax <= knee) {
        return x;
    }
    float excess = (ax - knee) / (1.0f - knee);
    float limited = knee + (1.0f - knee) * tanhf(excess);
    return (x >= 0.0f) ? limited : -limited;
}

static inline float svf_tick_band(const kabu_svf_band_coeff_t *c, float v0,
                                  float *ic1eq, float *ic2eq)
{
    float v3 = v0 - *ic2eq;
    float v1 = c->a1 * (*ic1eq) + c->a2 * v3;
    float v2 = (*ic2eq) + c->a2 * (*ic1eq) + c->a3 * v3;
    *ic1eq = 2.0f * v1 - *ic1eq;
    *ic2eq = 2.0f * v2 - *ic2eq;
    return v0 + c->m1 * v1;
}

void kabu_eq_svf_process_sample(kabu_eq_svf_t *eq, float *l, float *r)
{
    if (!eq || !l || !r) return;
    uint32_t idx = __atomic_load_n(&eq->active_bank, __ATOMIC_ACQUIRE) & 1U;
    const kabu_svf_bank_t *bank = &eq->banks[idx];
    if (!bank->enabled || bank->active_bands == 0) {
        return;
    }

    const kabu_svf_band_coeff_t *coeffs = (eq->sample_rate_hz == 44100U) ? bank->b44k : bank->b48k;
    float xl = (*l) * bank->headroom_gain;
    float xr = (*r) * bank->headroom_gain;

    for (size_t i = 0; i < KABU_SVF_BANDS; i++) {
        if (!coeffs[i].active) {
            continue;
        }
        xl = svf_tick_band(&coeffs[i], xl, &eq->st_l.ic1eq[i], &eq->st_l.ic2eq[i]);
        xr = svf_tick_band(&coeffs[i], xr, &eq->st_r.ic1eq[i], &eq->st_r.ic2eq[i]);
    }

    *l = kabu_soft_limit(xl);
    *r = kabu_soft_limit(xr);
}

uint8_t kabu_eq_svf_get_active_bands(const kabu_eq_svf_t *eq)
{
    if (!eq) return 0;
    uint32_t idx = __atomic_load_n(&eq->active_bank, __ATOMIC_ACQUIRE) & 1U;
    return eq->banks[idx].enabled ? eq->banks[idx].active_bands : 0;
}
