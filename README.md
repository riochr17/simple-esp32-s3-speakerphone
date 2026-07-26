# ESP32-S3 USB Speakerphone (USB Audio Class Device)

This project configures an ESP32-S3 as a USB composite audio device (earphone/headset) that is automatically detected by Windows, Linux, and macOS. It uses a **MAX98357A I2S DAC/Amplifier** for high-quality mono speaker output and an **INMP441 I2S Digital Microphone** for mono audio input.

The project is built on **ESP-IDF v5.x** using the modern `driver/i2s_std.h` APIs and the official `espressif/usb_device_uac` component which wraps the TinyUSB stack.

---

## Pin Configurations

### 1. MAX98357A (Speaker / Audio Output)

| MAX98357A Pin | ESP32-S3 Pin | Notes |
| :--- | :--- | :--- |
| **VIN** | 5V (or 3.3V) | 5V provides louder output. |
| **GND** | GND | Common ground. |
| **BCLK** | GPIO 4 | Bit Clock. |
| **LRC** | GPIO 5 | Left/Right Clock (Word Select). |
| **DIN** | GPIO 6 | Data In (from ESP32 to Amp). |

*Note: The **SD (Shutdown/Mode)** pin can be left floating for stereo mixing.*

### 2. INMP441 (Microphone / Audio Input)

| INMP441 Pin | ESP32-S3 Pin | Notes |
| :--- | :--- | :--- |
| **VDD** | 3.3V | **Strictly 3.3V**. |
| **GND** | GND | Common ground. |
| **L/R** | GND | Connect to GND to set as the Left channel. |
| **SCK** | GPIO 15 | Serial Clock (Bit Clock). |
| **WS** | GPIO 16 | Word Select (L/R Clock). |
| **SD** | GPIO 17 | Serial Data (from Mic to ESP32). |

### 3. USB Interface (Native Built-in USB OTG)

To act as a USB audio device, you connect the Host PC **directly** to the ESP32-S3's native built-in USB-OTG peripheral using GPIO 19 and 20. **No external USB converter chip or external USB-to-UART bridge is needed.**

| ESP32-S3 Pin | USB Connector / Cable Pin | Notes |
| :--- | :--- | :--- |
| **GPIO 19 (D-)** | Green (D-) | USB Data Minus (Native USB D-) |
| **GPIO 20 (D+)** | White (D+) | USB Data Plus (Native USB D+) |
| **GND** | Black (GND) | Common ground |
| **5V** | Red (VBUS) | Optional: power the ESP32 from PC USB |

---

## How it Works

1. **Native USB OTG**: The project utilizes the ESP32-S3's **built-in USB OTG controller**. It does not use any external USB audio chips. When connected to a computer, it directly registers as a standard class-compliant USB headset.
2. **Audio Quality**: The device enumerates as a **16-bit, 16kHz Mono Speakerphone** (perfect for Teams, Zoom, Discord, etc. using Wideband audio).
3. **Double I2S Ports**: Because the microphone and speaker are connected to different clock pins, the system uses two separate I2S ports:
   - `I2S_NUM_0` for the MAX98357A (standard TX).
   - `I2S_NUM_1` for the INMP441 (standard RX).
4. **Data Handling**:
   - **Speaker**: High-quality 16-bit samples are received from the host and written directly to `I2S_NUM_0`.
   - **Microphone**: The INMP441 transmits 24-bit data inside 32-bit slots. The system reads 32-bit slots from `I2S_NUM_1` and downsamples them in software by right-shifting by 16 bits to match the 16-bit format required by the USB Host.
5. **Volume Control**: Hardware volume slider on the PC/Mac controls volume by adjusting digital gain in software inside the speaker callback. Mute is also handled in software.

---

## Build and Run Instructions

### Prerequisites
1. Install **ESP-IDF v5.0** or later and set up your command environment (e.g. run `export.sh` or `. ./export.sh`).
2. Make sure you are using an ESP32-S3 target module.

### Step 1: Initialize Project Target
Configure the project target to compile specifically for the ESP32-S3:
```bash
idf.py set-target esp32s3
```

### Step 2: Build the Project
Run the build command. The ESP-IDF component manager will automatically download the `usb_device_uac` dependency:
```bash
idf.py build
```

### Step 3: Flash the Firmware
Connect your ESP32-S3 board to your computer using its UART/Programming USB port, then flash:
```bash
idf.py -p [PORT] flash monitor
```
Replace `[PORT]` with your serial port (e.g. `/dev/ttyUSB0` or `/dev/ttyACM0` on Linux, `COMx` on Windows).

### Step 4: Connect USB OTG to PC
Once flashed, connect the USB D+/D- pins (GPIO 20/19) of the ESP32-S3 to a USB port on your host PC.

- **On Windows**: Go to Settings -> System -> Sound. You should see a new Audio Input/Output device called "USB UAC".
- **On Linux**: Run `lsusb` to see the device listing, or run `aplay -l` and `arecord -l` to verify it appears in ALSA devices.
- **On macOS**: Check System Settings -> Sound -> Input/Output tab.

---

## Troubleshooting

1. **Static Noise / High-Pitch Whine**:
   - Check the `L/R` pin of the INMP441 is connected to `GND`. Floating this pin will result in garbled data.
   - Ensure the MAX98357A has a stable power source. If powered by 5V, add a decoupling capacitor (e.g., 10uF - 100uF) between VIN and GND right next to the amplifier.
2. **Device Not Enumerating**:
   - Make sure your USB cable supports data transfer (some cheap cables are power-only).
   - Ensure D+ (GPIO 20) and D- (GPIO 19) are not swapped.
   - Ensure you are using the USB-OTG port (often labeled "USB") rather than the "UART" port on the development board.
3. **No Sound / Stuttering / Grayed-out on macOS**:
   - macOS CoreAudio has a known driver bug when dealing with Async Feedback Endpoints on USB Full-Speed (12Mbps) devices. It expects a **10.14** feedback format, whereas Windows and Linux expect the standard **16.16** feedback format.
   - To make it work on **macOS**, you must enable the macOS compatibility flag in your configuration:
     - Open configuration: `idf.py menuconfig`
     - Navigate to: `Component config` -> `USB Device UAC` -> Enable `Support MacOS`.
     - (Alternatively, set `CONFIG_UAC_SUPPORT_MACOS=y` in `sdkconfig` or `sdkconfig.defaults`).
   - **Important Note**: Enabling macOS support (`CONFIG_UAC_SUPPORT_MACOS=y`) will make the device **unrecognizable on Windows** due to this OS-level driver divergence. You must select which OS platform to support when compiling the firmware.

