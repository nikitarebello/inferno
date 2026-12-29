// Smart glasses HUD v4: ESP32-C3 SuperMini + 0.96" 160x80 ST7735 + 2 copper touch pads + analog mic.
// Talks to your inferno server over one WebSocket (cards down, voice up).
//
// Libraries: Adafruit GFX Library, Adafruit ST7735 and ST7789 Library, WebSockets (Markus Sattler), ArduinoJson (v7)
// Needs secrets.h and ca_cert.h in the same folder.
// Board: "ESP32C3 Dev Module", USB CDC On Boot: Enabled,
//        Partition Scheme: Huge APP (3MB No OTA). esp32 core 3.x.
//
// GESTURES (pad A = front, pad B = rear)
//   Swipe A -> B / B -> A : next / previous screen (on Focus, scrolls a long card first)
//   Tap                   : next card (Home/Focus)  |  next row (Agenda)
//   Double tap            : DONE - on a task card this also completes the task on the server
//   Long press A          : TALK. Stops after you pause, or tap to send (8 s maximum)
//   Long press B          : Focus = snooze the card 10 min  |  other screens = sleep the display

#include <Arduino.h>
#include <SPI.h>
#include <WiFi.h>
#include <WebSocketsClient.h>
#include <ArduinoJson.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>
#include <Fonts/FreeSans9pt7b.h>
#include <Fonts/FreeSansBold9pt7b.h>
#include "soc/gpio_reg.h"
#include "soc/soc.h"
#include <time.h>
#include "esp_adc/adc_continuous.h"
#include "secrets.h"
#include "ca_cert.h"

// ---------------- pins ----------------
#define TFT_SCK  4
#define TFT_MOSI 6
#define TFT_CS   7
#define TFT_DC   20            // was GPIO1: the mic needs that ADC pin
#define TFT_RST  0
#define TFT_BLK  10
#define PAD_A    3
#define PAD_B    5
#define MIC_PIN  1             // GPIO1 = ADC1 channel 1
#define MIC_CHANNEL ADC_CHANNEL_1

// ---------------- config ----------------
#define DEBUG_TOUCH 0
#define MIC_TEST 0             // 1 = show a live mic meter only (no WiFi). Use it to check your wiring.
const int MIC_GAIN = 8;        // software gain; the server also normalises the volume
const uint32_t REC_MAX_MS = 8000, REC_SILENCE_MS = 1200, ANSWER_WAIT_MS = 60000;
const int W = 160, H = 80;
const bool MIRROR_HUD = false;
const uint8_t BRIGHTNESS = 180;
#define BACKLIGHT_PWM 0                // 0 = backlight fully on/off (quietest for the touch pads); 1 = dimmable but noisier
const uint32_t AUTO_SLEEP_MS = 10000;
const uint32_t TAP_MS = 250, LONG_MS = 600, SWIPE_MS = 300, SWIPE_RELEASE_MS = 150;
const uint32_t DOUBLE_GAP_MS = 300;    // max pause between the two taps of a double tap
const uint32_t TRANSITION_MS = 180;
const int WRAP_COLS = 24;              // characters per line in the reader (6 px each)
const int LINE_H = 9, VIEW_TOP = 12, VIEW_H = 66, SCROLL_STEP = 27;   // a swipe scrolls 3 lines
const int MAXL = 48;                   // max wrapped lines per card

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
const uint16_t C_BLACK = 0;
const uint16_t C_PHOS  = rgb(124, 255, 178);
const uint16_t C_DIM   = rgb(95, 191, 140);
const uint16_t C_FAINT = rgb(29, 74, 50);
const uint16_t C_SOFT  = rgb(200, 255, 224);
const uint16_t C_WARN  = rgb(255, 190, 90);

void backlight(uint8_t level) {
#if BACKLIGHT_PWM
  analogWrite(TFT_BLK, level);
#else
  digitalWrite(TFT_BLK, level ? HIGH : LOW);
#endif
}

Adafruit_ST7735 tft(&SPI, TFT_CS, TFT_DC, TFT_RST);
GFXcanvas16 cNew(W, H), cOld(W, H);
static uint16_t frame[W * H];

// ======================================================
// Touch: single-pin RC charge-time, hardened against WiFi / display noise
//  - median of 7 readings per pad (one noisy reading cannot matter)
//  - a touch must persist 40 ms and 4 readings in a row before it counts
//  - thresholds adapt to the live noise level (baseline + deviation)
//  - both pads "touched" at the same instant = electrical noise, ignored
//  - the noise floor is re-learned for 1.5 s whenever WiFi/server state changes
// ======================================================
struct Pad { uint8_t pin; float base; float dev; float thrOn; float thrOff; uint32_t raw; bool t; uint8_t cnt; uint32_t candSince; uint32_t since; uint32_t glitches; };
Pad pads[2] = {{PAD_A, 0, 3, 0, 0, 0, false, 0, 0, 0, 0}, {PAD_B, 0, 3, 0, 0, 0, false, 0, 0, 0, 0}};
uint32_t touchHoldoffUntil = 0;      // while now < this, touch only learns and reports "not touched"

uint32_t measureOnce(uint8_t pin) {
  pinMode(pin, OUTPUT);
  digitalWrite(pin, LOW);
  delayMicroseconds(20);
  pinMode(pin, INPUT);
  const uint32_t mask = 1u << pin;
  uint32_t n = 0;
  while (!(REG_READ(GPIO_IN_REG) & mask) && n < 4000) n++;
  return n;
}

