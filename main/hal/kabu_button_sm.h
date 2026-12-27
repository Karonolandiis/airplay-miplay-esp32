#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KABU_BTN_EVENT_NONE = 0,
    KABU_BTN_EVENT_SINGLE_CLICK,
    KABU_BTN_EVENT_DOUBLE_CLICK,
    KABU_BTN_EVENT_LONG_PRESS,
} kabu_button_event_t;

typedef struct {
    bool stable_pressed;
    bool last_raw;
    uint32_t raw_change_ms;
    uint32_t press_start_ms;
    uint32_t last_release_ms;
    uint8_t click_count;
    bool long_fired;
    uint32_t debounce_ms;
    uint32_t double_click_ms;
    uint32_t long_press_ms;
} kabu_button_sm_t;

void kabu_button_sm_init(kabu_button_sm_t *sm, bool initial_pressed, uint32_t now_ms);
kabu_button_event_t kabu_button_sm_update(kabu_button_sm_t *sm, bool raw_pressed, uint32_t now_ms);

#ifdef __cplusplus
}
#endif
