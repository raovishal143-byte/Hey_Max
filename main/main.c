#include <math.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_err.h"
#include "esp_log.h"

#define PIN_BCLK GPIO_NUM_3
#define PIN_LRCK GPIO_NUM_4
#define PIN_DOUT GPIO_NUM_2
#define LED_1 GPIO_NUM_8
#define LED_2 GPIO_NUM_7
#define LED_3 GPIO_NUM_6
#define SAMPLE_RATE 16000
#define PI_F 3.14159265358979323846f

static const char *TAG = "HEY_MAX";
static i2s_chan_handle_t tx_chan;

static void leds(bool a, bool b, bool c) {
    gpio_set_level(LED_1, a);
    gpio_set_level(LED_2, b);
    gpio_set_level(LED_3, c);
}

static void init_leds(void) {
    const gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << LED_1) | (1ULL << LED_2) | (1ULL << LED_3),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
    leds(false, false, false);
}

static void init_audio(void) {
    const i2s_chan_config_t channel_cfg =
        I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    ESP_ERROR_CHECK(i2s_new_channel(&channel_cfg, NULL, &tx_chan));

    const i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
            I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = PIN_BCLK,
            .ws = PIN_LRCK,
            .dout = PIN_DOUT,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false }
        }
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx_chan, &config));
    ESP_ERROR_CHECK(i2s_channel_enable(tx_chan));
    ESP_LOGI(TAG, "I2S ready: BCLK=3 LRC=4 DIN=2");
}

static void tone(uint32_t duration_ms, uint16_t frequency) {
    int16_t buffer[512 * 2];
    const uint32_t total_frames = SAMPLE_RATE * duration_ms / 1000;
    uint32_t sent_frames = 0;
    float phase = 0.0f;
    const float step = 2.0f * PI_F * frequency / SAMPLE_RATE;

    while (sent_frames < total_frames) {
        size_t frames = total_frames - sent_frames;
        if (frames > 512) frames = 512;
        for (size_t i = 0; i < frames; ++i) {
            int16_t sample = (int16_t)(sinf(phase) * 9000.0f);
            buffer[2 * i] = sample;
            buffer[2 * i + 1] = sample;
            phase += step;
            if (phase >= 2.0f * PI_F) phase -= 2.0f * PI_F;
        }
        size_t written = 0;
        ESP_ERROR_CHECK(i2s_channel_write(tx_chan, buffer,
            frames * 2 * sizeof(int16_t), &written, portMAX_DELAY));
        sent_frames += written / (2 * sizeof(int16_t));
    }
}

static void led_test(void) {
    ESP_LOGI(TAG, "LED test GPIO 8, 7, 6");
    leds(true, false, false); vTaskDelay(pdMS_TO_TICKS(700));
    leds(false, true, false); vTaskDelay(pdMS_TO_TICKS(700));
    leds(false, false, true); vTaskDelay(pdMS_TO_TICKS(700));
    leds(true, true, true); vTaskDelay(pdMS_TO_TICKS(1000));
    leds(false, false, false);
}

void app_main(void) {
    ESP_LOGI(TAG, "Hey Max diagnostics starting");
    init_leds();
    init_audio();
    while (1) {
        led_test();
        ESP_LOGI(TAG, "Playing 440 Hz test tone");
        leds(true, true, true);
        tone(1500, 440);
        leds(false, false, false);
        vTaskDelay(pdMS_TO_TICKS(1000));

        ESP_LOGI(TAG, "Playing 660 Hz test tone");
        leds(true, false, true);
        tone(1500, 660);
        leds(false, false, false);
        vTaskDelay(pdMS_TO_TICKS(1500));
    }
}
