#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "sys/kabu_cfg_model.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    esp_err_t (*on_mode_change)(kabu_mode_t new_mode);
    esp_err_t (*on_name_change)(const char *new_name);
    void (*on_volume_change)(uint8_t volume, bool muted);
    void (*on_channel_change)(kabu_channel_mode_t channel);
    void (*on_eq_change)(bool enabled, kabu_eq_preset_t preset, const float gains[KABU_EQ_BANDS]);
    void (*on_led_brightness_change)(uint8_t brightness);
    esp_err_t (*on_switch_factory_ota0)(void);
} kabu_web_hooks_t;

esp_err_t kabu_web_start(const kabu_web_hooks_t *hooks);
void kabu_web_stop(void);
bool kabu_web_is_running(void);

#ifdef __cplusplus
}
#endif
