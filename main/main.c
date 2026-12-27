#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "freertos/FreeRTOS.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/i2s_std.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "mbedtls/base64.h"
#include "cJSON.h"
#include "wakeword.h"
#include "nvs_flash.h"
#include "esp_system.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "lwip/sockets.h"
#include "lwip/inet.h"

#define PIN_BCLK       GPIO_NUM_3
#define PIN_LRCK       GPIO_NUM_4
#define PIN_DOUT       GPIO_NUM_2
#define LED_START      GPIO_NUM_8
#define LED_BREATH_7   GPIO_NUM_7
#define LED_BREATH_6   GPIO_NUM_6
#define LEDC_TIMER     LEDC_TIMER_0
#define LEDC_CHANNEL_7 LEDC_CHANNEL_0
#define LEDC_CHANNEL_6 LEDC_CHANNEL_1
#define LED_MIN_LEVEL  36  /* Gamma-corrected level for approximately 2% PWM duty */
#define LED_MIN_DUTY   5   /* approximately 2% of 8-bit PWM range */
#define LED_MAX_LEVEL  255
#define LED_BREATH_STEP_MS 10
#define LED_BREATH_STEPS 300
#define SAMPLE_RATE    48000
#define FADE_OUT_MS    1800
#define FRAMES_PER_CHUNK 512

/* Raw signed 16-bit little-endian mono PCM, generated at SAMPLE_RATE. */
extern const uint8_t startup_pcm_start[] asm("_binary_startup_pcm_start");
extern const uint8_t startup_pcm_end[]   asm("_binary_startup_pcm_end");
extern const uint8_t intro_pcm_start[] asm("_binary_intro_pcm_start");
extern const uint8_t intro_pcm_end[]   asm("_binary_intro_pcm_end");

static const char *TAG = "HEY_MAX_AUDIO";
static i2s_chan_handle_t tx_chan = NULL;

/* INMP441 I2S microphone: SD=GPIO11, SCK/BCLK=GPIO12, WS=GPIO13; L/R tied to GND selects LEFT. */
#define MIC_SD_PIN GPIO_NUM_11
#define MIC_BCLK_PIN GPIO_NUM_12
#define MIC_WS_PIN GPIO_NUM_13
#define MIC_SAMPLE_RATE 16000
#define MIC_READ_FRAMES 512
static i2s_chan_handle_t rx_chan = NULL;
static int16_t stereo_buffer[FRAMES_PER_CHUNK * 2];

static void play_startup_sound_once(void);
static void play_intro_sound_once(void);

#define WIFI_NVS_NAMESPACE "wifi_cfg"
#define WIFI_NVS_SSID_KEY  "ssid"
#define WIFI_NVS_PASS_KEY  "password"
#define GEMINI_NVS_KEY     "gemini_key"
#define GEMINI_API_KEY_MAX 128
#define SETUP_AP_SSID      "Hey Max"

static char gemini_api_key[GEMINI_API_KEY_MAX + 1] = {0};

static volatile bool wifi_has_ip = false;
static volatile bool startup_triggered = false;
static bool internet_task_started = false;
static int wifi_retry_count = 0;
static esp_netif_t *setup_netif = NULL;

static void start_startup_sequence(void)
{
    if (startup_triggered) return;
    startup_triggered = true;
    gpio_set_level(LED_START, 1);
    ESP_LOGI(TAG, "Internet confirmed: GPIO8 ON; playing Camaro startup sound");
    play_startup_sound_once();
    ESP_LOGI(TAG, "Camaro sound finished; waiting 3 seconds before Max intro");
    vTaskDelay(pdMS_TO_TICKS(3000));
    play_intro_sound_once();
}

