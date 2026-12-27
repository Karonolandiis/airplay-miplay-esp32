#include "sys/kabu_cfg.h"

#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "kabu_cfg";

/* Dedicated isolated namespace — never overlaps factory firmware namespaces. */
#define KABU_NVS_NAMESPACE "kabu_dual"
#define KABU_NVS_KEY_BLOB  "cfg_v1"

static SemaphoreHandle_t s_lock;
static kabu_cfg_t s_cfg;
static bool s_nvs_ready;

esp_err_t kabu_cfg_init(void)
{
    if (s_lock) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }

    kabu_cfg_defaults(&s_cfg);

    /*
     * Safety policy: NEVER call nvs_flash_erase()!
     * Shared NVS holds factory calibration/settings. If NVS init fails,
     * degrade gracefully to RAM-only defaults rather than erasing flash.
     */
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_flash_init returned %s; running RAM-only (refusing to erase NVS)",
                 esp_err_to_name(err));
        s_nvs_ready = false;
        return ESP_OK;
    }
    s_nvs_ready = true;

    nvs_handle_t h = 0;
    err = nvs_open(KABU_NVS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(TAG, "Namespace '%s' not yet created; using defaults (deferred write)",
                 KABU_NVS_NAMESPACE);
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_open('%s', RO) failed: %s; using defaults",
                 KABU_NVS_NAMESPACE, esp_err_to_name(err));
        return ESP_OK;
    }

    kabu_cfg_t loaded;
    size_t len = sizeof(loaded);
    err = nvs_get_blob(h, KABU_NVS_KEY_BLOB, &loaded, &len);
    nvs_close(h);

    if (err == ESP_OK && len == sizeof(loaded) && loaded.version == KABU_CFG_VERSION) {
        kabu_cfg_sanitize(&loaded);
        s_cfg = loaded;
        ESP_LOGI(TAG, "Loaded '%s': name='%s' mode=%s vol=%u%% ssid=%s",
                 KABU_NVS_NAMESPACE, s_cfg.device_name, kabu_mode_to_str(s_cfg.mode),
                 s_cfg.volume, s_cfg.wifi_ssid[0] ? s_cfg.wifi_ssid : "<unconfigured>");
    } else {
        ESP_LOGW(TAG, "No valid '%s/%s' blob (%s); using defaults",
                 KABU_NVS_NAMESPACE, KABU_NVS_KEY_BLOB, esp_err_to_name(err));
    }
    return ESP_OK;
}

void kabu_cfg_get(kabu_cfg_t *out)
{
    if (!out) {
        return;
    }
    if (!s_lock) {
        kabu_cfg_defaults(out);
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_cfg;
    xSemaphoreGive(s_lock);
}

static esp_err_t persist_locked(void)
{
    if (!s_nvs_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    nvs_handle_t h = 0;
    esp_err_t err = nvs_open(KABU_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open('%s', RW) failed: %s", KABU_NVS_NAMESPACE, esp_err_to_name(err));
        return err;
    }
    err = nvs_set_blob(h, KABU_NVS_KEY_BLOB, &s_cfg, sizeof(s_cfg));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Persist '%s' failed: %s", KABU_NVS_NAMESPACE, esp_err_to_name(err));
    }
    return err;
}

esp_err_t kabu_cfg_save(const kabu_cfg_t *cfg)
{
    if (!cfg || !s_lock) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cfg = *cfg;
    kabu_cfg_sanitize(&s_cfg);
    esp_err_t err = persist_locked();
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t kabu_cfg_set_mode(kabu_mode_t mode)
{
    kabu_cfg_t tmp;
    kabu_cfg_get(&tmp);
    tmp.mode = mode;
    return kabu_cfg_save(&tmp);
}

esp_err_t kabu_cfg_set_device_name(const char *name)
{
    kabu_cfg_t tmp;
    kabu_cfg_get(&tmp);
    kabu_sanitize_utf8_name(tmp.device_name, sizeof(tmp.device_name), name, "KABU CAST");
    return kabu_cfg_save(&tmp);
}

esp_err_t kabu_cfg_set_wifi(const char *ssid, const char *pass)
{
    kabu_cfg_t tmp;
    kabu_cfg_get(&tmp);
    memset(tmp.wifi_ssid, 0, sizeof(tmp.wifi_ssid));
    memset(tmp.wifi_pass, 0, sizeof(tmp.wifi_pass));
    if (ssid) {
        strncpy(tmp.wifi_ssid, ssid, KABU_WIFI_SSID_MAX);
    }
    if (pass) {
        strncpy(tmp.wifi_pass, pass, KABU_WIFI_PASS_MAX);
    }
    return kabu_cfg_save(&tmp);
}

esp_err_t kabu_cfg_set_volume(uint8_t volume)
{
    kabu_cfg_t tmp;
    kabu_cfg_get(&tmp);
    tmp.volume = (volume > 100) ? 100 : volume;
    return kabu_cfg_save(&tmp);
}

esp_err_t kabu_cfg_set_channel_mode(kabu_channel_mode_t mode)
{
    kabu_cfg_t tmp;
    kabu_cfg_get(&tmp);
    tmp.channel_mode = mode;
    return kabu_cfg_save(&tmp);
}

esp_err_t kabu_cfg_set_led_brightness(uint8_t brightness)
{
    kabu_cfg_t tmp;
    kabu_cfg_get(&tmp);
    tmp.led_brightness = (brightness > 100) ? 100 : brightness;
    return kabu_cfg_save(&tmp);
}

esp_err_t kabu_cfg_set_eq(bool enabled, kabu_eq_preset_t preset, const float gains[KABU_EQ_BANDS])
{
    kabu_cfg_t tmp;
    kabu_cfg_get(&tmp);
    tmp.eq_enabled = enabled;
    if (gains) {
        tmp.eq_preset = preset;
        memcpy(tmp.eq_gains_db, gains, sizeof(tmp.eq_gains_db));
    } else {
        kabu_cfg_apply_eq_preset(&tmp, preset);
    }
    return kabu_cfg_save(&tmp);
}

bool kabu_cfg_nvs_writable(void)
{
    return s_nvs_ready;
}
