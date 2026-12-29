// inferno desk display: ESP32 + SSD1306 OLED + INMP441 microphone + 2 buttons.
// Board: "ESP32 Dev Module" (esp32 by Espressif, 3.x). Libraries: Adafruit SSD1306, Adafruit GFX, ArduinoJson 7.
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Wire.h>
#include <time.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <ArduinoJson.h>
#include <driver/i2s_std.h>
#include "secrets.h"
#include "ca_cert.h"

// ---- wiring ----
const int PIN_SDA = 21, PIN_SCL = 22;            // OLED
const int PIN_SCK = 26, PIN_WS = 25, PIN_SD = 33;  // INMP441 (L/R pin to GND)
const int PIN_TALK = 27, PIN_NEXT = 14;          // buttons to GND

const uint32_t REFRESH_MS = 60000, SCROLL_MS = 3000, MAX_RECORD_MS = 10000;
const int VISIBLE = 6;   // text rows under the title
const int MAX_PAGES = 6, MAX_LINES = 30;

struct Page { String title; String lines[MAX_LINES]; int count; };
Page pages[MAX_PAGES];
int pageCount = 0, page = 0, offset = 0, approvals = 0;
uint32_t lastRefresh = 0, lastScroll = 0, holdUntil = 0;
String status = "starting";

Adafruit_SSD1306 oled(128, 64, &Wire, -1);
i2s_chan_handle_t mic;
WiFiClientSecure tls;
WiFiClient plain;

bool useTls() { return String(SERVER_URL).startsWith("https://"); }
WiFiClient& transport() { return useTls() ? (WiFiClient&)tls : plain; }

void draw() {
  oled.clearDisplay();
  oled.setCursor(0, 0);
  if (pageCount == 0) {
    oled.println("inferno");
    oled.println(status);
  } else {
    Page& p = pages[page];
    oled.print(p.title);
    if (approvals > 0) { oled.print(" !"); oled.print(approvals); }
    if (status.length()) { oled.print(" *"); }   // * = last refresh failed
    oled.drawFastHLine(0, 9, 128, SSD1306_WHITE);
    for (int i = 0; i < VISIBLE && offset + i < p.count; i++) {
      oled.setCursor(0, 12 + i * 8);
      oled.print(p.lines[offset + i]);
    }
  }
  oled.display();
}

void message(const String& title, const String& body) {
  oled.clearDisplay();
  oled.setCursor(0, 0);
  oled.println(title);
  oled.println();
  oled.println(body);
  oled.display();
}

void connectWifi() {
  if (WiFi.status() == WL_CONNECTED) return;
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  message("inferno", "Joining Wi-Fi...");
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(500);
  if (WiFi.status() == WL_CONNECTED && useTls()) {
    configTime(0, 0, "pool.ntp.org", "time.google.com");  // certificate checks need the date
    for (int i = 0; i < 40 && time(nullptr) < 1700000000; i++) delay(250);
  }
}

void setPage(int slot, const char* title, JsonArray lines) {
  pages[slot].title = title;
  pages[slot].count = 0;
  for (const char* line : lines) {
    if (pages[slot].count >= MAX_LINES) break;
    pages[slot].lines[pages[slot].count++] = line;
  }
}

void refresh() {
  lastRefresh = millis();
  connectWifi();
  if (WiFi.status() != WL_CONNECTED) { status = "no Wi-Fi"; draw(); return; }
  HTTPClient http;
  http.setTimeout(30000);
  http.begin(transport(), String(SERVER_URL) + "/device/screen");
  http.addHeader("Authorization", String("Bearer ") + DEVICE_TOKEN);
  int code = http.GET();
  JsonDocument doc;
  if (code == 200 && !deserializeJson(doc, http.getString())) {
    pageCount = 0;
    for (JsonObject p : doc["pages"].as<JsonArray>()) {
      if (pageCount >= MAX_PAGES) break;
      setPage(pageCount++, p["title"] | "", p["lines"].as<JsonArray>());
    }
    approvals = doc["approvals"] | 0;
    status = "";
    if (page >= pageCount) page = 0;
    if (offset >= pages[page].count) offset = 0;
  } else {
    status = "server error " + String(code);
  }
  http.end();
  draw();
}

bool sendChunk(WiFiClient& c, const uint8_t* data, size_t n) {
  c.printf("%X\r\n", (unsigned)n);
  bool ok = c.write(data, n) == n;
  c.print("\r\n");
  return ok;
}

