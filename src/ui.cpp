#include "ui.h"

#include <TJpg_Decoder.h>
#include <time.h>

#include "qrcodegen.h"

#include "config.h"

TFT_eSPI tft;

namespace ui {

static const int BL_CHANNEL = 7;

// Vinyl colours
constexpr uint16_t DISC = rgb(16, 16, 16);
constexpr uint16_t GROOVE = rgb(34, 34, 34);
constexpr uint16_t SHEEN = rgb(56, 56, 56);
constexpr uint16_t RIM = rgb(8, 8, 8);
constexpr uint16_t ARM = rgb(190, 190, 190);
constexpr uint16_t KEY = 0xF81F;  // transparent colour for the rotating label

// ---------------------------------------------------------------- JPEG sinks

enum class JpgSink : uint8_t { Screen, Sprite, Buffer, Accumulate };
static JpgSink sink = JpgSink::Screen;
static TFT_eSprite label(&tft);
static bool labelReady = false;
static uint16_t* sinkBuf = nullptr;  // Buffer sink: w x h, byte-swapped RGB565
static int sinkW = 0, sinkH = 0;
static uint32_t accR, accG, accB, accW;  // Accumulate sink
static uint16_t thumbBuf[64 * 64];       // decoded 64 px covers

static bool jpgOutput(int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t* bitmap) {
  switch (sink) {
    case JpgSink::Sprite:
      label.pushImage(x, y, w, h, bitmap);
      return true;
    case JpgSink::Buffer:
      for (int j = 0; j < h; ++j) {
        int yy = y + j;
        if (yy < 0 || yy >= sinkH) continue;
        for (int i = 0; i < w; ++i) {
          int xx = x + i;
          if (xx >= 0 && xx < sinkW) sinkBuf[yy * sinkW + xx] = bitmap[j * w + i];
        }
      }
      return true;
    case JpgSink::Accumulate:
      for (int i = 0; i < w * h; ++i) {
        uint16_t c = bitmap[i];
        c = (c >> 8) | (c << 8);  // undo byte swap
        uint8_t r = (c >> 8) & 0xF8, g = (c >> 3) & 0xFC, b = (c << 3) & 0xF8;
        uint8_t mx = max(r, max(g, b)), mn = min(r, min(g, b));
        uint32_t wgt = 1 + (mx - mn) / 8 + (mx > 40 ? 2 : 0);  // favour colourful, non-black pixels
        accR += r * wgt;
        accG += g * wgt;
        accB += b * wgt;
        accW += wgt;
      }
      return true;
    case JpgSink::Screen:
    default:
      if (y >= tft.height()) return false;
      tft.pushImage(x, y, w, h, bitmap);
      return true;
  }
}

// ---------------------------------------------------------------- text helpers

static String fit(const char* text, uint8_t font, int maxW) {
  String t(text);
  if (tft.textWidth(t, font) <= maxW) return t;
  while (t.length() && tft.textWidth(t + "...", font) > maxW) t.remove(t.length() - 1);
  t.trim();
  return t + "...";
}

// Word-wraps centred text on a black screen; returns the y after the last line.
static int wrapped(const char* text, int y, uint8_t font, uint16_t color, int maxLines = 3) {
  tft.setTextDatum(TC_DATUM);
  tft.setTextColor(color, BG);
  const int maxW = W - 20;
  const int lineH = tft.fontHeight(font) + 2;
  String rest(text);
  for (int line = 0; line < maxLines && rest.length(); ++line) {
    String cur;
    while (rest.length()) {
      int sp = rest.indexOf(' ');
      String word = sp < 0 ? rest : rest.substring(0, sp);
      String test = cur.length() ? cur + " " + word : word;
      if (tft.textWidth(test, font) > maxW && cur.length()) break;
      cur = test;
      rest = sp < 0 ? "" : rest.substring(sp + 1);
    }
    if (line == maxLines - 1 && rest.length()) cur = fit((cur + " " + rest).c_str(), font, maxW);
    tft.drawString(cur, W / 2, y, font);
    y += lineH;
  }
  return y;
}

static void noteIcon(int cx, int cy, uint16_t c) {
  tft.fillCircle(cx - 8, cy + 14, 9, c);
  tft.fillRect(cx - 1, cy - 20, 4, 34, c);
  tft.fillTriangle(cx + 3, cy - 20, cx + 3, cy - 6, cx + 16, cy - 10, c);
}

static void homeIcon(uint16_t c) {
  tft.fillTriangle(5, 11, 21, 11, 13, 3, c);
  tft.fillRect(7, 11, 12, 8, c);
  tft.fillRect(11, 14, 4, 5, bgAt(15));
}

// Fill the pixels outside a rounded corner with `c` (rounds a square image).
static void roundCorners(int x, int y, int w, int h, int r, uint16_t c) {
  for (int dy = 0; dy < r; ++dy) {
    for (int dx = 0; dx < r; ++dx) {
      int ex = r - dx - 1, ey = r - dy - 1;
      if (ex * ex + ey * ey <= (r - 1) * (r - 1)) continue;
      tft.drawPixel(x + dx, y + dy, c);
      tft.drawPixel(x + w - 1 - dx, y + dy, c);
      tft.drawPixel(x + dx, y + h - 1 - dy, c);
      tft.drawPixel(x + w - 1 - dx, y + h - 1 - dy, c);
    }
  }
}

// ---------------------------------------------------------------- basics

void begin() {
  tft.init();
  tft.setRotation(0);  // portrait, USB at the bottom
  tft.fillScreen(BG);
  ledcSetup(BL_CHANNEL, 5000, 8);
  ledcAttachPin(TFT_BL, BL_CHANNEL);
  backlight(BACKLIGHT_FULL);
  TJpgDec.setSwapBytes(true);
  TJpgDec.setCallback(jpgOutput);
  setTheme(rgb(70, 60, 90));
}

void backlight(uint8_t level) { ledcWrite(BL_CHANNEL, level); }

void bootScreen() {
  tft.fillScreen(BG);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(GREEN, BG);
  tft.drawString("Spotify Remote", W / 2, 100, 4);
  tft.setTextColor(DIM, BG);
  tft.drawString("Colour check:", W / 2, 160, 2);
  const uint16_t cols[3] = {rgb(255, 0, 0), rgb(0, 255, 0), rgb(0, 0, 255)};
  const char* names[3] = {"RED", "GREEN", "BLUE"};
  for (int i = 0; i < 3; ++i) {
    int x = 20 + i * 70;
    tft.fillRect(x, 180, 60, 40, cols[i]);
    tft.setTextColor(TEXT, BG);
    tft.drawString(names[i], x + 30, 235, 2);
  }
  tft.setTextColor(DIM, BG);
  tft.drawString("Black background? Good.", W / 2, 280, 2);
}

// ---------------------------------------------------------------- theme

static uint16_t gradTop = 0, gradBot = 0;        // active gradient
static uint16_t playerTop = 0, playerBot = 0;    // from album art
static const uint16_t HOME_TOP = rgb(34, 30, 58), HOME_BOT = rgb(6, 6, 12);
static bool homeTheme = false;

void useHomeTheme(bool home) {
  homeTheme = home;
  gradTop = home ? HOME_TOP : playerTop;
  gradBot = home ? HOME_BOT : playerBot;
}

uint16_t accentFromJpeg(const uint8_t* data, size_t len) {
  uint16_t w = 0, h = 0;
  if (!data || TJpgDec.getJpgSize(&w, &h, data, len) != JDR_OK) return rgb(70, 60, 90);
  accR = accG = accB = accW = 0;
  sink = JpgSink::Accumulate;
  TJpgDec.setJpgScale(8);
  TJpgDec.drawJpg(0, 0, data, len);
  sink = JpgSink::Screen;
  if (!accW) return rgb(70, 60, 90);
  uint32_t r = accR / accW, g = accG / accW, b = accB / accW;
  uint32_t mx = max(r, max(g, b));
  if (mx < 8) return rgb(60, 60, 60);
  // Normalise brightness so the gradient is rich but white text stays readable.
  r = r * 190 / mx;
  g = g * 190 / mx;
  b = b * 190 / mx;
  return rgb(r, g, b);
}

void setTheme(uint16_t accent) {
#if THEME_FROM_ART
  playerTop = tft.alphaBlend(215, accent, BG);
  playerBot = tft.alphaBlend(38, accent, BG);
#else
  playerTop = rgb(45, 45, 50);
  playerBot = rgb(8, 8, 10);
  (void)accent;
#endif
  useHomeTheme(homeTheme);
}

uint16_t bgAt(int y) {
  y = constrain(y, 0, H - 1);
  uint8_t a = (uint8_t)(255 - (y * 255) / (H - 1));
  return tft.alphaBlend(a, gradTop, gradBot);
}

void paintBg(int x, int y, int w, int h) {
  if (w <= 0 || h <= 0) return;
  tft.fillRectVGradient(x, y, w, h, bgAt(y), bgAt(y + h - 1));
}

void playerBackground() { paintBg(0, 0, W, H); }

static uint16_t cardColor() { return tft.alphaBlend(62, TEXT, bgAt(CARD_Y + CARD_H / 2)); }

int wifiBars(int rssi) {
  if (rssi == 0) return 0;
  return rssi > -55 ? 4 : rssi > -65 ? 3 : rssi > -75 ? 2 : 1;
}

void wifiIcon(int x, int y, int rssi, uint16_t fg, uint16_t bg) {
  // 4 rising bars in a 22 x 14 box; offline = a cross
  tft.fillRect(x, y, 22, 14, bg);
  int bars = wifiBars(rssi);
  if (!bars) {
    for (int o = 0; o <= 1; ++o) {
      tft.drawLine(x + 6 + o, y + 2, x + 16 + o, y + 12, fg);
      tft.drawLine(x + 16 + o, y + 2, x + 6 + o, y + 12, fg);
    }
    return;
  }
  for (int i = 0; i < 4; ++i) {
    int h = 4 + i * 3, bx = x + 2 + i * 5, by = y + 14 - h;
    if (i < bars) tft.fillRect(bx, by, 4, h, fg);
    else tft.drawRect(bx, by, 4, h, fg);
  }
}

void status(const char* text, uint16_t color, const char* clock, int rssi) {
  paintBg(0, 0, W, STATUS_H);
  int cw = (clock && clock[0]) ? tft.textWidth(clock, 2) + 10 : 0;
  homeIcon(TEXT);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(color);
  tft.drawString(fit(text, 2, W - 60 - cw), 28, 3, 2);
  if (cw) {
    tft.setTextDatum(TR_DATUM);
    tft.setTextColor(TEXT);
    tft.drawString(clock, W - 30, 3, 2);
  }
  // Wi-Fi bars on the gradient: draw without a box so the gradient shows through
  int bars = wifiBars(rssi);
  const int x = W - 26, y = 4;
  if (!bars) {
    tft.drawLine(x + 6, y + 2, x + 16, y + 12, TEXT);
    tft.drawLine(x + 16, y + 2, x + 6, y + 12, TEXT);
  } else {
    for (int i = 0; i < 4; ++i) {
      int h = 4 + i * 3, bx = x + 2 + i * 5, by = y + 14 - h;
      if (i < bars) tft.fillRect(bx, by, 4, h, TEXT);
      else tft.drawRect(bx, by, 4, h, tft.alphaBlend(120, TEXT, bgAt(10)));
    }
  }
}

// ---------------------------------------------------------------- cover flow

void sideCard(bool left, bool present, const uint8_t* jpg, size_t len) {
  if (!present) return;
  const int x = left ? SIDE_LEFT_X : SIDE_RIGHT_X;
  const uint16_t bgMid = bgAt(SIDE_Y + SIDE_H / 2);
  const uint16_t frame = tft.alphaBlend(34, TEXT, bgMid);
  tft.fillRoundRect(x + 2, SIDE_Y + 3, SIDE_W, SIDE_H, 9, tft.alphaBlend(90, BG, bgMid));  // shadow
  tft.fillRoundRect(x, SIDE_Y, SIDE_W, SIDE_H, 9, frame);

  const int ax = x + 6, ay = SIDE_Y + 6;
  uint16_t w = 0, h = 0;
  if (jpg && TJpgDec.getJpgSize(&w, &h, jpg, len) == JDR_OK && w && h) {
    uint8_t scale = 1;
    while ((w / scale > 64 || h / scale > 64) && scale < 8) scale *= 2;
    for (int i = 0; i < 64 * 64; ++i) thumbBuf[i] = 0;
    sinkBuf = thumbBuf;
    sinkW = sinkH = 64;
    sink = JpgSink::Buffer;
    TJpgDec.setJpgScale(scale);
    TJpgDec.drawJpg((64 - w / scale) / 2, (64 - h / scale) / 2, jpg, len);
    sink = JpgSink::Screen;
    // Push back in depth: blend towards the background
    for (int i = 0; i < 64 * 64; ++i) {
      uint16_t c = thumbBuf[i];
      c = (c >> 8) | (c << 8);
      c = tft.alphaBlend(165, c, bgMid);
      thumbBuf[i] = (c >> 8) | (c << 8);
    }
    tft.pushImage(ax, ay, 64, 64, thumbBuf);
    roundCorners(ax, ay, 64, 64, 5, frame);
  } else {
    tft.fillRoundRect(ax, ay, 64, 64, 5, tft.alphaBlend(60, BG, frame));
  }
  const uint16_t line = tft.alphaBlend(70, TEXT, frame);
  tft.fillRoundRect(x + 10, SIDE_Y + 77, 52, 5, 2, line);
  tft.fillRoundRect(x + 16, SIDE_Y + 87, 40, 4, 2, tft.alphaBlend(40, TEXT, frame));
}

// Decode a small JPEG (<= 64 px after scaling) into thumbBuf; returns false on failure.
static bool decodeThumb(const uint8_t* jpg, size_t len) {
  uint16_t w = 0, h = 0;
  if (!jpg || TJpgDec.getJpgSize(&w, &h, jpg, len) != JDR_OK || !w || !h) return false;
  uint8_t scale = 1;
  while ((w / scale > 64 || h / scale > 64) && scale < 8) scale *= 2;
  for (int i = 0; i < 64 * 64; ++i) thumbBuf[i] = 0;
  sinkBuf = thumbBuf;
  sinkW = sinkH = 64;
  sink = JpgSink::Buffer;
  TJpgDec.setJpgScale(scale);
  TJpgDec.drawJpg((64 - w / scale) / 2, (64 - h / scale) / 2, jpg, len);
  sink = JpgSink::Screen;
  return true;
}

// Push thumbBuf at 2x (128 x 128), pixel-doubled.
static void pushThumb2x(int x, int y) {
  static uint16_t line[128];
  for (int r = 0; r < 64; ++r) {
    for (int c = 0; c < 64; ++c) line[2 * c] = line[2 * c + 1] = thumbBuf[r * 64 + c];
    tft.pushImage(x, y + 2 * r, 128, 1, line);
    tft.pushImage(x, y + 2 * r + 1, 128, 1, line);
  }
}

void centerCard(const uint8_t* jpg, size_t len, const uint8_t* thumb, size_t thumbLen) {
  const uint16_t bgMid = bgAt(CARD_Y + CARD_H / 2);
  const uint16_t frame = cardColor();
  tft.fillRoundRect(CARD_X + 3, CARD_Y + 5, CARD_W, CARD_H, 12, tft.alphaBlend(120, BG, bgMid));  // shadow
  tft.fillRoundRect(CARD_X, CARD_Y, CARD_W, CARD_H, 12, frame);
  tft.drawRoundRect(CARD_X, CARD_Y, CARD_W, CARD_H, 12, tft.alphaBlend(110, TEXT, bgMid));  // glass edge

  uint16_t w = 0, h = 0;
  if (jpg && TJpgDec.getJpgSize(&w, &h, jpg, len) == JDR_OK && w && h) {
    uint8_t scale = 1;
    while ((w / scale > ART_SIZE + 12 || h / scale > ART_SIZE + 12) && scale < 8) scale *= 2;
    int dw = w / scale, dh = h / scale;
    tft.setViewport(ART_X, ART_Y, ART_SIZE, ART_SIZE, false);  // clip, absolute coords
    if (dw < ART_SIZE || dh < ART_SIZE) tft.fillRect(ART_X, ART_Y, ART_SIZE, ART_SIZE, tft.alphaBlend(80, BG, frame));
    TJpgDec.setJpgScale(scale);
    TJpgDec.drawJpg(ART_X + (ART_SIZE - dw) / 2, ART_Y + (ART_SIZE - dh) / 2, jpg, len);
    tft.resetViewport();
  } else if (decodeThumb(thumb, thumbLen)) {
    tft.fillRect(ART_X, ART_Y, ART_SIZE, ART_SIZE, tft.alphaBlend(70, BG, frame));
    pushThumb2x(ART_X + (ART_SIZE - 128) / 2, ART_Y + (ART_SIZE - 128) / 2);
  } else {
    tft.fillRect(ART_X, ART_Y, ART_SIZE, ART_SIZE, tft.alphaBlend(70, BG, frame));
    noteIcon(ART_X + ART_SIZE / 2, ART_Y + ART_SIZE / 2, tft.alphaBlend(80, TEXT, frame));
  }
  roundCorners(ART_X, ART_Y, ART_SIZE, ART_SIZE, 8, frame);
}

static void bandBackground(bool onCard, int x, int y, int w, int h) {
  if (onCard) tft.fillRect(x, y, w, h, cardColor());
  else paintBg(x, y, w, h);
}

void band(const char* title, const char* artist, bool onCard) {
  const int x0 = onCard ? CARD_X + 6 : 4;
  const int x1 = HEART_X0;  // heart lives to the right
  bandBackground(onCard, x0, BAND_Y, x1 - x0, BAND_H - 2);
  const int cx = onCard ? (CARD_X + CARD_W / 2 - 10) : (W / 2 - 18);
  const int maxW = onCard ? 112 : 190;
  tft.setTextDatum(TC_DATUM);
  tft.setTextColor(TEXT);
  tft.drawString(fit(title, 2, maxW), cx, BAND_Y + 6, 2);
  uint16_t base = onCard ? cardColor() : bgAt(BAND_Y + 30);
  tft.setTextColor(tft.alphaBlend(170, TEXT, base));
  tft.drawString(fit(artist, 2, maxW), cx, BAND_Y + 24, 2);
}

static void heartShape(int cx, int cy, int s, uint16_t c) {
  int r = s / 2;
  tft.fillCircle(cx - r, cy - r / 2, r, c);
  tft.fillCircle(cx + r, cy - r / 2, r, c);
  tft.fillTriangle(cx - s, cy - r / 2 + 1, cx + s, cy - r / 2 + 1, cx, cy + s, c);
}

void heart(bool visible, bool liked, bool known, bool onCard) {
  const int x1 = onCard ? CARD_X + CARD_W - 4 : W;
  bandBackground(onCard, HEART_X0, BAND_Y, x1 - HEART_X0, BAND_H - 2);
  if (!visible) return;
  const int cx = onCard ? 182 : 214, cy = BAND_Y + 20;
  uint16_t base = onCard ? cardColor() : bgAt(cy);
  if (liked) {
    heartShape(cx, cy, 9, GREEN);
  } else {
    heartShape(cx, cy, 9, known ? TEXT : tft.alphaBlend(120, TEXT, base));
    heartShape(cx, cy + 1, 6, base);
  }
}

void lyrics(const char* const lines[6], int currentRow, const char* message) {
  paintBg(0, AREA_Y0, W, BAND_Y - AREA_Y0);
  tft.setTextDatum(TC_DATUM);
  if (message) {
    tft.setTextColor(tft.alphaBlend(190, TEXT, bgAt(100)));
    tft.drawString(message, W / 2, 96, 2);
    return;
  }
  // 6 rows, 26 px apart; currentRow highlighted
  for (int i = 0; i < 6; ++i) {
    if (!lines[i]) continue;
    int y = AREA_Y0 + 6 + i * 26;
    if (i == currentRow) {
      tft.setTextColor(TEXT);
      uint8_t font = tft.textWidth(lines[i], 4) <= W - 16 ? 4 : 2;
      tft.drawString(fit(lines[i], font, W - 16), W / 2, font == 4 ? y - 4 : y + 2, font);
    } else {
      uint8_t a = i < currentRow ? 90 : 150;
      tft.setTextColor(tft.alphaBlend(a, TEXT, bgAt(y)));
      tft.drawString(fit(lines[i], 2, W - 16), W / 2, y + 2, 2);
    }
  }
}

static void fmtTime(uint32_t ms, char* out, size_t n) {
  uint32_t s = ms / 1000;
  if (s >= 3600) snprintf(out, n, "%lu:%02lu:%02lu", (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60), (unsigned long)(s % 60));
  else snprintf(out, n, "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
}

static int progLastW = -1, progLastSec = -1, progLastDur = -1;
static bool progLastDrag = false;

void progress(uint32_t posMs, uint32_t durMs, bool full, bool dragging) {
  const int x0 = SEEK_X0, bw = SEEK_W;
  int w = durMs ? (int)((uint64_t)min(posMs, durMs) * bw / durMs) : 0;
  int sec = posMs / 1000, durSec = durMs / 1000;
  if (full) {
    paintBg(0, PROG_Y0, W, PROG_Y1 - PROG_Y0);
    progLastW = progLastSec = progLastDur = -1;
  }
  if (w != progLastW || dragging != progLastDrag) {
    paintBg(0, BAR_Y - 7, W, 17);  // strip covering the knob
    uint16_t bg = bgAt(BAR_Y);
    tft.fillRoundRect(x0, BAR_Y, bw, 4, 2, tft.alphaBlend(70, TEXT, bg));
    if (w > 0) tft.fillRoundRect(x0, BAR_Y, max(w, 4), 4, 2, dragging ? GREEN : TEXT);
    tft.fillCircle(x0 + w, BAR_Y + 1, dragging ? 7 : 4, TEXT);
    progLastW = w;
    progLastDrag = dragging;
  }
  uint16_t tc = tft.alphaBlend(180, TEXT, bgAt(TIME_Y));
  if (sec != progLastSec) {
    char a[12];
    fmtTime(posMs, a, sizeof a);
    paintBg(x0 - 4, TIME_Y, 64, 16);
    tft.setTextColor(dragging ? TEXT : tc);
    tft.setTextDatum(TL_DATUM);
    tft.drawString(a, x0, TIME_Y, 2);
    progLastSec = sec;
  }
  if (durSec != progLastDur) {
    char b[12];
    fmtTime(durMs, b, sizeof b);
    paintBg(x0 + bw - 60, TIME_Y, 64, 16);
    if (durMs) {
      tft.setTextColor(tc);
      tft.setTextDatum(TR_DATUM);
      tft.drawString(b, x0 + bw, TIME_Y, 2);
    }
    progLastDur = durSec;
  }
}

static int zoneCenter(int i) { return (ZONE_X[i] + ZONE_X[i + 1]) / 2; }

static void volIcon(int cx, int cy, bool plus, uint16_t c) {
  tft.fillRect(cx - 10, cy - 3, 4, 7, c);
  tft.fillTriangle(cx - 7, cy, cx - 2, cy - 7, cx - 2, cy + 7, c);
  tft.fillRect(cx + 2, cy - 1, 8, 3, c);
  if (plus) tft.fillRect(cx + 5, cy - 4, 3, 9, c);
}

void controls(bool playing, int highlight) {
  paintBg(0, PROG_Y1, W, H - PROG_Y1);
  const uint16_t bg = bgAt(CTRL_CY);
  const uint16_t pill = tft.alphaBlend(40, TEXT, bg);
  tft.fillRoundRect(8, CTRL_CY - 24, W - 16, 48, 24, pill);
  tft.drawRoundRect(8, CTRL_CY - 24, W - 16, 48, 24, tft.alphaBlend(90, TEXT, bg));
  const int cy = CTRL_CY;
  auto col = [&](int b) { return highlight == b ? GREEN : TEXT; };
  const uint16_t soft = tft.alphaBlend(190, TEXT, pill);

  volIcon(zoneCenter(BTN_VOLDN), cy, false, highlight == BTN_VOLDN ? GREEN : soft);
  volIcon(zoneCenter(BTN_VOLUP), cy, true, highlight == BTN_VOLUP ? GREEN : soft);

  int px = zoneCenter(BTN_PREV);
  tft.fillRect(px - 11, cy - 9, 3, 18, col(BTN_PREV));
  tft.fillTriangle(px + 9, cy - 9, px + 9, cy + 9, px - 7, cy, col(BTN_PREV));

  int nx = zoneCenter(BTN_NEXT);
  tft.fillRect(nx + 8, cy - 9, 3, 18, col(BTN_NEXT));
  tft.fillTriangle(nx - 9, cy - 9, nx - 9, cy + 9, nx + 7, cy, col(BTN_NEXT));

  int cx = zoneCenter(BTN_PLAY);
  tft.fillCircle(cx, cy, 19, highlight == BTN_PLAY ? GREEN : TEXT);
  if (playing) {
    tft.fillRect(cx - 7, cy - 8, 5, 16, pill);
    tft.fillRect(cx + 2, cy - 8, 5, 16, pill);
  } else {
    tft.fillTriangle(cx - 5, cy - 9, cx - 5, cy + 9, cx + 10, cy, pill);
  }
}

// ---------------------------------------------------------------- vinyl

void vinylBase(bool armDown) {
  paintBg(DISC_CX + DISC_R + 1, AREA_Y0, W - (DISC_CX + DISC_R + 1), BAND_Y - AREA_Y0);
  tft.fillCircle(DISC_CX + 2, DISC_CY + 4, DISC_R, tft.alphaBlend(120, BG, bgAt(DISC_CY)));  // shadow
  tft.fillCircle(DISC_CX, DISC_CY, DISC_R, DISC);
  for (int r = LABEL_R + 4; r < DISC_R - 2; r += 3) tft.drawCircle(DISC_CX, DISC_CY, r, GROOVE);
  tft.drawArc(DISC_CX, DISC_CY, DISC_R - 4, LABEL_R + 5, 125, 150, SHEEN, DISC, false);
  tft.drawArc(DISC_CX, DISC_CY, DISC_R - 4, LABEL_R + 5, 305, 330, SHEEN, DISC, false);
  tft.drawCircle(DISC_CX, DISC_CY, DISC_R, rgb(64, 64, 64));
  tft.fillCircle(DISC_CX, DISC_CY, LABEL_R + 1, RIM);

  const int px = 222, py = 34;
  const int tx = armDown ? 178 : 228, ty = armDown ? 126 : 122;
  for (int o = -1; o <= 1; ++o) {
    tft.drawLine(px + o, py, tx + o, ty, ARM);
    tft.drawLine(px, py + o, tx, ty + o, ARM);
  }
  tft.fillRoundRect(tx - 6, ty - 3, 12, 15, 2, ARM);
  tft.fillRect(tx - 1, ty + 12, 3, 3, rgb(120, 120, 120));
  tft.fillCircle(px, py, 8, rgb(80, 80, 80));
  tft.fillCircle(px, py, 4, rgb(30, 30, 30));
}

bool vinylLabel(const uint8_t* data, size_t len) {
  if (!label.created()) {
    label.setColorDepth(16);
    if (!label.createSprite(LABEL_SIZE, LABEL_SIZE)) {
      labelReady = false;
      return false;
    }
    label.setPivot(LABEL_R, LABEL_R);
  }
  uint16_t w = 0, h = 0;
  if (data && TJpgDec.getJpgSize(&w, &h, data, len) == JDR_OK && w && h) {
    uint8_t scale = 1;
    while (scale < 8 && min(w, h) / (scale * 2) >= LABEL_SIZE - 4) scale *= 2;
    label.fillSprite(DISC);
    sink = JpgSink::Sprite;
    TJpgDec.setJpgScale(scale);
    TJpgDec.drawJpg((LABEL_SIZE - w / scale) / 2, (LABEL_SIZE - h / scale) / 2, data, len);
    sink = JpgSink::Screen;
  } else {
    label.fillSprite(GREEN);
    label.fillRect(0, 0, LABEL_SIZE, LABEL_R, rgb(20, 150, 70));
  }
  const int c = LABEL_R;
  const int rOut2 = LABEL_R * LABEL_R;
  const int rRim2 = (LABEL_R - 2) * (LABEL_R - 2);
  for (int y = 0; y < LABEL_SIZE; ++y) {
    for (int x = 0; x < LABEL_SIZE; ++x) {
      int d2 = (x - c) * (x - c) + (y - c) * (y - c);
      if (d2 > rOut2) label.drawPixel(x, y, KEY);
      else if (d2 > rRim2) label.drawPixel(x, y, RIM);
      else if (label.readPixel(x, y) == KEY) label.drawPixel(x, y, KEY ^ 0x0020);
    }
  }
  label.fillCircle(c, c, 5, rgb(210, 210, 210));
  label.fillCircle(c, c, 2, RIM);
  labelReady = true;
  return true;
}

void vinylSpin(int angleDeg) {
  if (!labelReady) return;
  tft.setPivot(DISC_CX, DISC_CY);
  label.pushRotated(angleDeg % 360, KEY);
}

// ---------------------------------------------------------------- message screens

void messageScreen(const PlayerState& s, const char* ip) {
  tft.fillScreen(BG);
  tft.setTextDatum(TC_DATUM);
  int y = 120;
  switch (s.status) {
    case AppStatus::WifiConnecting:
      noteIcon(W / 2, 70, TRACK);
      tft.setTextColor(TEXT, BG);
      tft.drawString("Connecting Wi-Fi", W / 2, y, 4);
      wrapped(s.message, y + 36, 2, DIM);
      break;
    case AppStatus::ConfigError:
      tft.setTextColor(RED, BG);
      tft.drawString("Setup needed", W / 2, y, 4);
      wrapped(s.message, y + 36, 2, DIM, 5);
      break;
    case AppStatus::NeedAuth: {
      noteIcon(W / 2, 60, GREEN);
      tft.setTextColor(TEXT, BG);
      tft.drawString("Connect Spotify", W / 2, 100, 4);
      y = wrapped("On a phone or PC on the same Wi-Fi, open:", 136, 2, DIM);
      tft.setTextColor(GREEN, BG);
      char url[40];
      snprintf(url, sizeof url, "http://%s", ip);
      tft.drawString(url, W / 2, y + 6, 4);
      tft.setTextColor(DIM, BG);
      tft.drawString("or http://" HOSTNAME ".local", W / 2, y + 40, 2);
      if (s.message[0]) wrapped(s.message, y + 70, 2, RED, 4);
      break;
    }
    case AppStatus::Loading:
      noteIcon(W / 2, 110, GREEN);
      tft.setTextColor(DIM, BG);
      tft.drawString(s.message[0] ? s.message : "Checking Spotify...", W / 2, 160, 2);
      break;
    case AppStatus::NoDevice:  // handled by the home screen
      break;
    case AppStatus::WifiSetup:
      tft.setTextColor(TEXT, BG);
      tft.drawString("Wi-Fi setup", W / 2, 36, 4);
      y = wrapped("No saved Wi-Fi in range. On your phone, join this Wi-Fi:", 76, 2, DIM);
      tft.setTextColor(GREEN, BG);
      tft.drawString(SETUP_AP_NAME, W / 2, y + 6, 4);
      tft.setTextColor(DIM, BG);
      if (strlen(SETUP_AP_PASSWORD) >= 8) tft.drawString("password: " SETUP_AP_PASSWORD, W / 2, y + 40, 2);
      y = wrapped("A setup page should pop up. If not, open:", y + 72, 2, DIM);
      tft.setTextColor(GREEN, BG);
      {
        char url[40];
        snprintf(url, sizeof url, "http://%s", s.message);
        tft.drawString(url, W / 2, y + 4, 4);
      }
      wrapped("Add your home Wi-Fi or phone hotspot (2.4 GHz).", y + 44, 2, DIM);
      break;
    case AppStatus::NetError:
      tft.setTextColor(RED, BG);
      tft.drawString("Can't reach Spotify", W / 2, y, 4);
      wrapped(s.message, y + 36, 2, DIM, 5);
      tft.setTextColor(TRACK, BG);
      tft.drawString("Retrying...", W / 2, 280, 2);
      break;
    case AppStatus::Active:
      break;
  }
}

void bottomNote(const char* text) {
  tft.fillRect(0, 298, W, 22, BG);
  if (!text || !text[0]) return;
  tft.setTextDatum(TC_DATUM);
  tft.setTextColor(TEXT, BG);
  tft.drawString(fit(text, 2, W - 12), W / 2, 302, 2);
}

// ---------------------------------------------------------------- library

static void backChevron() {
  for (int o = -1; o <= 1; ++o) {
    tft.drawLine(22 + o, 9, 12 + o, 18, TEXT);
    tft.drawLine(12 + o, 18, 22 + o, 27, TEXT);
  }
}

void listHeaderTabs(int activeTab) {
  tft.fillRect(0, 0, W, LIST_Y, BG);
  backChevron();
  const char* names[2] = {"Playlists", "Liked Songs"};
  const int centers[2] = {96, 192};
  tft.setTextDatum(TC_DATUM);
  for (int i = 0; i < 2; ++i) {
    tft.setTextColor(i == activeTab ? TEXT : DIM, BG);
    tft.drawString(names[i], centers[i], 9, 2);
    if (i == activeTab) tft.fillRect(centers[i] - 38, 30, 76, 3, GREEN);
  }
  tft.drawFastHLine(0, LIST_Y - 1, W, PANEL);
}

void listHeaderTitle(const char* name, bool playButtons) {
  tft.fillRect(0, 0, W, LIST_Y, BG);
  backChevron();
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(TEXT, BG);
  tft.drawString(fit(name, 2, playButtons ? 128 : 196), 34, 9, 2);
  if (playButtons) {
    const int sx = 184, sy = 18;
    for (int o = 0; o <= 1; ++o) {
      tft.drawLine(sx - 10, sy - 6 + o, sx + 8, sy + 6 + o, TEXT);
      tft.drawLine(sx - 10, sy + 6 + o, sx + 8, sy - 6 + o, TEXT);
    }
    tft.fillTriangle(sx + 11, sy - 7, sx + 4, sy - 10, sx + 6, sy - 2, TEXT);
    tft.fillTriangle(sx + 11, sy + 7, sx + 4, sy + 10, sx + 6, sy + 2, TEXT);
    tft.fillCircle(221, sy, 13, GREEN);
    tft.fillTriangle(217, sy - 7, 217, sy + 7, 228, sy, BG);
  }
  tft.drawFastHLine(0, LIST_Y - 1, W, PANEL);
}

void listRows(const ListItem* const rows[ROWS], const char* emptyMsg) {
  tft.fillRect(0, LIST_Y, W, FOOTER_Y - LIST_Y, BG);
  if (emptyMsg) {
    wrapped(emptyMsg, LIST_Y + 90, 2, DIM, 4);
    return;
  }
  tft.setTextDatum(TL_DATUM);
  for (int i = 0; i < ROWS; ++i) {
    if (!rows[i]) continue;
    int y = LIST_Y + i * ROW_H;
    tft.setTextColor(rows[i]->uri[0] ? TEXT : TRACK, BG);
    tft.drawString(fit(rows[i]->title, 2, W - 20), 10, y + 5, 2);
    tft.setTextColor(DIM, BG);
    tft.drawString(fit(rows[i]->subtitle, 2, W - 20), 10, y + 22, 2);
    tft.drawFastHLine(10, y + ROW_H - 1, W - 20, PANEL);
  }
}

void listFooter(int first, int last, int total, bool loading) {
  tft.fillRect(0, FOOTER_Y, W, H - FOOTER_Y, BG);
  tft.drawFastHLine(0, FOOTER_Y, W, PANEL);
  const int cy = FOOTER_Y + 16;
  tft.fillTriangle(20, cy + 6, 40, cy + 6, 30, cy - 6, first > 1 ? TEXT : TRACK);
  tft.fillTriangle(200, cy - 6, 220, cy - 6, 210, cy + 6, last < total ? TEXT : TRACK);
  char buf[32];
  if (loading) strlcpy(buf, "Loading...", sizeof buf);
  else if (total) snprintf(buf, sizeof buf, "%d-%d of %d", first, last, total);
  else buf[0] = 0;
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(DIM, BG);
  tft.drawString(buf, W / 2, cy, 2);
}

// ---------------------------------------------------------------- alarm

static void rowItem(int y, const char* label, const char* value, bool highlight) {
  tft.fillRoundRect(8, y, W - 16, AL_ROW_H - 4, 8, PANEL);
  tft.setTextDatum(ML_DATUM);
  tft.setTextColor(DIM, PANEL);
  tft.drawString(label, 18, y + (AL_ROW_H - 4) / 2, 2);
  tft.setTextDatum(MR_DATUM);
  tft.setTextColor(highlight ? GREEN : TEXT, PANEL);
  tft.drawString(fit(value, 2, 140), W - 18, y + (AL_ROW_H - 4) / 2, 2);
}

void alarmScreen(int hour, int minute, bool on, const char* days, const char* music) {
  tft.fillScreen(BG);
  backChevron();
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(TEXT, BG);
  tft.drawString("Alarm", 34, 9, 2);
  tft.drawFastHLine(0, 35, W, PANEL);

  char buf[8];
#if CLOCK_24H
  snprintf(buf, sizeof buf, "%02d:%02d", hour, minute);
#else
  snprintf(buf, sizeof buf, "%d:%02d", hour % 12 ? hour % 12 : 12, minute);
#endif
  tft.setTextDatum(TC_DATUM);
  tft.setTextColor(on ? GREEN : DIM, BG);
  tft.drawString(buf, W / 2 - (CLOCK_24H ? 0 : 12), 50, 7);
#if !CLOCK_24H
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(DIM, BG);
  tft.drawString(hour < 12 ? "AM" : "PM", W / 2 + tft.textWidth(buf, 7) / 2 - 6, 82, 2);
#endif

  const char* labels[4] = {"H -", "H +", "M -", "M +"};
  for (int i = 0; i < 4; ++i) {
    int x = 8 + i * 57;
    tft.fillRoundRect(x, AL_BTN_Y, 53, AL_BTN_H, 8, PANEL);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(TEXT, PANEL);
    tft.drawString(labels[i], x + 26, AL_BTN_Y + AL_BTN_H / 2, 2);
  }
  rowItem(AL_ROW_Y[0], "Alarm", on ? "ON" : "OFF", on);
  rowItem(AL_ROW_Y[1], "Days", days, false);
  rowItem(AL_ROW_Y[2], "Music", music, false);
  tft.setTextDatum(TC_DATUM);
  tft.setTextColor(TRACK, BG);
  tft.drawString("Volume ramps up gently. Tap rows to change.", W / 2, 296, 2);
}

// ---------------------------------------------------------------- focus

void focusScreen(const char* musicLabel) {
  tft.fillScreen(BG);
  backChevron();
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(TEXT, BG);
  tft.drawString("Focus", 34, 9, 2);
  tft.drawFastHLine(0, 35, W, PANEL);
  rowItem(FO_MUSIC_Y, "Music", musicLabel, false);
}

void focusUpdate(uint32_t remainSec, uint32_t totalSec, const char* phase, bool running, int sessions) {
  const int cx = W / 2, cy = 124, r = 78;
  tft.fillRect(0, 38, W, FO_BTN_Y + FO_BTN_H - 38, BG);
  // Progress ring (angle 0 = 6 o'clock in TFT_eSPI; start at 12 o'clock = 180)
  uint32_t done = totalSec ? (totalSec - remainSec) * 360 / totalSec : 0;
  tft.drawArc(cx, cy, r, r - 8, 0, 360, PANEL, BG, false);
  if (done > 0) {
    uint32_t start = 180, end = (180 + done) % 360;
    uint16_t c = strcmp(phase, "Break") == 0 ? AMBER : GREEN;
    if (end > start) tft.drawArc(cx, cy, r, r - 8, start, end, c, BG, false);
    else {
      tft.drawArc(cx, cy, r, r - 8, start, 360, c, BG, false);
      if (end) tft.drawArc(cx, cy, r, r - 8, 0, end, c, BG, false);
    }
  }
  char buf[8];
  snprintf(buf, sizeof buf, "%02lu:%02lu", (unsigned long)(remainSec / 60), (unsigned long)(remainSec % 60));
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TEXT, BG);
  tft.drawString(buf, cx, cy - 6, 7);
  tft.setTextColor(DIM, BG);
  tft.drawString(phase, cx, cy + 34, 2);
  char s[32];
  snprintf(s, sizeof s, "Sessions today: %d", sessions);
  tft.setTextColor(TRACK, BG);
  tft.drawString(s, cx, 214, 2);

  const char* l1 = running ? "Pause" : (remainSec < totalSec ? "Resume" : "Start");
  tft.fillRoundRect(16, FO_BTN_Y, 100, FO_BTN_H, 20, GREEN);
  tft.setTextColor(BG, GREEN);
  tft.drawString(l1, 66, FO_BTN_Y + FO_BTN_H / 2, 2);
  tft.fillRoundRect(124, FO_BTN_Y, 100, FO_BTN_H, 20, PANEL);
  tft.setTextColor(TEXT, PANEL);
  tft.drawString("Reset", 174, FO_BTN_Y + FO_BTN_H / 2, 2);
}

// ---------------------------------------------------------------- alarm ringing

void ringScreen(const char* hhmm, const char* line) {
  tft.fillScreen(BG);
  tft.setTextDatum(TC_DATUM);
  tft.setTextColor(AMBER, BG);
  tft.drawString(hhmm, W / 2, 50, 7);
  tft.setTextColor(TEXT, BG);
  tft.drawString("Good morning", W / 2, 120, 4);
  wrapped(line, 158, 2, DIM, 2);
  tft.fillRoundRect(10, RING_BTN_Y, 105, RING_BTN_H, 14, PANEL);
  tft.fillRoundRect(125, RING_BTN_Y, 105, RING_BTN_H, 14, AMBER);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TEXT, PANEL);
  tft.drawString("Snooze", 62, RING_BTN_Y + RING_BTN_H / 2, 4);
  tft.setTextColor(BG, AMBER);
  tft.drawString("Stop", 177, RING_BTN_Y + RING_BTN_H / 2, 4);
}