static bool internet_is_reachable(void)
{
    esp_http_client_config_t config = {
        .url = "http://connectivitycheck.gstatic.com/generate_204",
        .timeout_ms = 5000,
        .disable_auto_redirect = true
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return false;
    esp_err_t err = esp_http_client_perform(client);
    int status = (err == ESP_OK) ? esp_http_client_get_status_code(client) : 0;
    esp_http_client_cleanup(client);
    return (err == ESP_OK && status == 204);
}

static void internet_watch_task(void *arg)
{
    (void)arg;
    while (!startup_triggered) {
        if (wifi_has_ip && internet_is_reachable()) {
            start_startup_sequence();
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
    vTaskDelete(NULL);
}

static void start_internet_watch(void)
{
    if (internet_task_started) return;
    internet_task_started = true;
    if (xTaskCreate(internet_watch_task, "internet_watch", 4096, NULL, 3, NULL) != pdPASS) {
        internet_task_started = false;
        ESP_LOGE(TAG, "Could not start internet-check task");
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)arg; (void)event_data;
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_has_ip = false;
        wifi_retry_count++;
        ESP_LOGW(TAG, "Hotspot disconnected; reconnect attempt %d", wifi_retry_count);
        esp_wifi_connect();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        wifi_has_ip = true;
        wifi_retry_count = 0;
        ESP_LOGI(TAG, "Hotspot connected; checking actual internet access");
        start_internet_watch();
    }
}

static void url_decode(char *dst, const char *src)
{
    while (*src) {
        if (*src == '+') { *dst++ = ' '; src++; }
        else if (*src == '%' && src[1] && src[2]) {
            char hex[3] = { src[1], src[2], 0 };
            *dst++ = (char)strtol(hex, NULL, 16);
            src += 3;
        } else { *dst++ = *src++; }
    }
    *dst = 0;
}


/* Wildcard DNS: make phone captive-portal probes resolve to Hey Max. */
static void captive_dns_task(void *arg)
{
    (void)arg;
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "Could not create captive DNS socket");
        vTaskDelete(NULL);
        return;
    }
    struct sockaddr_in server = {0};
    server.sin_family = AF_INET;
    server.sin_port = htons(53);
    server.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&server, sizeof(server)) < 0) {
        ESP_LOGE(TAG, "Could not bind captive DNS port 53");
        close(sock);
        vTaskDelete(NULL);
        return;
    }

    for (;;) {
        uint8_t packet[512];
        struct sockaddr_in client = {0};
        socklen_t client_len = sizeof(client);
        int length = recvfrom(sock, packet, sizeof(packet), 0,
                              (struct sockaddr *)&client, &client_len);
        if (length < 17 || (packet[2] & 0x80)) continue;

        size_t pos = 12;
        while (pos < (size_t)length && packet[pos] != 0) {
            if ((packet[pos] & 0xC0) == 0xC0) break;
            pos += (size_t)packet[pos] + 1;
        }
        if (pos + 5 > (size_t)length || packet[pos] != 0) continue;
        uint16_t qtype = ((uint16_t)packet[pos + 1] << 8) | packet[pos + 2];
        if (qtype != 1 && qtype != 28) continue; /* A and AAAA queries */

        size_t answer_pos = pos + 5;
        packet[2] = 0x81; packet[3] = 0x80; /* successful DNS response */
        packet[6] = 0; packet[7] = (qtype == 1) ? 1 : 0;
        packet[8] = 0; packet[9] = 0;
        packet[10] = 0; packet[11] = 0;

        if (qtype == 28) {
            /* No IPv6 address is hosted; return NOERROR/NODATA instead of timing out. */
            sendto(sock, packet, answer_pos, 0,
                   (struct sockaddr *)&client, client_len);
        } else {
            const uint8_t answer[] = {
                0xC0, 0x0C, 0x00, 0x01, 0x00, 0x01,
                0x00, 0x00, 0x00, 0x3C, 0x00, 0x04,
                192, 168, 4, 1
            };
            if (answer_pos + sizeof(answer) <= sizeof(packet)) {
                memcpy(packet + answer_pos, answer, sizeof(answer));
                sendto(sock, packet, answer_pos + sizeof(answer), 0,
                       (struct sockaddr *)&client, client_len);
            }
        }
    }
}