uint32_t sample(uint8_t pin) {       // median of 7
  uint32_t v[7];
  for (int i = 0; i < 7; i++) v[i] = measureOnce(pin);
  for (int i = 1; i < 7; i++) { uint32_t x = v[i]; int j = i - 1; while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; } v[j + 1] = x; }
  return v[3];
}

void calibratePad(int idx) {         // learn the untouched level (keep fingers off)
  Pad &p = pads[idx];
  uint32_t v[30]; float sum = 0;
  for (int k = 0; k < 30; k++) { v[k] = sample(p.pin); sum += v[k]; delay(4); }
  p.base = sum / 30.0f;
  float d = 0; for (int k = 0; k < 30; k++) d += fabsf((float)v[k] - p.base);
  p.dev = max(2.0f, d / 30.0f);
}

bool updatePad(int idx) {
  Pad &p = pads[idx];
  uint32_t now = millis();
  p.raw = sample(p.pin);
  float fr = (float)p.raw;
  p.thrOn  = p.base + max(p.base * 0.5f + 30.0f, 6.0f * p.dev + 20.0f);
  p.thrOff = p.base + max(p.base * 0.25f + 15.0f, 3.0f * p.dev + 10.0f);

  if (now < touchHoldoffUntil) {                           // re-learn the noise floor quickly, report untouched
    float err = fr - p.base;
    p.base += err * 0.25f; p.dev += (fabsf(err) - p.dev) * 0.25f;
    p.t = false; p.cnt = 0;
    return false;
  }

  bool cand = p.t ? (fr > p.thrOff) : (fr > p.thrOn);
  if (cand != p.t) {                                       // looks like a change: demand it persists
    if (p.cnt == 0) p.candSince = now;
    if (p.cnt < 255) p.cnt++;
    if (p.cnt >= 4 && (now - p.candSince) >= 40) { p.t = cand; p.cnt = 0; p.since = now; }
  } else if (p.cnt > 0) {                                  // a blip that did not last: ignored
    p.glitches++; p.cnt = 0;
  }

  if (!p.t && fr < p.thrOn) {                              // learn only from quiet readings
    float err = fr - p.base;
    p.base += err / 32.0f; p.dev += (fabsf(err) - p.dev) / 16.0f;
  }
  if (p.t && (now - p.since) > 5000) {                     // "touched" for 5 s is drift, not a finger
    p.base = fr; p.dev = 3; p.t = false; p.cnt = 0;
  }
  return p.t;
}

#define G_NONE 0
#define G_TAP 1
#define G_LONG 2
#define G_SWIPE_FWD 3
#define G_SWIPE_BACK 4
#define G_DOUBLE 5
#define G_TALK 6
const uint32_t GHOST_MS = 15;          // two pads touched within this = noise, not a finger

int readGesture() {
  static bool prev[2] = {false, false}, consumed[2] = {false, false}, longFired[2] = {false, false};
  static uint32_t downAt[2] = {0, 0}, upAt[2] = {0, 0};
  static bool waitSecond = false, ghost = false;
  static uint32_t firstTapAt = 0;
  bool cur[2];
  cur[0] = updatePad(0);
  cur[1] = updatePad(1);
  uint32_t now = millis();
  int g = G_NONE;

  if (now < touchHoldoffUntil) {                           // still learning the noise floor
    prev[0] = prev[1] = false; waitSecond = false; ghost = false;
    return G_NONE;
  }

  bool d0 = cur[0] && !prev[0], d1 = cur[1] && !prev[1];
  if (!ghost && ((d0 && d1) || (d0 && cur[1] && (now - downAt[1]) < GHOST_MS) || (d1 && cur[0] && (now - downAt[0]) < GHOST_MS))) {
    ghost = true; waitSecond = false; consumed[0] = consumed[1] = true;
  }
  if (ghost) {                                             // ignore everything until both pads are quiet again
    if (!cur[0] && !cur[1]) ghost = false;
    prev[0] = cur[0]; prev[1] = cur[1];
    return G_NONE;
  }

  for (int i = 0; i < 2; i++) {
    int o = 1 - i;
    if (cur[i] && !prev[i]) {                              // finger arrived
      downAt[i] = now; consumed[i] = false; longFired[i] = false;
      bool otherRecent = !consumed[o] && downAt[o] != 0 && (now - downAt[o]) < SWIPE_MS &&
                         (prev[o] || (now - upAt[o]) < SWIPE_RELEASE_MS);
      if (otherRecent) {                                   // A then B = forward, B then A = back
        g = (i == 1) ? G_SWIPE_FWD : G_SWIPE_BACK;
        consumed[0] = consumed[1] = true;
        waitSecond = false;
      }
    }
    if (!cur[i] && prev[i]) {                              // finger left
      upAt[i] = now;
      if (!consumed[i] && !longFired[i] && (now - downAt[i]) < TAP_MS) {
        if (waitSecond && (downAt[i] - firstTapAt) < DOUBLE_GAP_MS) { waitSecond = false; g = G_DOUBLE; }
        else { waitSecond = true; firstTapAt = now; }
      }
    }
    if (cur[i] && !consumed[i] && !longFired[i] && !prev[o] && (now - downAt[i]) > LONG_MS) {
      longFired[i] = true; waitSecond = false; g = (i == 0) ? G_TALK : G_LONG;
    }
    prev[i] = cur[i];
  }
  if (waitSecond && !prev[0] && !prev[1] && (now - firstTapAt) > DOUBLE_GAP_MS) { waitSecond = false; g = G_TAP; }

#if DEBUG_TOUCH
  static uint32_t lastPrint = 0;
  if (now - lastPrint > 250) {
    lastPrint = now;
    for (int i = 0; i < 2; i++)
      Serial.printf("%c raw=%lu base=%.0f dev=%.1f on=%.0f %s glitches=%lu   ", i ? 'B' : 'A',
                    pads[i].raw, pads[i].base, pads[i].dev, pads[i].thrOn, pads[i].t ? "TOUCH" : "-", pads[i].glitches);
    Serial.println();
  }
#endif
  return g;
}

