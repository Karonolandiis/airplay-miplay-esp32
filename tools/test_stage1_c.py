#!/usr/bin/env python3
"""Host-compiled C unit tests for Stage 1 pure-logic audio & button modules."""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

HARNESS_C = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "audio/kabu_audio_dsp.h"
#include "audio/kabu_pcm_ring.h"
#include "hal/kabu_button_sm.h"

static void test_ring(void)
{
    uint8_t storage[128];
    kabu_pcm_ring_t ring;
    assert(!kabu_pcm_ring_init(&ring, storage, 100)); /* non-power-of-two rejected */
    assert(kabu_pcm_ring_init(&ring, storage, 128));
    assert(kabu_pcm_ring_used(&ring) == 0);
    assert(kabu_pcm_ring_free(&ring) == 128);

    uint8_t in[96], out[96];
    for (int i = 0; i < 96; i++) in[i] = (uint8_t)(i + 1);
    assert(kabu_pcm_ring_write(&ring, in, 96) == 96);
    assert(kabu_pcm_ring_used(&ring) == 96);
    assert(kabu_pcm_ring_free(&ring) == 32);

    /* Partial write when near full */
    assert(kabu_pcm_ring_write(&ring, in, 64) == 32);
    assert(kabu_pcm_ring_used(&ring) == 128);
    assert(kabu_pcm_ring_read(&ring, out, 80) == 80);
    assert(memcmp(out, in, 80) == 0);

    /* Wraparound write & read */
    uint8_t wrap_in[64], wrap_out[64];
    for (int i = 0; i < 64; i++) wrap_in[i] = (uint8_t)(0xA0 + i);
    assert(kabu_pcm_ring_write(&ring, wrap_in, 64) == 64);
    assert(kabu_pcm_ring_read(&ring, out, 48) == 48); /* drain remaining 16 + 32 */
    assert(kabu_pcm_ring_read(&ring, wrap_out, 64) == 64);
    assert(memcmp(wrap_out, wrap_in, 64) == 0);
    assert(kabu_pcm_ring_used(&ring) == 0);

    /* Reset drops pending bytes cleanly */
    assert(kabu_pcm_ring_write(&ring, in, 40) == 40);
    kabu_pcm_ring_reset(&ring);
    assert(kabu_pcm_ring_used(&ring) == 0);
}

static void test_dsp(void)
{
    assert(kabu_volume_percent_to_gain(-5) == 0.0f);
    assert(kabu_volume_percent_to_gain(0) == 0.0f);
    assert(fabsf(kabu_volume_percent_to_gain(100) - 1.0f) < 1e-6f);
    float prev = 0.0f;
    for (int p = 1; p <= 100; p++) {
        float g = kabu_volume_percent_to_gain(p);
        assert(g > prev);
        prev = g;
    }

    kabu_audio_dsp_t dsp;
    kabu_audio_dsp_init(&dsp, 48000);
    assert(dsp.muted); /* Boot default must be muted */
    assert(kabu_audio_dsp_is_settled(&dsp));

    int16_t in[1024];
    int32_t out[1024];
    for (int i = 0; i < 512; i++) {
        in[i * 2] = 16384;      /* +0.5 L */
        in[i * 2 + 1] = -16384; /* -0.5 R */
    }

    /* Muted output must stay exact zero */
    kabu_audio_dsp_process_s16_to_s32(&dsp, in, out, 512);
    for (int i = 0; i < 1024; i++) assert(out[i] == 0);

    /* Unmute at 100% ramps smoothly over ~480 frames (10 ms @ 48 kHz) */
    kabu_audio_dsp_set_volume(&dsp, 100);
    kabu_audio_dsp_set_mute(&dsp, false);
    kabu_audio_dsp_process_s16_to_s32(&dsp, in, out, 512);
    assert(out[0] > 0 && out[0] < out[200]);
    assert(kabu_audio_dsp_is_settled(&dsp));
    assert(out[511 * 2] > 1000000000);
    assert(out[511 * 2 + 1] < -1000000000);

    /* Channel swap */
    kabu_audio_dsp_set_channel_mode(&dsp, KABU_CHANNEL_SWAP);
    kabu_audio_dsp_process_s16_to_s32(&dsp, in, out, 16);
    assert(out[0] < -1000000000 && out[1] > 1000000000);

    /* Mono sum of +0.5 and -0.5 is zero */
    kabu_audio_dsp_set_channel_mode(&dsp, KABU_CHANNEL_MONO);
    kabu_audio_dsp_process_s16_to_s32(&dsp, in, out, 16);
    assert(out[0] == 0 && out[1] == 0);
}

static void test_button_sm(void)
{
    kabu_button_sm_t sm;
    kabu_button_sm_init(&sm, false, 0);

    /* Short 10 ms glitch must be ignored */
    assert(kabu_button_sm_update(&sm, true, 10) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, false, 20) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, false, 500) == KABU_BTN_EVENT_NONE);

    /* Single click emits after double-click window (400 ms) */
    assert(kabu_button_sm_update(&sm, true, 1000) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, true, 1040) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, false, 1100) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, false, 1140) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, false, 1500) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, false, 1545) == KABU_BTN_EVENT_SINGLE_CLICK);

    /* Double click fires immediately on second release */
    assert(kabu_button_sm_update(&sm, true, 2000) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, true, 2040) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, false, 2100) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, false, 2140) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, true, 2200) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, true, 2240) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, false, 2300) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, false, 2340) == KABU_BTN_EVENT_DOUBLE_CLICK);

    /* Long press fires at 3000 ms and release does not emit click */
    assert(kabu_button_sm_update(&sm, true, 4000) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, true, 4040) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, true, 7039) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, true, 7040) == KABU_BTN_EVENT_LONG_PRESS);
    assert(kabu_button_sm_update(&sm, false, 7200) == KABU_BTN_EVENT_NONE);
    assert(kabu_button_sm_update(&sm, false, 7700) == KABU_BTN_EVENT_NONE);
}

int main(void)
{
    test_ring();
    test_dsp();
    test_button_sm();
    printf("Stage 1 C host tests OK (ring, dsp, button_sm)\n");
    return 0;
}
'''


def main():
    cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
    if not cc:
        sys.exit("未找到本机 C 编译器，无法执行阶段 1 离线单测")
    with tempfile.TemporaryDirectory(prefix="kabu_stage1_test_") as tmp:
        tmp_dir = Path(tmp)
        harness = tmp_dir / "test_stage1.c"
        exe = tmp_dir / "test_stage1"
        harness.write_text(HARNESS_C, encoding="utf-8")
        cmd = [
            cc, "-std=c11", "-Wall", "-Wextra", "-Werror",
            f"-I{ROOT / 'main'}",
            str(harness),
            str(ROOT / "main/audio/kabu_pcm_ring.c"),
            str(ROOT / "main/audio/kabu_eq_svf.c"),
            str(ROOT / "main/audio/kabu_audio_dsp.c"),
            str(ROOT / "main/hal/kabu_button_sm.c"),
            "-lm",
            "-o", str(exe),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
