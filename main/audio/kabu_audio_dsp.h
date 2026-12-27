#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "audio/kabu_eq_svf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KABU_CHANNEL_STEREO = 0,
    KABU_CHANNEL_MONO,
    KABU_CHANNEL_SWAP,
    KABU_CHANNEL_LEFT_ONLY,
    KABU_CHANNEL_RIGHT_ONLY,
} kabu_channel_mode_t;

typedef struct {
    float current_gain;
    float target_gain;
    float ramp_step; /* Linear gain step per frame for ~10 ms soft ramp */
    kabu_channel_mode_t channel_mode;
    bool muted;
    int volume_percent;
    kabu_eq_svf_t eq;
} kabu_audio_dsp_t;

/* Convert 0..100% volume to smooth logarithmic linear gain (0.0 .. 1.0, -60 dB floor). */
float kabu_volume_percent_to_gain(int percent);

void kabu_audio_dsp_init(kabu_audio_dsp_t *dsp, uint32_t sample_rate_hz);
void kabu_audio_dsp_set_rate(kabu_audio_dsp_t *dsp, uint32_t sample_rate_hz);
void kabu_audio_dsp_set_volume(kabu_audio_dsp_t *dsp, int percent);
void kabu_audio_dsp_set_mute(kabu_audio_dsp_t *dsp, bool muted);
void kabu_audio_dsp_set_channel_mode(kabu_audio_dsp_t *dsp, kabu_channel_mode_t mode);
void kabu_audio_dsp_set_eq(kabu_audio_dsp_t *dsp, bool enabled, const float gains_db[KABU_SVF_BANDS]);

/* Process interleaved 16-bit stereo frames into 32-bit stereo I2S words (full 32-bit range). */
void kabu_audio_dsp_process_s16_to_s32(kabu_audio_dsp_t *dsp,
                                       const int16_t *in_stereo,
                                       int32_t *out_stereo,
                                       size_t frame_count);

bool kabu_audio_dsp_is_settled(const kabu_audio_dsp_t *dsp);

#ifdef __cplusplus
}
#endif
