# Inferno ESP32-C3 Smart Glasses Firmware

This directory owns the firmware for the ESP32-C3 SuperMini smart-glasses display.

## Hardware

- ESP32-C3 SuperMini
- 160x80 ST7735 TFT display
- Two copper touch pads

## Arduino IDE setup

1. Install the Espressif ESP32 board package.
2. Select **ESP32C3 Dev Module**.
3. Enable **USB CDC On Boot**.
4. Install these libraries:
   - Adafruit GFX Library
   - Adafruit ST7735 and ST7789 Library
   - WebSockets by Markus Sattler
   - ArduinoJson 7
5. Copy `secrets.example.h` to `secrets.h` in this directory.
6. Fill in the Wi-Fi networks, server hostname/port, TLS setting, and device token.
7. Open `inferno_glasses.ino` and upload it.

Never commit `secrets.h`; it contains local credentials.

## Firmware responsibilities

- Wi-Fi connection and reconnect handling
- WebSocket connection and heartbeat
- Display rendering and screen transitions
- Touch-pad calibration and gesture recognition
- Home, Agenda, and Focus screens
- Card lifecycle, dismissal, and snoozing
- Display sleep/wake behavior

## Server protocol dependency

The firmware currently expects a WebSocket endpoint at `/ws?token=DEVICE_TOKEN`. It sends a hello message with device ID `glasses1`, receives `card`, `agenda`, and `state` messages, and sends `done` and `snooze` events.

**Important:** the current Inferno server device API is HTTP-based (`/device/screen` and `/device/voice`), not this WebSocket protocol. This firmware is now stored in the repository, but it will not communicate with the current server until the matching WebSocket server endpoint and message handlers are implemented. Do not treat it as end-to-end tested yet.