// ---------------------------------------------------------------- weather icons

constexpr uint16_t SUN = rgb(255, 200, 60);
constexpr uint16_t CLOUD = rgb(225, 230, 240);
constexpr uint16_t CLOUD_DARK = rgb(140, 145, 160);
constexpr uint16_t RAIN = rgb(90, 170, 255);

static void cloudShape(int cx, int cy, int s, uint16_t c) {
  tft.fillCircle(cx - s * 2 / 5, cy + s / 10, s * 3 / 10, c);
  tft.fillCircle(cx + s / 10, cy - s / 6, s * 2 / 5, c);
  tft.fillCircle(cx + s / 2, cy + s / 8, s / 4, c);
  tft.fillRoundRect(cx - s * 7 / 10, cy + s / 10, s * 3 / 2 - s / 10, s * 3 / 10, s / 7, c);
}

static void sunShape(int cx, int cy, int s, uint16_t c = SUN) {
  tft.fillCircle(cx, cy, s / 2, c);
  for (int i = 0; i < 8; ++i) {
    float a = i * PI / 4;
    int x1 = cx + cosf(a) * s * 0.7f, y1 = cy + sinf(a) * s * 0.7f;
    int x2 = cx + cosf(a) * s * 0.95f, y2 = cy + sinf(a) * s * 0.95f;
    tft.drawLine(x1, y1, x2, y2, c);
    tft.drawLine(x1 + 1, y1, x2 + 1, y2, c);
  }
}

