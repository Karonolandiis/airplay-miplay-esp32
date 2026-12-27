#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio/kabu_audio_out.h"
#include "board.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/kabu_button.h"
#include "hal/kabu_led.h"
#include "hal/kabu_sys.h"
#include "kabu_airplay2.h"
#include "kabu_miplay.h"
#include "net/kabu_mdns.h"
#include "net/kabu_web.h"
#include "net/kabu_wifi.h"
#include "sdkconfig.h"
#include "sys/kabu_cfg.h"
#include "sys/kabu_mode.h"
#include "sys/kabu_state.h"

#if !CONFIG_IDF_TARGET_ESP32S3 || !CONFIG_ESPTOOLPY_FLASHSIZE_16MB || !CONFIG_SPIRAM_MODE_OCT
#error "Expected ESP32-S3 with 16 MiB flash and octal PSRAM"
#endif

static const char *TAG = "kabu_main";

static void on_wifi_event(kabu_wifi_state_t state, void *ctx)
{
    (void)ctx;
    ESP_LOGI(TAG, "Wi-Fi state -> %d", (int)state);
    kabu_mode_on_wifi_state(state == KABU_WIFI_STATE_CONNECTED);
    kabu_mode_refresh_led();
}

static esp_err_t on_web_mode_change(kabu_mode_t new_mode)
{
    return kabu_mode_request_switch(new_mode);
}

static esp_err_t on_web_name_change(const char *new_name)
{
    kabu_mode_on_name_changed(new_name);
    return ESP_OK;
}

static void on_web_volume_change(uint8_t volume, bool muted)
{
    (void)muted;
    kabu_mode_on_local_volume(volume);
}

static void on_web_eq_change(bool enabled, kabu_eq_preset_t preset, const float gains[KABU_EQ_BANDS])
{
    (void)preset;
    kabu_audio_out_set_eq(enabled, gains);
    ESP_LOGI(TAG, "EQ updated: enabled=%d", enabled ? 1 : 0);
}

static void on_button_event(kabu_button_event_t ev)
{
    switch (ev) {
    case KABU_BTN_EVENT_SINGLE_CLICK: {
        bool next_mute = !kabu_audio_out_is_muted();
        kabu_audio_out_set_mute(next_mute);
        ESP_LOGI(TAG, "[BUTTON] SINGLE_CLICK -> mute=%d", next_mute ? 1 : 0);
        break;
    }
    case KABU_BTN_EVENT_DOUBLE_CLICK:
        ESP_LOGI(TAG, "[BUTTON] DOUBLE_CLICK -> toggle AirPlay 2 <-> MiPlay");
        kabu_mode_request_toggle();
        break;
    case KABU_BTN_EVENT_LONG_PRESS:
        ESP_LOGI(TAG, "[BUTTON] LONG_PRESS -> starting Wi-Fi captive portal");
        kabu_wifi_start_portal();
        kabu_mode_refresh_led();
        break;
    default:
        break;
    }
}

static void print_help(void)
{
    ESP_LOGI(TAG, "Commands: help | info | mem | mode airplay2|miplay | toggle | wifi | portal | led | tone | vol <0-100> | reboot | confirm | factory");
}

