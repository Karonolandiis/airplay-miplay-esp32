#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Print read-only diagnostics: running slot, OTA state, PSRAM, SRAM, reset reason. */
void kabu_sys_print_info(void);

/* True only when running from ota_1 (0x600000). */
bool kabu_sys_is_running_ota1(void);

/* Explicitly mark current ota_1 image valid (cancels pending rollback). Never auto-called. */
esp_err_t kabu_sys_confirm_ota1(void);

/* Safely select factory ota_0@0x020000 for next boot (never writes to ota_0 flash). */
esp_err_t kabu_sys_switch_to_factory_ota0(void);

#ifdef __cplusplus
}
#endif