// ======================================================
// Data pushed from the server
// ======================================================
enum Screen { S_HOME, S_AGENDA, S_FOCUS, S_COUNT };
int screen = S_HOME, fromScreen = S_HOME, transDir = 1;
bool trans = false, dirty = true, asleep = false, animNeeded = false;
uint32_t transStart = 0, lastActivity = 0, lastDraw = 0, flashUntil = 0, sleepAfter = AUTO_SLEEP_MS;
int toastIdx = 0, agendaSel = 0;          // toastIdx = the card shown on Home AND Focus
int scrollTarget = 0, scrollMax = 0;      // reader scrolling (pixels)
float scrollCur = 0;

WebSocketsClient ws;
bool wifiOk = false, wsUp = false, wsStarted = false;
String stateTime = "--:--", stateNext = "", flashMsg = "";

const int MAX_CARDS = 8;
String cardId[MAX_CARDS], cardTitle[MAX_CARDS], cardBody[MAX_CARDS];
int cardPri[MAX_CARDS];
uint32_t cardStart[MAX_CARDS], cardTtlMs[MAX_CARDS];
int cardCount = 0;

String agendaTime[3], agendaTitle[3];
int agendaCount = 0;

String wl[MAXL];                           // wrapped lines for the reader
uint8_t wk[MAXL];                          // 0 = title line, 1 = body line
int wlCount = 0;

int findCard(const char* id) {
  for (int i = 0; i < cardCount; i++) if (cardId[i] == id) return i;
  return -1;
}

void resetScroll() { scrollTarget = 0; scrollCur = 0; }

void removeCardAt(int i) {
  for (int k = i; k < cardCount - 1; k++) {
    cardId[k] = cardId[k + 1]; cardTitle[k] = cardTitle[k + 1]; cardBody[k] = cardBody[k + 1];
    cardPri[k] = cardPri[k + 1]; cardStart[k] = cardStart[k + 1]; cardTtlMs[k] = cardTtlMs[k + 1];
  }
  if (cardCount > 0) cardCount--;
  if (toastIdx >= cardCount) toastIdx = 0;
  resetScroll();
}

int addCard(const char* id, const char* title, const char* body, int pri, uint32_t ttlSec) {
  int i = findCard(id);
  if (i < 0) {
    if (cardCount == MAX_CARDS) {              // full: drop the oldest of the LOWEST priority, never an urgent one
      int victim = 0;
      for (int k = 1; k < cardCount; k++) if (cardPri[k] < cardPri[victim]) victim = k;
      removeCardAt(victim);
    }
    i = cardCount++;
  }
  cardId[i] = id; cardTitle[i] = title; cardBody[i] = body; cardPri[i] = pri;
  cardStart[i] = millis(); cardTtlMs[i] = ttlSec * 1000UL;
  return i;
}

// ======================================================
// Text helpers
// ======================================================
void centerText(GFXcanvas16 &c, const char* s, int y, uint16_t col, const GFXfont* f) {
  int16_t x1, y1; uint16_t w, h;
  c.setFont(f);
  c.getTextBounds(s, 0, y, &x1, &y1, &w, &h);
  c.setCursor((W - (int)w) / 2 - x1, y);
  c.setTextColor(col);
  c.print(s);
  c.setFont(NULL);
}

String fit(GFXcanvas16 &c, String s, const GFXfont* f, int maxW) {
  int16_t x1, y1; uint16_t w, h;
  bool cut = false;
  c.setFont(f);
  while (s.length() > 1) {
    c.getTextBounds(s.c_str(), 0, 0, &x1, &y1, &w, &h);
    if ((int)w <= maxW) break;
    s.remove(s.length() - 1); cut = true;
  }
  c.setFont(NULL);
  if (cut && s.length() > 3) { s.remove(s.length() - 2); s += ".."; }
  return s;
}

String clip(String s, int n) { if ((int)s.length() > n) { s = s.substring(0, n - 2); s += ".."; } return s; }

bool titleTooWide(GFXcanvas16 &c, const String &t) {
  int16_t x1, y1; uint16_t w, h;
  c.setFont(&FreeSansBold9pt7b);
  c.getTextBounds(t.c_str(), 0, 0, &x1, &y1, &w, &h);
  c.setFont(NULL);
  return (int)w > W - 12;
}

void addLine(const String &l, uint8_t kind) {
  if (wlCount < MAXL) { wl[wlCount] = l; wk[wlCount] = kind; wlCount++; }
}

// word-wrap s into wl[] at `cols` characters per line
void wrapInto(const String &s, int cols, uint8_t kind) {
  String line = "";
  int i = 0, n = s.length();
  while (i < n && wlCount < MAXL) {
    int j = i;
    while (j < n && s[j] != ' ') j++;
    String w = s.substring(i, j);
    i = j + 1;
    if (w.length() == 0) continue;
    while ((int)w.length() > cols) {           // a word longer than a line: break it
      if (line.length()) { addLine(line, kind); line = ""; }
      addLine(w.substring(0, cols), kind);
      w = w.substring(cols);
    }
    if (line.length() && (int)(line.length() + 1 + w.length()) > cols) { addLine(line, kind); line = w; }
    else line = line.length() ? line + " " + w : w;
  }
  if (line.length()) addLine(line, kind);
}