static void moonShape(int cx, int cy, int s, uint16_t bg, uint16_t c = rgb(235, 230, 200)) {
  tft.fillCircle(cx, cy, s * 3 / 5, c);
  tft.fillCircle(cx + s * 3 / 10, cy - s / 5, s / 2, bg);
}

// mono != 0 draws everything in one colour (for the light neumorphic home).
void weatherIcon(int cx, int cy, int s, int code, bool isDay, uint16_t bg, uint16_t mono) {
  const uint16_t sun = mono ? mono : SUN, cloud = mono ? mono : CLOUD, cloudDark = mono ? mono : CLOUD_DARK,
                 rainC = mono ? mono : RAIN, snowC = mono ? mono : TEXT, moon = mono ? mono : rgb(235, 230, 200);
  bool rain = (code >= 51 && code <= 67) || (code >= 80 && code <= 82);
  bool snow = (code >= 71 && code <= 77) || code == 85 || code == 86;
  bool storm = code >= 95;
  bool fog = code == 45 || code == 48;
  if (code == 0) {
    if (isDay) sunShape(cx, cy, s, sun);
    else moonShape(cx, cy, s, bg, moon);
  } else if (code <= 2) {
    if (isDay) sunShape(cx - s / 3, cy - s / 3, s * 2 / 3, sun);
    else moonShape(cx - s / 3, cy - s / 3, s * 2 / 3, bg, moon);
    if (mono) cloudShape(cx + s / 8, cy + s / 6, s * 3 / 4 + 2, bg);  // cut-out so the outline reads
    cloudShape(cx + s / 8, cy + s / 6, s * 3 / 4, cloud);
  } else if (fog) {
    for (int i = 0; i < 3; ++i) tft.fillRoundRect(cx - s, cy - s / 2 + i * s / 2, 2 * s, s / 6 + 1, 2, cloudDark);
  } else {
    cloudShape(cx, cy - s / 6, s, storm ? cloudDark : cloud);
    if (rain)
      for (int i = -1; i <= 1; ++i)
        tft.drawLine(cx + i * s / 3, cy + s / 3, cx + i * s / 3 - s / 6, cy + s * 4 / 5, rainC);
    if (snow)
      for (int i = -1; i <= 1; ++i) tft.fillCircle(cx + i * s / 3, cy + s * 3 / 5, max(1, s / 10), snowC);
    if (storm) {
      tft.fillTriangle(cx, cy + s / 4, cx - s / 4, cy + s * 3 / 5, cx + s / 10, cy + s * 3 / 5, sun);
      tft.fillTriangle(cx + s / 10, cy + s / 2, cx - s / 10, cy + s / 2, cx - s / 6, cy + s, sun);
    }
  }
}

