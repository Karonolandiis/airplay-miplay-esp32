#include "net/kabu_web.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio/kabu_audio_out.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/kabu_led.h"
#include "hal/kabu_sys.h"
#include "net/kabu_mdns.h"
#include "net/kabu_wifi.h"
#include "sys/kabu_cfg.h"
#include "sys/kabu_state.h"

static const char *TAG = "kabu_web";

extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[]   asm("_binary_index_html_end");

static httpd_handle_t s_server;
static kabu_web_hooks_t s_hooks;

static esp_err_t send_json(httpd_req_t *req, cJSON *root, int status_code)
{
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!body) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM");
        return ESP_ERR_NO_MEM;
    }
    if (status_code == 400) {
        httpd_resp_set_status(req, "400 Bad Request");
    } else if (status_code == 403) {
        httpd_resp_set_status(req, "403 Forbidden");
    } else if (status_code == 409) {
        httpd_resp_set_status(req, "409 Conflict");
    } else if (status_code == 500) {
        httpd_resp_set_status(req, "500 Internal Server Error");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, body);
    cJSON_free(body);
    return err;
}

static cJSON *read_json_body(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len > 2048) {
        return NULL;
    }
    char *buf = malloc((size_t)req->content_len + 1);
    if (!buf) {
        return NULL;
    }
    int total = 0;
    while (total < req->content_len) {
        int r = httpd_req_recv(req, buf + total, req->content_len - total);
        if (r <= 0) {
            if (r == HTTPD_SOCK_ERR_TIMEOUT) {
                continue;
            }
            free(buf);
            return NULL;
        }
        total += r;
    }
    buf[total] = '\0';
    cJSON *json = cJSON_Parse(buf);
    free(buf);
    return json;
}

static esp_err_t send_ok_msg(httpd_req_t *req, const char *msg)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", true);
    if (msg) {
        cJSON_AddStringToObject(r, "message", msg);
    }
    return send_json(req, r, 200);
}

static esp_err_t send_err_msg(httpd_req_t *req, int code, const char *msg)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", false);
    cJSON_AddStringToObject(r, "error", msg ? msg : "error");
    return send_json(req, r, code);
}

/* ── Root & Captive Portal Handlers ── */
static esp_err_t h_index_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    size_t len = (size_t)(index_html_end - index_html_start);
    return httpd_resp_send(req, (const char *)index_html_start, (ssize_t)len);
}

static esp_err_t h_portal_redirect(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t h_404_redirect(httpd_req_t *req, httpd_err_code_t err)
{
    (void)err;
    if (strncmp(req->uri, "/api/", 5) == 0) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not Found");
        return ESP_OK;
    }
    kabu_wifi_status_t st;
    kabu_wifi_get_status(&st);
    if (st.ap_active) {
        return h_portal_redirect(req);
    }
    httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not Found");
    return ESP_OK;
}

/* ── /api/device/mode ── */
static esp_err_t h_mode_get(httpd_req_t *req)
{
    kabu_cfg_t cfg;
    kabu_cfg_get(&cfg);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "mode", kabu_mode_to_str(cfg.mode));
    cJSON_AddBoolToObject(r, "switching", kabu_state_is_switching());
    cJSON *modes = cJSON_AddArrayToObject(r, "supported");
    cJSON_AddItemToArray(modes, cJSON_CreateString("airplay2"));
    cJSON_AddItemToArray(modes, cJSON_CreateString("miplay"));
    return send_json(req, r, 200);
}

static esp_err_t h_mode_post(httpd_req_t *req)
{
    cJSON *body = read_json_body(req);
    if (!body) {
        return send_err_msg(req, 400, "invalid json");
    }
    cJSON *m = cJSON_GetObjectItem(body, "mode");
    kabu_mode_t new_mode;
    if (!cJSON_IsString(m) || !kabu_mode_from_str(m->valuestring, &new_mode)) {
        cJSON_Delete(body);
        return send_err_msg(req, 400, "mode must be airplay2 or miplay");
    }
    cJSON_Delete(body);

    esp_err_t err = ESP_OK;
    if (s_hooks.on_mode_change) {
        err = s_hooks.on_mode_change(new_mode);
    } else {
        kabu_cfg_set_mode(new_mode);
    }
    if (err != ESP_OK) {
        return send_err_msg(req, 409, esp_err_to_name(err));
    }
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", true);
    cJSON_AddStringToObject(r, "mode", kabu_mode_to_str(new_mode));
    return send_json(req, r, 200);
}