/* Redirect OS connectivity-check URLs to the local Wi-Fi setup page. */
static esp_err_t captive_redirect_handler(httpd_req_t *req)
{
    /* Android/iOS captive-network probes must be redirected to the local portal.
       Do not cache this response: every probe should be able to trigger sign-in. */
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, no-cache, must-revalidate");
    httpd_resp_set_hdr(req, "Pragma", "no-cache");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t setup_page_handler(httpd_req_t *req)
{
    const char page[] =
        "<!doctype html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>Hey Max Wi-Fi</title></head><body style='font-family:Arial;max-width:420px;margin:40px auto;padding:16px'>"
        "<h2>Connect Hey Max</h2><p>Enter your phone hotspot name and password. These are saved on the device.</p>"
        "<form method='POST' action='/save'><label>Hotspot name (SSID)</label><br>"
        "<input name='ssid' maxlength='32' required style='width:100%;padding:10px;margin:8px 0 16px'>"
        "<label>Hotspot password</label><br><input name='password' type='password' maxlength='64' "
        "style='width:100%;padding:10px;margin:8px 0 16px'>"
        "<label>Google Gemini API Key</label><br><input name='api_key' type='password' maxlength='128' required "
        "autocomplete='off' style='width:100%;padding:10px;margin:8px 0 16px'>"
        "<button style='padding:12px 20px'>Save Wi-Fi &amp; AI</button>"
        "</form></body></html>";
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, page, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t setup_save_handler(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len >= 512) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid form");
        return ESP_FAIL;
    }
    char body[512] = {0};
    int received = 0;
    while (received < req->content_len) {
        int n = httpd_req_recv(req, body + received, req->content_len - received);
        if (n <= 0) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Could not read form");
            return ESP_FAIL;
        }
        received += n;
    }
    body[received] = 0;
    char raw_ssid[96] = {0}, raw_pass[160] = {0}, raw_key[200] = {0};
    char *ssid_field = strstr(body, "ssid=");
    char *pass_field = strstr(body, "password=");
    char *key_field = strstr(body, "api_key=");
    if (!ssid_field || !key_field) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Hotspot name and Gemini API key are required");
        return ESP_FAIL;
    }
    ssid_field += 5;
    char *ssid_end = strchr(ssid_field, '&');
    size_t ssid_len = ssid_end ? (size_t)(ssid_end - ssid_field) : strlen(ssid_field);
    if (ssid_len >= sizeof(raw_ssid)) ssid_len = sizeof(raw_ssid) - 1;
    memcpy(raw_ssid, ssid_field, ssid_len);
    if (pass_field) {
        pass_field += 9;
        size_t pass_len = strcspn(pass_field, "&");
        if (pass_len >= sizeof(raw_pass)) pass_len = sizeof(raw_pass) - 1;
        memcpy(raw_pass, pass_field, pass_len);
    }
    key_field += 8;
    size_t key_len = strcspn(key_field, "&");
    if (key_len >= sizeof(raw_key)) key_len = sizeof(raw_key) - 1;
    memcpy(raw_key, key_field, key_len);

    char ssid[33] = {0}, password[65] = {0}, api_key[GEMINI_API_KEY_MAX + 1] = {0};
    url_decode(ssid, raw_ssid);
    url_decode(password, raw_pass);
    url_decode(api_key, raw_key);
    if (strlen(ssid) == 0 || strlen(ssid) > 32 || strlen(password) > 64 ||
        strlen(api_key) < 20 || strlen(api_key) > GEMINI_API_KEY_MAX) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid hotspot details or Gemini API key");
        return ESP_FAIL;
    }
    nvs_handle_t nvs = 0;
    esp_err_t err = nvs_open(WIFI_NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err == ESP_OK) err = nvs_set_str(nvs, WIFI_NVS_SSID_KEY, ssid);
    if (err == ESP_OK) err = nvs_set_str(nvs, WIFI_NVS_PASS_KEY, password);
    if (err == ESP_OK) err = nvs_set_str(nvs, GEMINI_NVS_KEY, api_key);
    if (err == ESP_OK) err = nvs_commit(nvs);
    if (err == ESP_OK) {
        strncpy(gemini_api_key, api_key, sizeof(gemini_api_key) - 1);
        nvs_close(nvs);
    } else {
        if (nvs) nvs_close(nvs);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not save Wi-Fi and AI settings");
        return ESP_FAIL;
    }
    httpd_resp_sendstr(req, "Wi-Fi and Gemini settings saved. Hey Max is restarting.");
    vTaskDelay(pdMS_TO_TICKS(1200));
    esp_restart();
    return ESP_OK;
}

