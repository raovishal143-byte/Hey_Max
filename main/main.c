#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "freertos/FreeRTOS.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/i2s_std.h"
#include "esp_err.h"
#include "esp_log.h"

#define PIN_BCLK       GPIO_NUM_3
#define PIN_LRCK       GPIO_NUM_4
#define PIN_DOUT       GPIO_NUM_2
#define LED_START      GPIO_NUM_8
#define LED_BREATH_7   GPIO_NUM_7
#define LED_BREATH_6   GPIO_NUM_6
#define LEDC_TIMER     LEDC_TIMER_0
#define LEDC_CHANNEL_7 LEDC_CHANNEL_0
#define LEDC_CHANNEL_6 LEDC_CHANNEL_1
#define LED_MIN_LEVEL  57  /* Gamma-corrected level for about 5% visible duty */
#define LED_MIN_DUTY   13  /* 5% of 8-bit PWM range */
#define LED_MAX_LEVEL  255
#define LED_BREATH_STEP_MS 10
#define LED_BREATH_STEPS 300
#define SAMPLE_RATE    48000
#define FADE_OUT_MS    1800
#define FRAMES_PER_CHUNK 512

/* Raw signed 16-bit little-endian mono PCM, generated at SAMPLE_RATE. */
extern const uint8_t startup_pcm_start[] asm("_binary_startup_pcm_start");
extern const uint8_t startup_pcm_end[]   asm("_binary_startup_pcm_end");

static const char *TAG = "HEY_MAX_AUDIO";
static i2s_chan_handle_t tx_chan = NULL;
static int16_t stereo_buffer[FRAMES_PER_CHUNK * 2];

static bool init_leds(void)
{
    const gpio_config_t output_cfg = {
        .pin_bit_mask = (1ULL << LED_START),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE
    };

    esp_err_t err = gpio_config(&output_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LED GPIO setup failed: %s", esp_err_to_name(err));
        return false;
    }

    gpio_set_level(LED_START, 0);

    const ledc_timer_config_t timer_cfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = LEDC_TIMER,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK
    };
    err = ledc_timer_config(&timer_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Breathing LED timer setup failed: %s", esp_err_to_name(err));
        return false;
    }

    const ledc_channel_config_t channel7_cfg = {
        .gpio_num = LED_BREATH_7,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_7,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER,
        .duty = LED_MIN_DUTY,
        .hpoint = 0
    };
    err = ledc_channel_config(&channel7_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "GPIO7 LEDC setup failed: %s", esp_err_to_name(err));
        return false;
    }

    const ledc_channel_config_t channel6_cfg = {
        .gpio_num = LED_BREATH_6,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_6,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER,
        .duty = LED_MIN_DUTY,
        .hpoint = 0
    };
    err = ledc_channel_config(&channel6_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "GPIO6 LEDC setup failed: %s", esp_err_to_name(err));
        return false;
    }

    ESP_LOGI(TAG, "LEDs ready: GPIO6 and GPIO7 breathe together smoothly, 5-100%%");
    return true;
}

/* Gamma-like curve maps the 5-100% perceived brightness range. */
static uint32_t led_perceptual_duty(int level)
{
    return (uint32_t)(((int64_t)level * level + 254) / 255);
}

static void breathing_led_task(void *arg)
{
    (void)arg;
    int phase = 0;
    int direction = 1;

    while (true) {
        /* Smoothstep easing gives a gentle inhale/exhale with no abrupt turns. */
        const float t = (float)phase / (float)LED_BREATH_STEPS;
        const float eased = t * t * (3.0f - 2.0f * t);
        const int level = LED_MIN_LEVEL +
            (int)((LED_MAX_LEVEL - LED_MIN_LEVEL) * eased + 0.5f);
        const uint32_t duty = led_perceptual_duty(level);

        /* Both LEDs share the exact same brightness curve and phase. */
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6, duty);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6);
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_7, duty);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_7);

        phase += direction;
        if (phase >= LED_BREATH_STEPS) {
            phase = LED_BREATH_STEPS;
            direction = -1;
        } else if (phase <= 0) {
            phase = 0;
            direction = 1;
        }

        vTaskDelay(pdMS_TO_TICKS(LED_BREATH_STEP_MS));
    }
}

static int16_t read_s16_le(const uint8_t *p)
{
    uint16_t value = (uint16_t)p[0] | ((uint16_t)p[1] << 8);
    return (int16_t)value;
}

