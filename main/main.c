#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "usb_device_uac.h"

static const char *TAG = "usb_speakerphone";

// Pin configurations for MAX98357A (Speaker)
#define SPK_BCLK_PIN     GPIO_NUM_4
#define SPK_LRC_PIN      GPIO_NUM_5
#define SPK_DIN_PIN      GPIO_NUM_6

// Pin configurations for INMP441 (Microphone)
#define MIC_SCK_PIN      GPIO_NUM_15
#define MIC_WS_PIN       GPIO_NUM_16
#define MIC_SD_PIN       GPIO_NUM_17

// UAC configs (Must match sdkconfig.defaults)
#define AUDIO_SAMPLE_RATE 16000

// I2S Handles
static i2s_chan_handle_t tx_handle = NULL; // MAX98357A
static i2s_chan_handle_t rx_handle = NULL; // INMP441

// Software volume control states
static int32_t s_volume = 100; // 0 to 100
static bool s_muted = false;

/**
 * @brief Initialize I2S TX (Speaker) and RX (Microphone) channels
 */
static void i2s_init(void)
{
    ESP_LOGI(TAG, "Initializing I2S peripherals...");

    // -------------------------------------------------------------
    // Configure Speaker (MAX98357A) on I2S_NUM_0
    // -------------------------------------------------------------
    i2s_chan_config_t tx_chan_cfg = {
        .id = I2S_NUM_0,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = 8,
        .dma_frame_num = 160, // Exactly 10ms at 16kHz to match USB interval
        .auto_clear = true,
    };
    ESP_ERROR_CHECK(i2s_new_channel(&tx_chan_cfg, &tx_handle, NULL));

    i2s_std_config_t tx_std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = SPK_BCLK_PIN,
            .ws   = SPK_LRC_PIN,
            .dout = SPK_DIN_PIN,
            .din  = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx_handle, &tx_std_cfg));
    ESP_ERROR_CHECK(i2s_channel_enable(tx_handle));
    ESP_LOGI(TAG, "I2S Speaker channel initialized successfully.");

    // -------------------------------------------------------------
    // Configure Microphone (INMP441) on I2S_NUM_1
    // -------------------------------------------------------------
    i2s_chan_config_t rx_chan_cfg = {
        .id = I2S_NUM_1,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = 8,
        .dma_frame_num = 160, // Exactly 10ms at 16kHz to match USB interval
        .auto_clear = false,
    };
    ESP_ERROR_CHECK(i2s_new_channel(&rx_chan_cfg, NULL, &rx_handle));

    // Note: INMP441 outputs 24-bit data in a 32-bit slot width
    i2s_std_config_t rx_std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
        .slot_cfg = {
            .data_bit_width = I2S_DATA_BIT_WIDTH_32BIT,
            .slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT,
            .slot_mode      = I2S_SLOT_MODE_MONO,
            .slot_mask      = I2S_STD_SLOT_LEFT, // Grounded L/R pin puts mic on LEFT
            .ws_width       = 32,
            .ws_pol         = false,
            .bit_shift      = true,
            .left_align     = false,
            .big_endian     = false,
            .bit_order_lsb  = false,
        },
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = MIC_SCK_PIN,
            .ws   = MIC_WS_PIN,
            .dout = I2S_GPIO_UNUSED,
            .din  = MIC_SD_PIN,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx_handle, &rx_std_cfg));
    ESP_ERROR_CHECK(i2s_channel_enable(rx_handle));
    ESP_LOGI(TAG, "I2S Microphone channel initialized successfully.");
}

/**
 * @brief Callback for Speaker Output (data received from USB Host to play)
 */
static esp_err_t usb_uac_device_output_cb(uint8_t *buf, size_t len, void *arg)
{
    int16_t *samples = (int16_t *)buf;
    size_t num_samples = len / sizeof(int16_t);

    // Apply Mute or Software Volume scaling
    if (s_muted) {
        memset(buf, 0, len);
    } else if (s_volume < 100) {
        for (size_t i = 0; i < num_samples; i++) {
            samples[i] = (int16_t)(((int32_t)samples[i] * s_volume) / 100);
        }
    }

    size_t bytes_written = 0;
    esp_err_t ret = i2s_channel_write(tx_handle, buf, len, &bytes_written, portMAX_DELAY);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2S Write failed!");
        return ESP_FAIL;
    }

    return ESP_OK;
}

/**
 * @brief Callback for Microphone Input (data read from I2S Mic to send to USB Host)
 */
