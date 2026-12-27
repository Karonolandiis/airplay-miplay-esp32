#include "kabu_led.h"

#include <string.h>

#include "board.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "kabu_led";

#define LED_RMT_RES_HZ 10000000U /* 10 MHz = 100 ns/tick */

static rmt_channel_handle_t s_rmt_chan;
static rmt_encoder_handle_t s_bytes_enc;
static SemaphoreHandle_t s_lock;
static uint8_t s_rgb[KABU_LED_COUNT][3]; /* Stored as R, G, B */
static volatile uint8_t s_brightness = 30;
static volatile kabu_led_state_t s_state = KABU_LED_STATE_MANUAL;

static void render_state_frame(kabu_led_state_t st, uint32_t tick)
{
    /* Triangle breathing curve 35..255 over ~2.4 s (48 ticks @ 50 ms) */
    uint32_t ph = tick % 48U;
    uint32_t tri = (ph < 24U) ? ph : (48U - ph);
    uint8_t breath = (uint8_t)(40U + (tri * 215U) / 24U);
    bool fast_on = ((tick / 4U) & 1U) == 0;
    bool alt = ((tick / 3U) & 1U) == 0;

    switch (st) {
    case KABU_LED_STATE_BOOT:
        s_rgb[0][0] = 0;   s_rgb[0][1] = 64;  s_rgb[0][2] = 255;
        s_rgb[1][0] = 0;   s_rgb[1][1] = 0;   s_rgb[1][2] = 0;
        break;
    case KABU_LED_STATE_AP_PORTAL: /* Amber blink */
        s_rgb[0][0] = fast_on ? 255 : 0; s_rgb[0][1] = fast_on ? 140 : 0; s_rgb[0][2] = 0;
        s_rgb[1][0] = fast_on ? 255 : 0; s_rgb[1][1] = fast_on ? 140 : 0; s_rgb[1][2] = 0;
        break;
    case KABU_LED_STATE_WIFI_CONNECTING: /* White breathing */
        s_rgb[0][0] = breath; s_rgb[0][1] = breath; s_rgb[0][2] = breath;
        s_rgb[1][0] = breath; s_rgb[1][1] = breath; s_rgb[1][2] = breath;
        break;
    case KABU_LED_STATE_AIRPLAY_IDLE: /* Cyan steady */
        s_rgb[0][0] = 0; s_rgb[0][1] = 180; s_rgb[0][2] = 255;
        s_rgb[1][0] = 0; s_rgb[1][1] = 180; s_rgb[1][2] = 255;
        break;
    case KABU_LED_STATE_AIRPLAY_PLAYING: /* Cyan gentle breath */
        s_rgb[0][0] = 0; s_rgb[0][1] = (uint8_t)((breath * 180U) / 255U); s_rgb[0][2] = breath;
        s_rgb[1][0] = 0; s_rgb[1][1] = (uint8_t)((breath * 180U) / 255U); s_rgb[1][2] = breath;
        break;
    case KABU_LED_STATE_MIPLAY_IDLE: /* Xiaomi Orange steady */
        s_rgb[0][0] = 255; s_rgb[0][1] = 96; s_rgb[0][2] = 0;
        s_rgb[1][0] = 255; s_rgb[1][1] = 96; s_rgb[1][2] = 0;
        break;
    case KABU_LED_STATE_MIPLAY_PLAYING: /* Xiaomi Orange gentle breath */
        s_rgb[0][0] = breath; s_rgb[0][1] = (uint8_t)((breath * 96U) / 255U); s_rgb[0][2] = 0;
        s_rgb[1][0] = breath; s_rgb[1][1] = (uint8_t)((breath * 96U) / 255U); s_rgb[1][2] = 0;
        break;
    case KABU_LED_STATE_SWITCHING: /* Alternating white/purple */
        s_rgb[0][0] = alt ? 200 : 80;  s_rgb[0][1] = alt ? 200 : 0; s_rgb[0][2] = 255;
        s_rgb[1][0] = alt ? 80  : 200; s_rgb[1][1] = alt ? 0 : 200; s_rgb[1][2] = 255;
        break;
    case KABU_LED_STATE_ERROR: /* Red flash */
        s_rgb[0][0] = fast_on ? 255 : 0; s_rgb[0][1] = 0; s_rgb[0][2] = 0;
        s_rgb[1][0] = fast_on ? 255 : 0; s_rgb[1][1] = 0; s_rgb[1][2] = 0;
        break;
    default:
        return;
    }
}

