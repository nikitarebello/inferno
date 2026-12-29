// Copy to secrets.h (same folder) and fill in. secrets.h is git-ignored.
const char* WIFI_SSID[] = { "" };          // 2.4 GHz only; add more as { "home", "hotspot" }
const char* WIFI_PASS[] = { "" };          // same order as above
const int   WIFI_COUNT  = sizeof(WIFI_SSID) / sizeof(WIFI_SSID[0]);

// Funnel: host "your-pc.your-tailnet.ts.net" (no https://), HTTPS port, USE_TLS 1
// Home LAN: host = laptop IPv4 address, HTTP port, USE_TLS 0
#define SERVER_HOST  ""
#define SERVER_PORT  8443
#define USE_TLS      1
#define DEVICE_TOKEN ""                    // DEVICE_TOKEN from the server's .env
