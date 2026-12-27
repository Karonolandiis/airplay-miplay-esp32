#pragma once

#include "esp_err.h"
#include "kabu_button_sm.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*kabu_button_cb_t)(kabu_button_event_t event);

esp_err_t kabu_button_init(kabu_button_cb_t cb);
int kabu_button_read_raw_level(void);

#ifdef __cplusplus
}
#endif
