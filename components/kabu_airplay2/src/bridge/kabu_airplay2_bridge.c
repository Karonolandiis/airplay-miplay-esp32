// SPDX-FileCopyrightText: 2026 KABU CAST contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "kabu_airplay2.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "audio_output.h"
#include "audio_receiver.h"
#include "dac.h"
#include "dacp_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hap.h"
#include "mdns_airplay.h"
#include "ntp_clock.h"
#include "playback_events.h"
#include "ptp_clock.h"
#include "rtsp_handlers.h"
#include "rtsp_server.h"
#include "settings.h"
#include "wifi.h"

static const char *TAG = "kabu_ap2";

#define AIRPLAY_PROTOCOL_VERSION "2"
#define AIRPLAY_SOURCE_VERSION   "377.40.00"
#define AIRPLAY_FLAGS            "0x4"
#define AIRPLAY_MODEL            "AudioAccessory5,1"
#define AIRPLAY_METADATA_TYPES   "0,2"

/* Matches main/audio/kabu_audio_out.c DMA geometry: 8 descriptors * 256 frames */
#define KABU_DMA_TOTAL_FRAMES    (8U * 256U)
#define OUTPUT_PIPELINE_LATENCY_US 5000U

static kabu_airplay2_config_t s_cfg;
static char s_device_name[48] = "KABU CAST";
static volatile bool s_running = false;
static volatile bool s_output_active = false;
static float s_volume_db = -12.0f;
static uint32_t s_source_rate = 44100;
static bool s_connected = false;
static bool s_playing = false;

static float percent_to_airplay_db(uint8_t percent)
{
    if (percent == 0) {
        return -144.0f;
    }
    if (percent >= 100) {
        return 0.0f;
    }
    return -30.0f + ((float)percent * 30.0f / 100.0f);
}

static uint8_t airplay_db_to_percent(float db)
{
    if (db <= -30.0f) {
        return 0;
    }
    if (db >= 0.0f) {
        return 100;
    }
    int p = (int)lroundf(((db + 30.0f) / 30.0f) * 100.0f);
    if (p < 0) p = 0;
    if (p > 100) p = 100;
    return (uint8_t)p;
}

static size_t airplay_pull_adapter(int16_t *stereo_out, size_t max_frames, void *ctx)
{
    (void)ctx;
    if (!s_running || !s_output_active) {
        return 0;
    }
    return audio_receiver_read(stereo_out, max_frames);
}

/* ── Shims required by upstream AirPlay 2 core ── */

