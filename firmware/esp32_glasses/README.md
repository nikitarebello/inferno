# Inferno ESP32-C3 Smart Glasses Firmware

Firmware for the ESP32-C3 SuperMini and a **0.96-inch 128x64 I2C SSD1306 OLED**. This version is display-only: microphone, audio capture, voice transcription, and WebSocket support are not included.

## Hardware and wiring

- ESP32-C3 SuperMini
- 0.96-inch 128x64 SSD1306 I2C OLED (usually address `0x3C`)
- Two momentary push buttons

Default wiring:

| Component | ESP32-C3 |
|---|---|
| OLED SDA | GPIO 8 |
| OLED SCL | GPIO 9 |
| OLED VCC | 3V3 (if supported by your module) |
| OLED GND | GND |
| Next button | GPIO 3 to GND |
| Previous button | GPIO 4 to GND |

Buttons use the ESP32's internal pull-ups. Do not connect a button GPIO to 3.3V; the button should simply short its GPIO to GND when pressed. If your board variant uses different exposed pins, change `BUTTON_NEXT` and `BUTTON_PREVIOUS` in the sketch. Check the pinout of your exact ESP32-C3 board before wiring.

## Arduino IDE

1. Install the Espressif ESP32 board package.
2. Select **ESP32C3 Dev Module**. Set **Tools → USB CDC On Boot → Enabled** when using the board USB connector for Serial Monitor. Use **115200 baud**. Close Serial Monitor before uploading; after upload, reopen it and press RESET. Select the COM port that appears for the board (it can change after reconnecting).
3. Install:
   - Adafruit GFX Library
   - Adafruit SSD1306
   - ArduinoJson 7
4. Copy `secrets.example.h` to `secrets.h` in this folder.
5. Set Wi-Fi, server host/port, TLS, and the device token.
6. Open `inferno_glasses.ino`, select the board/port, and upload.

Never commit `secrets.h`.

## Server connection

The firmware uses the existing Inferno HTTP endpoint. Its bearer token identifies which personal profile the device belongs to:

- `GET /device/screen`
- Header: `Authorization: Bearer DEVICE_TOKEN`

It expects the JSON response to contain a `pages` array. Each page has a `title` and a `lines` array, matching the current `app/device.py` response.

Example configuration:
- Funnel/Tailscale HTTPS: `SERVER_HOST` is the host name only (no scheme), `SERVER_PORT` is the externally exposed HTTPS port, and `USE_TLS` is `1`.
- Local HTTP: set `SERVER_HOST` to the server's LAN IP, `SERVER_PORT` to its HTTP port, and `USE_TLS` to `0`.

The supplied `ca_cert.h` is used for TLS verification. Use a trusted certificate chain matching the server hostname. Do not disable certificate verification for an internet-facing connection.

## Serial diagnostics and connection troubleshooting

Open Arduino IDE Serial Monitor at **115200 baud**, then press RESET. The firmware prints the configured server URL (never the token), Wi-Fi connection attempts, local IP, HTTP status, TLS/transport errors, authentication hints, and JSON parsing results. If no serial text appears, confirm **USB CDC On Boot = Enabled**, select the ESP32-C3 USB CDC COM port, close other serial terminals, reopen Serial Monitor after upload, and press RESET. Close Serial Monitor before uploading.

For Funnel mode, the device host must be the exact Tailscale DNS name only (no `https://`), port `8443`, and `USE_TLS 1`; run `tailscale funnel --bg --https=8443 8001` on Windows. The device service must be running in WSL on `127.0.0.1:8001`. For LAN mode, use the laptop IPv4 address, port `8001`, and `USE_TLS 0`; the Windows port proxy/firewall must forward TCP 8001 to WSL. `DEVICE_TOKEN` in `secrets.h` must match one server credential and be at least 24 characters. For N use `DEVICE_TOKEN_N` in the server `.env`; for M use `DEVICE_TOKEN_M`. The older `DEVICE_TOKEN` remains a fallback and is assigned to N. Each person's ESP32 should be flashed with their own token so the device API can resolve the correct profile automatically. Test the device endpoint from another device/browser only if it can reach that same host: `/device/health` should return `{"status":"ok"}`; `/device/screen` requires the bearer token.

## Controls and behavior

- Tap Next: advance one page.
- Tap Previous: go back one page.
- Hold either button: immediately refresh from the server.
- The device polls every 15 seconds and reconnects to Wi-Fi after connection loss.

The ESP32-C3 has no native capacitive-touch peripheral, so this firmware uses physical push buttons rather than the previous RC touch-pad approach. No microphone pin or audio-related code remains.

## ESP32-C3 resource considerations

The sketch avoids audio buffers and WebSocket stacks, uses a small fixed page/line cache, and performs short HTTPS requests with a 10-second timeout. It uses the ESP32 Arduino core's Wi-Fi, HTTPClient, TLS, and I2C implementations. Actual compile and hardware behavior still depend on the installed ESP32 board-core and library versions and the exact board/display wiring.
