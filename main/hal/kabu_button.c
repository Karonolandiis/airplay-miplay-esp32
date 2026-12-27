#include "kabu_button.h"

#include "board.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "kabu_btn";

static kabu_button_cb_t s_cb;
static kabu_button_sm_t s_sm;
static int s_idle_level = 1;

int kabu_button_read_raw_level(void)
{
    return gpio_get_level((gpio_num_t)KABU_BUTTON);
}

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

static void button_task(void *arg)
{
    (void)arg;
    int last_raw_level = kabu_button_read_raw_level();
    while (1) {
        int raw_level = kabu_button_read_raw_level();
        if (raw_level != last_raw_level) {
            ESP_LOGI(TAG, "GPIO%d raw edge: %d -> %d", KABU_BUTTON, last_raw_level, raw_level);
            last_raw_level = raw_level;
        }
        bool pressed = (raw_level != s_idle_level);
        kabu_button_event_t ev = kabu_button_sm_update(&s_sm, pressed, now_ms());
        if (ev != KABU_BTN_EVENT_NONE && s_cb) {
            s_cb(ev);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

esp_err_t kabu_button_init(kabu_button_cb_t cb)
{
    s_cb = cb;
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << KABU_BUTTON,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&cfg), TAG, "gpio_config failed");

    s_idle_level = kabu_button_read_raw_level();
    kabu_button_sm_init(&s_sm, false, now_ms());
    ESP_LOGI(TAG, "Button ready on GPIO%d (boot idle raw level=%d; active=%d)",
             KABU_BUTTON, s_idle_level, !s_idle_level);

    BaseType_t rc = xTaskCreatePinnedToCore(button_task, "kabu_btn", 3072, NULL, 6, NULL, 0);
    ESP_RETURN_ON_FALSE(rc == pdPASS, ESP_ERR_NO_MEM, TAG, "button task create failed");
    return ESP_OK;
}
