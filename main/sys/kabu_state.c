#include "sys/kabu_state.h"

#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static SemaphoreHandle_t s_lock;
static kabu_nowplaying_t s_np;
static bool s_switching;

static void safe_copy(char *dst, size_t dst_size, const char *src)
{
    if (!dst || dst_size == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    strncpy(dst, src, dst_size - 1);
    dst[dst_size - 1] = '\0';
}

esp_err_t kabu_state_init(void)
{
    if (s_lock) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }
    memset(&s_np, 0, sizeof(s_np));
    s_switching = false;
    return ESP_OK;
}

void kabu_state_get_nowplaying(kabu_nowplaying_t *out)
{
    if (!out) {
        return;
    }
    if (!s_lock) {
        memset(out, 0, sizeof(*out));
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_np;
    xSemaphoreGive(s_lock);
}

void kabu_state_set_playback(kabu_mode_t source, bool active, bool playing,
                             const char *codec, uint32_t sample_rate_hz,
                             const char *client_name)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_np.source = source;
    s_np.active = active;
    s_np.playing = playing;
    if (codec) {
        safe_copy(s_np.codec, sizeof(s_np.codec), codec);
    }
    if (sample_rate_hz > 0) {
        s_np.sample_rate_hz = sample_rate_hz;
    }
    if (client_name) {
        safe_copy(s_np.client_name, sizeof(s_np.client_name), client_name);
    }
    s_np.updated_us = esp_timer_get_time();
    xSemaphoreGive(s_lock);
}

void kabu_state_set_metadata(const char *title, const char *artist, const char *album,
                             uint32_t duration_ms)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (title) {
        safe_copy(s_np.title, sizeof(s_np.title), title);
    }
    if (artist) {
        safe_copy(s_np.artist, sizeof(s_np.artist), artist);
    }
    if (album) {
        safe_copy(s_np.album, sizeof(s_np.album), album);
    }
    if (duration_ms > 0) {
        s_np.duration_ms = duration_ms;
    }
    s_np.updated_us = esp_timer_get_time();
    xSemaphoreGive(s_lock);
}

void kabu_state_set_position(uint32_t position_ms)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_np.position_ms = position_ms;
    s_np.updated_us = esp_timer_get_time();
    xSemaphoreGive(s_lock);
}

void kabu_state_clear_playback(void)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(&s_np, 0, sizeof(s_np));
    xSemaphoreGive(s_lock);
}

void kabu_state_set_switching(bool switching)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_switching = switching;
    xSemaphoreGive(s_lock);
}

bool kabu_state_is_switching(void)
{
    if (!s_lock) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool v = s_switching;
    xSemaphoreGive(s_lock);
    return v;
}