// ======================================================
// Drawing
// ======================================================
void drawFlash(GFXcanvas16 &c) {
  if (millis() >= flashUntil || !flashMsg.length()) return;
  int w = 6 * flashMsg.length() + 14;
  c.fillRoundRect((W - w) / 2, 64, w, 14, 3, C_FAINT);
  c.setTextColor(C_PHOS); c.setCursor((W - w) / 2 + 7, 67); c.print(flashMsg);
}

void drawHome(GFXcanvas16 &c) {
  c.fillScreen(C_BLACK); c.setFont(NULL); c.setTextSize(1);
  c.setTextColor(C_PHOS); c.setCursor(4, 4); c.print(stateTime);
  const char* r = wsUp ? "ONLINE" : (wifiOk ? "SERVER..." : "OFFLINE");
  c.setTextColor(wsUp ? C_DIM : C_WARN); c.setCursor(W - 4 - 6 * strlen(r), 4); c.print(r);

  if (cardCount > 0) {
    int i = toastIdx % cardCount;
    centerText(c, fit(c, cardTitle[i], &FreeSans9pt7b, W - 12).c_str(), 46, C_PHOS, &FreeSans9pt7b);
  } else {
    centerText(c, "All clear", 46, C_DIM, &FreeSans9pt7b);
  }
  if (stateNext.length()) {
    c.setTextColor(C_DIM); c.setCursor(4, 70); c.print(clip(String("NEXT ") + stateNext, 18));
  }
  if (cardCount > 0) {
    String n = String(toastIdx % cardCount + 1) + "/" + String(cardCount);
    c.setTextColor(C_PHOS); c.setCursor(W - 4 - 6 * n.length(), 70); c.print(n);
  }
  drawFlash(c);
}

void drawAgenda(GFXcanvas16 &c) {
  animNeeded = false;
  c.fillScreen(C_BLACK); c.setFont(NULL); c.setTextSize(1);
  c.setTextColor(C_DIM); c.setCursor(4, 2); c.print("TODAY");
  if (agendaCount == 0) { centerText(c, "No events", 40, C_DIM, NULL); return; }
  for (int i = 0; i < agendaCount; i++) {
    int y = 14 + i * 22; bool sel = (i == agendaSel);
    c.fillRect(4, y, 3, 18, sel ? C_PHOS : C_FAINT);
    c.setTextColor(sel ? C_PHOS : C_DIM);
    c.setCursor(12, y + 1); c.print(agendaTime[i]);
    String t = agendaTitle[i];
    if (sel && t.length() > 24) {              // long title on the selected row: slide it across
      int cyc = t.length() * 6 + 30;
      int tt = (millis() / 40) % (cyc + 20);
      int off = tt < 20 ? 0 : tt - 20;         // short pause before it starts moving
      c.setCursor(12 - off, y + 10); c.print(t);
      c.fillRect(0, y, 11, 18, C_BLACK); c.fillRect(4, y, 3, 18, C_PHOS);   // re-cover the left margin
      animNeeded = true;
    } else {
      c.setCursor(12, y + 10); c.print(clip(t, 24));
    }
  }
}

// Long cards: the whole title + body, word-wrapped, scrolled by swiping.
void drawFocusReader(GFXcanvas16 &c, int i) {
  wlCount = 0;
  wrapInto(cardTitle[i], WRAP_COLS, 0);
  int titleLines = wlCount;
  wrapInto(cardBody[i], WRAP_COLS, 1);
  int gap = (titleLines > 0 && wlCount > titleLines) ? 4 : 0;
  int contentH = wlCount * LINE_H + gap + 2;
  scrollMax = max(0, contentH - VIEW_H);
  if (scrollTarget > scrollMax) scrollTarget = scrollMax;
  int sy = (int)(scrollCur + 0.5f);

  c.fillScreen(C_BLACK); c.setFont(NULL); c.setTextSize(1);
  for (int k = 0; k < wlCount; k++) {
    int y = VIEW_TOP + 2 + k * LINE_H + (k >= titleLines ? gap : 0) - sy;
    if (y < VIEW_TOP - 8 || y > H) continue;
    c.setTextColor(wk[k] == 0 ? C_PHOS : C_SOFT);
    c.setCursor(6, y); c.print(wl[k]);
  }
  c.fillRect(0, 0, W, VIEW_TOP, C_BLACK);      // header drawn over any text scrolled up under it
  c.setTextColor(C_DIM); c.setCursor(4, 2); c.print(stateTime);
  String pos = String(i + 1) + "/" + String(cardCount);
  c.setCursor((W - 6 * pos.length()) / 2, 2); c.print(pos);
  const char* tag = cardPri[i] >= 2 ? "URGENT" : "NOTE";
  c.setTextColor(cardPri[i] >= 2 ? C_WARN : C_DIM); c.setCursor(W - 4 - 6 * strlen(tag), 2); c.print(tag);
  if (scrollMax > 0) {                         // scrollbar
    int trackH = H - VIEW_TOP - 2;
    int thumbH = max(6, trackH * VIEW_H / contentH);
    int thumbY = VIEW_TOP + (trackH - thumbH) * sy / scrollMax;
    c.fillRect(W - 3, VIEW_TOP, 2, trackH, C_FAINT);
    c.fillRect(W - 3, thumbY, 2, thumbH, C_PHOS);
  }
  drawFlash(c);
}