static void start_setup_portal(void)
{
    wifi_config_t ap_cfg = {0};
    strncpy((char *)ap_cfg.ap.ssid, SETUP_AP_SSID, sizeof(ap_cfg.ap.ssid));
    ap_cfg.ap.ssid_len = strlen(SETUP_AP_SSID);
    ap_cfg.ap.channel = 1;
    ap_cfg.ap.max_connection = 2;
    ap_cfg.ap.authmode = WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    if (xTaskCreate(captive_dns_task, "captive_dns", 3072, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Could not start captive DNS task");
    }
    httpd_config_t server_cfg = HTTPD_DEFAULT_CONFIG();
    server_cfg.uri_match_fn = httpd_uri_match_wildcard;
    httpd_handle_t server = NULL;
    if (httpd_start(&server, &server_cfg) == ESP_OK) {
        const httpd_uri_t root = { .uri = "/", .method = HTTP_GET, .handler = setup_page_handler };
        const httpd_uri_t save = { .uri = "/save", .method = HTTP_POST, .handler = setup_save_handler };
        httpd_register_uri_handler(server, &root);
        httpd_register_uri_handler(server, &save);

        /* Explicit probe paths used by Android, Apple and Windows captive-network checks.
           Wildcard fallback below catches other plain-HTTP connectivity probes. */
        const httpd_uri_t android_probe = { .uri = "/generate_204", .method = HTTP_GET, .handler = captive_redirect_handler };
        const httpd_uri_t android_probe_alt = { .uri = "/gen_204", .method = HTTP_GET, .handler = captive_redirect_handler };
        const httpd_uri_t apple_probe = { .uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = captive_redirect_handler };
        const httpd_uri_t windows_probe = { .uri = "/connecttest.txt", .method = HTTP_GET, .handler = captive_redirect_handler };
        const httpd_uri_t windows_probe_alt = { .uri = "/ncsi.txt", .method = HTTP_GET, .handler = captive_redirect_handler };
        httpd_register_uri_handler(server, &android_probe);
        httpd_register_uri_handler(server, &android_probe_alt);
        httpd_register_uri_handler(server, &apple_probe);
        httpd_register_uri_handler(server, &windows_probe);
        httpd_register_uri_handler(server, &windows_probe_alt);

        const httpd_uri_t captive = { .uri = "/*", .method = HTTP_GET, .handler = captive_redirect_handler };
        httpd_register_uri_handler(server, &captive);
    }
    ESP_LOGI(TAG, "Open Wi-Fi setup network ready: connect to '%s'; setup page should open automatically (fallback: http://192.168.4.1)",
             SETUP_AP_SSID);
}

static void init_wifi_and_saved_credentials(void)
{
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    setup_netif = esp_netif_create_default_wifi_ap();
    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    char ssid[33] = {0}, password[65] = {0};
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(WIFI_NVS_NAMESPACE, NVS_READONLY, &nvs);
    if (err == ESP_OK) {
        size_t ssid_len = sizeof(ssid), pass_len = sizeof(password);
        size_t key_len = sizeof(gemini_api_key);
        nvs_get_str(nvs, WIFI_NVS_SSID_KEY, ssid, &ssid_len);
        nvs_get_str(nvs, WIFI_NVS_PASS_KEY, password, &pass_len);
        if (nvs_get_str(nvs, GEMINI_NVS_KEY, gemini_api_key, &key_len) != ESP_OK) {
            gemini_api_key[0] = 0;
        }
        nvs_close(nvs);
        ESP_LOGI(TAG, "Gemini API key %s in device storage", gemini_api_key[0] ? "found" : "not configured");
    }
    if (ssid[0] == 0) {
        ESP_LOGW(TAG, "No saved hotspot. Starting first-time phone setup portal.");
        start_setup_portal();
        return;
    }

    wifi_config_t sta_cfg = {0};
    strncpy((char *)sta_cfg.sta.ssid, ssid, sizeof(sta_cfg.sta.ssid));
    strncpy((char *)sta_cfg.sta.password, password, sizeof(sta_cfg.sta.password));
    sta_cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "Connecting to saved phone hotspot '%s'", ssid);
}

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

    ESP_LOGI(TAG, "LEDs ready: GPIO6 and GPIO7 breathe together smoothly, 2-100%%; 6-second cycle");
    return true;
}

/* Gamma-like curve maps the 2-100% brightness range. */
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