void wifi_get_mac_str(char *buf, size_t len)
{
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(buf, len, "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

esp_err_t settings_get_device_name(char *name, size_t len)
{
    if (!name || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    strncpy(name, s_device_name, len - 1);
    name[len - 1] = '\0';
    return ESP_OK;
}

void settings_device_name_to_hostname(const char *name, char *out, size_t out_len)
{
    if (!out || out_len < 2) {
        return;
    }
    size_t pos = 0;
    bool prev_dash = true;
    if (name) {
        for (size_t i = 0; name[i] != '\0' && pos + 1 < out_len; i++) {
            unsigned char c = (unsigned char)name[i];
            if (isalnum(c)) {
                out[pos++] = (char)tolower(c);
                prev_dash = false;
            } else if (!prev_dash && pos + 1 < out_len) {
                out[pos++] = '-';
                prev_dash = true;
            }
        }
    }
    while (pos > 0 && out[pos - 1] == '-') {
        pos--;
    }
    if (pos == 0) {
        uint8_t mac[6] = {0};
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        snprintf(out, out_len, "kabu-cast-%02x%02x", mac[4], mac[5]);
    } else {
        out[pos] = '\0';
    }
}

bool settings_airplay_v1(void)
{
    return false; /* Always AirPlay 2 */
}

esp_err_t settings_get_volume(float *volume_db)
{
    if (!volume_db) {
        return ESP_ERR_INVALID_ARG;
    }
    *volume_db = s_volume_db;
    return ESP_OK;
}

esp_err_t settings_set_volume(float volume_db)
{
    s_volume_db = volume_db;
    uint8_t pct = airplay_db_to_percent(volume_db);
    if (s_cfg.audio_set_volume) {
        s_cfg.audio_set_volume(pct);
    }
    if (s_cfg.on_volume_changed) {
        s_cfg.on_volume_changed(pct, false);
    }
    return ESP_OK;
}

esp_err_t settings_persist_volume(void)
{
    uint8_t pct = airplay_db_to_percent(s_volume_db);
    if (s_cfg.on_volume_changed) {
        s_cfg.on_volume_changed(pct, true);
    }
    return ESP_OK;
}

esp_err_t dac_set_volume(float volume_db)
{
    return settings_set_volume(volume_db);
}

void playback_events_emit(playback_source_t source, playback_event_t event,
                          const playback_event_data_t *data)
{
    (void)source;
    switch (event) {
    case PLAYBACK_EVENT_CONNECTED:
        s_connected = true;
        if (s_cfg.on_playback_state) {
            s_cfg.on_playback_state(true, s_playing, "AirPlay 2", s_source_rate);
        }
        break;
    case PLAYBACK_EVENT_PLAYING:
        s_connected = true;
        s_playing = true;
        if (s_cfg.audio_set_mute) {
            s_cfg.audio_set_mute(false);
        }
        if (s_cfg.on_playback_state) {
            s_cfg.on_playback_state(true, true, "AirPlay 2", s_source_rate);
        }
        break;
    case PLAYBACK_EVENT_PAUSED:
        s_playing = false;
        if (s_cfg.audio_set_mute) {
            s_cfg.audio_set_mute(true);
        }
        if (s_cfg.on_playback_state) {
            s_cfg.on_playback_state(s_connected, false, "AirPlay 2", s_source_rate);
        }
        break;
    case PLAYBACK_EVENT_DISCONNECTED:
        s_connected = false;
        s_playing = false;
        if (s_cfg.audio_set_mute) {
            s_cfg.audio_set_mute(true);
        }
        if (s_cfg.on_playback_state) {
            s_cfg.on_playback_state(false, false, "", s_source_rate);
        }
        break;
    case PLAYBACK_EVENT_METADATA:
        if (data && s_cfg.on_metadata) {
            s_cfg.on_metadata(data->metadata.title,
                              data->metadata.artist,
                              data->metadata.album,
                              data->metadata.duration_secs * 1000U,
                              data->metadata.position_secs * 1000U);
        }
        break;
    default:
        break;
    }
}

/* ── Audio Output Bridge (delegates to Stage 1 kabu_audio_out) ── */

esp_err_t audio_output_init(void)
{
    return ESP_OK;
}

void audio_output_start(void)
{
    s_output_active = true;
    if (s_cfg.audio_set_rate) {
        s_cfg.audio_set_rate(s_source_rate);
    }
    if (s_cfg.audio_set_pull) {
        s_cfg.audio_set_pull(airplay_pull_adapter, NULL);
    }
}

void audio_output_stop(void)
{
    s_output_active = false;
    if (s_cfg.audio_set_mute) {
        s_cfg.audio_set_mute(true);
    }
    if (s_cfg.audio_set_pull) {
        s_cfg.audio_set_pull(NULL, NULL);
    }
}

void audio_output_flush(void)
{
    if (s_cfg.audio_flush) {
        s_cfg.audio_flush();
    }
}

void audio_output_set_sample_rate(uint32_t rate)
{
    if (rate == 44100 || rate == 48000) {
        s_source_rate = rate;
        if (s_cfg.audio_set_rate) {
            s_cfg.audio_set_rate(rate);
        }
    }
}

void audio_output_set_source_rate(int rate)
{
    if (rate == 44100 || rate == 48000) {
        s_source_rate = (uint32_t)rate;
        if (s_cfg.audio_set_rate) {
            s_cfg.audio_set_rate((uint32_t)rate);
        }
    }
}

uint32_t audio_output_get_hardware_latency_us(void)
{
    uint32_t rate = s_cfg.audio_get_rate ? s_cfg.audio_get_rate() : 44100U;
    if (rate == 0) {
        rate = 44100U;
    }
    return (uint32_t)(((uint64_t)KABU_DMA_TOTAL_FRAMES * 1000000ULL) / rate);
}

bool audio_output_get_pipeline_us(int64_t *now_us, uint32_t *pipeline_us)
{
    (void)now_us;
    (void)pipeline_us;
    return false;
}

int64_t audio_output_get_next_playout_time_ns(int64_t now_us)
{
    uint32_t pipeline_us = audio_output_get_hardware_latency_us();
    return (now_us + (int64_t)pipeline_us + (int64_t)OUTPUT_PIPELINE_LATENCY_US) * 1000LL;
}

uint32_t audio_output_get_underruns(void)
{
    return 0;
}

/* ── mDNS registration via single-owner kabu_mdns hooks ── */

static void register_airplay_mdns(void)
{
    if (!s_cfg.mdns_add) {
        return;
    }
    char device_id[18];
    char features_str[32];
    char raop_name[80];
    char pk_str[65];

    wifi_get_mac_str(device_id, sizeof(device_id));
    const uint8_t *pk = hap_get_public_key();
    for (int i = 0; i < 32; i++) {
        snprintf(pk_str + (size_t)i * 2, 3, "%02x", pk[i]);
    }
    uint64_t features = airplay_features();
    snprintf(features_str, sizeof(features_str), "0x%X,0x%X",
             (unsigned)(features & 0xFFFFFFFFU), (unsigned)(features >> 32));

    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(raop_name, sizeof(raop_name), "%02X%02X%02X%02X%02X%02X@%s",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], s_device_name);

    const kabu_ap2_mdns_txt_t airplay_txt[] = {
        {"deviceid", device_id},
        {"features", features_str},
        {"flags", AIRPLAY_FLAGS},
        {"model", AIRPLAY_MODEL},
        {"pk", pk_str},
        {"pi", "00000000-0000-0000-0000-000000000000"},
        {"srcvers", AIRPLAY_SOURCE_VERSION},
        {"vv", AIRPLAY_PROTOCOL_VERSION},
        {"acl", "0"},
    };
    s_cfg.mdns_add(s_device_name, "_airplay", "_tcp", airplay_rtsp_port(),
                   airplay_txt, sizeof(airplay_txt) / sizeof(airplay_txt[0]));

    const kabu_ap2_mdns_txt_t raop_txt[] = {
        {"am", AIRPLAY_MODEL},
        {"cn", "0,1,2,3"},
        {"da", "true"},
        {"ek", "1"},
        {"et", "0,1,3,5"},
        {"ft", features_str},
        {"md", AIRPLAY_METADATA_TYPES},
        {"pk", pk_str},
        {"sf", AIRPLAY_FLAGS},
        {"tp", "UDP"},
        {"vn", "65537"},
        {"vs", AIRPLAY_SOURCE_VERSION},
        {"vv", AIRPLAY_PROTOCOL_VERSION},
    };
    s_cfg.mdns_add(raop_name, "_raop", "_tcp", airplay_rtsp_port(),
                   raop_txt, sizeof(raop_txt) / sizeof(raop_txt[0]));
}

static void unregister_airplay_mdns(void)
{
    if (!s_cfg.mdns_remove) {
        return;
    }
    s_cfg.mdns_remove("_airplay", "_tcp");
    s_cfg.mdns_remove("_raop", "_tcp");
}

void mdns_airplay_init(void)
{
    register_airplay_mdns();
}

/* ── Public Lifecycle API ── */

esp_err_t kabu_airplay2_start(const kabu_airplay2_config_t *cfg)
{
    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_running) {
        return ESP_OK;
    }

    s_cfg = *cfg;
    if (cfg->device_name && cfg->device_name[0]) {
        strncpy(s_device_name, cfg->device_name, sizeof(s_device_name) - 1);
        s_device_name[sizeof(s_device_name) - 1] = '\0';
    }
    s_volume_db = percent_to_airplay_db(cfg->initial_volume_percent);
    s_source_rate = CONFIG_OUTPUT_SAMPLE_RATE_HZ;
    s_connected = false;
    s_playing = false;

    esp_err_t err = hap_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "hap_init failed: %s", esp_err_to_name(err));
        return err;
    }
    dacp_init();
    err = audio_receiver_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "audio_receiver_init failed: %s", esp_err_to_name(err));
        return err;
    }

    ptp_clock_init();
    if (s_cfg.audio_set_rate) {
        s_cfg.audio_set_rate(CONFIG_OUTPUT_SAMPLE_RATE_HZ);
    }

    s_running = true;
    audio_output_start();

    err = rtsp_server_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "rtsp_server_start failed: %s", esp_err_to_name(err));
        kabu_airplay2_stop();
        return err;
    }

    register_airplay_mdns();
    ESP_LOGI(TAG, "AirPlay 2 started ('%s', port %u, rate %u Hz)",
             s_device_name, airplay_rtsp_port(), (unsigned)s_source_rate);
    return ESP_OK;
}

