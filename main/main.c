#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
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
#define SAMPLE_RATE 24000
#define FADE_OUT_MS 1800

extern const uint8_t startup_wav_start[] asm("_binary_startup_wav_start");
extern const uint8_t startup_wav_end[] asm("_binary_startup_wav_end");

static const char *TAG = "HEY_MAX";
static i2s_chan_handle_t tx_chan = NULL;

static uint16_t read_u16_le(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void leds(bool a, bool b, bool c) {
    gpio_set_level(LED_1, a);
    gpio_set_level(LED_2, b);
    gpio_set_level(LED_3, c);
}
static bool init_leds(void) {
    const gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << LED_1) | (1ULL << LED_2) | (1ULL << LED_3),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE
    };
    esp_err_t err = gpio_config(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LED GPIO setup failed: %s", esp_err_to_name(err));
        return false;
    }
    leds(false, false, false);
    return true;
}
static bool init_audio(void) {
    const i2s_chan_config_t channel_cfg =
        I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    esp_err_t err = i2s_new_channel(&channel_cfg, NULL, &tx_chan);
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
                .mclk_inv = false, .bclk_inv = false, .ws_inv = false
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
    ESP_LOGI(TAG, "I2S ready: BCLK GPIO3, LRC GPIO4, DOUT GPIO2");
    return true;
}

/* Locate RIFF chunks instead of assuming a fixed 44-byte WAV header. */
static bool find_wav_data(const uint8_t *wav, size_t size,
                          const uint8_t **pcm, size_t *pcm_size) {
    if (size < 12 || memcmp(wav, "RIFF", 4) || memcmp(wav + 8, "WAVE", 4))
        return false;

    size_t pos = 12;
    bool valid_format = false;
    while (pos + 8 <= size) {
        const uint8_t *chunk = wav + pos;
        uint32_t chunk_size = read_u32_le(chunk + 4);
        size_t data_pos = pos + 8;
        if ((size_t)chunk_size > size - data_pos) return false;

        if (!memcmp(chunk, "fmt ", 4)) {
            if (chunk_size < 16) return false;
            uint16_t format = read_u16_le(wav + data_pos);
            uint16_t channels = read_u16_le(wav + data_pos + 2);
            uint32_t rate = read_u32_le(wav + data_pos + 4);
            uint16_t bits = read_u16_le(wav + data_pos + 14);
            valid_format = (format == 1 && channels == 1 &&
                            rate == SAMPLE_RATE && bits == 16);
        } else if (!memcmp(chunk, "data", 4)) {
            if (!valid_format) return false;
            *pcm = wav + data_pos;
            *pcm_size = chunk_size;
            return true;
        }
        pos = data_pos + (size_t)chunk_size + (chunk_size & 1U);
    }
    return false;
}

static void play_startup_sound_once(void) {
    if (tx_chan == NULL) {
        ESP_LOGW(TAG, "Audio unavailable; skipping startup sound without rebooting");
        return;
    }

    const uint8_t *pcm = NULL;
    size_t pcm_size = 0;
    size_t wav_size = (size_t)(startup_wav_end - startup_wav_start);
    if (!find_wav_data(startup_wav_start, wav_size, &pcm, &pcm_size)) {
        ESP_LOGE(TAG, "Embedded WAV rejected: size=%u bytes, header=%02x %02x %02x %02x",
                 (unsigned)wav_size,
                 wav_size > 0 ? startup_wav_start[0] : 0,
                 wav_size > 1 ? startup_wav_start[1] : 0,
                 wav_size > 2 ? startup_wav_start[2] : 0,
                 wav_size > 3 ? startup_wav_start[3] : 0);
        ESP_LOGE(TAG, "Required format: RIFF/WAVE, mono PCM16, %d Hz", SAMPLE_RATE);
        return;
    }
    ESP_LOGI(TAG, "WAV accepted: %u bytes PCM, mono PCM16 at %d Hz",
             (unsigned)pcm_size, SAMPLE_RATE);

    size_t total_samples = pcm_size / 2;
    size_t fade_samples = (SAMPLE_RATE * FADE_OUT_MS) / 1000;
    size_t sent_samples = 0;
    int16_t output[512 * 2];

    ESP_LOGI(TAG, "Playing startup sound once; fade-out %d ms", FADE_OUT_MS);
    while (sent_samples < total_samples) {
        size_t count = total_samples - sent_samples;
        if (count > 512) count = 512;

        for (size_t i = 0; i < count; ++i) {
            int16_t sample = (int16_t)read_u16_le(pcm + (sent_samples + i) * 2);
            size_t remaining = total_samples - (sent_samples + i);
            float gain = (remaining < fade_samples)
                ? (float)remaining / (float)fade_samples : 1.0f;
            int16_t faded = (int16_t)((float)sample * gain);
            output[2 * i] = faded;
            output[2 * i + 1] = faded;
        }

        size_t written = 0;
        esp_err_t err = i2s_channel_write(
            tx_chan, output, count * sizeof(int16_t) * 2,
            &written, pdMS_TO_TICKS(2000));
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "I2S write failed: %s; stopping sound safely",
                     esp_err_to_name(err));
            return;
        }
        size_t samples_written = written / (sizeof(int16_t) * 2);
        if (samples_written == 0) {
            ESP_LOGE(TAG, "I2S write returned zero bytes; stopping sound safely");
            return;
        }
        sent_samples += samples_written;
    }
    ESP_LOGI(TAG, "Startup sound finished; it will not repeat until next reset");
}

static void led_test(void) {
    ESP_LOGI(TAG, "LED test GPIO 8, 7, 6");
    leds(true, false, false);
    vTaskDelay(pdMS_TO_TICKS(700));
    leds(false, true, false);
    vTaskDelay(pdMS_TO_TICKS(700));
    leds(false, false, true);
    vTaskDelay(pdMS_TO_TICKS(700));
    leds(true, true, true);
    vTaskDelay(pdMS_TO_TICKS(1000));
    leds(false, false, false);
}

static void startup_sound_task(void *arg) {
    (void)arg;
    play_startup_sound_once();
    vTaskDelete(NULL);
}

void app_main(void) {
    ESP_LOGI(TAG, "Hey Max safe-startup firmware");
    init_leds();
    init_audio();

    /* Keep the audio buffer and playback stack away from ESP-IDF's main task. */
    if (xTaskCreate(startup_sound_task, "startup_sound", 12288, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Could not create startup sound task; continuing with LEDs only");
    }

    while (1) {
        led_test(); /* Original repeating LED test remains unchanged. */
    }
}