static bool init_audio(void)
{
    const i2s_chan_config_t channel_cfg =
        I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);

    esp_err_t err = i2s_new_channel(&channel_cfg, &tx_chan, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
        tx_chan = NULL;
        return false;
    }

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
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false
            }
        }
    };

    err = i2s_channel_init_std_mode(tx_chan, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S standard-mode setup failed: %s", esp_err_to_name(err));
        i2s_del_channel(tx_chan);
        tx_chan = NULL;
        return false;
    }

    err = i2s_channel_enable(tx_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S channel enable failed: %s", esp_err_to_name(err));
        i2s_del_channel(tx_chan);
        tx_chan = NULL;
        return false;
    }

    ESP_LOGI(TAG,
        "I2S ready: 48 kHz, 16-bit stereo Philips; BCLK=%d, LRC=%d, DIN=%d",
        PIN_BCLK, PIN_LRCK, PIN_DOUT);
    return true;
}

/*
 * Write every byte in the chunk. A short I2S write must not cause the
 * unwritten tail of an audio chunk to be skipped.
 */
static bool write_all(const void *data, size_t length)
{
    const uint8_t *bytes = (const uint8_t *)data;
    size_t offset = 0;

    while (offset < length) {
        size_t written = 0;
        esp_err_t err = i2s_channel_write(
            tx_chan,
            bytes + offset,
            length - offset,
            &written,
            pdMS_TO_TICKS(1000));

        if (written > 0) {
            if ((written % (2 * sizeof(int16_t))) != 0) {
                ESP_LOGE(TAG, "I2S returned a non-frame-aligned write: %u bytes",
                         (unsigned)written);
                return false;
            }
            offset += written;
        }

        if (err != ESP_OK) {
            ESP_LOGE(TAG, "I2S write failed after %u/%u bytes: %s",
                     (unsigned)offset, (unsigned)length, esp_err_to_name(err));
            return false;
        }

        if (written == 0) {
            ESP_LOGE(TAG, "I2S write made no progress");
            return false;
        }
    }

    return true;
}

static void play_startup_sound_once(void)
{
    const size_t pcm_bytes = (size_t)(startup_pcm_end - startup_pcm_start);
    if (pcm_bytes < 2 || (pcm_bytes % 2) != 0) {
        ESP_LOGE(TAG, "Embedded PCM size is invalid: %u bytes",
                 (unsigned)pcm_bytes);
        return;
    }

    const size_t total_samples = pcm_bytes / sizeof(int16_t);
    const size_t fade_samples =
        ((size_t)SAMPLE_RATE * FADE_OUT_MS) / 1000U;

    ESP_LOGI(TAG, "Startup PCM verified: %u bytes, %u samples, %.2f seconds",
             (unsigned)pcm_bytes,
             (unsigned)total_samples,
             (double)total_samples / (double)SAMPLE_RATE);
    ESP_LOGI(TAG, "Playing Camaro startup sound once; fade-out %d ms",
             FADE_OUT_MS);

    size_t sent_samples = 0;
    while (sent_samples < total_samples) {
        size_t frames = total_samples - sent_samples;
        if (frames > FRAMES_PER_CHUNK) {
            frames = FRAMES_PER_CHUNK;
        }

        for (size_t i = 0; i < frames; ++i) {
            const size_t sample_index = sent_samples + i;
            int32_t sample = read_s16_le(
                startup_pcm_start + sample_index * sizeof(int16_t));

            const size_t remaining = total_samples - sample_index;
            if (remaining < fade_samples) {
                sample = (int32_t)(((int64_t)sample * (int64_t)remaining) /
                                   (int64_t)fade_samples);
            }

            const int16_t out = (int16_t)sample;
            stereo_buffer[2 * i] = out;
            stereo_buffer[(2 * i) + 1] = out;
        }

        const size_t bytes_to_write = frames * 2 * sizeof(int16_t);
        if (!write_all(stereo_buffer, bytes_to_write)) {
            ESP_LOGE(TAG, "Playback stopped because the I2S transfer failed");
            return;
        }

        sent_samples += frames;
    }

    ESP_LOGI(TAG, "Startup sound completed successfully; no repeat until reset");
}

void app_main(void)
{
    ESP_LOGI(TAG, "Hey Max startup sound + LED firmware booting");

    if (!init_leds()) {
        ESP_LOGE(TAG, "LED initialization failed");
        return;
    }

    if (xTaskCreate(breathing_led_task, "led_breathe", 2048, NULL, 1, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Could not start breathing LED task");
        return;
    }

    if (!init_audio()) {
        ESP_LOGE(TAG, "Audio initialization failed; startup sound not played");
        return;
    }

    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_level(LED_START, 1);
    ESP_LOGI(TAG, "GPIO8 startup LED ON; starting Camaro sound");
    play_startup_sound_once();
}
