#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *key;
    const char *value;
} kabu_mp_mdns_txt_t;

typedef struct {
    const char *device_name;
    uint8_t initial_volume_percent;
    uint32_t local_ip_be;
    uint8_t mac[6];

    /* Unified audio output hooks (main -> kabu_audio_out) */
    size_t (*audio_push_s16)(const int16_t *stereo_frames, size_t frame_count);
    esp_err_t (*audio_set_rate)(uint32_t sample_rate_hz);
    void (*audio_set_volume)(uint8_t percent);
    void (*audio_set_mute)(bool muted);
    void (*audio_flush)(void);

    /* Single-owner mDNS hooks (main -> kabu_mdns) */
    esp_err_t (*mdns_add)(const char *instance, const char *service_type,
                          const char *proto, uint16_t port,
                          const kabu_mp_mdns_txt_t *txt, size_t num_txt);
    esp_err_t (*mdns_remove)(const char *service_type, const char *proto);

    /* State & metadata callbacks (main -> kabu_state / kabu_led / kabu_cfg) */
    void (*on_volume_changed)(uint8_t percent, bool persist);
    void (*on_playback_state)(bool connected, bool playing, const char *codec, uint32_t rate_hz);
    void (*on_metadata)(const char *title, const char *artist, const char *album,
                        uint32_t duration_ms, uint32_t position_ms);
} kabu_miplay_config_t;

esp_err_t kabu_miplay_start(const kabu_miplay_config_t *cfg);
void kabu_miplay_stop(void);
bool kabu_miplay_is_running(void);

void kabu_miplay_update_name(const char *device_name);
void kabu_miplay_set_volume_percent(uint8_t percent);

#ifdef __cplusplus
}
#endif
