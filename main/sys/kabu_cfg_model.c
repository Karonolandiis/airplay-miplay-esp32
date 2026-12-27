#include "sys/kabu_cfg_model.h"

#include <ctype.h>
#include <math.h>
#include <string.h>

const float KABU_EQ_FREQS_HZ[KABU_EQ_BANDS] = {
    31.0f, 62.0f, 125.0f, 250.0f, 500.0f,
    1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f
};

static const float s_preset_gains[][KABU_EQ_BANDS] = {
    /* FLAT */   {  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f },
    /* BASS */   {  4.5f,  4.0f,  3.0f,  1.5f,  0.0f,  0.0f,  0.0f,  0.5f,  1.0f,  1.0f },
    /* VOCAL */  { -1.5f, -1.0f,  0.0f,  1.5f,  3.0f,  3.5f,  2.5f,  1.0f,  0.0f, -0.5f },
    /* TREBLE */ {  0.0f,  0.0f,  0.0f,  0.0f,  0.5f,  1.5f,  2.5f,  3.5f,  4.0f,  4.5f },
};

static bool str_ieq(const char *a, const char *b)
{
    if (!a || !b) {
        return false;
    }
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

void kabu_sanitize_utf8_name(char *dst, size_t dst_size, const char *src, const char *fallback)
{
    if (!dst || dst_size == 0) {
        return;
    }
    size_t out = 0;
    if (src) {
        /* Skip leading ASCII whitespace. */
        while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') {
            src++;
        }
        for (size_t i = 0; src[i] != '\0' && out + 1 < dst_size; i++) {
            unsigned char c = (unsigned char)src[i];
            if (c < 0x20 || c == 0x7F) {
                continue; /* Strip ASCII control characters */
            }
            dst[out++] = (char)c;
        }
        /* Trim trailing ASCII whitespace. */
        while (out > 0 && (dst[out - 1] == ' ' || dst[out - 1] == '\t')) {
            out--;
        }
        /* Avoid truncating inside a multi-byte UTF-8 sequence. */
        while (out > 0 && (((unsigned char)dst[out - 1] & 0xC0U) == 0x80U)) {
            /* Walk back to the start byte and verify complete length. */
            size_t lead = out - 1;
            while (lead > 0 && (((unsigned char)dst[lead] & 0xC0U) == 0x80U)) {
                lead--;
            }
            unsigned char b0 = (unsigned char)dst[lead];
            size_t expected = 1;
            if ((b0 & 0xE0U) == 0xC0U) expected = 2;
            else if ((b0 & 0xF0U) == 0xE0U) expected = 3;
            else if ((b0 & 0xF8U) == 0xF0U) expected = 4;
            if (out - lead == expected) {
                break;
            }
            out = lead;
        }
        if (out > 0 && ((unsigned char)dst[out - 1] & 0xC0U) == 0xC0U) {
            /* Dangling multi-byte lead byte. */
            out--;
        }
    }
    dst[out] = '\0';
    if (out == 0 && fallback) {
        strncpy(dst, fallback, dst_size - 1);
        dst[dst_size - 1] = '\0';
    }
}

void kabu_cfg_defaults(kabu_cfg_t *cfg)
{
    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->version = KABU_CFG_VERSION;
    strncpy(cfg->device_name, "KABU CAST", sizeof(cfg->device_name) - 1);
    cfg->mode = KABU_MODE_AIRPLAY2;
    cfg->volume = 60;
    cfg->channel_mode = KABU_CHANNEL_STEREO;
    cfg->led_brightness = 50;
    cfg->eq_enabled = false;
    cfg->eq_preset = KABU_EQ_PRESET_FLAT;
    for (size_t i = 0; i < KABU_EQ_BANDS; i++) {
        cfg->eq_gains_db[i] = 0.0f;
    }
}