/* ── /api/device/name ── */
static esp_err_t h_name_get(httpd_req_t *req)
{
    kabu_cfg_t cfg;
    kabu_cfg_get(&cfg);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "name", cfg.device_name);
    return send_json(req, r, 200);
}

static esp_err_t h_name_post(httpd_req_t *req)
{
    cJSON *body = read_json_body(req);
    if (!body) {
        return send_err_msg(req, 400, "invalid json");
    }
    cJSON *n = cJSON_GetObjectItem(body, "name");
    if (!cJSON_IsString(n) || n->valuestring[0] == '\0') {
        cJSON_Delete(body);
        return send_err_msg(req, 400, "missing name");
    }
    char clean[KABU_DEVICE_NAME_MAX + 1];
    kabu_sanitize_utf8_name(clean, sizeof(clean), n->valuestring, "KABU CAST");
    cJSON_Delete(body);

    kabu_cfg_set_device_name(clean);
    kabu_mdns_set_instance_name(clean);
    if (s_hooks.on_name_change) {
        s_hooks.on_name_change(clean);
    }
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", true);
    cJSON_AddStringToObject(r, "name", clean);
    return send_json(req, r, 200);
}

/* ── /api/audio/volume & /api/audio/channel ── */
static esp_err_t h_volume_get(httpd_req_t *req)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "volume", kabu_audio_out_get_volume());
    cJSON_AddBoolToObject(r, "muted", kabu_audio_out_is_muted());
    return send_json(req, r, 200);
}

static esp_err_t h_volume_post(httpd_req_t *req)
{
    cJSON *body = read_json_body(req);
    if (!body) {
        return send_err_msg(req, 400, "invalid json");
    }
    int vol = kabu_audio_out_get_volume();
    bool muted = kabu_audio_out_is_muted();

    cJSON *v = cJSON_GetObjectItem(body, "volume");
    if (cJSON_IsNumber(v)) {
        vol = v->valueint;
        if (vol < 0) vol = 0;
        if (vol > 100) vol = 100;
        kabu_audio_out_set_volume(vol);
        kabu_cfg_set_volume((uint8_t)vol);
    }
    cJSON *mu = cJSON_GetObjectItem(body, "muted");
    if (cJSON_IsBool(mu)) {
        muted = cJSON_IsTrue(mu);
        kabu_audio_out_set_mute(muted);
    }
    cJSON_Delete(body);

    if (s_hooks.on_volume_change) {
        s_hooks.on_volume_change((uint8_t)vol, muted);
    }
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", true);
    cJSON_AddNumberToObject(r, "volume", vol);
    cJSON_AddBoolToObject(r, "muted", muted);
    return send_json(req, r, 200);
}

static esp_err_t h_channel_get(httpd_req_t *req)
{
    kabu_cfg_t cfg;
    kabu_cfg_get(&cfg);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "channel", kabu_channel_to_str(cfg.channel_mode));
    return send_json(req, r, 200);
}

static esp_err_t h_channel_post(httpd_req_t *req)
{
    cJSON *body = read_json_body(req);
    if (!body) {
        return send_err_msg(req, 400, "invalid json");
    }
    cJSON *c = cJSON_GetObjectItem(body, "channel");
    kabu_channel_mode_t mode;
    if (!cJSON_IsString(c) || !kabu_channel_from_str(c->valuestring, &mode)) {
        cJSON_Delete(body);
        return send_err_msg(req, 400, "invalid channel");
    }
    cJSON_Delete(body);

    kabu_audio_out_set_channel_mode(mode);
    kabu_cfg_set_channel_mode(mode);
    if (s_hooks.on_channel_change) {
        s_hooks.on_channel_change(mode);
    }
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", true);
    cJSON_AddStringToObject(r, "channel", kabu_channel_to_str(mode));
    return send_json(req, r, 200);
}