void drawFocus(GFXcanvas16 &c) {
  static String lastId = "";
  if (cardCount == 0) {
    scrollMax = 0;
    c.fillScreen(C_BLACK); c.setFont(NULL); c.setTextSize(1);
    c.setTextColor(C_DIM); c.setCursor(4, 4); c.print(stateTime);
    centerText(c, "All clear", 40, C_PHOS, &FreeSansBold9pt7b);
    const char* sub = "nothing pending";
    c.setTextColor(C_SOFT); c.setCursor((W - 6 * (int)strlen(sub)) / 2, 52); c.print(sub);
    drawFlash(c);
    return;
  }
  int i = toastIdx % cardCount;
  if (cardId[i] != lastId) { lastId = cardId[i]; resetScroll(); }

  if (titleTooWide(c, cardTitle[i]) || cardBody[i].length() > 24) { drawFocusReader(c, i); return; }

  scrollMax = 0;                               // short card: big, centred layout
  c.fillScreen(C_BLACK); c.setFont(NULL); c.setTextSize(1);
  c.setTextColor(C_DIM); c.setCursor(4, 4); c.print(stateTime);
  String pos = String(i + 1) + "/" + String(cardCount);
  c.setCursor((W - 6 * pos.length()) / 2, 4); c.print(pos);
  const char* tag = cardPri[i] >= 2 ? "URGENT" : "NOTE";
  c.setTextColor(cardPri[i] >= 2 ? C_WARN : C_DIM); c.setCursor(W - 4 - 6 * strlen(tag), 4); c.print(tag);
  centerText(c, cardTitle[i].c_str(), 40, C_PHOS, &FreeSansBold9pt7b);
  c.setTextColor(C_SOFT); c.setCursor((W - 6 * (int)cardBody[i].length()) / 2, 50); c.print(cardBody[i]);
  uint32_t el = millis() - cardStart[i];
  int fill = (el >= cardTtlMs[i]) ? 0 : (int)((W - 20) * (uint64_t)(cardTtlMs[i] - el) / cardTtlMs[i]);
  c.fillRect(10, 68, W - 20, 4, C_FAINT);
  c.fillRect(10, 68, fill, 4, C_PHOS);
  drawFlash(c);
}

void render(int s, GFXcanvas16 &c) {
  if (s == S_HOME) drawHome(c); else if (s == S_AGENDA) drawAgenda(c); else drawFocus(c);
}

bool voiceScreen(GFXcanvas16 &c);      // draws the Listening / Thinking screen when active

void flushFrame() {
  if (MIRROR_HUD) for (int y = 0; y < H; y++) {
    uint16_t* row = frame + y * W;
    for (int a = 0, b = W - 1; a < b; a++, b--) { uint16_t tmp = row[a]; row[a] = row[b]; row[b] = tmp; }
  }
  tft.drawRGBBitmap(0, 0, frame, W, H);
}

void drawFrame() {
  uint32_t now = millis();
  if (voiceScreen(cNew)) {
    trans = false;
    memcpy(frame, cNew.getBuffer(), sizeof(frame));
  } else if (trans) {
    float t = (now - transStart) / (float)TRANSITION_MS;
    if (t >= 1.0f) { t = 1.0f; trans = false; }
    float e = 1.0f - powf(1.0f - t, 3.0f);
    int off = (int)(e * W); if (off > W) off = W;
    render(fromScreen, cOld); render(screen, cNew);
    uint16_t* bo = cOld.getBuffer(); uint16_t* bn = cNew.getBuffer();
    for (int y = 0; y < H; y++) {
      uint16_t *o = bo + y * W, *n = bn + y * W, *f = frame + y * W;
      if (transDir > 0) { memcpy(f, o + off, (W - off) * 2); memcpy(f + (W - off), n, off * 2); }
      else              { memcpy(f, n + (W - off), off * 2); memcpy(f + off, o, (W - off) * 2); }
    }
  } else {
    render(screen, cNew);
    memcpy(frame, cNew.getBuffer(), sizeof(frame));
  }
  flushFrame();
  lastDraw = now;
}

void gotoScreen(int s, int dir) {
  if (s == screen) return;
  fromScreen = screen; screen = s; transDir = dir; trans = true; transStart = millis();
}
void startTransition(int dir) { gotoScreen((screen + dir + S_COUNT) % S_COUNT, dir); }

void sleepDisplay() { asleep = true; backlight(0); }
void wakeDisplay()  { asleep = false; backlight(BRIGHTNESS); dirty = true; }

void animateScroll() {                         // ease the text toward its target position
  float d = scrollTarget - scrollCur;
  if (fabsf(d) > 0.5f) { scrollCur += d * 0.3f; dirty = true; }
  else if (scrollCur != (float)scrollTarget) { scrollCur = scrollTarget; dirty = true; }
}

// ======================================================
// Microphone: ADC + DMA at 32 kHz, averaged down to 16 kHz
// ======================================================
adc_continuous_handle_t adc = NULL;
static uint8_t adcBuf[1024];
static int16_t pcm[512];                   // one 32 ms packet
int pcmN = 0;
float dcLevel = -1;
int32_t pairSum = 0; int pairN = 0;

enum Voice { V_IDLE, V_LISTEN, V_WAIT };
Voice voice = V_IDLE;
uint32_t voiceStart = 0, lastLoud = 0, sampleTotal = 0;
float noiseFloor = 1e9, level = 0;
int chunkCount = 0, loudChunks = 0;