/* Configure INMP441 input independently from the existing MAX98357A output channel. */
static bool init_microphone(void)
{
    const i2s_chan_config_t channel_cfg =
        I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    esp_err_t err = i2s_new_channel(&channel_cfg, NULL, &rx_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "INMP441 RX channel allocation failed: %s", esp_err_to_name(err));
        rx_chan = NULL;
        return false;
    }

    i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(MIC_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
            I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = MIC_BCLK_PIN,
            .ws = MIC_WS_PIN,
            .dout = I2S_GPIO_UNUSED,
            .din = MIC_SD_PIN,
            .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false }
        }
    };
    config.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;

    err = i2s_channel_init_std_mode(rx_chan, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "INMP441 I2S setup failed: %s", esp_err_to_name(err));
        i2s_del_channel(rx_chan);
        rx_chan = NULL;
        return false;
    }
    err = i2s_channel_enable(rx_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "INMP441 RX enable failed: %s", esp_err_to_name(err));
        i2s_del_channel(rx_chan);
        rx_chan = NULL;
        return false;
    }
    ESP_LOGI(TAG, "INMP441 ready: 16 kHz, 32-bit I2S, LEFT channel; SD=%d BCLK=%d WS=%d",
             MIC_SD_PIN, MIC_BCLK_PIN, MIC_WS_PIN);
    return true;
}

#define VOICE_FRAME_SAMPLES MIC_READ_FRAMES
#define VOICE_MAX_SECONDS 3
#define VOICE_END_SILENCE_FRAMES 22
#define VOICE_START_THRESHOLD 450
#define GEMINI_MODEL "gemini-3.5-flash-lite"
#define GEMINI_RESPONSE_MAX 12288

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
} gemini_http_response_t;

static esp_err_t gemini_http_event(esp_http_client_event_t *evt)
{
    gemini_http_response_t *response = (gemini_http_response_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data_len > 0 && response) {
        size_t needed = response->length + (size_t)evt->data_len + 1;
        if (needed > response->capacity) {
            size_t new_capacity = response->capacity ? response->capacity : 2048;
            while (new_capacity < needed && new_capacity < GEMINI_RESPONSE_MAX) new_capacity *= 2;
            if (new_capacity > GEMINI_RESPONSE_MAX) new_capacity = GEMINI_RESPONSE_MAX;
            if (needed > new_capacity) return ESP_FAIL;
            char *grown = realloc(response->data, new_capacity);
            if (!grown) return ESP_ERR_NO_MEM;
            response->data = grown;
            response->capacity = new_capacity;
        }
        memcpy(response->data + response->length, evt->data, (size_t)evt->data_len);
        response->length += (size_t)evt->data_len;
        response->data[response->length] = 0;
    }
    return ESP_OK;
}