/* ── /api/eq ── */
static esp_err_t h_eq_get(httpd_req_t *req)
{
    kabu_cfg_t cfg;
    kabu_cfg_get(&cfg);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "enabled", cfg.eq_enabled);
    cJSON_AddNumberToObject(r, "preset", (int)cfg.eq_preset);
    cJSON *freqs = cJSON_AddArrayToObject(r, "freqs");
    cJSON *gains = cJSON_AddArrayToObject(r, "gains");
    for (size_t i = 0; i < KABU_EQ_BANDS; i++) {
        cJSON_AddItemToArray(freqs, cJSON_CreateNumber(KABU_EQ_FREQS_HZ[i]));
        cJSON_AddItemToArray(gains, cJSON_CreateNumber(cfg.eq_gains_db[i]));
    }
    return send_json(req, r, 200);
}

static esp_err_t h_eq_post(httpd_req_t *req)
{
    cJSON *body = read_json_body(req);
    if (!body) {
        return send_err_msg(req, 400, "invalid json");
    }
    kabu_cfg_t cfg;
    kabu_cfg_get(&cfg);

    cJSON *en = cJSON_GetObjectItem(body, "enabled");
    if (cJSON_IsBool(en)) {
        cfg.eq_enabled = cJSON_IsTrue(en);
    }
    cJSON *pr = cJSON_GetObjectItem(body, "preset");
    if (cJSON_IsNumber(pr)) {
        kabu_cfg_apply_eq_preset(&cfg, (kabu_eq_preset_t)pr->valueint);
    }
    cJSON *ga = cJSON_GetObjectItem(body, "gains");
    if (cJSON_IsArray(ga) && cJSON_GetArraySize(ga) == (int)KABU_EQ_BANDS) {
        for (size_t i = 0; i < KABU_EQ_BANDS; i++) {
            cJSON *item = cJSON_GetArrayItem(ga, (int)i);
            if (cJSON_IsNumber(item)) {
                cfg.eq_gains_db[i] = (float)item->valuedouble;
            }
        }
        if (!cJSON_IsNumber(pr)) {
            cfg.eq_preset = KABU_EQ_PRESET_CUSTOM;
        }
    }
    cJSON_Delete(body);

    kabu_cfg_sanitize(&cfg);
    kabu_cfg_save(&cfg);
    if (s_hooks.on_eq_change) {
        s_hooks.on_eq_change(cfg.eq_enabled, cfg.eq_preset, cfg.eq_gains_db);
    }
    return h_eq_get(req);
}

/* ── /api/led/brightness ── */
static esp_err_t h_led_get(httpd_req_t *req)
{
    kabu_cfg_t cfg;
    kabu_cfg_get(&cfg);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "brightness", cfg.led_brightness);
    return send_json(req, r, 200);
}

static esp_err_t h_led_post(httpd_req_t *req)
{
    cJSON *body = read_json_body(req);
    if (!body) {
        return send_err_msg(req, 400, "invalid json");
    }
    cJSON *b = cJSON_GetObjectItem(body, "brightness");
    if (!cJSON_IsNumber(b)) {
        cJSON_Delete(body);
        return send_err_msg(req, 400, "missing brightness");
    }
    int v = b->valueint;
    cJSON_Delete(body);
    if (v < 0) v = 0;
    if (v > 100) v = 100;

    kabu_led_set_brightness((uint8_t)v);
    kabu_cfg_set_led_brightness((uint8_t)v);
    if (s_hooks.on_led_brightness_change) {
        s_hooks.on_led_brightness_change((uint8_t)v);
    }
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", true);
    cJSON_AddNumberToObject(r, "brightness", v);
    return send_json(req, r, 200);
}