// ---------------------------------------------------------------- neo-brutalism helpers

constexpr uint16_t BR_PAPER = rgb(246, 241, 230);
constexpr uint16_t BR_INK = rgb(18, 18, 18);
constexpr uint16_t BR_WHITE = rgb(255, 253, 248);
constexpr uint16_t BR_YELLOW = rgb(255, 212, 64);
constexpr uint16_t BR_PINK = rgb(255, 120, 166);
constexpr uint16_t BR_PURPLE = rgb(122, 92, 255);
constexpr uint16_t BR_LIME = rgb(198, 240, 92);
constexpr uint16_t BR_ORANGE = rgb(255, 128, 80);
constexpr uint16_t BR_TEAL = rgb(64, 200, 184);
constexpr uint16_t BR_BLUE = rgb(84, 130, 255);
constexpr uint16_t BR_SAND = rgb(222, 214, 198);
constexpr uint16_t BR_MUTED = rgb(96, 92, 86);

uint16_t homeInk() { return BR_INK; }

// Flat block with a 2 px black outline and a hard black shadow (no blur).
static void brBox(int x, int y, int w, int h, uint16_t fill, int shadow = 4, int r = 5) {
  if (shadow) tft.fillRoundRect(x + shadow, y + shadow, w, h, r, BR_INK);
  tft.fillRoundRect(x, y, w, h, r, BR_INK);
  tft.fillRoundRect(x + 2, y + 2, w - 4, h - 4, max(r - 2, 0), fill);
}