void micBegin() {
  adc_continuous_handle_cfg_t hc = {};
  hc.max_store_buf_size = 32768;           // about 250 ms, rides out slow network writes
  hc.conv_frame_size = sizeof(adcBuf);
  ESP_ERROR_CHECK(adc_continuous_new_handle(&hc, &adc));
  adc_digi_pattern_config_t pat = {};
  pat.atten = ADC_ATTEN_DB_12;
  pat.channel = MIC_CHANNEL;
  pat.unit = ADC_UNIT_1;
  pat.bit_width = 12;
  adc_continuous_config_t cfg = {};
  cfg.pattern_num = 1;
  cfg.adc_pattern = &pat;
  cfg.sample_freq_hz = 32000;
  cfg.conv_mode = ADC_CONV_SINGLE_UNIT_1;
  cfg.format = ADC_DIGI_OUTPUT_FORMAT_TYPE2;
  ESP_ERROR_CHECK(adc_continuous_config(adc, &cfg));
}

void sendPacket() {
  float sum = 0;
  for (int i = 0; i < pcmN; i++) { float v = pcm[i] / (float)MIC_GAIN; sum += v * v; }
  level = sqrtf(sum / max(1, pcmN));       // RMS in ADC counts
  uint32_t now = millis();
  if (chunkCount++ < 10) noiseFloor = min(noiseFloor, level);
  else if (level > noiseFloor * 2.5f + 8.0f) { loudChunks++; lastLoud = now; }
  if (wsUp) ws.sendBIN((uint8_t*)pcm, pcmN * 2);
  pcmN = 0;
}

// Moves everything waiting in the DMA buffer into packets. Returns false when nothing was waiting.
bool micPump(bool send) {
  uint32_t got = 0;
  if (adc_continuous_read(adc, adcBuf, sizeof(adcBuf), &got, 0) != ESP_OK || got == 0) return false;
  for (uint32_t i = 0; i < got; i += SOC_ADC_DIGI_RESULT_BYTES) {
    adc_digi_output_data_t *d = (adc_digi_output_data_t*)&adcBuf[i];
    if (d->type2.channel != MIC_CHANNEL) continue;
    pairSum += d->type2.data;
    if (++pairN < 2) continue;
    float x = pairSum / 2.0f; pairSum = 0; pairN = 0;
    if (dcLevel < 0) dcLevel = x;
    dcLevel += (x - dcLevel) / 256.0f;     // remove the bias voltage
    int32_t y = (int32_t)((x - dcLevel) * MIC_GAIN);
    pcm[pcmN++] = (int16_t)constrain(y, -32768, 32767);
    sampleTotal++;
    if (pcmN == 512) { if (send) sendPacket(); else pcmN = 0; }
  }
  return true;
}

void showFlash(const String &msg, uint32_t ms) { flashMsg = msg; flashUntil = millis() + ms; dirty = true; }

void startTalking() {
  if (voice != V_IDLE) return;
  if (!wsUp) { showFlash("No server", 1500); return; }
  WiFi.setSleep(false);                    // power saving adds gaps while streaming
  pcmN = 0; dcLevel = -1; pairSum = 0; pairN = 0; sampleTotal = 0;
  noiseFloor = 1e9; level = 0; chunkCount = 0; loudChunks = 0;
  ws.sendTXT("{\"t\":\"audio_start\"}");
  adc_continuous_start(adc);
  voice = V_LISTEN; voiceStart = lastLoud = millis(); dirty = true;
}

void stopTalking(bool send) {
  if (voice != V_LISTEN) return;
  for (int i = 0; i < 40 && micPump(send); i++) {}      // drain what is buffered (bounded)
  adc_continuous_stop(adc);
  if (send && pcmN) sendPacket();
  WiFi.setSleep(true);
  if (!send || !wsUp) { voice = V_IDLE; showFlash("Voice cancelled", 1500); return; }
  uint32_t ms = max((uint32_t)1, millis() - voiceStart);
  uint32_t rate = (uint64_t)sampleTotal * 1000 / ms;   // measured, so speech is not sped up or slowed
  if (rate < 14000 || rate > 18000) rate = 16000;
  ws.sendTXT(String("{\"t\":\"audio_end\",\"rate\":") + rate + "}");
  voice = V_WAIT; voiceStart = millis(); dirty = true;
}

void voiceLoop() {
  uint32_t now = millis();
  if (voice == V_LISTEN) {
    if (!wsUp) { stopTalking(false); return; }
    for (int i = 0; i < 8 && micPump(true); i++) {}
    bool paused = loudChunks >= 3 && now - lastLoud > REC_SILENCE_MS;
    if (paused || now - voiceStart > REC_MAX_MS) stopTalking(true);
  } else if (voice == V_WAIT && now - voiceStart > ANSWER_WAIT_MS) {
    voice = V_IDLE; showFlash("No answer", 2500);
  }
  if (voice != V_IDLE) lastActivity = now;               // never sleep mid-request
}

void drawVoice(GFXcanvas16 &c) {
  c.fillScreen(C_BLACK); c.setFont(NULL); c.setTextSize(1);
  if (voice == V_LISTEN) {
    centerText(c, "Listening", 30, C_PHOS, &FreeSansBold9pt7b);
    int bar = min(W - 20, (int)(level / 4));
    c.fillRect(10, 44, W - 20, 8, C_FAINT);
    c.fillRect(10, 44, bar, 8, C_PHOS);
    c.setTextColor(C_DIM); c.setCursor(44, 64); c.print("tap to send");
  } else {
    centerText(c, "Thinking...", 44, C_PHOS, &FreeSansBold9pt7b);
  }
}

