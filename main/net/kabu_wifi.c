#include "net/kabu_wifi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "net/kabu_dns.h"
#include "net/kabu_mdns.h"
#include "sys/kabu_cfg.h"

static const char *TAG = "kabu_wifi";

static SemaphoreHandle_t s_lock;
static esp_netif_t *s_sta_netif;
static esp_netif_t *s_ap_netif;
static esp_timer_handle_t s_reconn_timer;
static esp_timer_handle_t s_mcast_timer;

static kabu_wifi_event_cb_t s_cb;
static void *s_cb_ctx;

static kabu_wifi_status_t s_status;
static char s_target_ssid[33];
static char s_target_pass[65];
static int s_retry_count;
static bool s_inited;
static bool s_wifi_started;
static bool s_scan_busy;

static void notify_state(kabu_wifi_state_t st)
{
    kabu_wifi_event_cb_t cb = NULL;
    void *ctx = NULL;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool changed = (s_status.state != st);
    s_status.state = st;
    cb = s_cb;
    ctx = s_cb_ctx;
    xSemaphoreGive(s_lock);
    if (changed && cb) {
        cb(st, ctx);
    }
}

static void start_ap_locked(void)
{
    if (s_status.ap_active) {
        return;
    }
    wifi_config_t ap_cfg;
    memset(&ap_cfg, 0, sizeof(ap_cfg));
    strncpy((char *)ap_cfg.ap.ssid, s_status.ap_ssid, sizeof(ap_cfg.ap.ssid) - 1);
    ap_cfg.ap.ssid_len = (uint8_t)strlen(s_status.ap_ssid);
    ap_cfg.ap.channel = 1;
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.authmode = WIFI_AUTH_OPEN;

    wifi_mode_t mode = s_target_ssid[0] ? WIFI_MODE_APSTA : WIFI_MODE_AP;
    esp_wifi_set_mode(mode);
    esp_wifi_set_config(WIFI_IF_AP, &ap_cfg);
    if (esp_wifi_start() == ESP_OK) {
        s_wifi_started = true;
    }

    esp_netif_ip_info_t ip_info;
    if (s_ap_netif && esp_netif_get_ip_info(s_ap_netif, &ip_info) == ESP_OK) {
        kabu_dns_start(ip_info.ip.addr);
    }
    s_status.ap_active = true;
    ESP_LOGI(TAG, "Captive portal AP active: SSID='%s' IP=192.168.4.1", s_status.ap_ssid);
}

static void stop_ap_locked(void)
{
    if (!s_status.ap_active) {
        return;
    }
    kabu_dns_stop();
    s_status.ap_active = false;
    esp_wifi_set_mode(WIFI_MODE_STA);
    ESP_LOGI(TAG, "Captive portal AP closed (STA connected)");
}

static void reconn_timer_cb(void *arg)
{
    (void)arg;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool should_conn = (s_target_ssid[0] != '\0') && !s_status.sta_connected && !s_scan_busy;
    xSemaphoreGive(s_lock);
    if (should_conn) {
        ESP_LOGI(TAG, "Attempting STA reconnect to '%s' (attempt %d)...", s_target_ssid, s_retry_count);
        esp_wifi_connect();
    }
}

static void mcast_keepalive_cb(void *arg)
{
    (void)arg;
    if (s_status.sta_connected) {
        kabu_mdns_keepalive_refresh();
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START:
            if (s_target_ssid[0] != '\0') {
                esp_wifi_connect();
            }
            break;
        case WIFI_EVENT_STA_DISCONNECTED: {
            wifi_event_sta_disconnected_t *ev = (wifi_event_sta_disconnected_t *)data;
            ESP_LOGW(TAG, "STA disconnected (reason=%u)", ev ? ev->reason : 0);

            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_status.sta_connected = false;
            s_status.ip_be = 0;
            s_status.ip_str[0] = '\0';
            s_status.rssi = 0;
            s_retry_count++;
            int retry = s_retry_count;
            bool has_ssid = (s_target_ssid[0] != '\0');
            if (retry >= 6 && !s_status.ap_active) {
                /* Fallback to AP+STA captive portal while continuing background STA retries. */
                start_ap_locked();
            }
            bool ap_on = s_status.ap_active;
            xSemaphoreGive(s_lock);

            notify_state(ap_on ? KABU_WIFI_STATE_AP_PORTAL : KABU_WIFI_STATE_CONNECTING);

            if (has_ssid) {
                uint32_t delay_ms = 1000U << (retry > 4 ? 4 : retry - 1);
                if (delay_ms > 15000U) {
                    delay_ms = 15000U;
                }
                esp_timer_stop(s_reconn_timer);
                esp_timer_start_once(s_reconn_timer, (uint64_t)delay_ms * 1000ULL);
            }
            break;
        }
        default:
            break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        esp_timer_stop(s_reconn_timer);

        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_retry_count = 0;
        s_status.sta_connected = true;
        s_status.ip_be = ev->ip_info.ip.addr;
        snprintf(s_status.ip_str, sizeof(s_status.ip_str), IPSTR, IP2STR(&ev->ip_info.ip));
        strncpy(s_status.ssid, s_target_ssid, sizeof(s_status.ssid) - 1);
        wifi_ap_record_t ap_info;
        if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
            s_status.rssi = ap_info.rssi;
        }
        if (s_status.ap_active) {
            stop_ap_locked();
        }
        xSemaphoreGive(s_lock);

        /* Disable power save for low-jitter AirPlay 2 & MiPlay audio streaming. */
        esp_wifi_set_ps(WIFI_PS_NONE);

        kabu_cfg_t cfg;
        kabu_cfg_get(&cfg);
        char hostname[32];
        kabu_wifi_get_hostname(hostname, sizeof(hostname));
        kabu_mdns_start(hostname, cfg.device_name);

        ESP_LOGI(TAG, "STA got IP %s (SSID='%s', RSSI=%d dBm)",
                 s_status.ip_str, s_status.ssid, s_status.rssi);
        notify_state(KABU_WIFI_STATE_CONNECTED);
    }
}