static void ask_gemini_with_audio(const int16_t *audio, size_t sample_count)
{
    if (!gemini_api_key[0] || !wifi_has_ip || sample_count < 4000) {
        ESP_LOGW(TAG, "Gemini request skipped: API key/Wi-Fi unavailable or clip too short");
        return;
    }

    const size_t audio_bytes = sample_count * sizeof(int16_t);
    const size_t b64_capacity = 4 * ((audio_bytes + 2) / 3) + 1;
    size_t b64_length = 0;

    const char *prompt =
        "You are Max, a friendly concise male car voice assistant. "
        "Understand spoken English and natural Indian Hinglish. "
        "Reply in natural Indian Hinglish, in one or two short sentences. "
        "Do not claim to perform actions you cannot perform. "
        "Respond to the user's spoken request; do not merely transcribe it.";

    const char *json_prefix =
        "{\"contents\":[{\"parts\":[{\"text\":\"You are Max, a friendly concise male car voice assistant. "
        "Understand spoken English and natural Indian Hinglish. Reply in natural Indian Hinglish in one or two short sentences. "
        "Do not claim to perform actions you cannot perform. Respond to the spoken request.\"},"
        "{\"inlineData\":{\"mimeType\":\"audio/pcm;rate=16000\",\"data\":\"";
    const char *json_suffix = "\"}}]}],\"generationConfig\":{\"temperature\":0.4,\"maxOutputTokens\":120}}";
    (void)prompt;

    const size_t prefix_length = strlen(json_prefix);
    const size_t suffix_length = strlen(json_suffix);
    size_t request_capacity = prefix_length + b64_capacity + suffix_length + 1;
    char *request = malloc(request_capacity);
    if (!request) {
        ESP_LOGE(TAG, "Not enough heap for Gemini request");
        return;
    }
    memcpy(request, json_prefix, prefix_length);
    int mret = mbedtls_base64_encode((unsigned char *)request + prefix_length,
                                     b64_capacity, &b64_length,
                                     (const unsigned char *)audio, audio_bytes);
    if (mret != 0) {
        ESP_LOGE(TAG, "Audio base64 encoding failed: -0x%04x", -mret);
        free(request);
        return;
    }
    memcpy(request + prefix_length + b64_length, json_suffix, suffix_length + 1);

    gemini_http_response_t response = {0};
    esp_http_client_config_t config = {
        .url = "https://generativelanguage.googleapis.com/v1beta/models/" GEMINI_MODEL ":generateContent",
        .method = HTTP_METHOD_POST,
        .timeout_ms = 45000,
        .buffer_size = 4096,
        .event_handler = gemini_http_event,
        .user_data = &response,
        .crt_bundle_attach = esp_crt_bundle_attach
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        ESP_LOGE(TAG, "Could not create Gemini HTTPS client");
        free(request);
        return;
    }
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "x-goog-api-key", gemini_api_key);
    esp_http_client_set_post_field(client, request, (int)strlen(request));

    ESP_LOGI(TAG, "Sending %.2f seconds of speech to Gemini model %s",
             (double)sample_count / MIC_SAMPLE_RATE, GEMINI_MODEL);
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    if (err == ESP_OK && status >= 200 && status < 300 && response.data) {
        cJSON *root = cJSON_Parse(response.data);
        cJSON *candidates = cJSON_GetObjectItem(root, "candidates");
        cJSON *candidate = cJSON_GetArrayItem(candidates, 0);
        cJSON *content = cJSON_GetObjectItem(candidate, "content");
        cJSON *parts = cJSON_GetObjectItem(content, "parts");
        cJSON *part = cJSON_GetArrayItem(parts, 0);
        cJSON *text = cJSON_GetObjectItem(part, "text");
        if (cJSON_IsString(text) && text->valuestring) {
            ESP_LOGI(TAG, "MAX GEMINI RESPONSE: %s", text->valuestring);
        } else {
            ESP_LOGW(TAG, "Gemini returned no text. Response: %s", response.data);
        }
        if (root) cJSON_Delete(root);
    } else {
        ESP_LOGE(TAG, "Gemini request failed: %s, HTTP %d",
                 esp_err_to_name(err), status);
        if (response.data) ESP_LOGE(TAG, "Gemini error body: %s", response.data);
    }

    esp_http_client_cleanup(client);
    free(response.data);
    free(request);
}

/* Development voice test: VAD captures speech automatically and sends it to Gemini.
   This is not the final 'Max' wake-word detector; any nearby speech can trigger it. */