void kabu_airplay2_stop(void)
{
    if (!s_running) {
        return;
    }
    ESP_LOGI(TAG, "Stopping AirPlay 2 engine...");

    /* 1. Unadvertise mDNS first so iOS/Mac immediately stops discovering/reconnecting. */
    unregister_airplay_mdns();

    /* 2. Soft-mute and detach Core 1 pull callback BEFORE tearing down buffers/tasks. */
    s_running = false;
    audio_output_stop();
    vTaskDelay(pdMS_TO_TICKS(30)); /* Let Core 1 finish any in-flight pull call */

    /* 3. Stop RTSP server & active client tasks. */
    rtsp_server_stop();
    rtsp_stop_event_port_task();

    /* 4. Stop receiver tasks & release ~790 KiB PSRAM audio_engine_v2 pool. */
    audio_receiver_stop();
    audio_receiver_end_session();
    audio_receiver_deinit_engine();

    /* 5. Stop timing clocks. */
    ntp_clock_stop();
    ptp_clock_stop();
    dacp_clear_session();

    s_connected = false;
    s_playing = false;
    if (s_cfg.on_playback_state) {
        s_cfg.on_playback_state(false, false, "", s_source_rate);
    }
    ESP_LOGI(TAG, "AirPlay 2 stopped cleanly");
}

bool kabu_airplay2_is_running(void)
{
    return s_running;
}

void kabu_airplay2_update_name(const char *device_name)
{
    if (!device_name || !device_name[0]) {
        return;
    }
    strncpy(s_device_name, device_name, sizeof(s_device_name) - 1);
    s_device_name[sizeof(s_device_name) - 1] = '\0';
    if (s_running) {
        unregister_airplay_mdns();
        register_airplay_mdns();
    }
}

void kabu_airplay2_set_volume_percent(uint8_t percent)
{
    s_volume_db = percent_to_airplay_db(percent);
    if (s_running) {
        airplay_set_volume(s_volume_db);
    }
}
