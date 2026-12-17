#pragma once
#include <TFT_eSPI.h>
#include "state.h"

extern TFT_eSPI tft;

namespace ui {

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
constexpr uint16_t BG = 0x0000;
constexpr uint16_t TEXT = 0xFFFF;
constexpr uint16_t GREEN = rgb(30, 215, 96);
constexpr uint16_t DIM = rgb(170, 170, 170);
constexpr uint16_t TRACK = rgb(70, 70, 70);
constexpr uint16_t PANEL = rgb(36, 36, 36);
constexpr uint16_t RED = rgb(255, 95, 95);
constexpr uint16_t AMBER = rgb(255, 180, 60);

// ---------------------------------------------------------------- player layout (240 x 320)
constexpr int W = 240, H = 320;
constexpr int STATUS_H = 22;
constexpr int AREA_Y0 = 22, AREA_Y1 = 232;  // art region (cover flow / vinyl / lyrics)
// Centre card
constexpr int CARD_X = 40, CARD_Y = 24, CARD_W = 160, CARD_H = 206;
constexpr int ART_X = 45, ART_Y = 29, ART_SIZE = 150;
constexpr int BAND_Y = 182, BAND_H = 46;  // title/artist band (inside the card in cover flow)
constexpr int HEART_X0 = 162, HEART_Y0 = 182, HEART_Y1 = 228;
// Side cards (previous / next)
// Side cards sit fully outside the centre card so they can be redrawn on their own.
constexpr int SIDE_W = 76, SIDE_H = 100, SIDE_Y = 54, SIDE_LEFT_X = -38, SIDE_RIGHT_X = 205;
// Progress + controls
constexpr int BAR_Y = 240, TIME_Y = 249;
constexpr int PROG_Y0 = 233, PROG_Y1 = 266;  // repaint band for the progress bar + times
constexpr int SEEK_Y0 = 230, SEEK_Y1 = 264;  // touch band for tap / drag to seek
constexpr int SEEK_X0 = 20, SEEK_W = 200;
constexpr int CTRL_Y = 262;   // touch zone starts here
constexpr int CTRL_CY = 290;  // icon centre line
constexpr int ZONE_X[6] = {0, 45, 95, 145, 195, 240};
enum Button { BTN_NONE = -1, BTN_VOLDN = 0, BTN_PREV, BTN_PLAY, BTN_NEXT, BTN_VOLUP };
constexpr int MENU_W = 40;  // tap zone of the home icon (top-left)

enum class ArtView : uint8_t { CoverFlow = 0, Vinyl = 1, Lyrics = 2 };

void begin();
void backlight(uint8_t level);
void bootScreen();

// Theme: background gradient derived from the album art colour (player),
// or a fixed dusk gradient (home and app pages).
uint16_t accentFromJpeg(const uint8_t* data, size_t len);
void setTheme(uint16_t accent);
void useHomeTheme(bool home);
uint16_t bgAt(int y);
void paintBg(int x, int y, int w, int h);
void playerBackground();

void status(const char* text, uint16_t color, const char* clock, int rssi);
int wifiBars(int rssi);  // 0 = offline, 1..4
void wifiIcon(int x, int y, int rssi, uint16_t fg, uint16_t bg);  // 22 x 14 px
void sideCard(bool left, bool present, const uint8_t* jpg, size_t len);
// Falls back to the 64 px cover (shown 2x) when the big cover is missing.
void centerCard(const uint8_t* jpg, size_t len, const uint8_t* thumb, size_t thumbLen);
void band(const char* title, const char* artist, bool onCard);
void heart(bool visible, bool liked, bool known, bool onCard);
void lyrics(const char* const lines[6], int currentRow, const char* message);
// full = repaint the whole band; otherwise only what changed (no flicker).
void progress(uint32_t posMs, uint32_t durMs, bool full = false, bool dragging = false);
void controls(bool playing, int highlight = BTN_NONE);

// Spinning-vinyl view
constexpr int DISC_CX = 120, DISC_CY = 104, DISC_R = 78;
constexpr int LABEL_SIZE = 77;  // odd so the centre pixel is exact
constexpr int LABEL_R = LABEL_SIZE / 2;
void vinylBase(bool armDown);
bool vinylLabel(const uint8_t* data, size_t len);
void vinylSpin(int angleDeg);

// ---------------------------------------------------------------- black screens
void messageScreen(const PlayerState& s, const char* ip);
void bottomNote(const char* text);

// ---------------------------------------------------------------- home (neo-brutalist)
// Cream paper, thick black outlines, hard offset shadows and flat colour blocks.
void homeBackground();  // background + app grid (static parts)
void homeStatus(const char* text, bool highlight, int rssi);  // top strip: day / toast + Wi-Fi
void homeTime(const char* hhmm, const char* ampm);
void homeWeather(bool valid, int tempC, int code, bool isDay, const char* cond);
constexpr int HN_CARD_Y = 114, HN_CARD_H = 94;  // now-playing card
constexpr int HN_BTN_Y = 168, HN_BTN_H = 28;
constexpr int HN_PREV_X = 92, HN_PLAY_X = 126, HN_NEXT_X = 168, HN_HEART_X = 202;
void homeNowPlaying(bool active, bool playing, const char* title, const char* artist, const uint8_t* thumb,
                    size_t thumbLen, bool liked);
constexpr int HG_X[4] = {8, 66, 124, 182}, HG_Y[2] = {220, 270}, HG_W = 50, HG_H = 44;  // app grid
enum App { APP_MUSIC, APP_LIBRARY, APP_FAVS, APP_WEATHER, APP_ALARM, APP_FOCUS, APP_SLEEP, APP_SETTINGS };
uint16_t homeInk();
void weatherIcon(int cx, int cy, int s, int code, bool isDay, uint16_t bg, uint16_t mono = 0);

// QR pairing screen
void pairScreen(const char* qrText, const char* ip, const char* note);

// ---------------------------------------------------------------- app pages (shared header with back chevron)
void pageHeader(const char* title, const char* right = nullptr);
void weatherPage(const Weather& w, uint32_t ageMin);
constexpr int FAVP_Y0 = 46, FAVP_H = 100, FAVP_GAP = 8;
void favouritesPage(const char* const names[4]);
constexpr int SLEEP_BTN_Y[2] = {120, 186}, SLEEP_BTN_X[3] = {10, 85, 160}, SLEEP_BTN_W = 70, SLEEP_BTN_H = 56;
void sleepPage(const char* stateLine);
constexpr int SET_ROW_Y0 = 42, SET_ROW_H = 39, SET_ROWS = 7;
void settingsPage(const char* const labels[SET_ROWS], const char* const values[SET_ROWS]);
void otaScreen(int percent);

// Library browser (6 rows of 42 px between a 36 px header and a 32 px footer)
constexpr int LIST_Y = 36, ROW_H = 42, ROWS = 6, FOOTER_Y = LIST_Y + ROWS * ROW_H;  // 288
void listHeaderTabs(int activeTab);  // 0 = Playlists, 1 = Liked Songs
void listHeaderTitle(const char* name, bool playButtons);
void listRows(const ListItem* const rows[ROWS], const char* emptyMsg);
void listFooter(int first, int last, int total, bool loading);

// Alarm settings
constexpr int AL_BTN_Y = 112, AL_BTN_H = 38;
constexpr int AL_ROW_Y[3] = {160, 204, 248};  // on/off, days, music
constexpr int AL_ROW_H = 40;
void alarmScreen(int hour, int minute, bool on, const char* days, const char* music);

// Focus timer
constexpr int FO_BTN_Y = 228, FO_BTN_H = 40, FO_MUSIC_Y = 276;
void focusScreen(const char* musicLabel);
void focusUpdate(uint32_t remainSec, uint32_t totalSec, const char* phase, bool running, int sessions);

// Alarm ringing
constexpr int RING_BTN_Y = 220, RING_BTN_H = 60;
void ringScreen(const char* hhmm, const char* line);

}  // namespace ui