bool voiceScreen(GFXcanvas16 &c) { if (voice == V_IDLE) return false; drawVoice(c); return true; }

void micTest() {                                         // live meter, never returns
  adc_continuous_start(adc);
  uint32_t shown = 0; float lo = 1e9, hi = -1e9, sum = 0; uint32_t n = 0;
  while (true) {
    uint32_t got = 0;
    if (adc_continuous_read(adc, adcBuf, sizeof(adcBuf), &got, 20) == ESP_OK)
      for (uint32_t i = 0; i < got; i += SOC_ADC_DIGI_RESULT_BYTES) {
        float v = ((adc_digi_output_data_t*)&adcBuf[i])->type2.data;
        lo = min(lo, v); hi = max(hi, v); sum += v; n++;
      }
    if (millis() - shown > 150 && n) {
      shown = millis();
      int mean = sum / n, pp = hi - lo;
      cNew.fillScreen(C_BLACK); cNew.setFont(NULL); cNew.setTextColor(C_PHOS);
      cNew.setCursor(4, 4);  cNew.print("MIC TEST");
      cNew.setCursor(4, 22); cNew.printf("bias  %4d / 4095", mean);
      cNew.setCursor(4, 34); cNew.printf("swing %4d", pp);
      cNew.fillRect(4, 52, W - 8, 10, C_FAINT);
      cNew.fillRect(4, 52, min(W - 8, pp / 6), 10, C_PHOS);
      tft.drawRGBBitmap(0, 0, cNew.getBuffer(), W, H);
      Serial.printf("bias=%d swing=%d\n", mean, pp);
      lo = 1e9; hi = -1e9; sum = 0; n = 0;
    }
  }
}

// ======================================================
// Network: WiFi (non-blocking) + WebSocket
// ======================================================
void sendEvent(const char* type, const String &id, int minutes) {
  if (!wsUp) return;
  JsonDocument d;
  d["t"] = type; d["id"] = id;
  if (minutes > 0) d["min"] = minutes;
  String out; serializeJson(d, out);
  ws.sendTXT(out);
}

void onNewCard(int idx, int pri) {
  if (pri <= 0) return;                        // silent: appears when you next wake the display
  if (asleep) wakeDisplay();
  lastActivity = millis();
  sleepAfter = (pri >= 2) ? 20000 : AUTO_SLEEP_MS;
  toastIdx = idx; resetScroll();
  if (pri >= 2) gotoScreen(S_FOCUS, +1); else gotoScreen(S_HOME, -1);
}

void handleMessage(const char* data, size_t len) {
  JsonDocument doc;
  if (deserializeJson(doc, data, len)) return;
  const char* t = doc["t"] | "";
  if (!strcmp(t, "card")) {
    int pri = doc["pri"] | 1;
    const char* id = doc["id"] | "";
    bool isNew = findCard(id) < 0;             // an update to a card we hold must not wake the display
    int idx = addCard(id, doc["title"] | "", doc["body"] | "", pri, doc["ttl"] | 600);
    if (isNew) {
      onNewCard(idx, pri);
      if (!strncmp(id, "ans:", 4)) { sleepAfter = 30000; if (voice == V_WAIT) voice = V_IDLE; }
    }
  } else if (!strcmp(t, "sync")) {             // drop cards the server no longer has
    String shown = cardCount ? cardId[toastIdx % cardCount] : String("");
    for (int i = cardCount - 1; i >= 0; i--) {
      bool keep = false;
      for (JsonVariant v : doc["ids"].as<JsonArray>()) if (cardId[i] == (v | "")) keep = true;
      if (!keep) removeCardAt(i);
    }
    int at = findCard(shown.c_str());
    if (at >= 0) toastIdx = at;
  } else if (!strcmp(t, "error")) {
    if (voice == V_WAIT) voice = V_IDLE;
    flashMsg = String(doc["msg"] | "Error").substring(0, 22); flashUntil = millis() + 3000;
    if (asleep) wakeDisplay();
  } else if (!strcmp(t, "agenda")) {
    agendaCount = 0;
    JsonArray items = doc["items"].as<JsonArray>();
    for (JsonObject it : items) {
      if (agendaCount >= 3) break;
      agendaTime[agendaCount] = String(it["time"] | "");
      agendaTitle[agendaCount] = String(it["title"] | "");
      agendaCount++;
    }
    if (agendaSel >= agendaCount) agendaSel = 0;
  } else if (!strcmp(t, "state")) {
    stateTime = String(doc["time"] | "--:--");
    stateNext = String(doc["next"] | "");
  }
  dirty = true;
}

void onWsEvent(WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_CONNECTED:
      wsUp = true; dirty = true; touchHoldoffUntil = millis() + 1500;
      Serial.println("[ws] connected");
      ws.sendTXT("{\"t\":\"hello\",\"dev\":\"glasses1\"}");
      break;
    case WStype_DISCONNECTED:
      if (wsUp) Serial.println("[ws] disconnected");
      wsUp = false; dirty = true; touchHoldoffUntil = millis() + 1500;
      break;
    case WStype_TEXT:
      handleMessage((const char*)payload, length);
      break;
    default: break;
  }
}