static void microphone_test_task(void *arg)
{
    (void)arg;
    int32_t raw[VOICE_FRAME_SAMPLES];
    const size_t max_samples = MIC_SAMPLE_RATE * VOICE_MAX_SECONDS;
    int16_t *audio = malloc(max_samples * sizeof(int16_t));
    if (!audio) {
        ESP_LOGE(TAG, "Could not allocate speech capture buffer");
        vTaskDelete(NULL);
        return;
    }

    size_t captured = 0;
    unsigned int silence_frames = 0;
    bool recording = false;
    ESP_LOGI(TAG, "Gemini voice test ready: speak a short command; this test has no wake-word yet");

    while (true) {
        if (!wifi_has_ip || !gemini_api_key[0]) {
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }

        size_t bytes_read = 0;
        esp_err_t err = i2s_channel_read(rx_chan, raw, sizeof(raw),
                                         &bytes_read, pdMS_TO_TICKS(1000));
        if (err != ESP_OK || bytes_read == 0) {
            ESP_LOGW(TAG, "INMP441 read issue: %s (%u bytes)",
                     esp_err_to_name(err), (unsigned)bytes_read);
            continue;
        }

        size_t count = bytes_read / sizeof(int32_t);
        int64_t abs_sum = 0;
        for (size_t i = 0; i < count; ++i) {
            int32_t s16 = raw[i] >> 16;
            abs_sum += (s16 < 0) ? -(int64_t)s16 : (int64_t)s16;
        }
        int32_t average = count ? (int32_t)(abs_sum / count) : 0;

        if (!recording) {
            if (average >= VOICE_START_THRESHOLD) {
                recording = true;
                captured = 0;
                silence_frames = 0;
                ESP_LOGI(TAG, "Speech detected (average level %ld); recording command",
                         (long)average);
            } else {
                continue;
            }
        }

        size_t room = max_samples - captured;
        size_t to_copy = (count < room) ? count : room;
        for (size_t i = 0; i < to_copy; ++i) audio[captured + i] = (int16_t)(raw[i] >> 16);
        captured += to_copy;

        if (average < (VOICE_START_THRESHOLD / 2)) silence_frames++;
        else silence_frames = 0;

        if (silence_frames >= VOICE_END_SILENCE_FRAMES || captured >= max_samples) {
            recording = false;
            ESP_LOGI(TAG, "Speech capture complete: %u samples", (unsigned)captured);
            ask_gemini_with_audio(audio, captured);
            captured = 0;
            silence_frames = 0;
            vTaskDelay(pdMS_TO_TICKS(1200));
            ESP_LOGI(TAG, "Ready for next spoken command (wake-word not enabled yet)");
        }
    }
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


static void play_intro_sound_once(void)
{
    const size_t pcm_bytes = (size_t)(intro_pcm_end - intro_pcm_start);
    if (pcm_bytes < 2 || (pcm_bytes % 2) != 0) {
        ESP_LOGE(TAG, "Intro PCM size is invalid: %u bytes", (unsigned)pcm_bytes);
        return;
    }

    const size_t total_samples = pcm_bytes / sizeof(int16_t);
    const size_t fade_samples = (SAMPLE_RATE * 500U) / 1000U;
    ESP_LOGI(TAG, "Playing replacement Max intro once: %u bytes, %.2f seconds",
             (unsigned)pcm_bytes, (double)total_samples / (double)SAMPLE_RATE);

    size_t sent_samples = 0;
    while (sent_samples < total_samples) {
        size_t frames = total_samples - sent_samples;
        if (frames > FRAMES_PER_CHUNK) frames = FRAMES_PER_CHUNK;

        for (size_t i = 0; i < frames; ++i) {
            const size_t sample_index = sent_samples + i;
            int32_t sample = read_s16_le(intro_pcm_start + sample_index * sizeof(int16_t));
            const size_t remaining = total_samples - sample_index;
            if (remaining < fade_samples) {
                sample = (int32_t)(((int64_t)sample * (int64_t)remaining) /
                                   (int64_t)fade_samples);
            }
            const int16_t out = (int16_t)sample;
            stereo_buffer[2 * i] = out;
            stereo_buffer[(2 * i) + 1] = out;
        }

        if (!write_all(stereo_buffer, frames * 2 * sizeof(int16_t))) {
            ESP_LOGE(TAG, "Intro playback stopped because the I2S transfer failed");
            return;
        }
        sent_samples += frames;
    }
    ESP_LOGI(TAG, "Replacement Max intro completed successfully");
}

void app_main(void)
{
    ESP_LOGI(TAG, "Hey Max Wi-Fi-triggered startup firmware booting");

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

    if (init_microphone()) {
        /* Safety: do not upload ambient speech while the local Hey Max wake-word
           detector is not yet integrated. The microphone remains initialized for
           the upcoming on-device inference pipeline; Gemini capture stays disabled. */
        ESP_LOGI(TAG, "INMP441 ready; automatic speech upload disabled until local Hey Max wake detection is active");
    } else {
        ESP_LOGW(TAG, "INMP441 unavailable; continuing with startup/Wi-Fi features");
    }

    if (heymax_wakeword_init()) {
        ESP_LOGI(TAG, "Trained Hey Max model and TFLite Micro runtime initialized; MFCC frontend integration is next");
    } else {
        ESP_LOGW(TAG, "Local wake-word model initialization failed; automatic speech upload remains disabled");
    }

    init_wifi_and_saved_credentials();
}
