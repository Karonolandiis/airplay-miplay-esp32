#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "sys/kabu_cfg_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Isolated configuration storage under dedicated NVS namespace "kabu_dual".
 * Never erases the NVS partition, never touches factory namespaces or SPIFFS.
 */
esp_err_t kabu_cfg_init(void);

/* Copy current config snapshot (thread-safe). */
void kabu_cfg_get(kabu_cfg_t *out);

/* Update in-memory config and persist exclusively to NVS namespace "kabu_dual". */
esp_err_t kabu_cfg_save(const kabu_cfg_t *cfg);

/* Convenience atomic field setters. */
esp_err_t kabu_cfg_set_mode(kabu_mode_t mode);
esp_err_t kabu_cfg_set_device_name(const char *name);
esp_err_t kabu_cfg_set_wifi(const char *ssid, const char *pass);
esp_err_t kabu_cfg_set_volume(uint8_t volume);
esp_err_t kabu_cfg_set_channel_mode(kabu_channel_mode_t mode);
esp_err_t kabu_cfg_set_led_brightness(uint8_t brightness);
esp_err_t kabu_cfg_set_eq(bool enabled, kabu_eq_preset_t preset, const float gains[KABU_EQ_BANDS]);

bool kabu_cfg_nvs_writable(void);

#ifdef __cplusplus
}
#endif
