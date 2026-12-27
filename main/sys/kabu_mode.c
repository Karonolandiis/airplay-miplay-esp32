#include "sys/kabu_mode.h"

#include <string.h>

#include "audio/kabu_audio_out.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "hal/kabu_led.h"
#include "kabu_airplay2.h"
#include "kabu_miplay.h"
#include "net/kabu_mdns.h"
#include "net/kabu_wifi.h"
#include "sys/kabu_cfg.h"
#include "sys/kabu_state.h"

static const char *TAG = "kabu_mode";

typedef enum {
    MODE_CMD_SYNC = 0,
    MODE_CMD_SWITCH,
    MODE_CMD_TOGGLE,
    MODE_CMD_WIFI_UP,
    MODE_CMD_WIFI_DOWN,
    MODE_CMD_UPDATE_NAME,
    MODE_CMD_PERSIST_VOL,
} mode_cmd_type_t;

typedef struct {
    mode_cmd_type_t type;
    kabu_mode_t target;
    uint8_t volume;
    char name[KABU_DEVICE_NAME_MAX + 1];
} mode_cmd_t;

static QueueHandle_t s_queue;
static esp_timer_handle_t s_vol_timer;
static volatile uint8_t s_pending_vol;
static bool s_wifi_up;
static uint32_t s_switch_count;

static void vol_debounce_timer_cb(void *arg)
{
    (void)arg;
    if (!s_queue) {
        return;
    }
    mode_cmd_t cmd = {
        .type = MODE_CMD_PERSIST_VOL,
        .volume = s_pending_vol,
    };
    xQueueSend(s_queue, &cmd, 0);
}

void kabu_mode_refresh_led(void)
{
    if (kabu_state_is_switching()) {
        kabu_led_set_state(KABU_LED_STATE_SWITCHING);
        return;
    }
    kabu_wifi_status_t wst;
    kabu_wifi_get_status(&wst);
    if (wst.state == KABU_WIFI_STATE_AP_PORTAL) {
        kabu_led_set_state(KABU_LED_STATE_AP_PORTAL);
        return;
    }
    if (!wst.sta_connected) {
        kabu_led_set_state(KABU_LED_STATE_WIFI_CONNECTING);
        return;
    }
    kabu_cfg_t cfg;
    kabu_cfg_get(&cfg);
    kabu_nowplaying_t np;
    kabu_state_get_nowplaying(&np);
    if (cfg.mode == KABU_MODE_MIPLAY) {
        kabu_led_set_state(np.playing ? KABU_LED_STATE_MIPLAY_PLAYING : KABU_LED_STATE_MIPLAY_IDLE);
    } else {
        kabu_led_set_state(np.playing ? KABU_LED_STATE_AIRPLAY_PLAYING : KABU_LED_STATE_AIRPLAY_IDLE);
    }
}

/* ── Shared Callbacks for AirPlay 2 & MiPlay ── */

static void shared_audio_set_vol(uint8_t percent)
{
    kabu_audio_out_set_volume((int)percent);
}

static void shared_on_vol_changed(uint8_t percent, bool persist)
{
    if (percent > 100U) {
        percent = 100U;
    }
    s_pending_vol = percent;
    if (persist) {
        if (s_vol_timer) {
            esp_timer_stop(s_vol_timer);
        }
        if (s_queue) {
            mode_cmd_t cmd = {
                .type = MODE_CMD_PERSIST_VOL,
                .volume = percent,
            };
            xQueueSend(s_queue, &cmd, 0);
        }
    } else if (s_vol_timer) {
        esp_timer_stop(s_vol_timer);
        esp_timer_start_once(s_vol_timer, 3000000ULL);
    }
}

static esp_err_t ap2_mdns_add(const char *instance, const char *service_type,
                              const char *proto, uint16_t port,
                              const kabu_ap2_mdns_txt_t *txt, size_t num_txt)
{
    kabu_mdns_txt_t items[20];
    size_t n = num_txt > 20 ? 20 : num_txt;
    for (size_t i = 0; i < n; i++) {
        items[i].key = txt[i].key;
        items[i].value = txt[i].value;
    }
    return kabu_mdns_add_service(instance, service_type, proto, port, items, n);
}

static esp_err_t mp_mdns_add(const char *instance, const char *service_type,
                             const char *proto, uint16_t port,
                             const kabu_mp_mdns_txt_t *txt, size_t num_txt)
{
    kabu_mdns_txt_t items[20];
    size_t n = num_txt > 20 ? 20 : num_txt;
    for (size_t i = 0; i < n; i++) {
        items[i].key = txt[i].key;
        items[i].value = txt[i].value;
    }
    return kabu_mdns_add_service(instance, service_type, proto, port, items, n);
}