esp_err_t kabu_wifi_init(kabu_wifi_event_cb_t cb, void *ctx)
{
    if (s_inited) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_NO_MEM, TAG, "mutex failed");

    s_cb = cb;
    s_cb_ctx = ctx;
    memset(&s_status, 0, sizeof(s_status));

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "esp_netif_init failed");
    esp_err_t loop_err = esp_event_loop_create_default();
    if (loop_err != ESP_OK && loop_err != ESP_ERR_INVALID_STATE) {
        return loop_err;
    }

    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif = esp_netif_create_default_wifi_ap();
    ESP_RETURN_ON_FALSE(s_sta_netif && s_ap_netif, ESP_ERR_NO_MEM, TAG, "netif create failed");

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    init_cfg.nvs_enable = 0; /* Hard guarantee: never touch shared nvs.net80211 */
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init_cfg), TAG, "esp_wifi_init failed");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "set_storage RAM failed");

    esp_read_mac(s_status.mac, ESP_MAC_WIFI_STA);
    snprintf(s_status.mac_str, sizeof(s_status.mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             s_status.mac[0], s_status.mac[1], s_status.mac[2],
             s_status.mac[3], s_status.mac[4], s_status.mac[5]);
    snprintf(s_status.ap_ssid, sizeof(s_status.ap_ssid), "KABU-CAST-%02X%02X",
             s_status.mac[4], s_status.mac[5]);

    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                   wifi_event_handler, NULL),
                        TAG, "reg wifi ev failed");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                   wifi_event_handler, NULL),
                        TAG, "reg ip ev failed");

    esp_timer_create_args_t reconn_args = {
        .callback = reconn_timer_cb,
        .name = "kabu_wifi_reconn",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&reconn_args, &s_reconn_timer), TAG, "reconn timer");

    esp_timer_create_args_t mcast_args = {
        .callback = mcast_keepalive_cb,
        .name = "kabu_mcast_keep",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&mcast_args, &s_mcast_timer), TAG, "mcast timer");
    esp_timer_start_periodic(s_mcast_timer, 90ULL * 1000000ULL); /* 90s multicast keepalive */

    s_inited = true;
    ESP_LOGI(TAG, "Wi-Fi initialized (WIFI_STORAGE_RAM, nvs_enable=0, MAC=%s)", s_status.mac_str);
    return ESP_OK;
}

esp_err_t kabu_wifi_start(const char *ssid, const char *pass)
{
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    if (ssid && ssid[0] != '\0') {
        return kabu_wifi_connect(ssid, pass);
    }
    return kabu_wifi_start_portal();
}

