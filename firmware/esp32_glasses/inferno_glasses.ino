// Inferno smart-glasses firmware
// Board: ESP32-C3 SuperMini
// Display: 0.96-inch 128x64 I2C SSD1306 OLED (address 0x3C)
// Microphone: analogue output connected to GPIO1 (ADC1)
// Controls: two copper touch pads on GPIO3 and GPIO5 (RC touch sensing)
//
// Arduino libraries:
//   Adafruit GFX Library
//   Adafruit SSD1306
//   ArduinoJson 7
//
// Copy secrets.example.h to secrets.h and fill in the credentials.
// ca_cert.h must be in this folder.
//
// Server integration uses the existing Inferno HTTP API:
//   GET  /device/screen  (Bearer DEVICE_TOKEN)
//   POST /device/voice   (Bearer DEVICE_TOKEN; raw mono PCM16 at 16 kHz)

#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <time.h>
#include <math.h>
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
#ifndef MIC_PIN
#define MIC_PIN 1
#endif
#ifndef PAD_A
#define PAD_A 3
#endif
#ifndef PAD_B
#define PAD_B 5
#endif

static constexpr int SCREEN_W = 128;
static constexpr int SCREEN_H = 64;
static constexpr uint32_t POLL_MS = 15000;
static constexpr uint32_t WIFI_RETRY_MS = 10000;
static constexpr uint32_t VOICE_MS = 3000;       // 3 seconds keeps PCM buffer modest on ESP32-C3
static constexpr uint32_t SAMPLE_RATE = 16000;
static constexpr size_t PCM_BYTES = (SAMPLE_RATE * VOICE_MS / 1000) * 2;

Adafruit_SSD1306 display(SCREEN_W, SCREEN_H, &Wire, -1);
String baseUrl;
bool wifiConnected = false;
bool serverReady = false;
bool displayReady = false;
uint32_t lastPoll = 0;
uint32_t lastWifiAttempt = 0;
uint32_t lastActivity = 0;
uint32_t lastTap = 0;
uint8_t currentPage = 0;
String pageTitle = "INFERNO";
String pageLines[24];
uint8_t pageLineCount = 0;
String statusLine = "Starting...";
String lastAnswer;

struct PadState {
  uint8_t pin;
  uint32_t baseline;
  uint32_t pressedAt;
  bool pressed;
};
PadState pads[2] = {{PAD_A, 0, 0, false}, {PAD_B, 0, 0, false}};

uint32_t rcRead(uint8_t pin) {
  pinMode(pin, OUTPUT);
  digitalWrite(pin, LOW);
  delayMicroseconds(10);
  pinMode(pin, INPUT);
  uint32_t count = 0;
  const uint32_t mask = 1UL << pin;
  while (!(REG_READ(GPIO_IN_REG) & mask) && count < 2500) ++count;
  return count;
}

void calibratePads() {
  for (auto &p : pads) {
    uint64_t total = 0;
    for (int i = 0; i < 24; ++i) {
      total += rcRead(p.pin);
      delay(3);
    }
    p.baseline = total / 24;
  }
}

bool padDown(PadState &p) {
  uint32_t value = rcRead(p.pin);
  uint32_t threshold = p.baseline + max((uint32_t)35, p.baseline / 2);
  bool down = value > threshold;
  if (!down && value < p.baseline + max((uint32_t)15, p.baseline / 4))
    p.baseline = (p.baseline * 31 + value) / 32;
  return down;
}

void drawTextScreen(const String &title, const String *lines, uint8_t count, const String &footer = "") {
  if (!displayReady) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setTextWrap(false);
  display.setCursor(0, 0);
  display.println(title.substring(0, 21));
  display.drawLine(0, 10, 127, 10, SSD1306_WHITE);
  for (uint8_t i = 0; i < count && i < 5; ++i) {
    display.setCursor(0, 14 + i * 9);
    String line = lines[i];
    if (line.length() > 21) line = line.substring(0, 21);
    display.println(line);
  }
  if (footer.length()) {
    display.drawLine(0, 56, 127, 56, SSD1306_WHITE);
    display.setCursor(0, 58);
    display.print(footer.substring(0, 21));
  }
  display.display();
}