/* ── /api/nowplaying ── */
static esp_err_t h_nowplaying_get(httpd_req_t *req)
{
    kabu_nowplaying_t np;
    kabu_state_get_nowplaying(&np);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "active", np.active);
    cJSON_AddBoolToObject(r, "playing", np.playing);
    cJSON_AddStringToObject(r, "source", kabu_mode_to_str(np.source));
    cJSON_AddStringToObject(r, "title", np.title);
    cJSON_AddStringToObject(r, "artist", np.artist);
    cJSON_AddStringToObject(r, "album", np.album);
    cJSON_AddStringToObject(r, "client", np.client_name);
    cJSON_AddStringToObject(r, "codec", np.codec);
    cJSON_AddNumberToObject(r, "sample_rate", (double)(np.sample_rate_hz ? np.sample_rate_hz : kabu_audio_out_get_rate()));
    cJSON_AddNumberToObject(r, "duration_ms", (double)np.duration_ms);
    cJSON_AddNumberToObject(r, "position_ms", (double)np.position_ms);
    return send_json(req, r, 200);
}

/* ── /api/wifi endpoints ── */
static esp_err_t h_wifi_status_get(httpd_req_t *req)
{
    kabu_wifi_status_t st;
    kabu_wifi_get_status(&st);
    kabu_cfg_t cfg;
    kabu_cfg_get(&cfg);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "connected", st.sta_connected);
    cJSON_AddBoolToObject(r, "ap_active", st.ap_active);
    cJSON_AddStringToObject(r, "ssid", st.sta_connected ? st.ssid : cfg.wifi_ssid);
    cJSON_AddStringToObject(r, "ap_ssid", st.ap_ssid);
    cJSON_AddStringToObject(r, "ip", st.ip_str);
    cJSON_AddStringToObject(r, "mac", st.mac_str);
    cJSON_AddNumberToObject(r, "rssi", st.rssi);
    return send_json(req, r, 200);
}

static esp_err_t h_wifi_scan_get(httpd_req_t *req)
{
    kabu_wifi_ap_record_t recs[20];
    size_t n = kabu_wifi_scan(recs, 20);
    cJSON *r = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(r, "networks");
    for (size_t i = 0; i < n; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "ssid", recs[i].ssid);
        cJSON_AddNumberToObject(it, "rssi", recs[i].rssi);
        cJSON_AddNumberToObject(it, "auth", recs[i].authmode);
        cJSON_AddNumberToObject(it, "channel", recs[i].channel);
        cJSON_AddItemToArray(arr, it);
    }
    return send_json(req, r, 200);
}

static esp_err_t h_wifi_config_post(httpd_req_t *req)
{
    cJSON *body = read_json_body(req);
    if (!body) {
        return send_err_msg(req, 400, "invalid json");
    }
    cJSON *s = cJSON_GetObjectItem(body, "ssid");
    cJSON *p = cJSON_GetObjectItem(body, "password");
    if (!cJSON_IsString(s) || s->valuestring[0] == '\0') {
        cJSON_Delete(body);
        return send_err_msg(req, 400, "missing ssid");
    }
    char ssid[KABU_WIFI_SSID_MAX + 1];
    char pass[KABU_WIFI_PASS_MAX + 1];
    memset(ssid, 0, sizeof(ssid));
    memset(pass, 0, sizeof(pass));
    strncpy(ssid, s->valuestring, KABU_WIFI_SSID_MAX);
    if (cJSON_IsString(p)) {
        strncpy(pass, p->valuestring, KABU_WIFI_PASS_MAX);
    }
    cJSON_Delete(body);

    kabu_cfg_set_wifi(ssid, pass);
    esp_err_t err = kabu_wifi_connect(ssid, pass);
    if (err != ESP_OK) {
        return send_err_msg(req, 500, esp_err_to_name(err));
    }
    return send_ok_msg(req, "connecting");
}

static esp_err_t h_wifi_reconnect_post(httpd_req_t *req)
{
    esp_err_t err = kabu_wifi_reconnect();
    if (err != ESP_OK) {
        return send_err_msg(req, 400, esp_err_to_name(err));
    }
    return send_ok_msg(req, "reconnecting");
}

