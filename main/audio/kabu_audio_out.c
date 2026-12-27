#include "kabu_audio_out.h"

#include <math.h>
#include <string.h>

#include "board.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kabu_pcm_ring.h"

static const char *TAG = "kabu_audio";

#define AUDIO_DMA_DESC_NUM   8
#define AUDIO_DMA_FRAME_NUM  256
#define AUDIO_CHUNK_FRAMES   256
#define AUDIO_RING_BYTES     (128U * 1024U) /* 128 KiB PSRAM ring (~0.68s @48k/16bit/2ch) */
#define AUDIO_PREROLL_BYTES  (12U * 1024U)  /* ~64 ms @48k/16bit/2ch jitter absorption for MiPlay */
#define AUDIO_TASK_STACK     4096           /* Internal SRAM stack */
#define AUDIO_TASK_PRIO      18
#define AUDIO_CORE           1

static i2s_chan_handle_t s_tx_chan;
static SemaphoreHandle_t s_ctrl_lock;
static kabu_audio_dsp_t s_dsp;
static kabu_pcm_ring_t s_ring;
static uint8_t *s_ring_mem;

static volatile uint32_t s_cur_rate = KABU_SAMPLE_RATE_HZ;
static volatile uint32_t s_req_rate = 0;
static volatile bool s_rate_done = true;
static volatile bool s_flush_req = false;
static volatile bool s_ring_primed = false;
static volatile uint32_t s_ring_underruns = 0;

static kabu_audio_pull_fn_t s_pull_fn;
static void *s_pull_ctx;

/* Static DMA-stage buffers (small, internal SRAM for fast Core 1 access). */
static int16_t s_in_s16[AUDIO_CHUNK_FRAMES * 2];
static int32_t s_out_s32[AUDIO_CHUNK_FRAMES * 2];
static int32_t s_silence_s32[AUDIO_CHUNK_FRAMES * 2];

static void write_silence_blocks(int blocks)
{
    size_t written = 0;
    for (int i = 0; i < blocks; i++) {
        i2s_channel_write(s_tx_chan, s_silence_s32, sizeof(s_silence_s32),
                          &written, pdMS_TO_TICKS(100));
    }
}

static void apply_rate_change_on_writer(uint32_t new_rate)
{
    bool prev_muted = s_dsp.muted;
    /* 1. Soft ramp down to zero to avoid DC step pop. */
    kabu_audio_dsp_set_mute(&s_dsp, true);
    for (int i = 0; i < 6 && !kabu_audio_dsp_is_settled(&s_dsp); i++) {
        memset(s_in_s16, 0, sizeof(s_in_s16));
        kabu_audio_dsp_process_s16_to_s32(&s_dsp, s_in_s16, s_out_s32, AUDIO_CHUNK_FRAMES);
        size_t written = 0;
        i2s_channel_write(s_tx_chan, s_out_s32, sizeof(s_out_s32), &written, pdMS_TO_TICKS(100));
    }
    /* 2. Push silence through DMA before stopping BCLK (PCM5102A internal PLL). */
    write_silence_blocks(3);

    /* 3. Disable -> reconfigure clock -> enable. */
    esp_err_t err = i2s_channel_disable(s_tx_chan);
    if (err == ESP_OK) {
        i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(new_rate);
        err = i2s_channel_reconfig_std_clock(s_tx_chan, &clk_cfg);
        if (err == ESP_OK) {
            s_cur_rate = new_rate;
            kabu_audio_dsp_set_rate(&s_dsp, new_rate);
            ESP_LOGI(TAG, "I2S sample rate switched to %lu Hz", (unsigned long)new_rate);
        } else {
            ESP_LOGE(TAG, "i2s_channel_reconfig_std_clock(%lu) failed: %s",
                     (unsigned long)new_rate, esp_err_to_name(err));
        }
        esp_err_t en_err = i2s_channel_enable(s_tx_chan);
        if (en_err != ESP_OK) {
            ESP_LOGE(TAG, "i2s_channel_enable failed: %s", esp_err_to_name(en_err));
        }
    } else {
        ESP_LOGE(TAG, "i2s_channel_disable failed: %s", esp_err_to_name(err));
    }

    /* 4. Hold silence briefly while PCM5102A PLL re-locks, then restore mute state. */
    write_silence_blocks(4);
    kabu_audio_dsp_set_mute(&s_dsp, prev_muted);
}