void kabu_cfg_sanitize(kabu_cfg_t *cfg)
{
    if (!cfg) {
        return;
    }
    cfg->version = KABU_CFG_VERSION;
    cfg->device_name[KABU_DEVICE_NAME_MAX] = '\0';
    kabu_sanitize_utf8_name(cfg->device_name, sizeof(cfg->device_name),
                            cfg->device_name, "KABU CAST");
    cfg->wifi_ssid[KABU_WIFI_SSID_MAX] = '\0';
    cfg->wifi_pass[KABU_WIFI_PASS_MAX] = '\0';
    if (cfg->mode != KABU_MODE_AIRPLAY2 && cfg->mode != KABU_MODE_MIPLAY) {
        cfg->mode = KABU_MODE_AIRPLAY2;
    }
    if (cfg->volume > 100) {
        cfg->volume = 100;
    }
    if ((int)cfg->channel_mode < KABU_CHANNEL_STEREO ||
        (int)cfg->channel_mode > KABU_CHANNEL_RIGHT_ONLY) {
        cfg->channel_mode = KABU_CHANNEL_STEREO;
    }
    if (cfg->led_brightness > 100) {
        cfg->led_brightness = 100;
    }
    if ((int)cfg->eq_preset < KABU_EQ_PRESET_FLAT ||
        (int)cfg->eq_preset > KABU_EQ_PRESET_CUSTOM) {
        cfg->eq_preset = KABU_EQ_PRESET_FLAT;
    }
    for (size_t i = 0; i < KABU_EQ_BANDS; i++) {
        float g = cfg->eq_gains_db[i];
        if (!isfinite(g)) {
            g = 0.0f;
        }
        if (g < -12.0f) g = -12.0f;
        if (g > 12.0f) g = 12.0f;
        cfg->eq_gains_db[i] = g;
    }
}

bool kabu_cfg_apply_eq_preset(kabu_cfg_t *cfg, kabu_eq_preset_t preset)
{
    if (!cfg) {
        return false;
    }
    if (preset == KABU_EQ_PRESET_CUSTOM) {
        cfg->eq_preset = KABU_EQ_PRESET_CUSTOM;
        return true;
    }
    if ((int)preset < 0 || (size_t)preset >= (sizeof(s_preset_gains) / sizeof(s_preset_gains[0]))) {
        return false;
    }
    cfg->eq_preset = preset;
    for (size_t i = 0; i < KABU_EQ_BANDS; i++) {
        cfg->eq_gains_db[i] = s_preset_gains[preset][i];
    }
    return true;
}

const char *kabu_mode_to_str(kabu_mode_t mode)
{
    return (mode == KABU_MODE_MIPLAY) ? "miplay" : "airplay2";
}

bool kabu_mode_from_str(const char *str, kabu_mode_t *out)
{
    if (!str || !out) {
        return false;
    }
    if (str_ieq(str, "airplay") || str_ieq(str, "airplay2")) {
        *out = KABU_MODE_AIRPLAY2;
        return true;
    }
    if (str_ieq(str, "miplay") || str_ieq(str, "xiaomi")) {
        *out = KABU_MODE_MIPLAY;
        return true;
    }
    return false;
}

const char *kabu_channel_to_str(kabu_channel_mode_t ch)
{
    switch (ch) {
    case KABU_CHANNEL_MONO:       return "mono";
    case KABU_CHANNEL_SWAP:       return "swap";
    case KABU_CHANNEL_LEFT_ONLY:  return "left";
    case KABU_CHANNEL_RIGHT_ONLY: return "right";
    case KABU_CHANNEL_STEREO:
    default:                      return "stereo";
    }
}

bool kabu_channel_from_str(const char *str, kabu_channel_mode_t *out)
{
    if (!str || !out) {
        return false;
    }
    if (str_ieq(str, "stereo")) {
        *out = KABU_CHANNEL_STEREO;
        return true;
    }
    if (str_ieq(str, "mono")) {
        *out = KABU_CHANNEL_MONO;
        return true;
    }
    if (str_ieq(str, "swap")) {
        *out = KABU_CHANNEL_SWAP;
        return true;
    }
    if (str_ieq(str, "left") || str_ieq(str, "left_only")) {
        *out = KABU_CHANNEL_LEFT_ONLY;
        return true;
    }
    if (str_ieq(str, "right") || str_ieq(str, "right_only")) {
        *out = KABU_CHANNEL_RIGHT_ONLY;
        return true;
    }
    return false;
}
