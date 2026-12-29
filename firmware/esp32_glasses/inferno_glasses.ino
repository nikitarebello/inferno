// Inferno smart-glasses display firmware
// Board: ESP32-C3 SuperMini
// Display: 0.96-inch 128x64 I2C SSD1306 OLED, usually address 0x3C
// Controls: two momentary buttons, each connected between its GPIO and GND
//
// Arduino IDE libraries:
//   Adafruit GFX Library
//   Adafruit SSD1306
//   ArduinoJson 7
//
// Copy secrets.example.h to secrets.h and fill in credentials.
// Keep secrets.h out of version control.
//
// Server API (implemented by Inferno):
//   GET /device/screen
//   Authorization: Bearer DEVICE_TOKEN
//
// No microphone, audio capture, voice endpoint, or WebSocket is used.

#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <time.h>
#include <ArduinoJson.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "secrets.h"
#include "ca_cert.h"

#ifndef OLED_SDA
#define OLED_SDA 8
#endif
#ifndef OLED_SCL
#define OLED_SCL 9
#endif
#ifndef OLED_ADDRESS
#define OLED_ADDRESS 0x3C
#endif
#ifndef BUTTON_NEXT
#define BUTTON_NEXT 3
#endif
#ifndef BUTTON_PREVIOUS
#define BUTTON_PREVIOUS 4
#endif

static constexpr uint8_t SCREEN_WIDTH = 128;
static constexpr uint8_t SCREEN_HEIGHT = 64;
static constexpr uint32_t POLL_INTERVAL_MS = 15000;
static constexpr uint32_t WIFI_RETRY_INTERVAL_MS = 10000;
static constexpr uint32_t BUTTON_DEBOUNCE_MS = 35;
static constexpr uint32_t BUTTON_LONG_PRESS_MS = 650;
static constexpr size_t MAX_PAGES = 8;
static constexpr size_t MAX_LINES_PER_PAGE = 30;

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);

String serverBaseUrl;
String pageTitles[MAX_PAGES];
String pageLines[MAX_PAGES][MAX_LINES_PER_PAGE];
uint8_t pageLineCounts[MAX_PAGES] = {};
uint8_t pageCount = 0;
uint8_t currentPage = 0;

bool displayReady = false;
bool wifiWasConnected = false;
bool serverAvailable = false;
uint32_t lastPollAt = 0;
uint32_t lastWifiAttemptAt = 0;

struct Button {
  uint8_t pin;
  bool stableState;
  bool lastReading;
  uint32_t changedAt;
  uint32_t pressedAt;
};

Button nextButton{BUTTON_NEXT, HIGH, HIGH, 0, 0};
Button previousButton{BUTTON_PREVIOUS, HIGH, HIGH, 0, 0};

String makeUrl(const char *path) {
  return serverBaseUrl + path;
}

// HTTPS certificate validation requires a real clock. ESP32-C3 boards often
// boot without a battery-backed RTC, so synchronize UTC over NTP before TLS.
bool ensureClockSynced() {
  if (time(nullptr) > 1700000000) return true;
  Serial.println("[TIME] Clock is not set; syncing UTC with NTP before HTTPS.");
  configTime(0, 0, "pool.ntp.org", "time.google.com", "time.nist.gov");
  uint32_t started = millis();
  while (millis() - started < 15000) {
    time_t now = time(nullptr);
    if (now > 1700000000) {
      struct tm utc;
      gmtime_r(&now, &utc);
      Serial.printf("[TIME] Clock synchronized: %04d-%02d-%02d %02d:%02d:%02d UTC\\n",
                    utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
                    utc.tm_hour, utc.tm_min, utc.tm_sec);
      return true;
    }
    delay(250);
  }
  Serial.println("[TIME] NTP synchronization failed; HTTPS certificate checks will fail. Check Wi-Fi internet access.");
  return false;
}

void drawMessage(const String &title, const String &message, const String &footer = "") {
  if (!displayReady) return;

  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setTextWrap(true);
  display.setCursor(0, 0);
  display.println(title.substring(0, 21));
  display.drawLine(0, 10, 127, 10, SSD1306_WHITE);
  display.setCursor(0, 15);
  display.println(message);

  if (footer.length()) {
    display.drawLine(0, 56, 127, 56, SSD1306_WHITE);
    display.setCursor(0, 58);
    display.setTextWrap(false);
    display.print(footer.substring(0, 21));
  }
  display.display();
}

