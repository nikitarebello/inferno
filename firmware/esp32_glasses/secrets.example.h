// Copy this file to secrets.h and fill in your Wi-Fi and Inferno server details.
// Keep secrets.h local: it is ignored by Git and must never be committed.

#pragma once

// ESP32-C3 supports 2.4 GHz Wi-Fi. Add more networks if needed.
const char* WIFI_SSID[] = {
  "YOUR_WIFI_SSID"
};
const char* WIFI_PASS[] = {
  "YOUR_WIFI_PASSWORD"
};
#define WIFI_COUNT 1

// Hostname only, without http:// or https:// and without a path.
#define SERVER_HOST "YOUR_INFERNO_SERVER_HOST"
#define SERVER_PORT 443
#define USE_TLS 1

// Must match the device token configured on the Inferno server.
#define DEVICE_TOKEN "YOUR_DEVICE_TOKEN"