static void audio_writer_task(void *arg)
{
    (void)arg;
    size_t written = 0;

    while (1) {
        uint32_t req = __atomic_exchange_n(&s_req_rate, 0, __ATOMIC_ACQ_REL);
        if (req != 0) {
            if (req != s_cur_rate) {
                apply_rate_change_on_writer(req);
            }
            __atomic_store_n(&s_rate_done, true, __ATOMIC_RELEASE);
        }

        if (__atomic_exchange_n(&s_flush_req, false, __ATOMIC_ACQ_REL)) {
            kabu_pcm_ring_reset(&s_ring);
            s_ring_primed = false;
            kabu_eq_svf_reset_state(&s_dsp.eq);
        }

        size_t frames = 0;
        kabu_audio_pull_fn_t pull = s_pull_fn;
        void *ctx = s_pull_ctx;
        if (pull) {
            frames = pull(s_in_s16, AUDIO_CHUNK_FRAMES, ctx);
        } else {
            size_t avail = kabu_pcm_ring_used(&s_ring);
            if (!s_ring_primed) {
                if (avail >= AUDIO_PREROLL_BYTES) {
                    s_ring_primed = true;
                }
            }
            if (s_ring_primed) {
                size_t want_bytes = AUDIO_CHUNK_FRAMES * 2 * sizeof(int16_t);
                size_t got = kabu_pcm_ring_read(&s_ring, s_in_s16, want_bytes);
                frames = got / (2 * sizeof(int16_t));
                if (got == 0) {
                    s_ring_primed = false;
                    s_ring_underruns++;
                }
            }
        }

        if (frames < AUDIO_CHUNK_FRAMES) {
            memset(s_in_s16 + frames * 2, 0,
                   (AUDIO_CHUNK_FRAMES - frames) * 2 * sizeof(int16_t));
        }

        kabu_audio_dsp_process_s16_to_s32(&s_dsp, s_in_s16, s_out_s32, AUDIO_CHUNK_FRAMES);
        i2s_channel_write(s_tx_chan, s_out_s32, sizeof(s_out_s32), &written, pdMS_TO_TICKS(100));
    }
}

esp_err_t kabu_audio_out_init(uint32_t initial_rate_hz)
{
    if (s_tx_chan) {
        return ESP_OK;
    }
    if (initial_rate_hz == 0) {
        initial_rate_hz = KABU_SAMPLE_RATE_HZ;
    }

    s_ctrl_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_ctrl_lock != NULL, ESP_ERR_NO_MEM, TAG, "mutex alloc failed");

    s_ring_mem = heap_caps_calloc(1, AUDIO_RING_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(s_ring_mem != NULL, ESP_ERR_NO_MEM, TAG, "PSRAM ring alloc failed");
    kabu_pcm_ring_init(&s_ring, s_ring_mem, AUDIO_RING_BYTES);

    kabu_audio_dsp_init(&s_dsp, initial_rate_hz);
    s_cur_rate = initial_rate_hz;

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = AUDIO_DMA_DESC_NUM;
    chan_cfg.dma_frame_num = AUDIO_DMA_FRAME_NUM;
    chan_cfg.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &s_tx_chan, NULL), TAG, "i2s_new_channel failed");

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(initial_rate_hz),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = (gpio_num_t)KABU_I2S_BCLK,
            .ws = (gpio_num_t)KABU_I2S_WS,
            .dout = (gpio_num_t)KABU_I2S_DOUT,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_tx_chan, &std_cfg), TAG,
                        "i2s_channel_init_std_mode failed");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_tx_chan), TAG, "i2s_channel_enable failed");

    BaseType_t rc = xTaskCreatePinnedToCore(audio_writer_task, "kabu_audio_out",
                                            AUDIO_TASK_STACK, NULL,
                                            AUDIO_TASK_PRIO, NULL, AUDIO_CORE);
    ESP_RETURN_ON_FALSE(rc == pdPASS, ESP_ERR_NO_MEM, TAG, "audio task create failed");

    ESP_LOGI(TAG, "PCM5102A I2S ready (32-bit, %lu Hz, BCLK=%d WS=%d DOUT=%d, muted=true)",
             (unsigned long)initial_rate_hz, KABU_I2S_BCLK, KABU_I2S_WS, KABU_I2S_DOUT);
    return ESP_OK;
}

size_t kabu_audio_out_push_s16(const int16_t *stereo_frames, size_t frame_count)
{
    if (!stereo_frames || frame_count == 0) {
        return 0;
    }
    size_t written = kabu_pcm_ring_write(&s_ring, stereo_frames, frame_count * 2 * sizeof(int16_t));
    return written / (2 * sizeof(int16_t));
}

void kabu_audio_out_set_pull_source(kabu_audio_pull_fn_t fn, void *ctx)
{
    xSemaphoreTake(s_ctrl_lock, portMAX_DELAY);
    s_pull_ctx = ctx;
    s_pull_fn = fn;
    xSemaphoreGive(s_ctrl_lock);
}

esp_err_t kabu_audio_out_set_rate(uint32_t sample_rate_hz)
{
    if (sample_rate_hz != 44100 && sample_rate_hz != 48000) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_ctrl_lock, portMAX_DELAY);
    if (sample_rate_hz == s_cur_rate) {
        xSemaphoreGive(s_ctrl_lock);
        return ESP_OK;
    }
    __atomic_store_n(&s_rate_done, false, __ATOMIC_RELEASE);
    __atomic_store_n(&s_req_rate, sample_rate_hz, __ATOMIC_RELEASE);
    for (int i = 0; i < 200 && !__atomic_load_n(&s_rate_done, __ATOMIC_ACQUIRE); i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    esp_err_t res = (s_cur_rate == sample_rate_hz) ? ESP_OK : ESP_ERR_TIMEOUT;
    xSemaphoreGive(s_ctrl_lock);
    return res;
}