// Sticker-style label: outlined pill with a small hard shadow.
static void brTag(int x, int y, const char* text, uint16_t fill, uint16_t ink = BR_INK) {
  int w = tft.textWidth(text, 1) + 12;
  brBox(x, y, w, 14, fill, 2, 4);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(ink, fill);
  tft.drawString(text, x + w / 2, y + 7, 1);
}

// ---------------------------------------------------------------- app glyphs

static void appGlyph(int app, int cx, int cy, uint16_t bg, uint16_t fg) {
  switch (app) {
    case APP_MUSIC:
      noteIcon(cx, cy, fg);
      break;
    case APP_LIBRARY:
      for (int i = 0; i < 3; ++i) tft.fillRoundRect(cx - 11, cy - 9 + i * 7, 22 - i * 4, 3, 1, fg);
      tft.fillTriangle(cx + 5, cy + 2, cx + 5, cy + 10, cx + 12, cy + 6, fg);
      break;
    case APP_FAVS:
      heartShape(cx, cy - 1, 10, fg);
      break;
    case APP_WEATHER:
      sunShape(cx - 5, cy - 5, 11, fg);
      cloudShape(cx + 3, cy + 4, 15, bg);
      cloudShape(cx + 3, cy + 4, 13, fg);
      break;
    case APP_ALARM:
      tft.fillCircle(cx, cy + 1, 11, fg);
      tft.fillCircle(cx, cy + 1, 8, bg);
      tft.drawLine(cx, cy + 1, cx, cy - 5, fg);
      tft.drawLine(cx, cy + 1, cx + 4, cy + 4, fg);
      tft.fillCircle(cx - 9, cy - 9, 3, fg);
      tft.fillCircle(cx + 9, cy - 9, 3, fg);
      break;
    case APP_FOCUS:
      tft.fillCircle(cx, cy, 11, fg);
      tft.fillCircle(cx, cy, 8, bg);
      tft.fillCircle(cx, cy, 4, fg);
      break;
    case APP_SLEEP:
      tft.fillCircle(cx - 2, cy, 10, fg);
      tft.fillCircle(cx + 4, cy - 4, 9, bg);
      tft.fillCircle(cx + 9, cy - 9, 2, fg);
      break;
    case APP_SETTINGS:
      for (int i = 0; i < 8; ++i) {
        float a = i * PI / 4;
        tft.fillCircle(cx + cosf(a) * 9, cy + sinf(a) * 9, 3, fg);
      }
      tft.fillCircle(cx, cy, 9, fg);
      tft.fillCircle(cx, cy, 4, bg);
      break;
  }
}