void startWs() {
#if USE_TLS
  ws.beginSslWithCA(SERVER_HOST, SERVER_PORT, "/ws", ROOT_CA);
#else
  ws.begin(SERVER_HOST, SERVER_PORT, "/ws");
#endif
  String auth = String("Authorization: Bearer ") + DEVICE_TOKEN;
  ws.setExtraHeaders(auth.c_str());            // must come after begin()
  ws.onEvent(onWsEvent);
  ws.setReconnectInterval(3000);
  ws.enableHeartbeat(15000, 5000, 2);
}

void wifiLoop() {
  static uint32_t lastTry = 0;
  static int idx = 0;
  bool ok = (WiFi.status() == WL_CONNECTED);
  if (ok != wifiOk) {
    wifiOk = ok; dirty = true; touchHoldoffUntil = millis() + 1500;
    if (ok) {
      Serial.printf("[wifi] connected to %s, ip %s\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
      configTime(0, 0, "pool.ntp.org", "time.google.com");   // certificate checks need the date
    } else Serial.println("[wifi] lost");
  }
  if (ok) return;
  if (lastTry == 0 || millis() - lastTry > 12000) {   // try the next saved network every 12 s
    lastTry = millis();
    Serial.printf("[wifi] trying %s\n", WIFI_SSID[idx]);
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID[idx], WIFI_PASS[idx]);
    idx = (idx + 1) % WIFI_COUNT;
  }
}

// ======================================================
// Gestures -> actions
// ======================================================
void dismissShown() {                          // DONE: tell the server, which also cancels later reminders
  if (cardCount == 0) return;
  int i = toastIdx % cardCount;
  sendEvent("done", cardId[i], 0);
  removeCardAt(i);
  flashMsg = "Done"; flashUntil = millis() + 1500;
}

void snoozeShown() {
  if (cardCount == 0) return;
  int i = toastIdx % cardCount;
  sendEvent("snooze", cardId[i], 10);
  removeCardAt(i);
  flashMsg = "Snoozed 10 min"; flashUntil = millis() + 1500;
}

void onGesture(int g) {
  switch (g) {
    case G_SWIPE_FWD:
      if (trans) break;
      if (screen == S_FOCUS && scrollTarget < scrollMax) scrollTarget = min(scrollMax, scrollTarget + SCROLL_STEP);
      else startTransition(+1);
      break;
    case G_SWIPE_BACK:
      if (trans) break;
      if (screen == S_FOCUS && scrollTarget > 0) scrollTarget = max(0, scrollTarget - SCROLL_STEP);
      else startTransition(-1);
      break;
    case G_TAP:
      if (screen == S_AGENDA) { if (agendaCount > 0) agendaSel = (agendaSel + 1) % agendaCount; }
      else if (cardCount > 0) { toastIdx = (toastIdx + 1) % cardCount; resetScroll(); }
      break;
    case G_DOUBLE:
      if (screen != S_AGENDA) dismissShown();
      break;
    case G_TALK:
      startTalking();
      break;
    case G_LONG:
      if (screen == S_FOCUS) snoozeShown(); else sleepDisplay();
      break;
    default: break;
  }
  dirty = true;
}

void setup() {
  Serial.begin(115200);
  pinMode(TFT_BLK, OUTPUT); backlight(0);
  SPI.begin(TFT_SCK, -1, TFT_MOSI, TFT_CS);
  tft.initR(INITR_MINI160x80);
  tft.setRotation(3);
  tft.fillScreen(C_BLACK);

  delay(300);                                  // hands off the pads while calibrating
  calibratePad(0); calibratePad(1);
  micBegin();
#if MIC_TEST
  backlight(BRIGHTNESS);
  micTest();
#endif
  touchHoldoffUntil = millis() + 1500;

  WiFi.mode(WIFI_STA);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);          // many SuperMini clones connect more reliably at lower TX power
  WiFi.setSleep(true);

  backlight(BRIGHTNESS);
  lastActivity = millis();
}

void loop() {
  uint32_t now = millis();
  wifiLoop();
  if (wifiOk) {
    bool clockOk = !USE_TLS || time(nullptr) > 1700000000;
    if (!wsStarted && clockOk) { startWs(); wsStarted = true; }
    if (wsStarted) ws.loop();
  }

  int g = readGesture();
  if (g != G_NONE) {
    lastActivity = now;
    if (voice == V_LISTEN) stopTalking(true);                 // any tap sends
    else if (voice == V_WAIT) { voice = V_IDLE; dirty = true; }   // hide; the answer still arrives as a card
    else {
      sleepAfter = AUTO_SLEEP_MS;
      if (asleep) { wakeDisplay(); if (g == G_TALK) startTalking(); }
      else onGesture(g);
    }
  }
  voiceLoop();
  if (voice == V_LISTEN && now - lastDraw > 150) dirty = true;

  animateScroll();
  if (animNeeded && screen == S_AGENDA) dirty = true;
  if (flashUntil && now > flashUntil) { flashUntil = 0; dirty = true; }

  static uint32_t lastPrune = 0;
  if (now - lastPrune > 1000) {                // drop cards whose time-to-live ran out
    lastPrune = now;
    for (int i = cardCount - 1; i >= 0; i--)
      if (millis() - cardStart[i] > cardTtlMs[i]) { removeCardAt(i); dirty = true; }
  }

  if (AUTO_SLEEP_MS && !asleep && (millis() - lastActivity) > sleepAfter) sleepDisplay();
  if (!asleep && (trans || dirty || (now - lastDraw) > 500)) { dirty = false; drawFrame(); }
  delay(2);
}
