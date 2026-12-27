#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "audio/kabu_audio_dsp.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KABU_CFG_VERSION        1U
#define KABU_DEVICE_NAME_MAX    32U
#define KABU_WIFI_SSID_MAX      32U
#define KABU_WIFI_PASS_MAX      64U
#define KABU_EQ_BANDS           10U

typedef enum {
    KABU_MODE_AIRPLAY2 = 0,
    KABU_MODE_MIPLAY = 1,
} kabu_mode_t;

typedef enum {
    KABU_EQ_PRESET_FLAT = 0,
    KABU_EQ_PRESET_BASS = 1,
    KABU_EQ_PRESET_VOCAL = 2,
    KABU_EQ_PRESET_TREBLE = 3,
    KABU_EQ_PRESET_CUSTOM = 4,
} kabu_eq_preset_t;

typedef struct {
    uint32_t version;
    char device_name[KABU_DEVICE_NAME_MAX + 1];
    char wifi_ssid[KABU_WIFI_SSID_MAX + 1];
    char wifi_pass[KABU_WIFI_PASS_MAX + 1];
    kabu_mode_t mode;
    uint8_t volume;                 /* 0..100 */
    kabu_channel_mode_t channel_mode;
    uint8_t led_brightness;         /* 0..100 */
    bool eq_enabled;
    kabu_eq_preset_t eq_preset;
    float eq_gains_db[KABU_EQ_BANDS]; /* -12.0 .. +12.0 dB */
} kabu_cfg_t;

/* ISO 10-band center frequencies (Hz). */
extern const float KABU_EQ_FREQS_HZ[KABU_EQ_BANDS];

void kabu_cfg_defaults(kabu_cfg_t *cfg);
void kabu_cfg_sanitize(kabu_cfg_t *cfg);
bool kabu_cfg_apply_eq_preset(kabu_cfg_t *cfg, kabu_eq_preset_t preset);

const char *kabu_mode_to_str(kabu_mode_t mode);
bool kabu_mode_from_str(const char *str, kabu_mode_t *out);

const char *kabu_channel_to_str(kabu_channel_mode_t ch);
bool kabu_channel_from_str(const char *str, kabu_channel_mode_t *out);

void kabu_sanitize_utf8_name(char *dst, size_t dst_size, const char *src, const char *fallback);

#ifdef __cplusplus
}
#endif
