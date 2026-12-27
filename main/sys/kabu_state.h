#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "sys/kabu_cfg_model.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool active;
    bool playing;
    kabu_mode_t source;
    char title[128];
    char artist[128];
    char album[128];
    char client_name[64];
    char codec[24];
    uint32_t sample_rate_hz;
    uint32_t duration_ms;
    uint32_t position_ms;
    int64_t updated_us;
} kabu_nowplaying_t;

esp_err_t kabu_state_init(void);

void kabu_state_get_nowplaying(kabu_nowplaying_t *out);
void kabu_state_set_playback(kabu_mode_t source, bool active, bool playing,
                             const char *codec, uint32_t sample_rate_hz,
                             const char *client_name);
void kabu_state_set_metadata(const char *title, const char *artist, const char *album,
                             uint32_t duration_ms);
void kabu_state_set_position(uint32_t position_ms);
void kabu_state_clear_playback(void);

void kabu_state_set_switching(bool switching);
bool kabu_state_is_switching(void);

#ifdef __cplusplus
}
#endif