static void ap2_on_playback(bool connected, bool playing, const char *codec, uint32_t rate_hz)
{
    if (!connected) {
        kabu_state_clear_playback();
    } else {
        kabu_state_set_playback(KABU_MODE_AIRPLAY2, true, playing, codec, rate_hz, "Apple Device");
    }
    kabu_mode_refresh_led();
}

static void mp_on_playback(bool connected, bool playing, const char *codec, uint32_t rate_hz)
{
    if (!connected) {
        kabu_state_clear_playback();
    } else {
        kabu_state_set_playback(KABU_MODE_MIPLAY, true, playing, codec, rate_hz, "Xiaomi MiPlay");
    }
    kabu_mode_refresh_led();
}

static void shared_on_metadata(const char *title, const char *artist, const char *album,
                               uint32_t duration_ms, uint32_t position_ms)
{
    if (title || artist || album || duration_ms > 0) {
        kabu_state_set_metadata(title, artist, album, duration_ms);
    }
    if (position_ms > 0) {
        kabu_state_set_position(position_ms);
    }
}

static void stop_all_protocols(void)
{
    if (kabu_airplay2_is_running()) {
        kabu_airplay2_stop();
    }
    if (kabu_miplay_is_running()) {
        kabu_miplay_stop();
    }
    /* Hard safety guarantees after protocol stop */
    kabu_audio_out_set_mute(true);
    kabu_audio_out_set_pull_source(NULL, NULL);
    kabu_audio_out_flush_ring();
    kabu_state_clear_playback();
}

static void start_active_protocol(kabu_mode_t mode)
{
    kabu_cfg_t cfg;
    kabu_cfg_get(&cfg);
    kabu_wifi_status_t wst;
    kabu_wifi_get_status(&wst);
    if (!wst.sta_connected) {
        return;
    }

    if (mode == KABU_MODE_AIRPLAY2) {
        kabu_airplay2_config_t ap = {
            .device_name = cfg.device_name,
            .initial_volume_percent = cfg.volume,
            .audio_set_pull = kabu_audio_out_set_pull_source,
            .audio_set_rate = kabu_audio_out_set_rate,
            .audio_get_rate = kabu_audio_out_get_rate,
            .audio_set_volume = shared_audio_set_vol,
            .audio_set_mute = kabu_audio_out_set_mute,
            .audio_flush = kabu_audio_out_flush_ring,
            .mdns_add = ap2_mdns_add,
            .mdns_remove = kabu_mdns_remove_service,
            .on_volume_changed = shared_on_vol_changed,
            .on_playback_state = ap2_on_playback,
            .on_metadata = shared_on_metadata,
        };
        esp_err_t err = kabu_airplay2_start(&ap);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "AirPlay 2 start failed: %s", esp_err_to_name(err));
            kabu_led_set_state(KABU_LED_STATE_ERROR);
        }
    } else {
        kabu_miplay_config_t mp = {
            .device_name = cfg.device_name,
            .initial_volume_percent = cfg.volume,
            .local_ip_be = wst.ip_be,
            .audio_push_s16 = kabu_audio_out_push_s16,
            .audio_set_rate = kabu_audio_out_set_rate,
            .audio_set_volume = shared_audio_set_vol,
            .audio_set_mute = kabu_audio_out_set_mute,
            .audio_flush = kabu_audio_out_flush_ring,
            .mdns_add = mp_mdns_add,
            .mdns_remove = kabu_mdns_remove_service,
            .on_volume_changed = shared_on_vol_changed,
            .on_playback_state = mp_on_playback,
            .on_metadata = shared_on_metadata,
        };
        memcpy(mp.mac, wst.mac, 6);
        esp_err_t err = kabu_miplay_start(&mp);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "MiPlay start failed: %s", esp_err_to_name(err));
            kabu_led_set_state(KABU_LED_STATE_ERROR);
        }
    }
}

static void log_memory_watermarks(const char *phase)
{
    size_t sram = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t sram_blk = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "[MEM %s] SRAM=%u KiB (maxblk=%u KiB) PSRAM=%u KiB switches=%lu",
             phase, (unsigned)(sram / 1024U), (unsigned)(sram_blk / 1024U),
             (unsigned)(psram / 1024U), (unsigned long)s_switch_count);
}

static void perform_transition(kabu_mode_t target)
{
    kabu_state_set_switching(true);
    kabu_mode_refresh_led();

    stop_all_protocols();
    log_memory_watermarks("post-stop");

    if (s_wifi_up) {
        start_active_protocol(target);
        log_memory_watermarks("post-start");
    }

    s_switch_count++;
    kabu_state_set_switching(false);
    kabu_mode_refresh_led();
}

