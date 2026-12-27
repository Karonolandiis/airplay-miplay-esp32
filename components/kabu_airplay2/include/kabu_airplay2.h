#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef size_t (*kabu_ap2_pull_fn_t)(int16_t *stereo_out, size_t max_frames, void *ctx);

typedef struct {
    const char *key;
    const char *value;
} kabu_ap2_mdns_txt_t;

typedef struct {
    const char *device_name;
    uint8_t initial_volume_percent;

    /* Audio output hooks (injected by main -> kabu_audio_out) */
    void (*audio_set_pull)(kabu_ap2_pull_fn_t fn, void *ctx);
    esp_err_t (*audio_set_rate)(uint32_t sample_rate_hz);
    uint32_t (*audio_get_rate)(void);
    void (*audio_set_volume)(uint8_t percent);
    void (*audio_set_mute)(bool muted);
    void (*audio_flush)(void);

    /* mDNS hooks (injected by main -> kabu_mdns) */
    esp_err_t (*mdns_add)(const char *instance, const char *service_type,
                          const char *proto, uint16_t port,
                          const kabu_ap2_mdns_txt_t *txt, size_t num_txt);
    esp_err_t (*mdns_remove)(const char *service_type, const char *proto);

    /* State/metadata hooks (injected by main -> kabu_state / kabu_led / kabu_cfg) */
    void (*on_volume_changed)(uint8_t percent, bool persist);
    void (*on_playback_state)(bool connected, bool playing, const char *codec, uint32_t rate_hz);
    void (*on_metadata)(const char *title, const char *artist, const char *album,
                        uint32_t duration_ms, uint32_t position_ms);
} kabu_airplay2_config_t;

esp_err_t kabu_airplay2_start(const kabu_airplay2_config_t *cfg);
void kabu_airplay2_stop(void);
bool kabu_airplay2_is_running(void);

void kabu_airplay2_update_name(const char *device_name);
void kabu_airplay2_set_volume_percent(uint8_t percent);

#ifdef __cplusplus
}
#endif