// ---------------------------------------------------------------- home (neo-brutalist)

void homeBackground() {
  tft.fillScreen(BR_PAPER);
  // faint graph-paper grid behind everything
  for (int x = 0; x < W; x += 16) tft.drawFastVLine(x, 0, H, rgb(234, 228, 214));
  for (int y = 0; y < H; y += 16) tft.drawFastHLine(0, y, W, rgb(234, 228, 214));
  static const char* names[8] = {"MUSIC", "LIBRARY", "FAVS", "WEATHER", "ALARM", "FOCUS", "SLEEP", "SETUP"};
  static const uint16_t fills[8] = {BR_LIME, BR_PURPLE, BR_PINK, BR_BLUE, BR_ORANGE, BR_TEAL, BR_YELLOW, BR_SAND};
  for (int i = 0; i < 8; ++i) {
    int x = HG_X[i % 4], y = HG_Y[i / 4];
    brBox(x, y, HG_W, HG_H, fills[i], 3, 6);
    appGlyph(i, x + HG_W / 2, y + 17, fills[i], BR_INK);
    tft.setTextDatum(TC_DATUM);
    tft.setTextColor(BR_INK, fills[i]);
    tft.drawString(names[i], x + HG_W / 2, y + 33, 1);
  }
}

void homeStatus(const char* text, bool highlight, int rssi) {
  tft.fillRect(0, 0, W, 23, BR_PAPER);
  if (highlight) {
    brTag(8, 4, fit(text, 1, W - 70).c_str(), BR_INK, BR_WHITE);
  } else {
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(BR_INK, BR_PAPER);
    tft.drawString(fit(text, 2, W - 50), 8, 4, 2);
  }
  wifiIcon(W - 30, 4, rssi, BR_INK, BR_PAPER);
}