static void led_anim_task(void *arg)
{
    (void)arg;
    uint32_t tick = 0;
    while (1) {
        kabu_led_state_t st = s_state;
        if (st != KABU_LED_STATE_MANUAL) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            render_state_frame(st, tick);
            xSemaphoreGive(s_lock);
            kabu_led_refresh();
            tick++;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

esp_err_t kabu_led_init(void)
{
    if (s_rmt_chan) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_NO_MEM, TAG, "mutex failed");

    rmt_tx_channel_config_t tx_cfg = {
        .gpio_num = (gpio_num_t)KABU_RGB,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = LED_RMT_RES_HZ,
        .mem_block_symbols = 64,
        .trans_queue_depth = 4,
    };
    ESP_RETURN_ON_ERROR(rmt_new_tx_channel(&tx_cfg, &s_rmt_chan), TAG, "rmt_new_tx_channel failed");

    rmt_bytes_encoder_config_t enc_cfg = {
        .bit0 = { .duration0 = 3, .level0 = 1, .duration1 = 9, .level1 = 0 },
        .bit1 = { .duration0 = 9, .level0 = 1, .duration1 = 3, .level1 = 0 },
        .flags = { .msb_first = 1 },
    };
    ESP_RETURN_ON_ERROR(rmt_new_bytes_encoder(&enc_cfg, &s_bytes_enc), TAG,
                        "rmt_new_bytes_encoder failed");
    ESP_RETURN_ON_ERROR(rmt_enable(s_rmt_chan), TAG, "rmt_enable failed");

    memset(s_rgb, 0, sizeof(s_rgb));
    ESP_RETURN_ON_ERROR(kabu_led_refresh(), TAG, "initial LED clear failed");

    xTaskCreatePinnedToCore(led_anim_task, "kabu_led", 2560, NULL, 2, NULL, 0);

    ESP_LOGI(TAG, "RGB RMT ready (GPIO%d, %d LEDs, brightness=%u%%)",
             KABU_RGB, KABU_LED_COUNT, s_brightness);
    return ESP_OK;
}

void kabu_led_set_brightness(uint8_t percent)
{
    s_brightness = (percent > 100) ? 100 : percent;
}

uint8_t kabu_led_get_brightness(void)
{
    return s_brightness;
}

void kabu_led_set_state(kabu_led_state_t state)
{
    s_state = state;
}

kabu_led_state_t kabu_led_get_state(void)
{
    return s_state;
}

esp_err_t kabu_led_set_pixel(int index, uint8_t r, uint8_t g, uint8_t b)
{
    if (index < 0 || index >= KABU_LED_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_rgb[index][0] = r;
    s_rgb[index][1] = g;
    s_rgb[index][2] = b;
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

esp_err_t kabu_led_set_all(uint8_t r, uint8_t g, uint8_t b)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < KABU_LED_COUNT; i++) {
        s_rgb[i][0] = r;
        s_rgb[i][1] = g;
        s_rgb[i][2] = b;
    }
    xSemaphoreGive(s_lock);
    return kabu_led_refresh();
}

esp_err_t kabu_led_refresh(void)
{
    if (!s_rmt_chan || !s_bytes_enc || !s_lock) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t wire[KABU_LED_COUNT * 3];
    uint8_t br = s_brightness;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < KABU_LED_COUNT; i++) {
        uint8_t r = (uint8_t)(((uint16_t)s_rgb[i][0] * br) / 100U);
        uint8_t g = (uint8_t)(((uint16_t)s_rgb[i][1] * br) / 100U);
        uint8_t b = (uint8_t)(((uint16_t)s_rgb[i][2] * br) / 100U);
        /* Standard WS2812B wire order: GRB. */
        wire[i * 3 + 0] = g;
        wire[i * 3 + 1] = r;
        wire[i * 3 + 2] = b;
    }
    rmt_transmit_config_t tx_cfg = { .loop_count = 0 };
    esp_err_t err = rmt_transmit(s_rmt_chan, s_bytes_enc, wire, sizeof(wire), &tx_cfg);
    if (err == ESP_OK) {
        err = rmt_tx_wait_all_done(s_rmt_chan, 100);
    }
    xSemaphoreGive(s_lock);
    if (err == ESP_OK) {
        esp_rom_delay_us(80);
    }
    return err;
}

void kabu_led_run_selftest(void)
{
    kabu_led_state_t prev = s_state;
    s_state = KABU_LED_STATE_MANUAL;
    vTaskDelay(pdMS_TO_TICKS(60));

    ESP_LOGI(TAG, "[SELFTEST] LED0+LED1 RED (confirm GRB order)");
    kabu_led_set_all(255, 0, 0);
    vTaskDelay(pdMS_TO_TICKS(700));

    ESP_LOGI(TAG, "[SELFTEST] LED0+LED1 GREEN");
    kabu_led_set_all(0, 255, 0);
    vTaskDelay(pdMS_TO_TICKS(700));

    ESP_LOGI(TAG, "[SELFTEST] LED0+LED1 BLUE");
    kabu_led_set_all(0, 0, 255);
    vTaskDelay(pdMS_TO_TICKS(700));

    ESP_LOGI(TAG, "[SELFTEST] LED0=CYAN, LED1=AMBER (confirm 2 individual LEDs)");
    kabu_led_set_pixel(0, 0, 255, 255);
    kabu_led_set_pixel(1, 255, 128, 0);
    kabu_led_refresh();
    vTaskDelay(pdMS_TO_TICKS(1000));

    kabu_led_set_all(0, 0, 0);
    s_state = prev;
    ESP_LOGI(TAG, "[SELFTEST] LED restored");
}
