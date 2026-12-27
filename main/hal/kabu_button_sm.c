#include "kabu_button_sm.h"

void kabu_button_sm_init(kabu_button_sm_t *sm, bool initial_pressed, uint32_t now_ms)
{
    if (!sm) {
        return;
    }
    sm->stable_pressed = initial_pressed;
    sm->last_raw = initial_pressed;
    sm->raw_change_ms = now_ms;
    sm->press_start_ms = now_ms;
    sm->last_release_ms = now_ms;
    sm->click_count = 0;
    sm->long_fired = false;
    sm->debounce_ms = 30;
    sm->double_click_ms = 400;
    sm->long_press_ms = 3000;
}

kabu_button_event_t kabu_button_sm_update(kabu_button_sm_t *sm, bool raw_pressed, uint32_t now_ms)
{
    if (!sm) {
        return KABU_BTN_EVENT_NONE;
    }

    if (raw_pressed != sm->last_raw) {
        sm->last_raw = raw_pressed;
        sm->raw_change_ms = now_ms;
    }

    if (raw_pressed != sm->stable_pressed && (now_ms - sm->raw_change_ms) >= sm->debounce_ms) {
        sm->stable_pressed = raw_pressed;
        if (sm->stable_pressed) {
            sm->press_start_ms = now_ms;
            sm->long_fired = false;
        } else {
            if (!sm->long_fired) {
                sm->click_count++;
                sm->last_release_ms = now_ms;
                if (sm->click_count >= 2) {
                    sm->click_count = 0;
                    return KABU_BTN_EVENT_DOUBLE_CLICK;
                }
            } else {
                sm->click_count = 0;
            }
        }
    }

    if (sm->stable_pressed && !sm->long_fired &&
        (now_ms - sm->press_start_ms) >= sm->long_press_ms) {
        sm->long_fired = true;
        sm->click_count = 0;
        return KABU_BTN_EVENT_LONG_PRESS;
    }

    if (!sm->stable_pressed && sm->click_count == 1 &&
        (now_ms - sm->last_release_ms) >= sm->double_click_ms) {
        sm->click_count = 0;
        return KABU_BTN_EVENT_SINGLE_CLICK;
    }

    return KABU_BTN_EVENT_NONE;
}