static void mode_worker_task(void *arg)
{
    (void)arg;
    mode_cmd_t cmd;
    while (1) {
        if (xQueueReceive(s_queue, &cmd, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        kabu_cfg_t cfg;
        kabu_cfg_get(&cfg);

        switch (cmd.type) {
        case MODE_CMD_WIFI_UP:
            s_wifi_up = true;
            ESP_LOGI(TAG, "Wi-Fi UP -> starting remembered mode: %s", kabu_mode_to_str(cfg.mode));
            perform_transition(cfg.mode);
            break;
        case MODE_CMD_WIFI_DOWN:
            s_wifi_up = false;
            ESP_LOGI(TAG, "Wi-Fi DOWN -> stopping active protocol");
            kabu_state_set_switching(true);
            stop_all_protocols();
            kabu_state_set_switching(false);
            kabu_mode_refresh_led();
            break;
        case MODE_CMD_SWITCH:
            kabu_cfg_set_mode(cmd.target);
            ESP_LOGI(TAG, "Switching protocol -> %s", kabu_mode_to_str(cmd.target));
            perform_transition(cmd.target);
            break;
        case MODE_CMD_TOGGLE: {
            kabu_mode_t next = (cfg.mode == KABU_MODE_AIRPLAY2) ? KABU_MODE_MIPLAY : KABU_MODE_AIRPLAY2;
            kabu_cfg_set_mode(next);
            ESP_LOGI(TAG, "Toggling protocol -> %s", kabu_mode_to_str(next));
            perform_transition(next);
            break;
        }
        case MODE_CMD_UPDATE_NAME:
            if (kabu_airplay2_is_running()) {
                kabu_airplay2_update_name(cmd.name);
            } else if (kabu_miplay_is_running()) {
                kabu_miplay_update_name(cmd.name);
            }
            break;
        case MODE_CMD_PERSIST_VOL:
            if (cmd.volume <= 100U && cmd.volume != cfg.volume) {
                if (kabu_cfg_set_volume(cmd.volume) == ESP_OK) {
                    ESP_LOGI(TAG, "Persisted volume=%u%% to NVS", cmd.volume);
                }
            }
            break;
        case MODE_CMD_SYNC:
        default:
            kabu_mode_refresh_led();
            break;
        }
    }
}

esp_err_t kabu_mode_init(void)
{
    if (s_queue) {
        return ESP_OK;
    }
    s_queue = xQueueCreate(8, sizeof(mode_cmd_t));
    if (!s_queue) {
        return ESP_ERR_NO_MEM;
    }
    const esp_timer_create_args_t targs = {
        .callback = vol_debounce_timer_cb,
        .name = "vol_save",
    };
    esp_err_t terr = esp_timer_create(&targs, &s_vol_timer);
    if (terr != ESP_OK) {
        vQueueDelete(s_queue);
        s_queue = NULL;
        return terr;
    }
    /* Internal SRAM stack because worker persists config to NVS. */
    BaseType_t rc = xTaskCreatePinnedToCore(mode_worker_task, "kabu_mode", 6144, NULL, 6, NULL, 0);
    if (rc != pdPASS) {
        esp_timer_delete(s_vol_timer);
        s_vol_timer = NULL;
        vQueueDelete(s_queue);
        s_queue = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t kabu_mode_request_switch(kabu_mode_t target_mode)
{
    if (!s_queue) return ESP_ERR_INVALID_STATE;
    mode_cmd_t cmd = {.type = MODE_CMD_SWITCH, .target = target_mode};
    return (xQueueSend(s_queue, &cmd, pdMS_TO_TICKS(100)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t kabu_mode_request_toggle(void)
{
    if (!s_queue) return ESP_ERR_INVALID_STATE;
    mode_cmd_t cmd = {.type = MODE_CMD_TOGGLE};
    return (xQueueSend(s_queue, &cmd, pdMS_TO_TICKS(100)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

void kabu_mode_on_wifi_state(bool sta_connected)
{
    if (!s_queue) return;
    mode_cmd_t cmd = {.type = sta_connected ? MODE_CMD_WIFI_UP : MODE_CMD_WIFI_DOWN};
    xQueueSend(s_queue, &cmd, pdMS_TO_TICKS(100));
}

void kabu_mode_on_name_changed(const char *new_name)
{
    if (!s_queue || !new_name) return;
    mode_cmd_t cmd = {.type = MODE_CMD_UPDATE_NAME};
    strncpy(cmd.name, new_name, KABU_DEVICE_NAME_MAX);
    xQueueSend(s_queue, &cmd, pdMS_TO_TICKS(100));
}

void kabu_mode_on_local_volume(uint8_t volume_percent)
{
    s_pending_vol = (volume_percent > 100U) ? 100U : volume_percent;
    if (s_vol_timer) {
        esp_timer_stop(s_vol_timer);
    }
    if (kabu_airplay2_is_running()) {
        kabu_airplay2_set_volume_percent(volume_percent);
    } else if (kabu_miplay_is_running()) {
        kabu_miplay_set_volume_percent(volume_percent);
    }
}

uint32_t kabu_mode_get_switch_count(void)
{
    return s_switch_count;
}