void homeTime(const char* hhmm, const char* ampm) {
  brBox(8, 26, 224, 76, BR_YELLOW);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(BR_INK, BR_YELLOW);
  tft.drawString(hhmm, 16, 40, 7);
  int tw = tft.textWidth(hhmm, 7);
  if (ampm[0] && 16 + tw + 30 < 156) brTag(20 + tw, 72, ampm, BR_INK, BR_YELLOW);
}

void homeWeather(bool valid, int tempC, int code, bool isDay, const char* cond) {
  const int x = 160, y = 34, w = 62, h = 58;
  brBox(x, y, w, h, BR_WHITE, 3, 5);
  if (!valid) {
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(BR_MUTED, BR_WHITE);
    tft.drawString("...", x + w / 2, y + h / 2, 2);
    return;
  }
  weatherIcon(x + 17, y + 18, 9, code, isDay, BR_WHITE, BR_INK);
  char t[6];
  snprintf(t, sizeof t, "%d", tempC);
  tft.setTextDatum(TR_DATUM);
  tft.setTextColor(BR_INK, BR_WHITE);
  tft.drawString(t, x + w - 10, y + 6, 4);
  tft.drawCircle(x + w - 7, y + 9, 2, BR_INK);
  tft.setTextDatum(BC_DATUM);
  tft.drawString(fit(cond, 1, w - 6), x + w / 2, y + h - 5, 1);
}

static void brButton(int x, int w, uint16_t fill) { brBox(x, HN_BTN_Y, w, HN_BTN_H, fill, 2, 4); }

void homeNowPlaying(bool active, bool playing, const char* title, const char* artist, const uint8_t* thumb,
                    size_t thumbLen, bool liked) {
  tft.fillRect(4, HN_CARD_Y - 10, W - 4, HN_CARD_H + 16, BR_PAPER);
  brBox(8, HN_CARD_Y, 224, HN_CARD_H, BR_WHITE);
  brTag(16, HN_CARD_Y - 7, active ? (playing ? "NOW PLAYING" : "PAUSED") : "NOTHING ON", active ? BR_LIME : BR_SAND);
  // cover in a thick frame
  const int cx = 16, cy = HN_CARD_Y + 12;
  tft.fillRect(cx, cy, 68, 68, BR_INK);
  if (active && decodeThumb(thumb, thumbLen)) {
    tft.pushImage(cx + 2, cy + 2, 64, 64, thumbBuf);
  } else {
    tft.fillRect(cx + 2, cy + 2, 64, 64, BR_PURPLE);
    noteIcon(cx + 34, cy + 34, BR_WHITE);
  }
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(BR_INK, BR_WHITE);
  tft.drawString(fit(active ? title : "Pick something", 2, 132), 92, HN_CARD_Y + 12, 2);
  tft.setTextColor(BR_MUTED, BR_WHITE);
  tft.drawString(fit(active ? artist : "Tap to open favourites", 2, 132), 92, HN_CARD_Y + 30, 2);
  if (!active) {
    brButton(92, 134, BR_INK);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(BR_WHITE, BR_INK);
    tft.drawString("FAVOURITES  >", 92 + 67, HN_BTN_Y + HN_BTN_H / 2, 2);
    return;
  }
  const int by = HN_BTN_Y + HN_BTN_H / 2;
  brButton(HN_PREV_X, 28, BR_WHITE);
  tft.fillRect(HN_PREV_X + 8, by - 6, 2, 12, BR_INK);
  tft.fillTriangle(HN_PREV_X + 20, by - 6, HN_PREV_X + 20, by + 6, HN_PREV_X + 11, by, BR_INK);
  brButton(HN_PLAY_X, 36, BR_INK);
  if (playing) {
    tft.fillRect(HN_PLAY_X + 12, by - 6, 4, 12, BR_WHITE);
    tft.fillRect(HN_PLAY_X + 20, by - 6, 4, 12, BR_WHITE);
  } else {
    tft.fillTriangle(HN_PLAY_X + 14, by - 7, HN_PLAY_X + 14, by + 7, HN_PLAY_X + 25, by, BR_WHITE);
  }
  brButton(HN_NEXT_X, 28, BR_WHITE);
  tft.fillTriangle(HN_NEXT_X + 8, by - 6, HN_NEXT_X + 8, by + 6, HN_NEXT_X + 17, by, BR_INK);
  tft.fillRect(HN_NEXT_X + 18, by - 6, 2, 12, BR_INK);
  brButton(HN_HEART_X, 24, liked ? BR_PINK : BR_WHITE);
  heartShape(HN_HEART_X + 12, by, 6, BR_INK);
  if (!liked) heartShape(HN_HEART_X + 12, by + 1, 3, BR_WHITE);
}

// ---------------------------------------------------------------- QR pairing

void pairScreen(const char* qrText, const char* ip, const char* note) {
  tft.fillScreen(BR_PAPER);
  brTag(8, 8, "PAIR WITH SPOTIFY", BR_INK, BR_YELLOW);
  static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(14)];
  static uint8_t tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(14)];
  const int box = 184, bx = (W - box) / 2 - 2, by = 30;
  brBox(bx, by, box, box, BR_WHITE, 5, 4);
  if (qrcodegen_encodeText(qrText, tmp, qr, qrcodegen_Ecc_LOW, 1, 14, qrcodegen_Mask_AUTO, true)) {
    int n = qrcodegen_getSize(qr);
    int scale = (box - 16) / n;
    int ox = bx + (box - n * scale) / 2, oy = by + (box - n * scale) / 2;
    for (int y = 0; y < n; ++y)
      for (int x = 0; x < n; ++x)
        if (qrcodegen_getModule(qr, x, y)) tft.fillRect(ox + x * scale, oy + y * scale, scale, scale, BR_INK);
  } else {
    wrapped("QR too long - shorten PAIR_PAGE_URL", by + 80, 2, RED, 2);
  }
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(BR_INK, BR_PAPER);
  tft.drawString("1. Scan with your phone camera", 10, 224, 2);
  tft.drawString("2. Log in - any network works", 10, 242, 2);
  tft.setTextColor(BR_MUTED, BR_PAPER);
  char alt[48];
  snprintf(alt, sizeof alt, "Same Wi-Fi? Or open http://%s", ip);
  tft.drawString(fit(alt, 1, W - 20), 10, 264, 1);
  if (note && note[0]) {
    brBox(8, 280, 224, 32, BR_PINK, 3, 4);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(BR_INK, BR_PINK);
    tft.drawString(fit(note, 2, 212), W / 2, 296, 2);
  }
}

