#!/usr/bin/env python3
"""Host-compiled C unit tests for Stage 6 trapezoidal SVF EQ and soft limiter."""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

HARNESS_C = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "audio/kabu_eq_svf.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static float measure_gain_db(kabu_eq_svf_t *eq, float freq_hz, uint32_t fs)
{
    kabu_eq_svf_set_rate(eq, fs);
    kabu_eq_svf_reset_state(eq);
    const int settle = (int)(fs / 2);
    const int meas = (int)(fs / 2);
    double sum_in = 0.0, sum_out = 0.0;
    const double w = 2.0 * M_PI * (double)freq_hz / (double)fs;
    for (int n = 0; n < settle + meas; n++) {
        float x = (float)(0.25 * sin(w * (double)n));
        float l = x, r = x;
        kabu_eq_svf_process_sample(eq, &l, &r);
        assert(isfinite(l) && isfinite(r));
        assert(fabsf(l - r) < 1e-6f);
        if (n >= settle) {
            sum_in += (double)x * (double)x;
            sum_out += (double)l * (double)l;
        }
    }
    return (float)(10.0 * log10(sum_out / sum_in));
}

static void test_bypass_and_flat(void)
{
    kabu_eq_svf_t eq;
    kabu_eq_svf_init(&eq, 48000);
    float gains[KABU_SVF_BANDS] = {0};
    kabu_eq_svf_update(&eq, true, gains);
    assert(kabu_eq_svf_get_active_bands(&eq) == 0);

    float l = 0.5f, r = -0.3f;
    kabu_eq_svf_process_sample(&eq, &l, &r);
    assert(fabsf(l - 0.5f) < 1e-6f && fabsf(r + 0.3f) < 1e-6f);
}

static void test_frequency_response(void)
{
    kabu_eq_svf_t eq;
    kabu_eq_svf_init(&eq, 48000);

    /* Cut 1 kHz (band 5) by -6 dB -> no headroom shift, exact -6 dB at 1 kHz */
    float gains[KABU_SVF_BANDS] = {0};
    gains[5] = -6.0f;
    kabu_eq_svf_update(&eq, true, gains);
    assert(kabu_eq_svf_get_active_bands(&eq) == 1);

    float g_1k = measure_gain_db(&eq, 1000.0f, 48000);
    float g_62 = measure_gain_db(&eq, 62.0f, 48000);
    assert(fabsf(g_1k + 6.0f) < 0.35f);
    assert(fabsf(g_62) < 0.25f);

    /* Also check 44.1 kHz precomputed bank */
    float g_1k_44 = measure_gain_db(&eq, 1000.0f, 44100);
    assert(fabsf(g_1k_44 + 6.0f) < 0.35f);

    /* Boost 62 Hz (band 1) by +6 dB: headroom attenuates -6 dB so 62 Hz ~= 0 dB, 8 kHz ~= -6 dB */
    memset(gains, 0, sizeof(gains));
    gains[1] = 6.0f;
    kabu_eq_svf_update(&eq, true, gains);
    float gb_62 = measure_gain_db(&eq, 62.0f, 48000);
    float gb_8k = measure_gain_db(&eq, 8000.0f, 48000);
    assert(fabsf((gb_62 - gb_8k) - 6.0f) < 0.45f);
}

static void test_soft_limiter_and_overload(void)
{
    /* Transparent below knee (0.92) */
    assert(fabsf(kabu_soft_limit(0.5f) - 0.5f) < 1e-6f);
    assert(fabsf(kabu_soft_limit(-0.91f) + 0.91f) < 1e-6f);

    /* Smoothly bounded strictly below 1.0 even under extreme +10x overload */
    float hi = kabu_soft_limit(10.0f);
    float lo = kabu_soft_limit(-10.0f);
    assert(hi > 0.92f && hi <= 1.0f);
    assert(lo < -0.92f && lo >= -1.0f);

    /* Max +12 dB on all 10 bands with full-scale input stays finite and <= 1.0 */
    kabu_eq_svf_t eq;
    kabu_eq_svf_init(&eq, 48000);
    float gains[KABU_SVF_BANDS];
    for (size_t i = 0; i < KABU_SVF_BANDS; i++) gains[i] = 12.0f;
    kabu_eq_svf_update(&eq, true, gains);
    assert(kabu_eq_svf_get_active_bands(&eq) == KABU_SVF_BANDS);
    for (int n = 0; n < 4096; n++) {
        float l = 0.99f * sinf(2.0f * (float)M_PI * 1000.0f * (float)n / 48000.0f);
        float r = -l;
        kabu_eq_svf_process_sample(&eq, &l, &r);
        assert(isfinite(l) && isfinite(r));
        assert(fabsf(l) <= 1.0f && fabsf(r) <= 1.0f);
    }
}

int main(void)
{
    test_bypass_and_flat();
    test_frequency_response();
    test_soft_limiter_and_overload();
    printf("Stage 6 C host tests OK (10-band SVF EQ 44.1k/48k, headroom, soft limiter)\n");
    return 0;
}
'''


def main():
    cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
    if not cc:
        sys.exit("未找到本机 C 编译器，无法执行阶段 6 离线单测")
    with tempfile.TemporaryDirectory(prefix="kabu_stage6_test_") as tmp:
        tmp_dir = Path(tmp)
        harness = tmp_dir / "test_stage6.c"
        exe = tmp_dir / "test_stage6"
        harness.write_text(HARNESS_C, encoding="utf-8")
        cmd = [
            cc, "-std=c11", "-Wall", "-Wextra", "-Werror",
            f"-I{ROOT / 'main'}",
            str(harness),
            str(ROOT / "main/audio/kabu_eq_svf.c"),
            "-lm",
            "-o", str(exe),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