/* ── /api/system & /api/ota endpoints ── */
static void delayed_restart_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(400));
    esp_restart();
}

static esp_err_t h_sys_info_get(httpd_req_t *req)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    const esp_app_desc_t *app = esp_app_get_description();
    kabu_cfg_t cfg;
    kabu_cfg_get(&cfg);
    kabu_wifi_status_t wst;
    kabu_wifi_get_status(&wst);

    char host[32];
    kabu_wifi_get_hostname(host, sizeof(host));

    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "project", app ? app->project_name : "kabu_dual");
    cJSON_AddStringToObject(r, "version", app ? app->version : "dev");
    cJSON_AddStringToObject(r, "idf_ver", app ? app->idf_ver : "5.5");
    cJSON_AddStringToObject(r, "running_slot", run ? run->label : "unknown");
    cJSON_AddBoolToObject(r, "is_ota1", kabu_sys_is_running_ota1());
    cJSON_AddStringToObject(r, "device_name", cfg.device_name);
    cJSON_AddStringToObject(r, "mode", kabu_mode_to_str(cfg.mode));
    cJSON_AddStringToObject(r, "hostname", host);
    cJSON_AddStringToObject(r, "mac", wst.mac_str);
    cJSON_AddNumberToObject(r, "uptime_s", (double)(esp_timer_get_time() / 1000000ULL));
    cJSON_AddNumberToObject(r, "sample_rate", (double)kabu_audio_out_get_rate());
    cJSON_AddBoolToObject(r, "nvs_writable", kabu_cfg_nvs_writable());
    return send_json(req, r, 200);
}

