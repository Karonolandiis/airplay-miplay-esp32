#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "kabu_audio_dsp.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Optional pull-mode audio source callback (returns frames filled, 0 = silence). */
typedef size_t (*kabu_audio_pull_fn_t)(int16_t *stereo_out, size_t max_frames, void *ctx);

/* Initialize PCM5102A I2S TX (32-bit stereo, muted by default) and Core 1 output task. */
esp_err_t kabu_audio_out_init(uint32_t initial_rate_hz);

/* Push interleaved 16-bit stereo PCM into PSRAM ring buffer (non-blocking). */
size_t kabu_audio_out_push_s16(const int16_t *stereo_frames, size_t frame_count);

/* Register/clear pull source (takes precedence over ring buffer when non-NULL). */
void kabu_audio_out_set_pull_source(kabu_audio_pull_fn_t fn, void *ctx);

/* Pop-free sample rate switch (fade out -> silence -> disable/reconfig/enable -> fade in). */
esp_err_t kabu_audio_out_set_rate(uint32_t sample_rate_hz);
uint32_t kabu_audio_out_get_rate(void);

void kabu_audio_out_set_volume(int percent);
int kabu_audio_out_get_volume(void);
void kabu_audio_out_set_mute(bool muted);
bool kabu_audio_out_is_muted(void);
void kabu_audio_out_set_channel_mode(kabu_channel_mode_t mode);
void kabu_audio_out_set_eq(bool enabled, const float gains_db[KABU_SVF_BANDS]);
void kabu_audio_out_flush_ring(void);

typedef struct {
    uint32_t ring_used_bytes;
    uint32_t ring_capacity_bytes;
    uint32_t ring_underruns;
    uint8_t eq_active_bands;
    bool ring_primed;
} kabu_audio_stats_t;

void kabu_audio_out_get_stats(kabu_audio_stats_t *out);

/* Low-volume (-30 dBFS) L/R channel + 48k<->44.1k pop-free switch self-test. */
esp_err_t kabu_audio_out_run_selftest(void);

#ifdef __cplusplus
}
#endif
