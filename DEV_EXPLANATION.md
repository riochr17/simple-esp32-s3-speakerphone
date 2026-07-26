# Developer Guide - ESP32-S3 USB Speakerphone Codebase

This guide provides a detailed, beginner-friendly explanation of the ESP32-S3 USB Speakerphone codebase. It breaks down the files, explains key protocols (I2S and UAC), and does a line-by-line walkthrough of the core code.

---

## 1. Project Directory Structure

```
├── CMakeLists.txt              # Root CMake configuration
├── sdkconfig.defaults          # Default configurations for build settings
├── main/
│   ├── CMakeLists.txt          # Main component CMake file
│   ├── idf_component.yml       # ESP Component Manager dependencies
│   └── main.c                  # Core application source code
└── README.md                   # Setup and flashing instructions
```

---

## 2. Core Concepts Explained (For Newbies)

### A. What is I2S (Inter-IC Sound)?
I2S is a standard electrical serial bus interface used for connecting digital audio devices together. It separates clock and data signals, resulting in highly stable, low-jitter streams. In this project:
*   **Speaker (MAX98357A)**: Acts as an **I2S Receiver**. It takes digital audio signals from the ESP32 and converts them to analog signals to drive a physical speaker.
*   **Microphone (INMP441)**: Acts as an **I2S Transmitter**. It captures sound waves, converts them into digital audio, and transmits them to the ESP32.

An I2S interface uses three primary lines:
1.  **BCLK (Bit Clock)**: The clock signal that shifts each bit of audio data.
2.  **LRC/WS (Left-Right Clock / Word Select)**: Tells the receiver whether the current data bit belongs to the Left channel or the Right channel. Its frequency is the audio **Sample Rate** (e.g. 16,000 Hz).
3.  **DIN/DOUT (Data In/Out)**: The line carrying the actual bits of audio data.

### B. What is USB Audio Class (UAC)?
UAC is a standard USB device class defined by the USB Implementers Forum. Because we use UAC, the ESP32-S3 presents itself to your PC/Mac as a standard USB audio interface. The operating system uses its built-in generic USB audio driver to talk to it, meaning **no custom drivers need to be installed** on the host computer.

---

## 3. Configuration Files Breakdown

### [sdkconfig.defaults](sdkconfig.defaults)
This file overrides standard ESP-IDF settings. The crucial configurations include:
*   `CONFIG_UAC_SAMPLE_RATE=16000`: Sets both input (mic) and output (speaker) to run at **16 kHz (Wideband voice)**.
*   `CONFIG_UAC_SUPPORT_MACOS=y`: Enables macOS CoreAudio support by formatting clock feedback rate in Apple's non-standard `10.14` fixed-point format instead of the standard `16.16` format.
*   `CONFIG_TUSB_PRODUCT="ExpSP1"`: Sets the product name that appears in your OS settings.
*   `CONFIG_UAC_TINYUSB_TASK_PRIORITY=15`: Configures the USB controller's task priority to a high level to prevent other background operating system tasks from causing audio glitches.

### [main/idf_component.yml](main/idf_component.yml)
This file is read by the ESP Component Manager. It tells the build system to download the official `usb_device_uac` driver and standard USB peripheral files from the Espressif registry during compilation:
```yaml
dependencies:
  espressif/usb_device_uac: "^1.0.1"
  usb: "^1.0.0"
```

---

## 4. Main Code Walkthrough: `main.c`

Here is how the core code inside **[main/main.c](main/main.c)** is structured and how it operates:

### A. Peripherals Initialization (`i2s_init`)
```c
static void i2s_init(void)
{
    // Configure Speaker (I2S_NUM_0)
    i2s_chan_config_t tx_chan_cfg = {
        .id = I2S_NUM_0,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = 8,
        .dma_frame_num = 160, // 10ms frame at 16kHz to match USB interval
        .auto_clear = true,   // Play silence if buffer runs empty
    };
    ...
```
*   **DMA Alignment**: We configure the frame size to exactly `160` samples. At a sample rate of 16,000 Hz, 160 samples is exactly **10 milliseconds** of audio. This aligns the I2S hardware interrupts in perfect lock-step with the USB host's 10ms polling rate, resolving periodic dropouts.
*   **Auto-Clear**: Setting `.auto_clear = true` guarantees that if the PC stops sending audio, the speaker plays silence instead of looping the last audio fragment (which sounds like an annoying buzz).

