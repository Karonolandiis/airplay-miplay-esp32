#!/usr/bin/env python3
"""Host-compiled C unit tests for Stage 2 config model & sanitization."""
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

#include "sys/kabu_cfg_model.h"

static void test_defaults_and_sanitize(void)
{
    kabu_cfg_t cfg;
    kabu_cfg_defaults(&cfg);
    assert(cfg.version == KABU_CFG_VERSION);
    assert(strcmp(cfg.device_name, "KABU CAST") == 0);
    assert(cfg.mode == KABU_MODE_AIRPLAY2);
    assert(cfg.volume == 60);
    assert(cfg.channel_mode == KABU_CHANNEL_STEREO);
    assert(cfg.led_brightness == 50);
    assert(!cfg.eq_enabled);

    /* Out-of-range values get sanitized cleanly */
    cfg.volume = 250;
    cfg.led_brightness = 180;
    cfg.mode = (kabu_mode_t)99;
    cfg.channel_mode = (kabu_channel_mode_t)77;
    cfg.eq_gains_db[0] = 25.0f;
    cfg.eq_gains_db[1] = -99.0f;
    cfg.eq_gains_db[2] = NAN;
    strcpy(cfg.device_name, "  \x01\x02  ");
    kabu_cfg_sanitize(&cfg);
    assert(cfg.volume == 100);
    assert(cfg.led_brightness == 100);
    assert(cfg.mode == KABU_MODE_AIRPLAY2);
    assert(cfg.channel_mode == KABU_CHANNEL_STEREO);
    assert(strcmp(cfg.device_name, "KABU CAST") == 0);
    assert(fabsf(cfg.eq_gains_db[0] - 12.0f) < 1e-6f);
    assert(fabsf(cfg.eq_gains_db[1] + 12.0f) < 1e-6f);
    assert(fabsf(cfg.eq_gains_db[2] - 0.0f) < 1e-6f);
}

static void test_utf8_name_sanitization(void)
{
    char out[12];
    /* Control chars stripped, surrounding spaces trimmed */
    kabu_sanitize_utf8_name(out, sizeof(out), "  My\t\nCast  ", "FALLBACK");
    assert(strcmp(out, "MyCast") == 0);

    /* Multi-byte UTF-8 (3 bytes per CJK char) must not be split mid-character */
    /* Buffer size 12 => max 11 bytes => 3 CJK chars (9 bytes), NOT 11 bytes */
    kabu_sanitize_utf8_name(out, sizeof(out), "\xE5\xB0\x8F\xE7\xB1\xB3\xE5\xA6\x99\xE6\x92\xAD", "FB");
    assert(strlen(out) == 9);
    assert(strcmp(out, "\xE5\xB0\x8F\xE7\xB1\xB3\xE5\xA6\x99") == 0);
}

static void test_enums_and_presets(void)
{
    kabu_mode_t m;
    assert(kabu_mode_from_str("AirPlay2", &m) && m == KABU_MODE_AIRPLAY2);
    assert(kabu_mode_from_str("airplay", &m) && m == KABU_MODE_AIRPLAY2);
    assert(kabu_mode_from_str("miplay", &m) && m == KABU_MODE_MIPLAY);
    assert(!kabu_mode_from_str("dlna", &m));
    assert(strcmp(kabu_mode_to_str(KABU_MODE_AIRPLAY2), "airplay2") == 0);
    assert(strcmp(kabu_mode_to_str(KABU_MODE_MIPLAY), "miplay") == 0);

    kabu_channel_mode_t ch;
    assert(kabu_channel_from_str("STEREO", &ch) && ch == KABU_CHANNEL_STEREO);
    assert(kabu_channel_from_str("mono", &ch) && ch == KABU_CHANNEL_MONO);
    assert(kabu_channel_from_str("swap", &ch) && ch == KABU_CHANNEL_SWAP);
    assert(kabu_channel_from_str("left", &ch) && ch == KABU_CHANNEL_LEFT_ONLY);
    assert(kabu_channel_from_str("right", &ch) && ch == KABU_CHANNEL_RIGHT_ONLY);
    assert(!kabu_channel_from_str("surround", &ch));

    kabu_cfg_t cfg;
    kabu_cfg_defaults(&cfg);
    assert(kabu_cfg_apply_eq_preset(&cfg, KABU_EQ_PRESET_BASS));
    assert(cfg.eq_gains_db[0] > 3.0f);
    assert(kabu_cfg_apply_eq_preset(&cfg, KABU_EQ_PRESET_FLAT));
    assert(fabsf(cfg.eq_gains_db[0]) < 1e-6f);
}

int main(void)
{
    test_defaults_and_sanitize();
    test_utf8_name_sanitization();
    test_enums_and_presets();
    printf("Stage 2 C host tests OK (cfg_model, utf8_sanitize, presets)\n");
    return 0;
}
'''


def main():
    cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
    if not cc:
        sys.exit("未找到本机 C 编译器，无法执行阶段 2 离线单测")
    with tempfile.TemporaryDirectory(prefix="kabu_stage2_test_") as tmp:
        tmp_dir = Path(tmp)
        harness = tmp_dir / "test_stage2.c"
        exe = tmp_dir / "test_stage2"
        harness.write_text(HARNESS_C, encoding="utf-8")
        cmd = [
            cc, "-std=c11", "-Wall", "-Wextra", "-Werror",
            f"-I{ROOT / 'main'}",
            str(harness),
            str(ROOT / "main/sys/kabu_cfg_model.c"),
            "-lm",
            "-o", str(exe),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