void showStatus(const String &message) {
  String lines[3] = {message, wifiConnected ? "WiFi connected" : "WiFi offline",
                     serverReady ? "Server connected" : "Server waiting"};
  drawTextScreen("INFERNO", lines, 3);
}

String makeUrl(const char *path) {
  return baseUrl + path;
}

bool configureNetwork() {
  if (WiFi.status() == WL_CONNECTED) return true;
  if (millis() - lastWifiAttempt < WIFI_RETRY_MS) return false;
  lastWifiAttempt = millis();
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  for (int i = 0; i < WIFI_COUNT; ++i) {
    if (strlen(WIFI_SSID[i]) == 0) continue;
    WiFi.begin(WIFI_SSID[i], WIFI_PASS[i]);
    uint32_t started = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - started < 7000) {
      delay(100);
    }
    if (WiFi.status() == WL_CONNECTED) {
      configTime(0, 0, "pool.ntp.org", "time.google.com");
      return true;
    }
  }
  return false;
}

bool getScreen() {
  if (WiFi.status() != WL_CONNECTED) return false;
  WiFiClientSecure client;
  client.setCACert(ROOT_CA);
  HTTPClient http;
  http.setTimeout(7000);
  if (!http.begin(client, makeUrl("/device/screen"))) return false;
  http.addHeader("Authorization", String("Bearer ") + DEVICE_TOKEN);
  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    statusLine = "HTTP " + String(code);
    http.end();
    return false;
  }

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getStream());
  http.end();
  if (err) {
    statusLine = "Bad server data";
    return false;
  }

  JsonArray pages = doc["pages"].as<JsonArray>();
  if (pages.isNull() || pages.size() == 0) {
    statusLine = "No server pages";
    return false;
  }

  currentPage %= pages.size();
  JsonObject page = pages[currentPage];
  pageTitle = String(page["title"] | "INFERNO");
  pageLineCount = 0;
  for (JsonVariant v : page["lines"].as<JsonArray>()) {
    if (pageLineCount >= 24) break;
    pageLines[pageLineCount++] = String(v.as<const char *>());
  }
  statusLine = "Updated";
  serverReady = true;
  return true;
}

void showCurrentPage() {
  String footer = String(currentPage + 1) + " page  |  tap next";
  drawTextScreen(pageTitle, pageLines, pageLineCount, footer);
}