void drawCurrentPage() {
  if (!displayReady) return;
  if (pageCount == 0) {
    drawMessage("INFERNO", WiFi.status() == WL_CONNECTED
        ? "Waiting for server data..." : "Waiting for WiFi...");
    return;
  }

  currentPage %= pageCount;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setTextWrap(true);
  display.setCursor(0, 0);
  display.println(pageTitles[currentPage].substring(0, 21));
  display.drawLine(0, 10, 127, 10, SSD1306_WHITE);

  // The 128x64 OLED has room for approximately five 8-pixel text rows.
  // Keep the server's lines intact and let the display wrap long lines.
  uint8_t visibleLines = min((uint8_t)5, pageLineCounts[currentPage]);
  for (uint8_t i = 0; i < visibleLines; ++i) {
    display.setCursor(0, 13 + i * 9);
    display.println(pageLines[currentPage][i]);
  }

  display.drawLine(0, 56, 127, 56, SSD1306_WHITE);
  display.setTextWrap(false);
  display.setCursor(0, 58);
  display.print(String(currentPage + 1) + "/" + String(pageCount) + "  NEXT/PREV");
  display.display();
}

bool connectWiFi() {
  if (WiFi.status() == WL_CONNECTED) return true;
  uint32_t now = millis();
  if (lastWifiAttemptAt != 0 && now - lastWifiAttemptAt < WIFI_RETRY_INTERVAL_MS) return false;
  lastWifiAttemptAt = now;

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  Serial.printf("[WiFi] Starting connection; configured networks: %d\n", WIFI_COUNT);

  for (int i = 0; i < WIFI_COUNT; ++i) {
    if (!WIFI_SSID[i] || strlen(WIFI_SSID[i]) == 0) {
      Serial.printf("[WiFi] Network %d has an empty SSID; skipping.\n", i + 1);
      continue;
    }
    Serial.printf("[WiFi] Trying network %d: %s\n", i + 1, WIFI_SSID[i]);
    WiFi.begin(WIFI_SSID[i], WIFI_PASS[i]);
    uint32_t started = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - started < 8000) {
      delay(100);
    }
    if (WiFi.status() == WL_CONNECTED) {
      Serial.printf("[WiFi] Connected. IP=%s RSSI=%d dBm\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
      return true;
    }
    Serial.printf("[WiFi] Connection timed out; status=%d\n", (int)WiFi.status());
    WiFi.disconnect();
    delay(150);
  }
  Serial.println("[WiFi] Could not connect to any configured network.");
  return false;
}

bool fetchServerPages() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[HTTP] Skipping request: Wi-Fi is not connected.");
    return false;
  }
  if (USE_TLS && !ensureClockSynced()) return false;

  WiFiClient plainClient;
  WiFiClientSecure secureClient;
  HTTPClient http;
  http.setTimeout(10000);

  Serial.printf("[HTTP] GET %s (TLS=%d)\n", makeUrl("/device/screen").c_str(), (int)USE_TLS);
  bool started = false;
  if (USE_TLS) {
    secureClient.setCACert(ROOT_CA);
    started = http.begin(secureClient, makeUrl("/device/screen"));
  } else {
    started = http.begin(plainClient, makeUrl("/device/screen"));
  }

  if (!started) {
    Serial.println("[HTTP] Could not initialize HTTP connection (check URL/host).");
    return false;
  }
  http.addHeader("Authorization", String("Bearer ") + DEVICE_TOKEN);
  http.addHeader("Accept", "application/json");

  int status = http.GET();
  if (status != HTTP_CODE_OK) {
    if (status < 0) {
      Serial.printf("[HTTP] Transport/TLS failure %d: %s\n", status, HTTPClient::errorToString(status).c_str());
    } else {
      Serial.printf("[HTTP] Server returned HTTP %d\n", status);
      if (status == 401 || status == 403) Serial.println("[HTTP] DEVICE_TOKEN is missing or does not match the server .env.");
      if (status == 404) Serial.println("[HTTP] Wrong host/port or path; expected /device/screen on the device API.");
      if (status >= 500) Serial.println("[HTTP] Device API server error; inspect hp-context-device logs.");
    }
    http.end();
    return false;
  }
  Serial.println("[HTTP] Screen endpoint returned HTTP 200.");

  JsonDocument doc;
  DeserializationError error = deserializeJson(doc, http.getStream());
  http.end();
  if (error) {
    Serial.printf("JSON parse failed: %s\n", error.c_str());
    return false;
  }

  JsonArray pages = doc["pages"].as<JsonArray>();
  if (pages.isNull()) {
    Serial.println("[JSON] Response has no pages array.");
    return false;
  }

  uint8_t newCount = 0;
  for (JsonObject page : pages) {
    if (newCount >= MAX_PAGES) break;
    pageTitles[newCount] = String(page["title"] | "INFERNO");
    pageLineCounts[newCount] = 0;

    JsonArray lines = page["lines"].as<JsonArray>();
    for (JsonVariant line : lines) {
      if (pageLineCounts[newCount] >= MAX_LINES_PER_PAGE) break;
      pageLines[newCount][pageLineCounts[newCount]++] = String(line.as<const char *>());
    }
    ++newCount;
  }

  if (newCount == 0) {
    Serial.println("[JSON] Response contained zero display pages.");
    return false;
  }
  Serial.printf("[JSON] Loaded %u display pages.\n", newCount);
  pageCount = newCount;
  currentPage %= pageCount;
  serverAvailable = true;
  return true;
}