```c
    // Configure Microphone (I2S_NUM_1)
    i2s_std_config_t rx_std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
        .slot_cfg = {
            .data_bit_width = I2S_DATA_BIT_WIDTH_32BIT,
            .slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT,
            .slot_mode      = I2S_SLOT_MODE_MONO,
            .slot_mask      = I2S_STD_SLOT_LEFT, // Grounded L/R pin puts mic on LEFT
            ...
        }
    };
```
*   **32-bit Slot Width**: Even though the INMP441 is a 24-bit microphone, it requires a 32-bit slot width on the I2S bus. The microphone transmits 24 bits of valid audio data and pads the remaining 8 bits with zeros. We must read it as a 32-bit integer (`int32_t`) to prevent alignment shifts.

---

### B. USB Host Audio Output Callback (`usb_uac_device_output_cb`)
This function runs when the PC/Mac sends a packet of audio to be played on the speaker:
```c
static esp_err_t usb_uac_device_output_cb(uint8_t *buf, size_t len, void *arg)
{
    int16_t *samples = (int16_t *)buf;
    size_t num_samples = len / sizeof(int16_t);

    // Apply Mute or Software Volume scaling
    if (s_muted) {
        memset(buf, 0, len);
    } else if (s_volume < 100) {
        for (size_t i = 0; i < num_samples; i++) {
            // Scale sample linearly: sample * (volume / 100)
            samples[i] = (int16_t)(((int32_t)samples[i] * s_volume) / 100);
        }
    }

    size_t bytes_written = 0;
    i2s_channel_write(tx_handle, buf, len, &bytes_written, portMAX_DELAY);
    return ESP_OK;
}
```
1.  **Software Volume Scaling**: Because the MAX98357A amplifier does not have physical hardware registers for volume adjustment, the volume is adjusted by multiplying the raw 16-bit sound samples by the volume ratio.
2.  **I2S Output**: The processed samples are then pushed to the I2S DMA queue using `i2s_channel_write`.

---

### C. USB Host Audio Input Callback (`usb_uac_device_input_cb`)
This function runs when the PC/Mac requests a packet of voice data from the microphone:
```c
static esp_err_t usb_uac_device_input_cb(uint8_t *buf, size_t len, size_t *bytes_read, void *arg)
{
    size_t num_samples = len / sizeof(int16_t);
    ...
    // Read 32-bit samples from INMP441 with a 20ms timeout
    esp_err_t ret = i2s_channel_read(rx_handle, rx_temp_buf, bytes_needed, &bytes_r, pdMS_TO_TICKS(20));
    ...
```
1.  **I2S Read**: We read 32-bit values from the microphone. We specify a `20ms` timeout (`pdMS_TO_TICKS(20)`) to prevent the USB thread from locking up indefinitely if the hardware microphone becomes physically unplugged.
2.  **Downsampling (32-bit to 16-bit)**:
    ```c
    for (size_t i = 0; i < samples_read; i++) {
        // Shift right by 16 to keep the most significant 16 bits
        out_buf[i] = (int16_t)(rx_temp_buf[i] >> 16);
    }
    ```
    We discard the lower 16 bits of the 32-bit word, downsampling it to a standard signed 16-bit PCM integer (`int16_t`) required by the USB Host.
3.  **Clock Drift Padding**:
    ```c
    for (size_t i = samples_read; i < num_samples; i++) {
        out_buf[i] = last_sample;
    }
    *bytes_read = len;
    ```
    If the ESP32 clock runs slightly slower than the PC clock, the microphone may have recorded one or two fewer samples than requested. Instead of sending a short packet (which makes macOS CoreAudio crash/mute), we pad the missing samples by repeating the last recorded sample and always report that we filled the entire requested size (`len`).

---

### D. System Start (`app_main`)
```c
void app_main(void)
{
    i2s_init();       // 1. Fire up Speaker and Mic clocks
    usb_uac_init();   // 2. Initialize the USB Audio Class stack

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000)); // 3. Keep main task alive
    }
}
```
*   `app_main` sets up the audio interfaces and runs the USB stack.
*   Once running, the core tasks are handled in the background by interrupts and dedicated driver threads, so the main thread simply delays itself to prevent the microcontroller from resetting.
