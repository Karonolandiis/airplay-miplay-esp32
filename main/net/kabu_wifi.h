#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KABU_WIFI_STATE_IDLE = 0,
    KABU_WIFI_STATE_CONNECTING,
    KABU_WIFI_STATE_CONNECTED,
    KABU_WIFI_STATE_AP_PORTAL,
} kabu_wifi_state_t;

typedef struct {
    kabu_wifi_state_t state;
    bool sta_connected;
    bool ap_active;
    char ssid[33];
    char ap_ssid[33];
    char ip_str[16];
    char mac_str[18];
    uint8_t mac[6];
    uint32_t ip_be;
    int8_t rssi;
} kabu_wifi_status_t;

typedef struct {
    char ssid[33];
    int8_t rssi;
    uint8_t authmode;
    uint8_t channel;
} kabu_wifi_ap_record_t;

typedef void (*kabu_wifi_event_cb_t)(kabu_wifi_state_t state, void *ctx);

/*
 * Initialize Wi-Fi stack strictly with WIFI_STORAGE_RAM and WIFI_PS_NONE.
 * Never mutates shared nvs.net80211.
 */
esp_err_t kabu_wifi_init(kabu_wifi_event_cb_t cb, void *ctx);

/* Connect STA with configured credentials, or launch captive AP portal if empty. */
esp_err_t kabu_wifi_start(const char *ssid, const char *pass);

/* Reconfigure STA credentials and reconnect (also persists via caller). */
esp_err_t kabu_wifi_connect(const char *ssid, const char *pass);

/* Explicitly launch AP+STA captive portal (e.g., GPIO6 long-press). */
esp_err_t kabu_wifi_start_portal(void);

/* Force STA reconnect with current credentials. */
esp_err_t kabu_wifi_reconnect(void);

void kabu_wifi_get_status(kabu_wifi_status_t *out);
void kabu_wifi_get_hostname(char *out, size_t out_size);

/* Synchronous scan returning up to max_out unique APs sorted by RSSI descending. */
size_t kabu_wifi_scan(kabu_wifi_ap_record_t *out, size_t max_out);

#ifdef __cplusplus
}
#endif