static void handle_command(const char *line)
{
    if (strcmp(line, "help") == 0) {
        print_help();
    } else if (strcmp(line, "info") == 0) {
        kabu_sys_print_info();
        kabu_cfg_t cfg;
        kabu_cfg_get(&cfg);
        kabu_wifi_status_t wst;
        kabu_wifi_get_status(&wst);
        ESP_LOGI(TAG, "Cfg: name='%s' mode=%s (ap2=%d mp=%d switches=%lu) vol=%u%% ch=%s led=%u%%",
                 cfg.device_name, kabu_mode_to_str(cfg.mode),
                 kabu_airplay2_is_running() ? 1 : 0, kabu_miplay_is_running() ? 1 : 0,
                 (unsigned long)kabu_mode_get_switch_count(),
                 cfg.volume, kabu_channel_to_str(cfg.channel_mode), cfg.led_brightness);
        ESP_LOGI(TAG, "Net: sta=%d ip=%s ssid='%s' ap=%d('%s') mdns=%d web=%d",
                 wst.sta_connected ? 1 : 0, wst.ip_str, wst.ssid,
                 wst.ap_active ? 1 : 0, wst.ap_ssid,
                 kabu_mdns_is_running() ? 1 : 0, kabu_web_is_running() ? 1 : 0);
        kabu_audio_stats_t ast;
        kabu_audio_out_get_stats(&ast);
        ESP_LOGI(TAG, "Audio: rate=%lu Hz vol=%d%% muted=%d eq_bands=%u ring=%lu/%lu B primed=%d underruns=%lu",
                 (unsigned long)kabu_audio_out_get_rate(), kabu_audio_out_get_volume(),
                 kabu_audio_out_is_muted() ? 1 : 0,
                 ast.eq_active_bands, (unsigned long)ast.ring_used_bytes,
                 (unsigned long)ast.ring_capacity_bytes, ast.ring_primed ? 1 : 0,
                 (unsigned long)ast.ring_underruns);
    } else if (strcmp(line, "mem") == 0) {
        ESP_LOGI(TAG, "SRAM free=%u min=%u maxblk=%u | PSRAM free=%u min=%u",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
    } else if (strncmp(line, "mode ", 5) == 0) {
        kabu_mode_t m;
        if (kabu_mode_from_str(line + 5, &m)) {
            kabu_mode_request_switch(m);
        } else {
            ESP_LOGW(TAG, "Usage: mode airplay2 | mode miplay");
        }
    } else if (strcmp(line, "toggle") == 0) {
        kabu_mode_request_toggle();
    } else if (strcmp(line, "wifi") == 0) {
        kabu_wifi_status_t wst;
        kabu_wifi_get_status(&wst);
        ESP_LOGI(TAG, "Wi-Fi: state=%d sta=%d ip=%s rssi=%d ap=%d(%s)",
                 (int)wst.state, wst.sta_connected ? 1 : 0, wst.ip_str,
                 wst.rssi, wst.ap_active ? 1 : 0, wst.ap_ssid);
    } else if (strcmp(line, "portal") == 0) {
        kabu_wifi_start_portal();
        kabu_mode_refresh_led();
    } else if (strcmp(line, "led") == 0) {
        kabu_led_run_selftest();
    } else if (strcmp(line, "tone") == 0) {
        kabu_audio_out_run_selftest();
    } else if (strncmp(line, "vol ", 4) == 0) {
        int vol = atoi(line + 4);
        if (vol < 0) vol = 0;
        if (vol > 100) vol = 100;
        kabu_audio_out_set_volume(vol);
        kabu_cfg_set_volume((uint8_t)vol);
        kabu_mode_on_local_volume((uint8_t)vol);
        ESP_LOGI(TAG, "volume set to %d%%", kabu_audio_out_get_volume());
    } else if (strcmp(line, "reboot") == 0) {
        ESP_LOGW(TAG, "Rebooting now...");
        vTaskDelay(pdMS_TO_TICKS(150));
        esp_restart();
    } else if (strcmp(line, "confirm") == 0) {
        kabu_sys_confirm_ota1();
    } else if (strcmp(line, "factory") == 0) {
        if (kabu_sys_switch_to_factory_ota0() == ESP_OK) {
            ESP_LOGW(TAG, "Rebooting into factory ota_0...");
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_restart();
        }
    } else if (line[0] != '\0') {
        ESP_LOGW(TAG, "Unknown command: '%s' (type 'help')", line);
    }
}

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(400));
    kabu_sys_print_info();

    ESP_ERROR_CHECK(kabu_state_init());
    ESP_ERROR_CHECK(kabu_cfg_init());

    kabu_cfg_t cfg;
    kabu_cfg_get(&cfg);

    ESP_ERROR_CHECK(kabu_led_init());
    kabu_led_set_brightness(cfg.led_brightness);
    kabu_led_set_state(KABU_LED_STATE_BOOT);

    ESP_ERROR_CHECK(kabu_button_init(on_button_event));
    ESP_ERROR_CHECK(kabu_audio_out_init(KABU_SAMPLE_RATE_HZ));
    kabu_audio_out_set_volume(cfg.volume);
    kabu_audio_out_set_channel_mode(cfg.channel_mode);
    kabu_audio_out_set_eq(cfg.eq_enabled, cfg.eq_gains_db);

    ESP_ERROR_CHECK(kabu_mode_init());
    ESP_ERROR_CHECK(kabu_wifi_init(on_wifi_event, NULL));

    kabu_web_hooks_t web_hooks = {
        .on_mode_change = on_web_mode_change,
        .on_name_change = on_web_name_change,
        .on_volume_change = on_web_volume_change,
        .on_eq_change = on_web_eq_change,
        .on_switch_factory_ota0 = kabu_sys_switch_to_factory_ota0,
    };
    ESP_ERROR_CHECK(kabu_web_start(&web_hooks));
    esp_err_t werr = kabu_wifi_start(cfg.wifi_ssid, cfg.wifi_pass);
    if (werr != ESP_OK) {
        ESP_LOGW(TAG, "kabu_wifi_start returned %s; continuing in portal/retry mode",
                 esp_err_to_name(werr));
    }
    kabu_mode_refresh_led();

    usb_serial_jtag_driver_config_t usb_cfg = {
        .tx_buffer_size = 1024,
        .rx_buffer_size = 256,
    };
    if (usb_serial_jtag_driver_install(&usb_cfg) == ESP_OK) {
        usb_serial_jtag_vfs_use_driver();
    }

    print_help();

    char line[64];
    size_t pos = 0;
    uint8_t ch = 0;
    while (1) {
        int n = usb_serial_jtag_read_bytes(&ch, 1, pdMS_TO_TICKS(200));
        if (n <= 0) {
            continue;
        }
        if (ch == '\r' || ch == '\n') {
            line[pos] = '\0';
            if (pos > 0) {
                handle_command(line);
                pos = 0;
            }
        } else if (pos + 1 < sizeof(line)) {
            line[pos++] = (char)ch;
        }
    }
}