static esp_err_t usb_uac_device_input_cb(uint8_t *buf, size_t len, size_t *bytes_read, void *arg)
{
    // UAC requests len bytes (16-bit mono PCM).
    // Each sample is 2 bytes (int16_t).
    size_t num_samples = len / sizeof(int16_t);
    
    // The I2S channel reads 32-bit slot data (4 bytes per sample).
    // So we need to allocate a temp buffer to read (num_samples * 4) bytes.
    #define TEMP_BUFFER_SIZE 1024
    static int32_t rx_temp_buf[TEMP_BUFFER_SIZE];

    // Safety guard to avoid buffer overflow
    if (num_samples > TEMP_BUFFER_SIZE) {
        num_samples = TEMP_BUFFER_SIZE;
    }

    size_t bytes_needed = num_samples * sizeof(int32_t);
    size_t bytes_r = 0;

    // Read 32-bit samples from INMP441 with a 20ms timeout to prevent hanging if hardware fails
    esp_err_t ret = i2s_channel_read(rx_handle, rx_temp_buf, bytes_needed, &bytes_r, pdMS_TO_TICKS(20));
    
    // Determine how many samples were actually read
    size_t samples_read = 0;
    if (ret == ESP_OK || ret == ESP_ERR_TIMEOUT) {
        samples_read = bytes_r / sizeof(int32_t);
    } else {
        ESP_LOGE(TAG, "I2S Read failed with error: %d", ret);
    }

    int16_t *out_buf = (int16_t *)buf;
    int16_t last_sample = 0;

    // Get the last valid sample for interpolation/padding if needed
    if (samples_read > 0) {
        last_sample = (int16_t)(rx_temp_buf[samples_read - 1] >> 16);
    }

    // Downsample the read 32-bit words (containing 24-bit MSB-aligned data) to 16-bit PCM
    for (size_t i = 0; i < samples_read; i++) {
        out_buf[i] = (int16_t)(rx_temp_buf[i] >> 16);
    }

    // Pad any missing samples with the last valid sample (or 0) to match the exact size
    // requested by the USB host. This prevents macOS CoreAudio from triggering buffer underruns and muting.
    for (size_t i = samples_read; i < num_samples; i++) {
        out_buf[i] = last_sample;
    }

    // Always report that we filled the entire requested buffer size to prevent host-side dropouts
    if (bytes_read) {
        *bytes_read = len;
    }

    return ESP_OK;
}

/**
 * @brief Callback for mute state change from USB Host
 */
static void usb_uac_device_set_mute_cb(uint32_t mute, void *arg)
{
    s_muted = !!mute;
    ESP_LOGI(TAG, "USB Speakerphone Mute state: %s", s_muted ? "MUTED" : "UNMUTED");
}

/**
 * @brief Callback for volume percentage change from USB Host
 */
static void usb_uac_device_set_volume_cb(uint32_t volume, void *arg)
{
    int32_t vol_signed = (int32_t)volume;
    
    // Clamp to 0-100 to handle driver conversions (e.g., quiet/silence values below -50 dB wrapping around)
    if (vol_signed < 0) {
        s_volume = 0;
    } else if (vol_signed > 100) {
        s_volume = 100;
    } else {
        s_volume = vol_signed;
    }
    ESP_LOGI(TAG, "USB Speakerphone Volume set to: %" PRId32 "%% (raw: %" PRIu32 ")", s_volume, volume);
}

/**
 * @brief Initialize USB Audio Class Device
 */
static void usb_uac_init(void)
{
    ESP_LOGI(TAG, "Initializing USB UAC stack...");
    uac_device_config_t config = {
        .output_cb = usb_uac_device_output_cb,
        .input_cb = usb_uac_device_input_cb,
        .set_mute_cb = usb_uac_device_set_mute_cb,
        .set_volume_cb = usb_uac_device_set_volume_cb,
        .cb_ctx = NULL,
    };

    ESP_ERROR_CHECK(uac_device_init(&config));
    ESP_LOGI(TAG, "USB UAC stack initialized successfully. Device is ready.");
}

void app_main(void)
{
    ESP_LOGI(TAG, "Starting ESP32-S3 USB Speakerphone...");

    // Initialize audio interfaces
    i2s_init();

    // Initialize USB UAC interface
    usb_uac_init();

    ESP_LOGI(TAG, "System running. Connect ESP32-S3 OTG USB to host PC.");

    // Keep the task alive (driver threads handle the callbacks)
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