esp_err_t kabu_wifi_connect(const char *ssid, const char *pass)
{
    if (!s_inited || !ssid || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    esp_timer_stop(s_reconn_timer);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(s_target_ssid, 0, sizeof(s_target_ssid));
    memset(s_target_pass, 0, sizeof(s_target_pass));
    strncpy(s_target_ssid, ssid, sizeof(s_target_ssid) - 1);
    if (pass) {
        strncpy(s_target_pass, pass, sizeof(s_target_pass) - 1);
    }
    s_retry_count = 0;

    wifi_config_t sta_cfg;
    memset(&sta_cfg, 0, sizeof(sta_cfg));
    strncpy((char *)sta_cfg.sta.ssid, s_target_ssid, sizeof(sta_cfg.sta.ssid) - 1);
    strncpy((char *)sta_cfg.sta.password, s_target_pass, sizeof(sta_cfg.sta.password) - 1);
    sta_cfg.sta.threshold.authmode = s_target_pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    sta_cfg.sta.pmf_cfg.capable = true;
    sta_cfg.sta.pmf_cfg.required = false;

    wifi_mode_t mode = s_status.ap_active ? WIFI_MODE_APSTA : WIFI_MODE_STA;
    bool was_started = s_wifi_started;
    if (was_started) {
        esp_wifi_disconnect();
    }
    esp_wifi_set_mode(mode);
    esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
    esp_err_t err = ESP_OK;
    if (!was_started) {
        /* WIFI_EVENT_STA_START will invoke esp_wifi_connect() exactly once. */
        err = esp_wifi_start();
        if (err == ESP_OK) {
            s_wifi_started = true;
        }
    }
    esp_wifi_set_ps(WIFI_PS_NONE);
    xSemaphoreGive(s_lock);

    notify_state(KABU_WIFI_STATE_CONNECTING);
    ESP_LOGI(TAG, "Connecting STA to SSID='%s'...", s_target_ssid);
    if (err == ESP_OK && was_started) {
        err = esp_wifi_connect();
        if (err == ESP_ERR_WIFI_CONN) {
            err = ESP_OK;
        }
    }
    return err;
}

esp_err_t kabu_wifi_start_portal(void)
{
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    start_ap_locked();
    xSemaphoreGive(s_lock);
    notify_state(KABU_WIFI_STATE_AP_PORTAL);
    return ESP_OK;
}

esp_err_t kabu_wifi_reconnect(void)
{
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool has_ssid = (s_target_ssid[0] != '\0');
    xSemaphoreGive(s_lock);
    if (!has_ssid) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(100));
    return esp_wifi_connect();
}

void kabu_wifi_get_status(kabu_wifi_status_t *out)
{
    if (!out) {
        return;
    }
    if (!s_lock) {
        memset(out, 0, sizeof(*out));
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_status.sta_connected) {
        wifi_ap_record_t ap_info;
        if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
            s_status.rssi = ap_info.rssi;
        }
    }
    *out = s_status;
    xSemaphoreGive(s_lock);
}

void kabu_wifi_get_hostname(char *out, size_t out_size)
{
    if (!out || out_size == 0) {
        return;
    }
    snprintf(out, out_size, "kabu-cast-%02x%02x", s_status.mac[4], s_status.mac[5]);
}

static int cmp_ap_rssi_desc(const void *a, const void *b)
{
    const kabu_wifi_ap_record_t *ra = (const kabu_wifi_ap_record_t *)a;
    const kabu_wifi_ap_record_t *rb = (const kabu_wifi_ap_record_t *)b;
    return (int)rb->rssi - (int)ra->rssi;
}

size_t kabu_wifi_scan(kabu_wifi_ap_record_t *out, size_t max_out)
{
    if (!s_inited || !out || max_out == 0) {
        return 0;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_scan_busy = true;
    wifi_mode_t cur_mode = WIFI_MODE_NULL;
    esp_wifi_get_mode(&cur_mode);
    if (cur_mode == WIFI_MODE_AP) {
        esp_wifi_set_mode(WIFI_MODE_APSTA);
    }
    xSemaphoreGive(s_lock);

    wifi_scan_config_t sc;
    memset(&sc, 0, sizeof(sc));
    sc.show_hidden = false;
    sc.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    sc.scan_time.active.min = 80;
    sc.scan_time.active.max = 200;

    size_t count = 0;
    if (esp_wifi_scan_start(&sc, true) == ESP_OK) {
        uint16_t num = 0;
        esp_wifi_scan_get_ap_num(&num);
        if (num > 32) {
            num = 32;
        }
        if (num > 0) {
            wifi_ap_record_t *recs = calloc(num, sizeof(wifi_ap_record_t));
            if (recs) {
                if (esp_wifi_scan_get_ap_records(&num, recs) == ESP_OK) {
                    for (uint16_t i = 0; i < num && count < max_out; i++) {
                        if (recs[i].ssid[0] == '\0') {
                            continue;
                        }
                        /* Deduplicate SSIDs keeping strongest RSSI. */
                        bool dup = false;
                        for (size_t j = 0; j < count; j++) {
                            if (strcmp(out[j].ssid, (const char *)recs[i].ssid) == 0) {
                                if (recs[i].rssi > out[j].rssi) {
                                    out[j].rssi = recs[i].rssi;
                                }
                                dup = true;
                                break;
                            }
                        }
                        if (!dup) {
                            strncpy(out[count].ssid, (const char *)recs[i].ssid, 32);
                            out[count].ssid[32] = '\0';
                            out[count].rssi = recs[i].rssi;
                            out[count].authmode = (uint8_t)recs[i].authmode;
                            out[count].channel = recs[i].primary;
                            count++;
                        }
                    }
                    if (count > 1) {
                        qsort(out, count, sizeof(out[0]), cmp_ap_rssi_desc);
                    }
                }
                free(recs);
            }
        }
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_scan_busy = false;
    xSemaphoreGive(s_lock);
    return count;
}