// Streams audio while the button is held, so no large RAM buffer is needed.
void talk() {
  connectWifi();
  if (WiFi.status() != WL_CONNECTED) { message("Voice", "No Wi-Fi"); delay(1500); return; }

  String url = SERVER_URL;
  url.remove(0, url.indexOf("//") + 2);
  int slash = url.indexOf('/');
  if (slash >= 0) url.remove(slash);
  int colon = url.indexOf(':');
  String host = colon >= 0 ? url.substring(0, colon) : url;
  int port = colon >= 0 ? url.substring(colon + 1).toInt() : (useTls() ? 443 : 80);

  message("Voice", "Connecting...");
  WiFiClient& c = transport();
  c.stop();
  if (!c.connect(host.c_str(), port)) { message("Voice", "Cannot reach server"); delay(2000); return; }
  c.printf("POST /device/voice HTTP/1.1\r\nHost: %s:%d\r\nAuthorization: Bearer %s\r\n"
           "Content-Type: application/octet-stream\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n",
           host.c_str(), port, DEVICE_TOKEN);

  message("Listening", "Release when done");
  static int32_t raw[512];
  static int16_t pcm[512];
  i2s_channel_enable(mic);
  uint32_t start = millis();
  bool ok = true;
  while (ok && digitalRead(PIN_TALK) == LOW && millis() - start < MAX_RECORD_MS) {
    size_t bytes = 0;
    if (i2s_channel_read(mic, raw, sizeof(raw), &bytes, 1000) != ESP_OK) break;
    int n = bytes / 4;
    for (int i = 0; i < n; i++) pcm[i] = constrain(raw[i] >> 14, -32768, 32767);  // lower shift = louder
    ok = sendChunk(c, (uint8_t*)pcm, n * 2);
  }
  i2s_channel_disable(mic);
  c.print("0\r\n\r\n");

  message("Voice", "Thinking...");
  c.setTimeout(100000);  // milliseconds
  uint32_t waited = millis();
  while (!c.available() && c.connected() && millis() - waited < 100000) delay(50);
  String statusLine = c.readStringUntil('\n');
  while (c.connected() || c.available()) {
    String header = c.readStringUntil('\n');
    if (header == "\r" || header.length() == 0) break;
  }
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, c);
  c.stop();

  if (statusLine.indexOf(" 200") < 0 || err) {
    message("Voice failed", err ? statusLine : String(doc["message"] | "unknown error"));
    delay(4000);
    draw();
    return;
  }
  setPage(0, "ANSWER", doc["answer"].as<JsonArray>());
  if (pageCount == 0) pageCount = 1;
  page = 0;
  offset = 0;
  status = "";
  holdUntil = millis() + 30000;  // keep the answer up before refreshing
  lastScroll = millis();
  draw();
}

void setupMic() {
  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  chan.dma_desc_num = 16;   // about half a second of buffer to ride out slow network writes
  chan.dma_frame_num = 511;
  ESP_ERROR_CHECK(i2s_new_channel(&chan, nullptr, &mic));
  i2s_std_config_t cfg = {
    .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(16000),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
    .gpio_cfg = { .mclk = I2S_GPIO_UNUSED, .bclk = (gpio_num_t)PIN_SCK, .ws = (gpio_num_t)PIN_WS,
                  .dout = I2S_GPIO_UNUSED, .din = (gpio_num_t)PIN_SD,
                  .invert_flags = { false, false, false } },
  };
  cfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
  ESP_ERROR_CHECK(i2s_channel_init_std_mode(mic, &cfg));
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_TALK, INPUT_PULLUP);
  pinMode(PIN_NEXT, INPUT_PULLUP);
  Wire.begin(PIN_SDA, PIN_SCL);
  if (!oled.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    Serial.println("OLED not found at 0x3C");
    while (true) delay(1000);
  }
  oled.setTextSize(1);
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextWrap(true);
  tls.setCACert(ROOT_CA);
  setupMic();
  refresh();
}

void loop() {
  if (digitalRead(PIN_TALK) == LOW) {
    delay(30);
    if (digitalRead(PIN_TALK) == LOW) talk();
    while (digitalRead(PIN_TALK) == LOW) delay(10);
  }
  if (digitalRead(PIN_NEXT) == LOW) {
    delay(30);
    if (digitalRead(PIN_NEXT) == LOW && pageCount > 0) {
      page = (page + 1) % pageCount;
      offset = 0;
      lastScroll = millis();
      draw();
      while (digitalRead(PIN_NEXT) == LOW) delay(10);
    }
  }
  if (pageCount > 0 && pages[page].count > VISIBLE && millis() - lastScroll > SCROLL_MS) {
    lastScroll = millis();
    offset = offset + VISIBLE >= pages[page].count ? 0 : offset + 1;
    draw();
  }
  if (millis() - lastRefresh > REFRESH_MS && (int32_t)(millis() - holdUntil) > 0) refresh();
  delay(10);
}