static esp_err_t h_sys_memory_get(httpd_req_t *req)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "sram_free", (double)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(r, "sram_min", (double)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(r, "sram_largest", (double)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(r, "psram_free", (double)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(r, "psram_min", (double)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(r, "psram_largest", (double)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    return send_json(req, r, 200);
}

static esp_err_t h_sys_restart_post(httpd_req_t *req)
{
    esp_err_t err = send_ok_msg(req, "restarting");
    xTaskCreate(delayed_restart_task, "kabu_reboot", 2048, NULL, 5, NULL);
    return err;
}

static esp_err_t h_ota_status_get(httpd_req_t *req)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    if (run) {
        esp_ota_get_state_partition(run, &st);
    }
    const char *st_str = "undefined";
    if (st == ESP_OTA_IMG_VALID) st_str = "valid";
    else if (st == ESP_OTA_IMG_PENDING_VERIFY) st_str = "pending_verify";
    else if (st == ESP_OTA_IMG_NEW) st_str = "new";

    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "running_slot", run ? run->label : "unknown");
    cJSON_AddStringToObject(r, "boot_slot", boot ? boot->label : "unknown");
    cJSON_AddStringToObject(r, "ota_state", st_str);
    cJSON_AddBoolToObject(r, "ota0_protected", true);
    cJSON_AddBoolToObject(r, "can_switch_factory", s_hooks.on_switch_factory_ota0 != NULL);
    return send_json(req, r, 200);
}

static esp_err_t h_ota_factory_post(httpd_req_t *req)
{
    if (!s_hooks.on_switch_factory_ota0) {
        return send_err_msg(req, 403, "factory switch hook disabled");
    }
    cJSON *body = read_json_body(req);
    if (!body) {
        return send_err_msg(req, 400, "invalid json");
    }
    cJSON *confirm = cJSON_GetObjectItem(body, "confirm");
    bool ok = cJSON_IsString(confirm) && strcmp(confirm->valuestring, "SWITCH_TO_FACTORY_OTA0") == 0;
    cJSON_Delete(body);
    if (!ok) {
        return send_err_msg(req, 400, "confirmation phrase required");
    }
    esp_err_t err = s_hooks.on_switch_factory_ota0();
    if (err != ESP_OK) {
        return send_err_msg(req, 500, esp_err_to_name(err));
    }
    send_ok_msg(req, "switching to factory ota_0");
    xTaskCreate(delayed_restart_task, "kabu_reboot", 2048, NULL, 5, NULL);
    return ESP_OK;
}

/* Single aggregated dashboard snapshot to avoid 9-way parallel HTTP polling sockets. */
static esp_err_t h_dashboard_get(httpd_req_t *req)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    const esp_app_desc_t *app = esp_app_get_description();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    if (run) {
        esp_ota_get_state_partition(run, &st);
    }
    const char *st_str = "undefined";
    if (st == ESP_OTA_IMG_VALID) st_str = "valid";
    else if (st == ESP_OTA_IMG_PENDING_VERIFY) st_str = "pending_verify";
    else if (st == ESP_OTA_IMG_NEW) st_str = "new";

    kabu_cfg_t cfg;
    kabu_cfg_get(&cfg);
    kabu_wifi_status_t wst;
    kabu_wifi_get_status(&wst);
    kabu_nowplaying_t np;
    kabu_state_get_nowplaying(&np);

    cJSON *root = cJSON_CreateObject();

    cJSON *info = cJSON_AddObjectToObject(root, "info");
    cJSON_AddStringToObject(info, "version", app ? app->version : "dev");
    cJSON_AddStringToObject(info, "running_slot", run ? run->label : "unknown");
    cJSON_AddStringToObject(info, "device_name", cfg.device_name);
    cJSON_AddStringToObject(info, "mode", kabu_mode_to_str(cfg.mode));
    cJSON_AddStringToObject(info, "mac", wst.mac_str);
    cJSON_AddNumberToObject(info, "uptime_s", (double)(esp_timer_get_time() / 1000000ULL));

    cJSON *mem = cJSON_AddObjectToObject(root, "mem");
    cJSON_AddNumberToObject(mem, "sram_free", (double)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(mem, "psram_free", (double)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    cJSON *jnp = cJSON_AddObjectToObject(root, "np");
    cJSON_AddBoolToObject(jnp, "active", np.active);
    cJSON_AddBoolToObject(jnp, "playing", np.playing);
    cJSON_AddStringToObject(jnp, "title", np.title);
    cJSON_AddStringToObject(jnp, "artist", np.artist);
    cJSON_AddStringToObject(jnp, "album", np.album);
    cJSON_AddStringToObject(jnp, "client", np.client_name);
    cJSON_AddStringToObject(jnp, "codec", np.codec);
    cJSON_AddNumberToObject(jnp, "sample_rate", (double)(np.sample_rate_hz ? np.sample_rate_hz : kabu_audio_out_get_rate()));

    cJSON *vol = cJSON_AddObjectToObject(root, "vol");
    cJSON_AddNumberToObject(vol, "volume", kabu_audio_out_get_volume());
    cJSON_AddBoolToObject(vol, "muted", kabu_audio_out_is_muted());

    cJSON *ch = cJSON_AddObjectToObject(root, "ch");
    cJSON_AddStringToObject(ch, "channel", kabu_channel_to_str(cfg.channel_mode));

    cJSON *led = cJSON_AddObjectToObject(root, "led");
    cJSON_AddNumberToObject(led, "brightness", cfg.led_brightness);

    cJSON *eq = cJSON_AddObjectToObject(root, "eq");
    cJSON_AddBoolToObject(eq, "enabled", cfg.eq_enabled);
    cJSON_AddNumberToObject(eq, "preset", (int)cfg.eq_preset);
    cJSON *freqs = cJSON_AddArrayToObject(eq, "freqs");
    cJSON *gains = cJSON_AddArrayToObject(eq, "gains");
    for (size_t i = 0; i < KABU_EQ_BANDS; i++) {
        cJSON_AddItemToArray(freqs, cJSON_CreateNumber(KABU_EQ_FREQS_HZ[i]));
        cJSON_AddItemToArray(gains, cJSON_CreateNumber(cfg.eq_gains_db[i]));
    }

    cJSON *wifi = cJSON_AddObjectToObject(root, "wifi");
    cJSON_AddBoolToObject(wifi, "connected", wst.sta_connected);
    cJSON_AddBoolToObject(wifi, "ap_active", wst.ap_active);
    cJSON_AddStringToObject(wifi, "ssid", wst.sta_connected ? wst.ssid : cfg.wifi_ssid);
    cJSON_AddStringToObject(wifi, "ap_ssid", wst.ap_ssid);
    cJSON_AddStringToObject(wifi, "ip", wst.ip_str);
    cJSON_AddNumberToObject(wifi, "rssi", wst.rssi);

    cJSON *ota = cJSON_AddObjectToObject(root, "ota");
    cJSON_AddStringToObject(ota, "ota_state", st_str);
    cJSON_AddBoolToObject(ota, "can_switch_factory", s_hooks.on_switch_factory_ota0 != NULL);

    return send_json(req, root, 200);
}

esp_err_t kabu_web_start(const kabu_web_hooks_t *hooks)
{
    if (s_server) {
        return ESP_OK;
    }
    if (hooks) {
        s_hooks = *hooks;
    } else {
        memset(&s_hooks, 0, sizeof(s_hooks));
    }

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 32;
    cfg.max_open_sockets = 4;
    cfg.lru_purge_enable = true;
    cfg.stack_size = 6144;
    cfg.core_id = 0;

    esp_err_t err = httpd_start(&s_server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }

    const httpd_uri_t routes[] = {
        { "/", HTTP_GET, h_index_get, NULL },
        { "/generate_204", HTTP_GET, h_portal_redirect, NULL },
        { "/hotspot-detect.html", HTTP_GET, h_portal_redirect, NULL },
        { "/connecttest.txt", HTTP_GET, h_portal_redirect, NULL },
        { "/api/device/mode", HTTP_GET, h_mode_get, NULL },
        { "/api/device/mode", HTTP_POST, h_mode_post, NULL },
        { "/api/device/name", HTTP_GET, h_name_get, NULL },
        { "/api/device/name", HTTP_POST, h_name_post, NULL },
        { "/api/audio/volume", HTTP_GET, h_volume_get, NULL },
        { "/api/audio/volume", HTTP_POST, h_volume_post, NULL },
        { "/api/audio/channel", HTTP_GET, h_channel_get, NULL },
        { "/api/audio/channel", HTTP_POST, h_channel_post, NULL },
        { "/api/eq", HTTP_GET, h_eq_get, NULL },
        { "/api/eq", HTTP_POST, h_eq_post, NULL },
        { "/api/led/brightness", HTTP_GET, h_led_get, NULL },
        { "/api/led/brightness", HTTP_POST, h_led_post, NULL },
        { "/api/nowplaying", HTTP_GET, h_nowplaying_get, NULL },
        { "/api/wifi/status", HTTP_GET, h_wifi_status_get, NULL },
        { "/api/wifi/scan", HTTP_GET, h_wifi_scan_get, NULL },
        { "/api/wifi/config", HTTP_POST, h_wifi_config_post, NULL },
        { "/api/wifi/reconnect", HTTP_POST, h_wifi_reconnect_post, NULL },
        { "/api/system/info", HTTP_GET, h_sys_info_get, NULL },
        { "/api/system/memory", HTTP_GET, h_sys_memory_get, NULL },
        { "/api/system/restart", HTTP_POST, h_sys_restart_post, NULL },
        { "/api/ota/status", HTTP_GET, h_ota_status_get, NULL },
        { "/api/ota/switch-factory", HTTP_POST, h_ota_factory_post, NULL },
        { "/api/dashboard", HTTP_GET, h_dashboard_get, NULL },
    };

    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        httpd_register_uri_handler(s_server, &routes[i]);
    }
    httpd_register_err_handler(s_server, HTTPD_404_NOT_FOUND, h_404_redirect);

    ESP_LOGI(TAG, "Web server started on HTTP :80 (%u routes)",
             (unsigned)(sizeof(routes) / sizeof(routes[0])));
    return ESP_OK;
}

void kabu_web_stop(void)
{
    if (s_server) {
        httpd_stop(s_server);
        s_server = NULL;
    }
}

bool kabu_web_is_running(void)
{
    return s_server != NULL;
}
