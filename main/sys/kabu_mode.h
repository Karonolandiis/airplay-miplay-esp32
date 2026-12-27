#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "sys/kabu_cfg_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Serialized dual-protocol lifecycle manager (AirPlay 2 <-> MiPlay).
 * Enforces strict mutual exclusion: tears down outgoing protocol completely
 * (audio pull/push, sockets, tasks, mDNS, PSRAM pools) before starting the next.
 */
esp_err_t kabu_mode_init(void);

/* Request mode switch (persists to kabu_dual and schedules serialized transition). */
esp_err_t kabu_mode_request_switch(kabu_mode_t target_mode);

/* Toggle AirPlay 2 <-> MiPlay (e.g., GPIO6 double-click). */
esp_err_t kabu_mode_request_toggle(void);

/* Notify Wi-Fi connectivity changes (starts active mode on connect, stops on disconnect). */
void kabu_mode_on_wifi_state(bool sta_connected);

/* Notify device name change so active protocol refreshes mDNS advertisements. */
void kabu_mode_on_name_changed(const char *new_name);

/* Propagate volume changes from Web UI to active protocol (e.g., MiPlay NOTIFY). */
void kabu_mode_on_local_volume(uint8_t volume_percent);

/* Sync RGB status LED to current Wi-Fi / switching / protocol / playback state. */
void kabu_mode_refresh_led(void);

/* Diagnostic counters for soak & switch-leak verification. */
uint32_t kabu_mode_get_switch_count(void);

#ifdef __cplusplus
}
#endif