// ---------------------------------------------------------------- app pages

void pageHeader(const char* title, const char* right) {
  tft.fillScreen(BG);
  backChevron();
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(TEXT, BG);
  tft.drawString(title, 34, 9, 2);
  if (right && right[0]) {
    tft.setTextDatum(TR_DATUM);
    tft.setTextColor(DIM, BG);
    tft.drawString(fit(right, 2, 120), W - 8, 9, 2);
  }
  tft.drawFastHLine(0, 35, W, PANEL);
}

static const char* wxName(int code) {
  if (code == 0) return "Clear";
  if (code <= 2) return "Partly cloudy";
  if (code == 3) return "Cloudy";
  if (code == 45 || code == 48) return "Fog";
  if (code >= 51 && code <= 57) return "Drizzle";
  if (code >= 61 && code <= 67) return "Rain";
  if (code >= 71 && code <= 77) return "Snow";
  if (code >= 80 && code <= 82) return "Showers";
  if (code >= 95) return "Thunderstorm";
  return "";
}

void weatherPage(const Weather& w, uint32_t ageMin) {
  pageHeader("Weather", w.city);
  if (!w.valid) {
    wrapped("Getting the weather... (needs internet; location is detected automatically)", 130, 2, DIM, 3);
    return;
  }
  // Current
  const uint16_t card = rgb(22, 44, 74);
  tft.fillRoundRect(8, 44, W - 16, 100, 14, card);
  weatherIcon(56, 92, 30, w.code, w.isDay, card);
  char t[8];
  snprintf(t, sizeof t, "%d", (int)roundf(w.tempC));
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(TEXT, card);
  tft.drawString(t, 112, 56, 7);
  int tw = tft.textWidth(t, 7);
  tft.drawCircle(116 + tw, 60, 3, TEXT);
  tft.drawString("C", 122 + tw, 56, 4);
  tft.setTextColor(rgb(180, 205, 235), card);
  tft.drawString(wxName(w.code), 112, 112, 2);

  // Details
  const char* labels[3] = {"Feels like", "Humidity", "Wind"};
  char vals[3][16];
  snprintf(vals[0], 16, "%d C", (int)roundf(w.feelsC));
  snprintf(vals[1], 16, "%d%%", w.humidity);
  snprintf(vals[2], 16, "%d km/h", (int)roundf(w.windKmh));
  for (int i = 0; i < 3; ++i) {
    int x = 8 + i * 76;
    tft.fillRoundRect(x, 152, 72, 48, 10, PANEL);
    tft.setTextDatum(TC_DATUM);
    tft.setTextColor(DIM, PANEL);
    tft.drawString(labels[i], x + 36, 157, 1);
    tft.setTextColor(TEXT, PANEL);
    tft.drawString(vals[i], x + 36, 174, 2);
  }

  // 4-day forecast
  static const char* dnames[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  time_t now = time(nullptr);
  struct tm tmv;
  localtime_r(&now, &tmv);
  for (int i = 0; i < 4; ++i) {
    int x = 8 + i * 57;
    tft.fillRoundRect(x, 208, 53, 88, 10, PANEL);
    tft.setTextDatum(TC_DATUM);
    tft.setTextColor(i == 0 ? GREEN : TEXT, PANEL);
    tft.drawString(i == 0 ? "Today" : dnames[(tmv.tm_wday + i) % 7], x + 26, 213, 2);
    weatherIcon(x + 26, 245, 11, w.dayCode[i], true, PANEL);
    char hl[16];
    snprintf(hl, sizeof hl, "%d/%d", (int)roundf(w.dayHi[i]), (int)roundf(w.dayLo[i]));
    tft.setTextColor(TEXT, PANEL);
    tft.drawString(hl, x + 26, 272, 2);
  }
  char upd[40];
  snprintf(upd, sizeof upd, ageMin ? "Updated %lu min ago" : "Updated just now", (unsigned long)ageMin);
  tft.setTextDatum(BC_DATUM);
  tft.setTextColor(TRACK, BG);
  tft.drawString(upd, W / 2, H - 4, 1);
}

void favouritesPage(const char* const names[4]) {
  pageHeader("Favourites");
  for (int i = 0; i < 4; ++i) {
    int x = (i % 2) ? 124 : 8;
    int y = FAVP_Y0 + (i / 2) * (FAVP_H + FAVP_GAP);
    bool has = names[i] && names[i][0];
    if (!has) {
      tft.drawRoundRect(x, y, 108, FAVP_H, 12, TRACK);
      tft.setTextDatum(MC_DATUM);
      tft.setTextColor(TRACK, BG);
      tft.drawString("+ pin a playlist", x + 54, y + FAVP_H / 2, 2);
      continue;
    }
    uint16_t c = rgb(24 + i * 10, 60 - i * 6, 46 + i * 14);
    tft.fillRoundRect(x, y, 108, FAVP_H, 12, c);
    tft.fillCircle(x + 22, y + 24, 12, GREEN);
    tft.fillTriangle(x + 18, y + 17, x + 18, y + 31, x + 30, y + 24, c);
    // name on up to 2 lines
    String n(names[i]);
    String l1 = n, l2 = "";
    if (tft.textWidth(n, 2) > 96) {
      int cut = n.lastIndexOf(' ', 14);
      if (cut < 4) cut = min((int)n.length(), 13);
      l1 = n.substring(0, cut);
      l2 = n.substring(cut);
      l2.trim();
    }
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(TEXT, c);
    tft.drawString(fit(l1.c_str(), 2, 96), x + 8, y + 50, 2);
    if (l2.length()) tft.drawString(fit(l2.c_str(), 2, 96), x + 8, y + 70, 2);
  }
  wrapped("Tap to play. Long-press to unpin. Pin playlists by long-pressing them in Library.", 262, 2, TRACK, 3);
}

void sleepPage(const char* stateLine) {
  pageHeader("Sleep timer");
  tft.setTextDatum(TC_DATUM);
  tft.setTextColor(TEXT, BG);
  tft.drawString(stateLine, W / 2, 62, 4);
  static const char* labels[6] = {"15 min", "30 min", "45 min", "60 min", "90 min", "Off"};
  for (int i = 0; i < 6; ++i) {
    int x = SLEEP_BTN_X[i % 3], y = SLEEP_BTN_Y[i / 3];
    uint16_t c = i == 5 ? rgb(70, 30, 30) : rgb(40, 40, 90);
    tft.fillRoundRect(x, y, SLEEP_BTN_W, SLEEP_BTN_H, 12, c);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(TEXT, c);
    tft.drawString(labels[i], x + SLEEP_BTN_W / 2, y + SLEEP_BTN_H / 2, 2);
  }
  wrapped("Music fades out over the last 20 seconds, then pauses. Volume is restored for next time.", 262, 2, TRACK, 3);
}

void settingsPage(const char* const labels[SET_ROWS], const char* const values[SET_ROWS]) {
  pageHeader("Settings", "v" FW_VERSION);
  for (int i = 0; i < SET_ROWS; ++i) rowItem(SET_ROW_Y0 + i * SET_ROW_H, labels[i], values[i], false);
}

void otaScreen(int percent) {
  static int last = -2;
  if (percent == last) return;
  if (last < 0 || percent < last) {
    tft.fillScreen(BG);
    tft.setTextDatum(TC_DATUM);
    tft.setTextColor(TEXT, BG);
    tft.drawString("Updating firmware", W / 2, 110, 4);
    tft.setTextColor(DIM, BG);
    tft.drawString("Don't unplug the remote", W / 2, 146, 2);
    tft.drawRoundRect(20, 180, W - 40, 16, 8, TRACK);
  }
  last = percent;
  int w = (W - 44) * constrain(percent, 0, 100) / 100;
  tft.fillRoundRect(22, 182, max(w, 12), 12, 6, GREEN);
  char b[8];
  snprintf(b, sizeof b, "%d%%", percent);
  tft.setTextDatum(TC_DATUM);
  tft.setTextColor(TEXT, BG);
  tft.setTextPadding(60);
  tft.drawString(b, W / 2, 206, 2);
  tft.setTextPadding(0);
}

}  // namespace ui