bool updateButton(Button &button, bool &shortPress, bool &longPress) {
  shortPress = false;
  longPress = false;
  bool reading = digitalRead(button.pin);
  uint32_t now = millis();

  if (reading != button.lastReading) {
    button.lastReading = reading;
    button.changedAt = now;
  }

  if (now - button.changedAt >= BUTTON_DEBOUNCE_MS &&
      reading != button.stableState) {
    button.stableState = reading;
    if (button.stableState == LOW) {
      button.pressedAt = now;
    } else {
      uint32_t held = now - button.pressedAt;
      if (held >= BUTTON_LONG_PRESS_MS) longPress = true;
      else shortPress = true;
    }
  }
  return button.stableState == LOW;
}

void refreshFromServer() {
  drawMessage("INFERNO", "Syncing with server...");
  if (fetchServerPages()) {
    drawCurrentPage();
  } else {
    serverAvailable = false;
    drawMessage("INFERNO", WiFi.status() == WL_CONNECTED
        ? "Server unavailable. Retrying..." : "WiFi disconnected.");
  }
}

void setup() {
  Serial.begin(115200);
  // On ESP32-C3 native USB, enable Tools > USB CDC On Boot and select the
  // USB CDC COM port. This short wait allows the monitor to attach after reset.
  uint32_t serialWaitStarted = millis();
  while (!Serial && millis() - serialWaitStarted < 3000) delay(10);
  Serial.println();
  Serial.println("================================");
  Serial.println("INFERNO ESP32-C3 BOOT");
  Serial.println("Serial diagnostics enabled at 115200 baud.");
  Serial.println("================================");
  delay(150);

  pinMode(BUTTON_NEXT, INPUT_PULLUP);
  pinMode(BUTTON_PREVIOUS, INPUT_PULLUP);

  Wire.begin(OLED_SDA, OLED_SCL);
  Wire.setClock(400000);
  displayReady = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS);
  if (!displayReady) {
    Serial.println("[OLED] SSD1306 not detected. Check I2C wiring/address.");
    while (true) delay(1000);
  }

  display.clearDisplay();
  display.display();
  drawMessage("INFERNO", "Starting ESP32-C3...");

  serverBaseUrl = String(USE_TLS ? "https://" : "http://") +
                  SERVER_HOST + ":" + String(SERVER_PORT);
  Serial.printf("[CONFIG] Server URL: %s\n", serverBaseUrl.c_str());
  Serial.printf("[CONFIG] Device token configured: %s\n", strlen(DEVICE_TOKEN) >= 24 ? "yes" : "NO/TOO SHORT");
  Serial.printf("[CONFIG] Wi-Fi networks configured: %d\n", WIFI_COUNT);

  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  connectWiFi();
  wifiWasConnected = (WiFi.status() == WL_CONNECTED);

  if (wifiWasConnected) refreshFromServer();
  else {
    Serial.printf("[WiFi] Not connected at startup; status=%d. Will retry.\n", (int)WiFi.status());
    drawMessage("INFERNO", "WiFi connection pending...");
  }
  lastPollAt = millis();
}

void loop() {
  bool nextShort = false, nextLong = false;
  bool prevShort = false, prevLong = false;
  updateButton(nextButton, nextShort, nextLong);
  updateButton(previousButton, prevShort, prevLong);

  if (nextShort && pageCount > 0) {
    currentPage = (currentPage + 1) % pageCount;
    drawCurrentPage();
  }
  if (prevShort && pageCount > 0) {
    currentPage = currentPage == 0 ? pageCount - 1 : currentPage - 1;
    drawCurrentPage();
  }
  // Either button held for a long press forces an immediate server refresh.
  if (nextLong || prevLong) refreshFromServer();

  bool connected = connectWiFi();
  if (connected && !wifiWasConnected) {
    wifiWasConnected = true;
    refreshFromServer();
  } else if (!connected && wifiWasConnected) {
    wifiWasConnected = false;
    serverAvailable = false;
    drawMessage("INFERNO", "WiFi disconnected.");
  }

  uint32_t now = millis();
  if (WiFi.status() == WL_CONNECTED && now - lastPollAt >= POLL_INTERVAL_MS) {
    lastPollAt = now;
    if (fetchServerPages()) drawCurrentPage();
    else {
      serverAvailable = false;
      Serial.println("[HTTP] Screen refresh failed; will retry in 15 seconds.");
      drawMessage("INFERNO", "Server unavailable. Retrying...");
    }
  }

  delay(5);
}