bool recordAndSendVoice() {
  if (WiFi.status() != WL_CONNECTED) {
    statusLine = "WiFi offline";
    showStatus(statusLine);
    return false;
  }

  String lines[3] = {"Speak now", "Recording 3 seconds", "Please wait..."};
  drawTextScreen("VOICE", lines, 3);

  uint8_t *pcm = (uint8_t *)malloc(PCM_BYTES);
  if (!pcm) {
    statusLine = "Not enough RAM";
    showStatus(statusLine);
    return false;
  }

  analogReadResolution(12);
  analogSetPinAttenuation(MIC_PIN, ADC_11db);
  uint32_t nextSample = micros();
  int32_t dc = 2048;
  for (size_t i = 0; i < PCM_BYTES / 2; ++i) {
    while ((int32_t)(micros() - nextSample) < 0) delayMicroseconds(10);
    nextSample += 1000000UL / SAMPLE_RATE;
    int sample = analogRead(MIC_PIN);
    dc += (sample - dc) / 64;
    int32_t value = (sample - dc) * 12;
    value = constrain(value, -32768, 32767);
    int16_t signedSample = (int16_t)value;
    pcm[i * 2] = (uint8_t)(signedSample & 0xff);
    pcm[i * 2 + 1] = (uint8_t)((signedSample >> 8) & 0xff);
  }

  WiFiClientSecure client;
  client.setCACert(ROOT_CA);
  HTTPClient http;
  http.setTimeout(90000);
  if (!http.begin(client, makeUrl("/device/voice"))) {
    free(pcm);
    statusLine = "HTTP init failed";
    showStatus(statusLine);
    return false;
  }
  http.addHeader("Authorization", String("Bearer ") + DEVICE_TOKEN);
  http.addHeader("Content-Type", "application/octet-stream");
  int code = http.POST(pcm, PCM_BYTES);
  free(pcm);

  if (code != HTTP_CODE_OK) {
    statusLine = "Voice HTTP " + String(code);
    http.end();
    showStatus(statusLine);
    return false;
  }

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getStream());
  http.end();
  if (err) {
    statusLine = "Voice response error";
    showStatus(statusLine);
    return false;
  }

  String heard;
  for (JsonVariant v : doc["heard"].as<JsonArray>()) {
    if (heard.length()) heard += " ";
    heard += String(v.as<const char *>());
  }
  String answer;
  for (JsonVariant v : doc["answer"].as<JsonArray>()) {
    if (answer.length()) answer += " ";
    answer += String(v.as<const char *>());
  }
  if (!heard.length() && !answer.length()) {
    statusLine = "No speech detected";
    showStatus(statusLine);
    return false;
  }

  pageTitle = "ANSWER";
  pageLineCount = 0;
  if (heard.length()) pageLines[pageLineCount++] = "You: " + heard;
  if (answer.length()) {
    // Break the server's wrapped answer into display-sized lines.
    int pos = 0;
    while (pos < (int)answer.length() && pageLineCount < 24) {
      pageLines[pageLineCount++] = answer.substring(pos, pos + 21);
      pos += 21;
    }
  }
  currentPage = 0;
  statusLine = "Voice complete";
  showCurrentPage();
  return true;
}

void refreshScreen() {
  if (getScreen()) showCurrentPage();
  else {
    serverReady = false;
    showStatus(statusLine);
  }
}

void setup() {
  Serial.begin(115200);
  delay(150);
  Wire.begin(OLED_SDA, OLED_SCL);
  displayReady = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS);
  if (!displayReady) {
    Serial.println("SSD1306 not found. Check SDA/SCL/address.");
    while (true) delay(1000);
  }
  display.clearDisplay();
  display.display();

  baseUrl = String(USE_TLS ? "https://" : "http://") + SERVER_HOST + ":" + String(SERVER_PORT);
  pinMode(PAD_A, INPUT);
  pinMode(PAD_B, INPUT);
  calibratePads();
  showStatus("Connecting...");
  configureNetwork();
  if (WiFi.status() == WL_CONNECTED) refreshScreen();
  lastPoll = millis();
  lastActivity = millis();
}

void loop() {
  bool connected = configureNetwork();
  if (connected && !wifiConnected) {
    wifiConnected = true;
    serverReady = false;
    refreshScreen();
  } else if (!connected && wifiConnected) {
    wifiConnected = false;
    serverReady = false;
    showStatus("WiFi lost");
  }

  bool a = padDown(pads[0]);
  bool b = padDown(pads[1]);
  uint32_t now = millis();

  static bool prevA = false, prevB = false;
  static uint32_t downA = 0, downB = 0;
  if (a && !prevA) downA = now;
  if (b && !prevB) downB = now;

  if (!a && prevA) {
    uint32_t held = now - downA;
    if (held >= 650) {
      recordAndSendVoice();
      lastPoll = millis();
    } else if (held < 500) {
      currentPage++;
      refreshScreen();
    }
    lastActivity = millis();
  }
  if (!b && prevB) {
    uint32_t held = now - downB;
    if (held >= 650) {
      currentPage = 0;
      refreshScreen();
    } else if (held < 500) {
      currentPage = currentPage ? currentPage - 1 : 0;
      refreshScreen();
    }
    lastActivity = millis();
  }
  prevA = a;
  prevB = b;

  if (WiFi.status() == WL_CONNECTED && now - lastPoll >= POLL_MS) {
    lastPoll = now;
    refreshScreen();
  }
  delay(5);
}
