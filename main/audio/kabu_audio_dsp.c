#include "audio/kabu_audio_dsp.h"

#include <math.h>

#define KABU_VOL_MIN_DB (-60.0f)
#define KABU_RAMP_MS    10.0f

float kabu_volume_percent_to_gain(int percent)
{
    if (percent <= 0) {
        return 0.0f;
    }
    if (percent >= 100) {
        return 1.0f;
    }
    /* Map 1..100% smoothly across -60 dB .. 0 dB. */
    float norm = (float)percent / 100.0f;
    float db = KABU_VOL_MIN_DB * (1.0f - norm);
    return powf(10.0f, db / 20.0f);
}

static void refresh_target(kabu_audio_dsp_t *dsp)
{
    dsp->target_gain = dsp->muted ? 0.0f : kabu_volume_percent_to_gain(dsp->volume_percent);
}

void kabu_audio_dsp_set_rate(kabu_audio_dsp_t *dsp, uint32_t sample_rate_hz)
{
    if (!dsp) {
        return;
    }
    if (sample_rate_hz < 8000) {
        sample_rate_hz = 48000;
    }
    float ramp_frames = (float)sample_rate_hz * (KABU_RAMP_MS / 1000.0f);
    dsp->ramp_step = (ramp_frames >= 1.0f) ? (1.0f / ramp_frames) : 1.0f;
    kabu_eq_svf_set_rate(&dsp->eq, sample_rate_hz);
}

void kabu_audio_dsp_init(kabu_audio_dsp_t *dsp, uint32_t sample_rate_hz)
{
    if (!dsp) {
        return;
    }
    dsp->current_gain = 0.0f;
    dsp->target_gain = 0.0f;
    dsp->channel_mode = KABU_CHANNEL_STEREO;
    dsp->muted = true; /* Safe boot default: always muted until explicitly enabled. */
    dsp->volume_percent = 25;
    kabu_eq_svf_init(&dsp->eq, sample_rate_hz);
    kabu_audio_dsp_set_rate(dsp, sample_rate_hz);
}

void kabu_audio_dsp_set_volume(kabu_audio_dsp_t *dsp, int percent)
{
    if (!dsp) {
        return;
    }
    if (percent < 0) {
        percent = 0;
    } else if (percent > 100) {
        percent = 100;
    }
    dsp->volume_percent = percent;
    refresh_target(dsp);
}

void kabu_audio_dsp_set_mute(kabu_audio_dsp_t *dsp, bool muted)
{
    if (!dsp) {
        return;
    }
    dsp->muted = muted;
    refresh_target(dsp);
}

void kabu_audio_dsp_set_channel_mode(kabu_audio_dsp_t *dsp, kabu_channel_mode_t mode)
{
    if (!dsp) {
        return;
    }
    if (mode < KABU_CHANNEL_STEREO || mode > KABU_CHANNEL_RIGHT_ONLY) {
        mode = KABU_CHANNEL_STEREO;
    }
    dsp->channel_mode = mode;
}

void kabu_audio_dsp_set_eq(kabu_audio_dsp_t *dsp, bool enabled, const float gains_db[KABU_SVF_BANDS])
{
    if (!dsp) {
        return;
    }
    kabu_eq_svf_update(&dsp->eq, enabled, gains_db);
}

static inline int32_t float_to_s32(float v)
{
    if (v >= 1.0f) {
        return 2147483520; /* Largest exact float32 value below INT32_MAX */
    }
    if (v <= -1.0f) {
        return -2147483647 - 1;
    }
    return (int32_t)(v * 2147483520.0f);
}

void kabu_audio_dsp_process_s16_to_s32(kabu_audio_dsp_t *dsp,
                                       const int16_t *in_stereo,
                                       int32_t *out_stereo,
                                       size_t frame_count)
{
    if (!dsp || !in_stereo || !out_stereo || frame_count == 0) {
        return;
    }
    const float inv_s16 = 1.0f / 32768.0f;
    float g = dsp->current_gain;
    const float target = dsp->target_gain;
    const float step = dsp->ramp_step;
    const kabu_channel_mode_t mode = dsp->channel_mode;

    for (size_t i = 0; i < frame_count; i++) {
        if (g < target) {
            g += step;
            if (g > target) {
                g = target;
            }
        } else if (g > target) {
            g -= step;
            if (g < target) {
                g = target;
            }
        }

        float l = (float)in_stereo[i * 2] * inv_s16;
        float r = (float)in_stereo[i * 2 + 1] * inv_s16;

        /* 10-band trapezoidal SVF EQ + automatic headroom + soft limiter in float32 domain. */
        kabu_eq_svf_process_sample(&dsp->eq, &l, &r);

        float ol = l;
        float or_ = r;

        switch (mode) {
        case KABU_CHANNEL_MONO:
            ol = or_ = 0.5f * (l + r);
            break;
        case KABU_CHANNEL_SWAP:
            ol = r;
            or_ = l;
            break;
        case KABU_CHANNEL_LEFT_ONLY:
            or_ = l;
            break;
        case KABU_CHANNEL_RIGHT_ONLY:
            ol = r;
            break;
        case KABU_CHANNEL_STEREO:
        default:
            break;
        }

        out_stereo[i * 2] = float_to_s32(ol * g);
        out_stereo[i * 2 + 1] = float_to_s32(or_ * g);
    }

    dsp->current_gain = g;
}

bool kabu_audio_dsp_is_settled(const kabu_audio_dsp_t *dsp)
{
    if (!dsp) {
        return true;
    }
    return fabsf(dsp->current_gain - dsp->target_gain) <= 1e-6f;
}