uint32_t kabu_audio_out_get_rate(void)
{
    return s_cur_rate;
}

void kabu_audio_out_set_volume(int percent)
{
    kabu_audio_dsp_set_volume(&s_dsp, percent);
}

int kabu_audio_out_get_volume(void)
{
    return s_dsp.volume_percent;
}

void kabu_audio_out_set_mute(bool muted)
{
    kabu_audio_dsp_set_mute(&s_dsp, muted);
}

bool kabu_audio_out_is_muted(void)
{
    return s_dsp.muted;
}

void kabu_audio_out_set_channel_mode(kabu_channel_mode_t mode)
{
    kabu_audio_dsp_set_channel_mode(&s_dsp, mode);
}

void kabu_audio_out_set_eq(bool enabled, const float gains_db[KABU_SVF_BANDS])
{
    kabu_audio_dsp_set_eq(&s_dsp, enabled, gains_db);
}

void kabu_audio_out_flush_ring(void)
{
    __atomic_store_n(&s_flush_req, true, __ATOMIC_RELEASE);
}

void kabu_audio_out_get_stats(kabu_audio_stats_t *out)
{
    if (!out) return;
    out->ring_used_bytes = (uint32_t)kabu_pcm_ring_used(&s_ring);
    out->ring_capacity_bytes = AUDIO_RING_BYTES;
    out->ring_underruns = s_ring_underruns;
    out->eq_active_bands = kabu_eq_svf_get_active_bands(&s_dsp.eq);
    out->ring_primed = s_ring_primed;
}

/* ── Safe -30 dBFS Sine Generator for R2/R3 Bring-Up ── */
typedef struct {
    float phase;
    float phase_inc;
    bool left_en;
    bool right_en;
    float amp;
} tone_ctx_t;

static size_t tone_pull_cb(int16_t *out, size_t max_frames, void *ctx)
{
    tone_ctx_t *t = (tone_ctx_t *)ctx;
    const float two_pi = 6.28318530718f;
    for (size_t i = 0; i < max_frames; i++) {
        int16_t s = (int16_t)(sinf(t->phase) * t->amp);
        t->phase += t->phase_inc;
        if (t->phase >= two_pi) {
            t->phase -= two_pi;
        }
        out[i * 2] = t->left_en ? s : 0;
        out[i * 2 + 1] = t->right_en ? s : 0;
    }
    return max_frames;
}

esp_err_t kabu_audio_out_run_selftest(void)
{
    /* -30 dBFS amplitude (~0.0316 * 32767 = 1036) on top of current volume (default 25%). */
    static tone_ctx_t tone;
    const float two_pi = 6.28318530718f;
    tone.amp = 1036.0f;
    tone.phase = 0.0f;

    ESP_LOGI(TAG, "[SELFTEST] Step 1/4: 48 kHz LEFT 440 Hz (-30 dBFS, vol=%d%%)",
             kabu_audio_out_get_volume());
    kabu_audio_out_set_rate(48000);
    tone.phase_inc = two_pi * 440.0f / 48000.0f;
    tone.left_en = true;
    tone.right_en = false;
    kabu_audio_out_set_pull_source(tone_pull_cb, &tone);
    kabu_audio_out_set_mute(false);
    vTaskDelay(pdMS_TO_TICKS(1000));

    kabu_audio_out_set_mute(true);
    vTaskDelay(pdMS_TO_TICKS(300));

    ESP_LOGI(TAG, "[SELFTEST] Step 2/4: 48 kHz RIGHT 660 Hz (-30 dBFS)");
    tone.phase = 0.0f;
    tone.phase_inc = two_pi * 660.0f / 48000.0f;
    tone.left_en = false;
    tone.right_en = true;
    kabu_audio_out_set_mute(false);
    vTaskDelay(pdMS_TO_TICKS(1000));

    kabu_audio_out_set_mute(true);
    vTaskDelay(pdMS_TO_TICKS(400));

    ESP_LOGI(TAG, "[SELFTEST] Step 3/4: Switch 48 kHz -> 44.1 kHz (check for pop!) + STEREO 523 Hz");
    esp_err_t err = kabu_audio_out_set_rate(44100);
    if (err == ESP_OK) {
        tone.phase = 0.0f;
        tone.phase_inc = two_pi * 523.25f / 44100.0f;
        tone.left_en = true;
        tone.right_en = true;
        kabu_audio_out_set_mute(false);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    ESP_LOGI(TAG, "[SELFTEST] Step 4/4: Mute & switch 44.1 kHz -> 48 kHz (check for pop!)");
    kabu_audio_out_set_mute(true);
    vTaskDelay(pdMS_TO_TICKS(100));
    kabu_audio_out_set_pull_source(NULL, NULL);
    kabu_audio_out_set_rate(48000);
    ESP_LOGI(TAG, "[SELFTEST] Complete (output muted)");
    return err;
}
