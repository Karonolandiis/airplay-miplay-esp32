#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KABU_LED_STATE_MANUAL = 0,
    KABU_LED_STATE_BOOT,
    KABU_LED_STATE_AP_PORTAL,
    KABU_LED_STATE_WIFI_CONNECTING,
    KABU_LED_STATE_AIRPLAY_IDLE,
    KABU_LED_STATE_AIRPLAY_PLAYING,
    KABU_LED_STATE_MIPLAY_IDLE,
    KABU_LED_STATE_MIPLAY_PLAYING,
    KABU_LED_STATE_SWITCHING,
    KABU_LED_STATE_ERROR,
} kabu_led_state_t;

esp_err_t kabu_led_init(void);
void kabu_led_set_brightness(uint8_t percent); /* 0..100 */
uint8_t kabu_led_get_brightness(void);
void kabu_led_set_state(kabu_led_state_t state);
kabu_led_state_t kabu_led_get_state(void);

esp_err_t kabu_led_set_pixel(int index, uint8_t r, uint8_t g, uint8_t b);
esp_err_t kabu_led_set_all(uint8_t r, uint8_t g, uint8_t b);
esp_err_t kabu_led_refresh(void);
void kabu_led_run_selftest(void);

#ifdef __cplusplus
}
#endif
