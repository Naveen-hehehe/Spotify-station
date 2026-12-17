// CYD Spotify Station - a phone-free music + desk companion
// ESP32-2432S032C: UI + touch + timers on core 1 (this file), network on core 0 (net.cpp).

#include <Arduino.h>
#include <Preferences.h>
#include <TAMC_GT911.h>
#include <WiFi.h>
#include <ctype.h>
#include <math.h>
#include <time.h>

#include "config.h"
#include "net.h"
#include "state.h"
#include "ui.h"

// ================================================================ shared state (see state.h)
PlayerState g_state;
ArtBuffer g_art;
Neighbours g_nb;
Lyrics g_lyrics;
Weather g_weather;
BrowseData g_browse;
BrowseRequest g_browseReq;
PlayRequest g_playReq;
char g_transferId[48] = "";
SemaphoreHandle_t g_stateMutex;
QueueHandle_t g_actionQueue;
char g_ipAddress[20] = "";
volatile bool g_screenAsleep = false;
volatile int g_otaProgress = -1;
volatile int g_wifiRssi = 0;
PairInfo g_pair;

static TAMC_GT911 touch(TOUCH_SDA, TOUCH_SCL, TOUCH_INT, TOUCH_RST, TOUCH_RAW_W, TOUCH_RAW_H);
static Preferences prefs;

// ================================================================ app state

enum class Screen { Boot, Message, Pair, Home, Player, Library, Favs, Weather, Alarm, Focus, Sleep, Settings, Ring, Ota };
static Screen screen = Screen::Boot;
static bool isPage() {  // app pages that time out back to Home
  return screen == Screen::Library || screen == Screen::Favs || screen == Screen::Weather ||
         screen == Screen::Alarm || screen == Screen::Focus || screen == Screen::Sleep || screen == Screen::Settings;
}

static PlayerState shown;  // what's on screen, including optimistic local edits
static uint32_t shownVersion = 0xFFFFFFFF;
static uint32_t lastToastId = 0;
static uint8_t* artData = nullptr;
static size_t artLen = 0;
static bool labelStale = true;

static uint32_t optimisticUntil = 0;
static uint32_t toastUntil = 0;
static uint32_t flashUntil = 0;
static uint32_t lastProgressDraw = 0;
static uint32_t lastTouchAt = 0;
static uint32_t openPlayerUntil = 0;  // jump to the player once playback starts
static int lastMinute = -1;

static ui::ArtView artView = (ui::ArtView)ART_VIEW_DEFAULT;
static float spinAngle = 0;
static uint32_t lastSpin = 0;

static uint32_t nbShownVersion = 0xFFFFFFFF, nbDirtyAt = 0;
static uint32_t lyricsShownVersion = 0xFFFFFFFF;
static int lyricsShownLine = -100;
static char lyricsRequestedFor[64] = "";
static uint32_t weatherShownVersion = 0xFFFFFFFF;

// Seek-bar dragging
static bool scrubbing = false;
static uint32_t scrubPos = 0;

// Settings (NVS)
struct Favourite {
  char name[64];
  char uri[64];
};
static Favourite favs[4];
static bool alarmOn = false;
static int alarmHour = 7, alarmMinute = 0, alarmDays = 0, alarmFav = -1;  // days: 0 every day, 1 weekdays, 2 weekends
static int focusFav = -1;
static int brightMode = 0;  // 0 auto/high, 1 medium, 2 low

// Timers
static uint32_t sleepEndAt = 0;
static int sleepOrigVolume = -1;
static uint8_t sleepFadeStep = 0;

enum class FocusPhase { Idle, Focus, Break };
static FocusPhase focusPhase = FocusPhase::Idle;
static bool focusRunning = false;
static uint32_t focusRemainMs = FOCUS_MINUTES * 60000UL;
static uint32_t focusLastTick = 0;
static int focusSessions = 0;

static bool ringing = false;
static uint32_t ringStartedAt = 0, snoozeUntil = 0, nextRampAt = 0;
static int rampVolume = ALARM_START_VOLUME;
static int lastAlarmMinute = -1;

// Backlight
enum class Dim { Awake, Dimmed, Off };
static Dim dimState = Dim::Awake;
static uint32_t lastActivity = 0;
static uint8_t blLevel = 0;
static float ldrSmooth = -1;

// Forward declarations
static void drawPlayerFull();
static void drawArtRegion();
static void drawStatusLine();
static void openHome();
static void openPlayer();
static void openLibrary();
static void openDevices();
static void openFavs();
static void openWeather();
static void openAlarm();
static void openFocus();
static void openSleep();
static void openSettings();
static void redrawPage();
static void cue(int pattern);

// ================================================================ helpers

static uint32_t currentProgress() {
  uint32_t p = shown.progressMs;
  if (shown.isPlaying) p += millis() - shown.fetchedAt;
  if (shown.durationMs && p > shown.durationMs) p = shown.durationMs;
  return p;
}

static void sendAction(ActionType t, int v = 0) {
  Action a{t, v};
  xQueueSend(g_actionQueue, &a, 0);
}

static bool timeValid() { return time(nullptr) > 1700000000; }

static bool localNow(struct tm& t) {
  if (!timeValid()) return false;
  time_t now = time(nullptr);
  localtime_r(&now, &t);
  return true;
}

static void fmtClock(int h, int m, char* out, size_t n, bool withAmPm) {
#if CLOCK_24H
  snprintf(out, n, "%02d:%02d", h, m);
  (void)withAmPm;
#else
  if (withAmPm) snprintf(out, n, "%d:%02d %s", h % 12 ? h % 12 : 12, m, h < 12 ? "AM" : "PM");
  else snprintf(out, n, "%d:%02d", h % 12 ? h % 12 : 12, m);
#endif
}

static void statusClock(char* out, size_t n) {
  struct tm t;
  if (!localNow(t)) {
    out[0] = 0;
    return;
  }
  fmtClock(t.tm_hour, t.tm_min, out, n, true);
}

static int favCount() {
  int n = 0;
  for (auto& f : favs) n += f.uri[0] ? 1 : 0;
  return n;
}

static bool active() { return shown.status == AppStatus::Active; }

// ================================================================ settings (NVS)

static void loadSettings() {
  prefs.begin("ui", false);
  artView = (ui::ArtView)prefs.getUChar("view", ART_VIEW_DEFAULT);
  if ((int)artView > 2) artView = ui::ArtView::CoverFlow;
  for (int i = 0; i < 4; ++i) {
    String n = prefs.getString(("fn" + String(i)).c_str(), "");
    String u = prefs.getString(("fu" + String(i)).c_str(), "");
    strlcpy(favs[i].name, n.c_str(), sizeof favs[i].name);
    strlcpy(favs[i].uri, u.c_str(), sizeof favs[i].uri);
  }
  alarmOn = prefs.getBool("aon", false);
  alarmHour = prefs.getUChar("ah", 7);
  alarmMinute = prefs.getUChar("am", 0);
  alarmDays = prefs.getUChar("ad", 0);
  alarmFav = prefs.getChar("af", -1);
  focusFav = prefs.getChar("ff", -1);
  brightMode = prefs.getUChar("bm", 0);
}

static void saveFav(int i) {
  prefs.putString(("fn" + String(i)).c_str(), favs[i].name);
  prefs.putString(("fu" + String(i)).c_str(), favs[i].uri);
}

static void saveAlarm() {
  prefs.putBool("aon", alarmOn);
  prefs.putUChar("ah", alarmHour);
  prefs.putUChar("am", alarmMinute);
  prefs.putUChar("ad", alarmDays);
  prefs.putChar("af", alarmFav);
}

static void loadFocusSessions() {
  struct tm t;
  int today = localNow(t) ? t.tm_yday : -1;
  focusSessions = (prefs.getShort("fday", -2) == today) ? prefs.getUChar("fcnt", 0) : 0;
}

static void addFocusSession() {
  struct tm t;
  int today = localNow(t) ? t.tm_yday : -1;
  loadFocusSessions();
  focusSessions++;
  prefs.putShort("fday", today);
  prefs.putUChar("fcnt", focusSessions);
}

// ================================================================ cues: LED + speaker

static const int LED_R = 4, LED_G = 16, LED_B = 17;  // active LOW
static const int SPK_CH = 6;
static int cuePattern = 0, cueStep = 0;
static uint32_t cueNextAt = 0;

static void led(bool r, bool g, bool b) {
  digitalWrite(LED_R, r ? LOW : HIGH);
  digitalWrite(LED_G, g ? LOW : HIGH);
  digitalWrite(LED_B, b ? LOW : HIGH);
}

static void tone(int freq) {
#if SPEAKER_CUES
  ledcWriteTone(SPK_CH, freq);
#else
  (void)freq;
#endif
}

// pattern 1: focus/break end (3 green blinks + chime), 2: alarm (repeats while ringing)
static void cue(int pattern) {
  cuePattern = pattern;
  cueStep = 0;
  cueNextAt = millis();
}

static void cueTick() {
  if (!cuePattern || (int32_t)(millis() - cueNextAt) < 0) return;
  static const int chime[] = {880, 0, 1175, 0, 1568, 0};
  bool on = (cueStep % 2) == 0;
  if (cuePattern == 1) {
    if (cueStep >= 6) {
      cuePattern = 0;
      tone(0);
      led(false, false, false);
      return;
    }
    if (LED_CUES) led(false, on, false);
    tone(chime[cueStep]);
    cueNextAt = millis() + (on ? 180 : 120);
  } else if (cuePattern == 2) {
    if (LED_CUES) led(on, on, false);
    tone(on ? (cueStep % 4 == 0 ? 988 : 784) : 0);
    cueNextAt = millis() + (on ? 300 : (cueStep % 8 == 7 ? 1400 : 200));
  }
  cueStep++;
}

static void cueStop() {
  cuePattern = 0;
  tone(0);
  led(false, false, false);
}

// ================================================================ toasts & status

static void drawHomeBanner();

static void showToast(const char* text) {
  if (screen == Screen::Player) {
    char clk[16];
    statusClock(clk, sizeof clk);
    ui::status(text, ui::TEXT, clk, g_wifiRssi);
  } else if (screen == Screen::Home) {
    ui::homeStatus(text, true, g_wifiRssi);
  } else if (screen != Screen::Boot && screen != Screen::Ota) {
    ui::bottomNote(text);
  } else {
    return;
  }
  toastUntil = millis() + 3000;
}

static void drawStatusLine() {
  if (toastUntil) return;
  char buf[64], clk[16];
  if (focusPhase != FocusPhase::Idle) {
    snprintf(buf, sizeof buf, "%s - %lu min left", focusPhase == FocusPhase::Focus ? "Focus" : "Break",
             (unsigned long)((focusRemainMs + 59999) / 60000));
  } else if (sleepEndAt) {
    snprintf(buf, sizeof buf, "Sleep in %lu min", (unsigned long)((sleepEndAt - millis() + 59999) / 60000));
  } else if (shown.device[0]) {
    snprintf(buf, sizeof buf, "On %s", shown.device);
  } else {
    strlcpy(buf, "Spotify", sizeof buf);
  }
  statusClock(clk, sizeof clk);
  ui::status(buf, tft.alphaBlend(200, ui::TEXT, ui::bgAt(10)), clk, g_wifiRssi);
}

static void flash(int button) {
  ui::controls(shown.isPlaying, button);
  flashUntil = millis() + 160;
}

// ================================================================ player screen

static void drawLyrics(bool force) {
  if (screen != Screen::Player || artView != ui::ArtView::Lyrics) return;
  StateLock lock;
  const char* msg = nullptr;
  int cur = -1;
  bool same = strcmp(g_lyrics.uri, shown.uri) == 0;
  if (!same || g_lyrics.loading) msg = "Loading lyrics...";
  else if (!g_lyrics.found) msg = g_lyrics.instrumental ? "Instrumental" : "No synced lyrics for this song";
  else {
    uint32_t pos = currentProgress() + 300;
    for (int i = 0; i < g_lyrics.count; ++i) {
      if (g_lyrics.timeMs[i] <= pos) cur = i;
      else break;
    }
  }
  if (!force && g_lyrics.version == lyricsShownVersion && cur == lyricsShownLine) return;
  lyricsShownVersion = g_lyrics.version;
  lyricsShownLine = cur;
  const char* lines[6] = {};
  int currentRow = -1;
  if (!msg) {
    int start = cur - 2;
    for (int r = 0; r < 6; ++r) {
      int idx = start + r;
      if (idx >= 0 && idx < g_lyrics.count) lines[r] = g_lyrics.text + g_lyrics.offset[idx];
    }
    currentRow = cur >= 0 ? 2 : -1;
  }
  ui::lyrics(lines, currentRow, msg);
}

// What the centre card currently shows, so we only redraw it when that changes.
enum class Centre { None, Thumb, Hd };
static Centre centreState = Centre::None;
static uint16_t themeAccent = 0;

static void drawSideCards() {
  ui::paintBg(0, ui::SIDE_Y - 2, ui::CARD_X - 1, ui::SIDE_H + 8);
  int rx = ui::CARD_X + ui::CARD_W + 4;
  ui::paintBg(rx, ui::SIDE_Y - 2, ui::W - rx, ui::SIDE_H + 8);
  StateLock lock;
  ui::sideCard(true, g_nb.prev.uri[0] != 0, g_nb.prev.data, g_nb.prev.len);
  ui::sideCard(false, g_nb.next.uri[0] != 0, g_nb.next.data, g_nb.next.len);
  nbShownVersion = g_nb.version;
}

static void drawCentre() {
  if (artData) {
    ui::centerCard(artData, artLen, nullptr, 0);
    centreState = Centre::Hd;
  } else {
    StateLock lock;
    ui::centerCard(nullptr, 0, g_nb.cur.data, g_nb.cur.len);  // small cover, doubled
    centreState = g_nb.cur.data ? Centre::Thumb : Centre::None;
  }
}

static void drawArtRegion() {
  bool onCard = artView == ui::ArtView::CoverFlow;
  ui::paintBg(0, ui::AREA_Y0, ui::W, ui::AREA_Y1 - ui::AREA_Y0);
  if (artView == ui::ArtView::CoverFlow) {
    drawSideCards();
    drawCentre();
  } else if (artView == ui::ArtView::Vinyl) {
    ui::vinylBase(shown.isPlaying);
    if (labelStale) {
      if (artData) ui::vinylLabel(artData, artLen);
      else {
        StateLock lock;
        ui::vinylLabel(g_nb.cur.data, g_nb.cur.len);
      }
      labelStale = false;
    }
    ui::vinylSpin((int)spinAngle);
  } else {
    drawLyrics(true);
  }
  ui::band(shown.title, shown.artist, onCard);
  ui::heart(shown.hasItem && shown.uri[0], shown.liked, shown.likedKnown, onCard);
}

static void drawPlayerFull() {
  ui::useHomeTheme(false);
  centreState = Centre::None;
  ui::playerBackground();
  if (toastUntil) {
    char clk[16];
    statusClock(clk, sizeof clk);
    ui::status(shown.toast, ui::TEXT, clk, g_wifiRssi);
  } else {
    drawStatusLine();
  }
  drawArtRegion();
  ui::progress(currentProgress(), shown.durationMs, true);
  ui::controls(shown.isPlaying);
  lastProgressDraw = millis();
}

static void openPlayer() {
  openPlayerUntil = 0;
  if (!active()) {
    openFavs();
    showToast("Nothing playing - pick a favourite");
    return;
  }
  screen = Screen::Player;
  drawPlayerFull();
}

// ---- Instant skip: show the up-next (or previous) song from the queue right away;
// Spotify confirms a moment later. Stale polls that still report the old song are ignored.
static char optOldUri[64] = "";
static uint32_t optTrackUntil = 0;

static void skipTrack(bool next) {
  sendAction(next ? ActionType::Next : ActionType::Prev);
  if (!active() || !shown.hasItem) return;
  if (!next && currentProgress() > 3000) {  // Spotify's "previous" first restarts the song
    shown.progressMs = 0;
    shown.fetchedAt = millis();
    optimisticUntil = millis() + 1500;
    if (screen == Screen::Player) ui::progress(0, shown.durationMs);
    return;
  }
  char title[64] = "", artist[48] = "", uri[64] = "";
  uint32_t dur = 0;
  {
    StateLock lock;
    const Thumb& t = next ? g_nb.next : g_nb.prev;
    if (!t.uri[0]) return;  // nothing known yet: wait for Spotify
    strlcpy(title, t.title, sizeof title);
    strlcpy(artist, t.artist, sizeof artist);
    strlcpy(uri, t.uri, sizeof uri);
    dur = t.durationMs;
  }
  strlcpy(optOldUri, shown.uri, sizeof optOldUri);
  optTrackUntil = millis() + 4000;
  strlcpy(shown.title, title, sizeof shown.title);
  strlcpy(shown.artist, artist, sizeof shown.artist);
  strlcpy(shown.uri, uri, sizeof shown.uri);
  shown.durationMs = dur;
  shown.progressMs = 0;
  shown.fetchedAt = millis();
  shown.liked = shown.likedKnown = false;
  lyricsShownLine = -100;

  if (screen == Screen::Player) {
    bool onCard = artView == ui::ArtView::CoverFlow;
    if (onCard) {
      // Slide: old current becomes the side card, target cover fills the centre (doubled until HD arrives)
      ui::paintBg(0, ui::AREA_Y0, ui::W, ui::BAND_Y - ui::AREA_Y0);
      StateLock lock;
      const Thumb& target = next ? g_nb.next : g_nb.prev;
      ui::sideCard(true, next && g_nb.cur.uri[0], g_nb.cur.data, g_nb.cur.len);
      ui::sideCard(false, !next && g_nb.cur.uri[0], g_nb.cur.data, g_nb.cur.len);
      ui::centerCard(nullptr, 0, target.data, target.len);
      centreState = Centre::Thumb;
    } else if (artView == ui::ArtView::Vinyl) {
      StateLock lock;
      const Thumb& target = next ? g_nb.next : g_nb.prev;
      ui::vinylLabel(target.data, target.len);
      ui::vinylSpin((int)spinAngle);
    }
    ui::band(shown.title, shown.artist, onCard);
    ui::heart(true, false, false, onCard);
    ui::progress(0, shown.durationMs, true);
  } else if (screen == Screen::Home) {
    StateLock lock;
    const Thumb& target = next ? g_nb.next : g_nb.prev;
    ui::homeNowPlaying(true, shown.isPlaying, shown.title, shown.artist, target.data, target.len, false);
  }
}

// After starting playback from a page: show the player once Spotify reports it.
static void afterStartPlayback() {
  if (active()) {
    openPlayer();
  } else {
    openHome();
    openPlayerUntil = millis() + 12000;
    showToast("Starting...");
  }
}

// ================================================================ home (neo-brutalist)

static void drawHomeTime() {
  char hhmm[8] = "--:--", ampm[4] = "";
  struct tm t;
  if (localNow(t)) {
#if CLOCK_24H
    strftime(hhmm, sizeof hhmm, "%H:%M", &t);
#else
    snprintf(hhmm, sizeof hhmm, "%d:%02d", t.tm_hour % 12 ? t.tm_hour % 12 : 12, t.tm_min);
    strlcpy(ampm, t.tm_hour < 12 ? "AM" : "PM", sizeof ampm);
#endif
  }
  ui::homeTime(hhmm, ampm);
}

static const char* weatherShort(int code) {
  if (code == 0) return "CLEAR";
  if (code <= 2) return "PARTLY";
  if (code == 3) return "CLOUDY";
  if (code == 45 || code == 48) return "FOG";
  if (code >= 51 && code <= 67) return "RAIN";
  if (code >= 71 && code <= 77) return "SNOW";
  if (code >= 80 && code <= 82) return "SHOWERS";
  if (code >= 95) return "STORM";
  return "";
}

static void drawHomeWeather() {
  bool valid;
  float temp;
  int code;
  bool day;
  {
    StateLock lock;
    valid = g_weather.valid;
    temp = g_weather.tempC;
    code = g_weather.code;
    day = g_weather.isDay;
    weatherShownVersion = g_weather.version;
  }
  ui::homeWeather(valid, (int)roundf(temp), code, day, weatherShort(code));
}

static void drawHomeNowPlaying() {
  bool hasTrack = active() && shown.hasItem;
  StateLock lock;
  ui::homeNowPlaying(hasTrack, shown.isPlaying, shown.title, shown.artist, g_nb.cur.data, g_nb.cur.len,
                     shown.liked);
  nbShownVersion = g_nb.version;
}

// Top strip: day + date, or alarm / focus / error info, and the Wi-Fi icon.
static void drawHomeBanner() {
  char buf[64] = "";
  bool hi = false;
  struct tm t;
  if (shown.status == AppStatus::NetError) {
    strlcpy(buf, "CAN'T REACH SPOTIFY", sizeof buf);
    hi = true;
  } else if (focusPhase != FocusPhase::Idle) {
    snprintf(buf, sizeof buf, "%s %lu MIN LEFT", focusPhase == FocusPhase::Focus ? "FOCUS" : "BREAK",
             (unsigned long)((focusRemainMs + 59999) / 60000));
    hi = true;
  } else if (localNow(t)) {
    strftime(buf, sizeof buf, "%a %d %b", &t);
    for (char* c = buf; *c; ++c) *c = toupper(*c);
    if (alarmOn) {
      char hm[16];
      fmtClock(alarmHour, alarmMinute, hm, sizeof hm, true);
      strlcat(buf, "  ALARM ", sizeof buf);
      strlcat(buf, hm, sizeof buf);
    }
  } else {
    strlcpy(buf, "SYNCING TIME...", sizeof buf);
  }
  ui::homeStatus(buf, hi, g_wifiRssi);
}

static void openHome() {
  screen = Screen::Home;
  ui::homeBackground();
  drawHomeBanner();
  drawHomeTime();
  drawHomeWeather();
  drawHomeNowPlaying();
}

static void launchApp(int app) {
  switch (app) {
    case ui::APP_MUSIC: openPlayer(); break;
    case ui::APP_LIBRARY: openLibrary(); break;
    case ui::APP_FAVS: openFavs(); break;
    case ui::APP_WEATHER: openWeather(); break;
    case ui::APP_ALARM: openAlarm(); break;
    case ui::APP_FOCUS: openFocus(); break;
    case ui::APP_SLEEP: openSleep(); break;
    case ui::APP_SETTINGS: openSettings(); break;
    default: break;
  }
}

static void togglePlay();
static void skipTrack(bool next);

static void homeTap(int x, int y) {
  bool hasTrack = active() && shown.hasItem;
  if (y < 104) {  // time card: weather box -> Weather, rest -> Alarm
    if (x >= 156) openWeather();
    else if (y > 24) openAlarm();
    return;
  }
  if (y >= ui::HN_CARD_Y - 8 && y < ui::HN_CARD_Y + ui::HN_CARD_H + 4) {
    if (!hasTrack) {
      openFavs();
      return;
    }
    if (y >= ui::HN_BTN_Y - 4 && y < ui::HN_BTN_Y + ui::HN_BTN_H + 4 && x >= ui::HN_PREV_X - 4) {
      if (x < ui::HN_PLAY_X) skipTrack(false);
      else if (x < ui::HN_NEXT_X) {
        togglePlay();
        drawHomeNowPlaying();
      } else if (x < ui::HN_HEART_X) skipTrack(true);
      else if (shown.likedKnown) {
        shown.liked = !shown.liked;
        optimisticUntil = millis() + 2500;
        sendAction(shown.liked ? ActionType::Like : ActionType::Unlike);
        drawHomeNowPlaying();
      }
      return;
    }
    openPlayer();
    return;
  }
  for (int r = 0; r < 2; ++r) {
    if (y >= ui::HG_Y[r] - 3 && y < ui::HG_Y[r] + ui::HG_H + 4) {
      for (int c = 0; c < 4; ++c)
        if (x >= ui::HG_X[c] - 3 && x < ui::HG_X[c] + ui::HG_W + 5) launchApp(r * 4 + c);
      return;
    }
  }
}

// ================================================================ state -> screen

static AppStatus shownMsgStatus = AppStatus::Loading;
static char shownMsg[128] = "";
static uint32_t pairShownVersion = 0xFFFFFFFF;

static void drawPair() {
  char qr[256], note[96];
  uint32_t v;
  {
    StateLock lock;
    strlcpy(qr, g_pair.qr, sizeof qr);
    strlcpy(note, g_pair.note, sizeof note);
    v = g_pair.version;
  }
  if (screen == Screen::Pair && v == pairShownVersion) return;
  ui::pairScreen(qr, g_ipAddress, note);
  screen = Screen::Pair;
  pairShownVersion = v;
}

static bool isBlocking(AppStatus s) {
  return s == AppStatus::WifiConnecting || s == AppStatus::WifiSetup || s == AppStatus::ConfigError ||
         s == AppStatus::NeedAuth;
}

static void applyState(PlayerState cur) {
  bool newToast = cur.toastId != lastToastId;
  lastToastId = cur.toastId;

  if (isBlocking(cur.status)) {
    bool pairing;
    {
      StateLock lock;
      pairing = cur.status == AppStatus::NeedAuth && g_pair.ready;
    }
    shown = cur;
    if (pairing) {
      drawPair();
    } else if (screen != Screen::Message || cur.status != shownMsgStatus || strcmp(cur.message, shownMsg) != 0) {
      ui::messageScreen(cur, g_ipAddress);
      screen = Screen::Message;
      shownMsgStatus = cur.status;
      strlcpy(shownMsg, cur.message, sizeof shownMsg);
    }
    if (newToast) showToast(cur.toast);
    return;
  }

  // Instant skip in progress: keep showing the target song until Spotify catches up.
  if (optTrackUntil) {
    if ((int32_t)(optTrackUntil - millis()) > 0 && strcmp(cur.uri, optOldUri) == 0) {
      strlcpy(cur.title, shown.title, sizeof cur.title);
      strlcpy(cur.artist, shown.artist, sizeof cur.artist);
      strlcpy(cur.uri, shown.uri, sizeof cur.uri);
      cur.durationMs = shown.durationMs;
      cur.progressMs = shown.progressMs;
      cur.fetchedAt = shown.fetchedAt;
      cur.liked = shown.liked;
      cur.likedKnown = shown.likedKnown;
    } else {
      if (strcmp(cur.uri, shown.uri) != 0 && screen == Screen::Player) centreState = Centre::None;  // guess was wrong
      optTrackUntil = 0;
    }
  }

  if (screen == Screen::Player && (int32_t)(optimisticUntil - millis()) > 0) {
    cur.isPlaying = shown.isPlaying;
    cur.liked = shown.liked;
    cur.likedKnown = shown.likedKnown;
    cur.volume = shown.volume;
    cur.shuffle = shown.shuffle;
    cur.repeat = shown.repeat;
    if (!cur.isPlaying) {
      cur.progressMs = shown.progressMs;
      cur.fetchedAt = shown.fetchedAt;
    }
  }

  PlayerState prev = shown;
  shown = cur;
  bool trackChanged = strcmp(cur.uri, prev.uri) != 0 || strcmp(cur.title, prev.title) != 0 ||
                      strcmp(cur.artist, prev.artist) != 0;
  bool likedChanged = cur.liked != prev.liked || cur.likedKnown != prev.likedKnown || cur.hasItem != prev.hasItem;
  bool playChanged = cur.isPlaying != prev.isPlaying;
  bool statusChanged = cur.status != prev.status;

  if (screen == Screen::Message || screen == Screen::Boot || screen == Screen::Pair) {
    openHome();
  } else if (screen == Screen::Home) {
    if (trackChanged || playChanged || statusChanged || likedChanged) drawHomeNowPlaying();
    if (statusChanged) drawHomeBanner();
  } else if (screen == Screen::Player) {
    if (!active()) {
      openHome();
    } else {
      bool onCard = artView == ui::ArtView::CoverFlow;
      if (trackChanged) {
        if (centreState == Centre::None || artView != ui::ArtView::CoverFlow) {
          labelStale = true;
          drawArtRegion();
        } else {
          ui::band(shown.title, shown.artist, onCard);
        }
        lyricsShownLine = -100;
      }
      if (trackChanged || likedChanged) ui::heart(shown.hasItem && shown.uri[0], shown.liked, shown.likedKnown, onCard);
      if (playChanged) {
        ui::controls(shown.isPlaying);
        if (artView == ui::ArtView::Vinyl) {
          ui::vinylBase(shown.isPlaying);
          ui::vinylSpin((int)spinAngle);
        }
      }
      if (strcmp(cur.device, prev.device) != 0) drawStatusLine();
      if (!scrubbing) ui::progress(currentProgress(), shown.durationMs);
      lastProgressDraw = millis();
    }
  }

  if (openPlayerUntil && active() && (screen == Screen::Home || screen == Screen::Favs)) openPlayer();
  if (openPlayerUntil && (int32_t)(millis() - openPlayerUntil) > 0) openPlayerUntil = 0;
  if (newToast) showToast(shown.toast);
}

// ================================================================ library browser

enum class View { Playlists, Liked, Tracks, Devices };
static View view = View::Playlists;
static int listTop = 0, playlistsTop = 0;
static char tracksTitle[64] = "", tracksId[24] = "", tracksUri[64] = "";
static uint32_t browseSeq = 0, browseShownVersion = 0xFFFFFFFF;

static BrowseKind viewKind() {
  switch (view) {
    case View::Playlists: return BrowseKind::Playlists;
    case View::Liked: return BrowseKind::Liked;
    case View::Devices: return BrowseKind::Devices;
    default: return BrowseKind::PlaylistTracks;
  }
}

static bool browseMatchesView() {  // call with the lock held
  return g_browse.kind == viewKind() && (view != View::Tracks || strcmp(g_browse.playlistId, tracksId) == 0);
}

static void requestChunk(int index) {
  {
    StateLock lock;
    g_browseReq.kind = viewKind();
    g_browseReq.offset = index - index % BROWSE_CHUNK;
    strlcpy(g_browseReq.playlistId, view == View::Tracks ? tracksId : "", sizeof g_browseReq.playlistId);
    g_browseReq.seq = ++browseSeq;
  }
  sendAction(ActionType::BrowseLoad);
}

static void drawLibrary(bool full) {
  ListItem vis[ui::ROWS];
  const ListItem* rows[ui::ROWS] = {};
  int total = 0;
  bool loading, match;
  char err[96] = "";
  {
    StateLock lock;
    match = browseMatchesView();
    loading = g_browse.loading;
    if (match) {
      total = g_browse.total;
      strlcpy(err, g_browse.error, sizeof err);
      for (int i = 0; i < ui::ROWS; ++i) {
        int idx = listTop + i;
        if (idx >= g_browse.offset && idx < g_browse.offset + g_browse.count && idx < total) {
          vis[i] = g_browse.items[idx - g_browse.offset];
          rows[i] = &vis[i];
        }
      }
    }
    browseShownVersion = g_browse.version;
  }
  if (full) {
    if (view == View::Tracks) ui::listHeaderTitle(tracksTitle, true);
    else if (view == View::Devices) ui::listHeaderTitle("Play on...", false);
    else ui::listHeaderTabs(view == View::Playlists ? 0 : 1);
  }
  const char* empty = nullptr;
  bool anyRow = false;
  for (auto r : rows) anyRow |= (r != nullptr);
  if (err[0]) empty = err;
  else if (!anyRow && (loading || !match)) empty = "Loading...";
  else if (!anyRow && total == 0)
    empty = view == View::Playlists ? "No playlists yet."
            : view == View::Devices ? "No devices found. Open Spotify on your phone, PC or speaker."
                                    : "No songs here.";
  ui::listRows(rows, empty);
  ui::listFooter(total ? listTop + 1 : 0, min(listTop + ui::ROWS, total), total, loading);
}

static void enterList(View v, int top, bool forceFetch) {
  screen = Screen::Library;
  view = v;
  listTop = top;
  bool cached;
  {
    StateLock lock;
    cached = !forceFetch && browseMatchesView() && !g_browse.error[0] && g_browse.count > 0 &&
             listTop >= g_browse.offset && listTop < g_browse.offset + g_browse.count &&
             millis() - g_browse.fetchedAt < 120000;
  }
  if (!cached) requestChunk(listTop);
  drawLibrary(true);
}

static void openLibrary() { enterList(View::Playlists, playlistsTop, false); }
static void openDevices() { enterList(View::Devices, 0, true); }

static void switchView(View v) {
  if (view == View::Playlists) playlistsTop = listTop;
  view = v;
  listTop = (v == View::Playlists) ? playlistsTop : 0;
  requestChunk(listTop);
  drawLibrary(true);
}

static void pageBy(int dir) {
  int total, offset, count;
  {
    StateLock lock;
    bool m = browseMatchesView();
    total = m ? g_browse.total : 0;
    offset = g_browse.offset;
    count = m ? g_browse.count : 0;
  }
  int nt = listTop + dir * ui::ROWS;
  if (nt < 0 || nt >= total) return;
  listTop = nt;
  if (listTop < offset || listTop >= offset + count) requestChunk(listTop);
  drawLibrary(false);
}

static void playRequest(BrowseKind kind, const char* contextUri, const char* trackUri, int index, bool fromStart,
                        bool shuffle, int volume) {
  {
    StateLock lock;
    g_playReq.kind = kind;
    strlcpy(g_playReq.contextUri, contextUri ? contextUri : "", sizeof g_playReq.contextUri);
    strlcpy(g_playReq.trackUri, trackUri ? trackUri : "", sizeof g_playReq.trackUri);
    g_playReq.index = index < 0 ? 0 : index;
    g_playReq.fromStart = fromStart;
    g_playReq.shuffle = shuffle;
    g_playReq.volume = volume;
  }
  sendAction(ActionType::PlayItem);
}

static void playFavourite(int i, int volume = -1) {
  if (i < 0 || i > 3 || !favs[i].uri[0]) return;
  playRequest(BrowseKind::PlaylistTracks, favs[i].uri, nullptr, 0, true, false, volume);
}

static void pinFavourite(const ListItem& item) {
  for (auto& f : favs)
    if (strcmp(f.uri, item.uri) == 0) {
      showToast("Already in favourites");
      return;
    }
  for (int i = 0; i < 4; ++i) {
    if (!favs[i].uri[0]) {
      strlcpy(favs[i].name, item.title, sizeof favs[i].name);
      strlcpy(favs[i].uri, item.uri, sizeof favs[i].uri);
      saveFav(i);
      char buf[48];
      snprintf(buf, sizeof buf, "Pinned to favourites (%d/4)", favCount());
      showToast(buf);
      return;
    }
  }
  showToast("Favourites full - long-press one to unpin");
}

static void libraryTap(int x, int y, bool longPress) {
  if (y < ui::LIST_Y) {
    if (x < 44) {
      if (view == View::Tracks) switchView(View::Playlists);
      else openHome();
    } else if (view == View::Playlists || view == View::Liked) {
      View v = x < 144 ? View::Playlists : View::Liked;
      if (v != view) switchView(v);
    } else if (view == View::Tracks && x >= 166 && x < 202) {
      playRequest(BrowseKind::PlaylistTracks, tracksUri, nullptr, 0, true, true, -1);
      afterStartPlayback();
    } else if (view == View::Tracks && x >= 202) {
      playRequest(BrowseKind::PlaylistTracks, tracksUri, nullptr, 0, true, false, -1);
      afterStartPlayback();
    }
    return;
  }
  if (y >= ui::FOOTER_Y) {
    if (x < 80) pageBy(-1);
    else if (x >= 160) pageBy(+1);
    return;
  }
  int idx = listTop + (y - ui::LIST_Y) / ui::ROW_H;
  ListItem item;
  int local = -1;
  {
    StateLock lock;
    if (browseMatchesView() && idx >= g_browse.offset && idx < g_browse.offset + g_browse.count) {
      local = idx - g_browse.offset;
      item = g_browse.items[local];
    }
  }
  if (local < 0) return;
  switch (view) {
    case View::Playlists:
      if (longPress) {
        pinFavourite(item);
        return;
      }
      playlistsTop = listTop;
      strlcpy(tracksTitle, item.title, sizeof tracksTitle);
      strlcpy(tracksId, item.id, sizeof tracksId);
      strlcpy(tracksUri, item.uri, sizeof tracksUri);
      view = View::Tracks;
      listTop = 0;
      requestChunk(0);
      drawLibrary(true);
      break;
    case View::Devices:
      if (!item.uri[0]) return;
      {
        StateLock lock;
        strlcpy(g_transferId, item.id, sizeof g_transferId);
      }
      sendAction(ActionType::Transfer);
      afterStartPlayback();
      break;
    default:  // Tracks / Liked
      if (!item.uri[0]) return;
      playRequest(view == View::Liked ? BrowseKind::Liked : BrowseKind::PlaylistTracks, tracksUri, item.uri, local,
                  false, false, -1);
      afterStartPlayback();
  }
}

// ================================================================ favourites page

static void openFavs() {
  screen = Screen::Favs;
  const char* names[4];
  for (int i = 0; i < 4; ++i) names[i] = favs[i].name;
  ui::favouritesPage(names);
}

static void favsTap(int x, int y, bool longPress) {
  if (y < 36) {
    if (x < 44) openHome();
    return;
  }
  if (y < ui::FAVP_Y0 || y >= ui::FAVP_Y0 + 2 * ui::FAVP_H + ui::FAVP_GAP) return;
  int i = (y - ui::FAVP_Y0) / (ui::FAVP_H + ui::FAVP_GAP) * 2 + (x >= 120 ? 1 : 0);
  if (i < 0 || i > 3) return;
  if (!favs[i].uri[0]) {
    openLibrary();
  } else if (longPress) {
    char buf[96];
    snprintf(buf, sizeof buf, "Unpinned %s", favs[i].name);
    favs[i].name[0] = favs[i].uri[0] = 0;
    saveFav(i);
    if (alarmFav == i) {
      alarmFav = -1;
      saveAlarm();
    }
    if (focusFav == i) {
      focusFav = -1;
      prefs.putChar("ff", -1);
    }
    openFavs();
    showToast(buf);
  } else {
    playFavourite(i);
    afterStartPlayback();
  }
}

// ================================================================ weather page

static void drawWeatherPage() {
  Weather w;
  {
    StateLock lock;
    w = g_weather;
    weatherShownVersion = g_weather.version;
  }
  uint32_t age = w.valid ? (millis() - w.updatedAt) / 60000 : 0;
  ui::weatherPage(w, age);
}

static void openWeather() {
  screen = Screen::Weather;
  bool stale;
  {
    StateLock lock;
    stale = !g_weather.valid || millis() - g_weather.updatedAt > 10UL * 60 * 1000;
  }
  if (stale) sendAction(ActionType::FetchWeather);
  drawWeatherPage();
}

// ================================================================ sleep page

static void startSleepTimer(uint32_t minutes) {
  sleepEndAt = minutes ? millis() + minutes * 60000UL : 0;
  sleepFadeStep = 0;
  sleepOrigVolume = -1;
}

static void openSleep() {
  screen = Screen::Sleep;
  char line[32];
  if (sleepEndAt) snprintf(line, sizeof line, "Pausing in %lu min", (unsigned long)((sleepEndAt - millis() + 59999) / 60000));
  else strlcpy(line, "Off", sizeof line);
  ui::sleepPage(line);
}

static void sleepTap(int x, int y) {
  if (y < 36) {
    if (x < 44) openHome();
    return;
  }
  static const uint32_t mins[6] = {15, 30, 45, 60, 90, 0};
  for (int i = 0; i < 6; ++i) {
    int bx = ui::SLEEP_BTN_X[i % 3], by = ui::SLEEP_BTN_Y[i / 3];
    if (x >= bx && x < bx + ui::SLEEP_BTN_W && y >= by && y < by + ui::SLEEP_BTN_H) {
      startSleepTimer(mins[i]);
      openSleep();
      return;
    }
  }
}

// ================================================================ settings page

static void openSettings() {
  screen = Screen::Settings;
  static const char* viewNames[3] = {"Cover flow", "Vinyl", "Lyrics"};
  static const char* repeatNames[3] = {"Off", "All", "One"};
  static const char* brightNames[3] = {AUTO_BRIGHTNESS ? "Auto" : "High", "Medium", "Low"};
  static char wifi[40], dev[48];
  strlcpy(wifi, WiFi.status() == WL_CONNECTED ? WiFi.SSID().c_str() : "Not connected", sizeof wifi);
  strlcpy(dev, shown.device[0] ? shown.device : "Choose >", sizeof dev);
  const char* labels[ui::SET_ROWS] = {"Art view", "Brightness", "Shuffle", "Repeat", "Play on", "Wi-Fi", "Firmware"};
  const char* values[ui::SET_ROWS] = {viewNames[(int)artView], brightNames[brightMode % 3],
                                      shown.shuffle ? "On" : "Off", repeatNames[shown.repeat % 3],
                                      dev, wifi, "Update via Wi-Fi >"};
  ui::settingsPage(labels, values);
}

static void settingsTap(int x, int y) {
  if (y < 36) {
    if (x < 44) openHome();
    return;
  }
  int row = (y - ui::SET_ROW_Y0) / ui::SET_ROW_H;
  if (y < ui::SET_ROW_Y0 || row >= ui::SET_ROWS) return;
  char buf[64];
  switch (row) {
    case 0:
      artView = (ui::ArtView)(((int)artView + 1) % 3);
      prefs.putUChar("view", (uint8_t)artView);
      labelStale = true;
      break;
    case 1:
      brightMode = (brightMode + 1) % 3;
      prefs.putUChar("bm", brightMode);
      break;
    case 2:
      if (!active()) { showToast("Start some music first"); return; }
      shown.shuffle = !shown.shuffle;
      sendAction(ActionType::Shuffle, shown.shuffle);
      break;
    case 3:
      if (!active()) { showToast("Start some music first"); return; }
      shown.repeat = (shown.repeat + 1) % 3;
      sendAction(ActionType::Repeat, shown.repeat);
      break;
    case 4:
      openDevices();
      return;
    case 5:
      snprintf(buf, sizeof buf, "Manage Wi-Fi at http://%s/wifi", g_ipAddress);
      showToast(buf);
      return;
    case 6:
      snprintf(buf, sizeof buf, "Open http://%s/update", g_ipAddress);
      showToast(buf);
      return;
  }
  openSettings();
}

// ================================================================ alarm

static const char* daysName(int d) { return d == 1 ? "Weekdays" : d == 2 ? "Weekends" : "Every day"; }

static const char* alarmMusicName() {
  if (alarmFav >= 0 && alarmFav < 4 && favs[alarmFav].uri[0]) return favs[alarmFav].name;
  return "Chime only";
}

static void openAlarm() {
  screen = Screen::Alarm;
  ui::alarmScreen(alarmHour, alarmMinute, alarmOn, daysName(alarmDays), alarmMusicName());
}

static void alarmTap(int x, int y) {
  if (y < 36) {
    if (x < 44) openHome();
    return;
  }
  if (y >= ui::AL_BTN_Y && y < ui::AL_BTN_Y + ui::AL_BTN_H) {
    int b = constrain((x - 8) / 57, 0, 3);
    if (b == 0) alarmHour = (alarmHour + 23) % 24;
    if (b == 1) alarmHour = (alarmHour + 1) % 24;
    if (b == 2) alarmMinute = (alarmMinute + 55) % 60;
    if (b == 3) alarmMinute = (alarmMinute + 5) % 60;
    alarmOn = true;
  } else if (y >= ui::AL_ROW_Y[0] && y < ui::AL_ROW_Y[0] + ui::AL_ROW_H) {
    alarmOn = !alarmOn;
    snoozeUntil = 0;
  } else if (y >= ui::AL_ROW_Y[1] && y < ui::AL_ROW_Y[1] + ui::AL_ROW_H) {
    alarmDays = (alarmDays + 1) % 3;
  } else if (y >= ui::AL_ROW_Y[2] && y < ui::AL_ROW_Y[2] + ui::AL_ROW_H) {
    int start = alarmFav;
    do {
      alarmFav = alarmFav >= 3 ? -1 : alarmFav + 1;
    } while (alarmFav >= 0 && !favs[alarmFav].uri[0] && alarmFav != start);
    if (alarmFav >= 0 && !favs[alarmFav].uri[0]) alarmFav = -1;
    if (alarmFav < 0 && favCount() == 0) showToast("Pin a playlist first (long-press in Library)");
  } else {
    return;
  }
  saveAlarm();
  openAlarm();
}

static bool alarmDueNow(const struct tm& t) {
  if (!alarmOn || t.tm_hour != alarmHour || t.tm_min != alarmMinute) return false;
  bool weekday = t.tm_wday >= 1 && t.tm_wday <= 5;
  return alarmDays == 0 || (alarmDays == 1 && weekday) || (alarmDays == 2 && !weekday);
}

static void startRing() {
  ringing = true;
  snoozeUntil = 0;
  ringStartedAt = millis();
  rampVolume = ALARM_START_VOLUME;
  nextRampAt = millis() + 15000;
  lastActivity = millis();
  screen = Screen::Ring;
  char hm[16];
  struct tm t;
  if (localNow(t)) fmtClock(t.tm_hour, t.tm_min, hm, sizeof hm, false);
  else strlcpy(hm, "--:--", sizeof hm);
  char line[96];
  if (alarmFav >= 0 && favs[alarmFav].uri[0]) {
    snprintf(line, sizeof line, "Playing %s", favs[alarmFav].name);
    playFavourite(alarmFav, ALARM_START_VOLUME);
  } else {
    strlcpy(line, "Pin a playlist and choose it under Alarm > Music to wake up to music.", sizeof line);
  }
  ui::ringScreen(hm, line);
  cue(2);
}

static void stopRing(bool snooze) {
  ringing = false;
  cueStop();
  if (snooze) {
    snoozeUntil = millis() + ALARM_SNOOZE_MIN * 60000UL;
    sendAction(ActionType::Pause);
  }
  openHome();
}

static void ringTap(int x, int y) {
  if (y >= ui::RING_BTN_Y && y < ui::RING_BTN_Y + ui::RING_BTN_H) stopRing(x < ui::W / 2);
}

static void alarmTick() {
  struct tm t;
  if (localNow(t)) {
    int minuteOfDay = t.tm_hour * 60 + t.tm_min;
    if (minuteOfDay != lastAlarmMinute) {
      lastAlarmMinute = minuteOfDay;
      if (!ringing && alarmDueNow(t)) startRing();
    }
  }
  if (snoozeUntil && (int32_t)(millis() - snoozeUntil) >= 0) {
    snoozeUntil = 0;
    startRing();
  }
  if (ringing) {
    lastActivity = millis();
    if (alarmFav >= 0 && rampVolume < ALARM_MAX_VOLUME && (int32_t)(millis() - nextRampAt) >= 0) {
      rampVolume = min(rampVolume + 5, ALARM_MAX_VOLUME);
      sendAction(ActionType::SetVolume, rampVolume);
      nextRampAt = millis() + 15000;
    }
    if (millis() - ringStartedAt > ALARM_RING_MAX_MIN * 60000UL) stopRing(false);
  }
}

// ================================================================ focus timer

static const char* focusMusicName() {
  if (focusFav >= 0 && focusFav < 4 && favs[focusFav].uri[0]) return favs[focusFav].name;
  return "Keep current";
}

static uint32_t focusTotalMs() {
  return (focusPhase == FocusPhase::Break ? BREAK_MINUTES : FOCUS_MINUTES) * 60000UL;
}

static void drawFocus() {
  const char* phase = focusPhase == FocusPhase::Focus ? "Focus" : focusPhase == FocusPhase::Break ? "Break" : "Ready";
  ui::focusUpdate(focusRemainMs / 1000, focusTotalMs() / 1000, phase, focusRunning, focusSessions);
}

static void openFocus() {
  screen = Screen::Focus;
  loadFocusSessions();
  ui::focusScreen(focusMusicName());
  drawFocus();
}

static void focusStartStop() {
  if (focusPhase == FocusPhase::Idle) {
    focusPhase = FocusPhase::Focus;
    focusRemainMs = FOCUS_MINUTES * 60000UL;
    focusRunning = true;
    if (focusFav >= 0 && favs[focusFav].uri[0]) playFavourite(focusFav);
    else if (active() && !shown.isPlaying) sendAction(ActionType::Play);
  } else {
    focusRunning = !focusRunning;
  }
  focusLastTick = millis();
}

static void focusReset() {
  focusPhase = FocusPhase::Idle;
  focusRunning = false;
  focusRemainMs = FOCUS_MINUTES * 60000UL;
}

static void focusTap(int x, int y) {
  if (y < 36) {
    if (x < 44) openHome();
    return;
  }
  if (y >= ui::FO_BTN_Y && y < ui::FO_BTN_Y + ui::FO_BTN_H) {
    if (x < ui::W / 2) focusStartStop();
    else focusReset();
    drawFocus();
  } else if (y >= ui::FO_MUSIC_Y) {
    int start = focusFav;
    do {
      focusFav = focusFav >= 3 ? -1 : focusFav + 1;
    } while (focusFav >= 0 && !favs[focusFav].uri[0] && focusFav != start);
    if (focusFav >= 0 && !favs[focusFav].uri[0]) focusFav = -1;
    prefs.putChar("ff", focusFav);
    openFocus();
  }
}

static void focusTick() {
  static uint32_t lastDraw = 0;
  uint32_t now = millis();
  if (focusRunning) {
    uint32_t dt = now - focusLastTick;
    focusLastTick = now;
    focusRemainMs = dt >= focusRemainMs ? 0 : focusRemainMs - dt;
    if (focusRemainMs == 0) {
      if (focusPhase == FocusPhase::Focus) {
        addFocusSession();
        focusPhase = FocusPhase::Break;
        focusRemainMs = BREAK_MINUTES * 60000UL;
        if (shown.isPlaying) sendAction(ActionType::Pause);
        lastActivity = now;
        cue(1);
        showToast("Break time - stretch, look away");
      } else {
        focusReset();
        lastActivity = now;
        cue(1);
        showToast("Break over - tap Start for the next one");
      }
    }
  } else {
    focusLastTick = now;
  }
  if (screen == Screen::Focus && now - lastDraw >= 1000) {
    lastDraw = now;
    drawFocus();
  }
}

// ================================================================ sleep timer

static void sleepTick() {
  if (!sleepEndAt) return;
  int32_t left = (int32_t)(sleepEndAt - millis());
  if (left > 20000) return;
  if (sleepOrigVolume < 0) sleepOrigVolume = shown.volume;
  if (shown.supportsVolume && sleepOrigVolume > 0) {
    if (left <= 20000 && sleepFadeStep == 0) {
      sendAction(ActionType::SetVolume, sleepOrigVolume * 6 / 10);
      sleepFadeStep = 1;
    } else if (left <= 10000 && sleepFadeStep == 1) {
      sendAction(ActionType::SetVolume, sleepOrigVolume * 3 / 10);
      sleepFadeStep = 2;
    }
  }
  if (left <= 0) {
    sendAction(ActionType::Pause);
    if (sleepOrigVolume > 0) sendAction(ActionType::SetVolume, sleepOrigVolume);
    sleepEndAt = 0;
    showToast("Sleep timer - paused");
  }
}

// ================================================================ redraw helpers

static void redrawPage() {
  switch (screen) {
    case Screen::Library: drawLibrary(false); break;
    case Screen::Favs: openFavs(); break;
    case Screen::Weather: drawWeatherPage(); break;
    case Screen::Alarm: openAlarm(); break;
    case Screen::Focus: openFocus(); break;
    case Screen::Sleep: openSleep(); break;
    case Screen::Settings: openSettings(); break;
    case Screen::Home: drawHomeBanner(); break;
    case Screen::Message: ui::bottomNote(""); break;
    default: break;
  }
}

// ================================================================ touch

enum class Swipe { Left, Right, Up, Down };

static void mapTouch(int rx, int ry, int& x, int& y) {
  x = rx;
  y = ry;
#if TOUCH_SWAP_XY
  int t = x; x = y; y = t;
#endif
#if TOUCH_INVERT_X
  x = ui::W - 1 - x;
#endif
#if TOUCH_INVERT_Y
  y = ui::H - 1 - y;
#endif
  x = constrain(x, 0, ui::W - 1);
  y = constrain(y, 0, ui::H - 1);
}

static void changeVolume(int delta) {
  if (!shown.supportsVolume || shown.volume < 0) {
    showToast("Volume not controllable here");
    return;
  }
  int v = constrain(shown.volume + delta, 0, 100);
  shown.volume = v;
  optimisticUntil = millis() + 2500;
  char buf[24];
  snprintf(buf, sizeof buf, "Volume %d%%", v);
  showToast(buf);
  sendAction(ActionType::SetVolume, v);
}

static void togglePlay() {
  uint32_t p = currentProgress();
  shown.isPlaying = !shown.isPlaying;
  shown.progressMs = p;
  shown.fetchedAt = millis();
  optimisticUntil = millis() + 2500;
  if (screen == Screen::Player) {
    ui::controls(shown.isPlaying);
    if (artView == ui::ArtView::Vinyl) {
      ui::vinylBase(shown.isPlaying);
      ui::vinylSpin((int)spinAngle);
    }
  }
  sendAction(shown.isPlaying ? ActionType::Play : ActionType::Pause);
}

static void cycleArtView() {
  artView = (ui::ArtView)(((int)artView + 1) % 3);
  prefs.putUChar("view", (uint8_t)artView);
  labelStale = true;
  lyricsShownLine = -100;
  drawArtRegion();
}

static uint32_t seekPosFor(int x) {
  int rel = constrain(x - ui::SEEK_X0, 0, ui::SEEK_W);
  return (uint64_t)rel * shown.durationMs / ui::SEEK_W;
}

static bool inSeekBand(int y) { return y >= ui::SEEK_Y0 && y < ui::SEEK_Y1; }

static void playerTap(int x, int y) {
  if (y < ui::STATUS_H + 2 && x < ui::MENU_W) {
    openHome();
  } else if (y < ui::STATUS_H + 2 && x < 180) {
    openDevices();  // tapped the "On <device>" text
  } else if (y >= ui::CTRL_Y + 2) {
    int b = 0;
    while (b < 4 && x >= ui::ZONE_X[b + 1]) ++b;
    switch (b) {
      case ui::BTN_VOLDN: flash(b); changeVolume(-10); break;
      case ui::BTN_PREV:  flash(b); skipTrack(false); break;
      case ui::BTN_PLAY:  togglePlay(); break;
      case ui::BTN_NEXT:  flash(b); skipTrack(true); break;
      case ui::BTN_VOLUP: flash(b); changeVolume(+10); break;
    }
  } else if (x >= ui::HEART_X0 && y >= ui::HEART_Y0 && y < ui::HEART_Y1 && shown.hasItem && shown.likedKnown) {
    shown.liked = !shown.liked;
    optimisticUntil = millis() + 2500;
    ui::heart(true, shown.liked, true, artView == ui::ArtView::CoverFlow);
    sendAction(shown.liked ? ActionType::Like : ActionType::Unlike);
    showToast(shown.liked ? "Added to Liked Songs" : "Removed from Liked Songs");
  } else if (artView == ui::ArtView::CoverFlow && y >= ui::SIDE_Y && y < ui::SIDE_Y + ui::SIDE_H && x < ui::CARD_X) {
    flash(ui::BTN_PREV);
    skipTrack(false);
  } else if (artView == ui::ArtView::CoverFlow && y >= ui::SIDE_Y && y < ui::SIDE_Y + ui::SIDE_H &&
             x >= ui::CARD_X + ui::CARD_W) {
    flash(ui::BTN_NEXT);
    skipTrack(true);
  } else if (y >= ui::AREA_Y0 && y < ui::BAND_Y) {
    cycleArtView();
  }
}

static void onTap(int x, int y, bool longPress) {
  switch (screen) {
    case Screen::Home: homeTap(x, y); break;
    case Screen::Player: playerTap(x, y); break;
    case Screen::Library: libraryTap(x, y, longPress); break;
    case Screen::Favs: favsTap(x, y, longPress); break;
    case Screen::Weather:
      if (y < 36 && x < 44) openHome();
      else sendAction(ActionType::FetchWeather);  // tap anywhere to refresh
      break;
    case Screen::Alarm: alarmTap(x, y); break;
    case Screen::Focus: focusTap(x, y); break;
    case Screen::Sleep: sleepTap(x, y); break;
    case Screen::Settings: settingsTap(x, y); break;
    case Screen::Ring: ringTap(x, y); break;
    default: break;
  }
}

static void onSwipe(Swipe s) {
  if (screen == Screen::Player) {
    if (s == Swipe::Left) { flash(ui::BTN_NEXT); skipTrack(true); }
    else if (s == Swipe::Right) { flash(ui::BTN_PREV); skipTrack(false); }
    else if (s == Swipe::Up) openLibrary();
    else if (s == Swipe::Down) openHome();
  } else if (screen == Screen::Library) {
    if (s == Swipe::Up) pageBy(+1);
    else if (s == Swipe::Down) pageBy(-1);
    else if (s == Swipe::Right) {
      if (view == View::Tracks) switchView(View::Playlists);
      else openHome();
    }
  } else if (screen == Screen::Home) {
    if (s == Swipe::Left && active()) openPlayer();
    else if (s == Swipe::Up) openLibrary();
  } else if (isPage() && s == Swipe::Right) {
    openHome();
  }
}

// Gestures are recognised on release: short travel = tap, long travel = swipe, held = long press.
// Exception: a touch that starts on the player's seek bar drags the position live.
static void onRelease(int x0, int y0, int x1, int y1, uint32_t heldMs) {
  static uint32_t lastWakeTap = 0;
  uint32_t now = millis();
  int dx = x1 - x0, dy = y1 - y0;
#if TOUCH_DEBUG
  Serial.printf("[touch] down=(%d,%d) up=(%d,%d) %lums\n", x0, y0, x1, y1, (unsigned long)heldMs);
#endif
  if (scrubbing) {
    scrubbing = false;
    shown.progressMs = scrubPos;
    shown.fetchedAt = now;
    optimisticUntil = now + 1500;
    ui::progress(scrubPos, shown.durationMs, false, false);
    sendAction(ActionType::Seek, (int)scrubPos);
    lastActivity = lastTouchAt = now;
    return;
  }
  if (dimState == Dim::Off) {
#if DOUBLE_TAP_WAKE
    if (lastWakeTap && now - lastWakeTap < DOUBLE_TAP_MS) {
      lastWakeTap = 0;
      lastActivity = now;
    } else {
      lastWakeTap = now;
    }
#else
    lastActivity = now;
#endif
    return;
  }
  lastActivity = now;
  lastTouchAt = now;
  if (dimState == Dim::Dimmed) return;  // this tap just wakes the screen

  if (abs(dx) >= SWIPE_MIN_PX && abs(dx) > abs(dy)) onSwipe(dx < 0 ? Swipe::Left : Swipe::Right);
  else if (abs(dy) >= SWIPE_MIN_PX) onSwipe(dy < 0 ? Swipe::Up : Swipe::Down);
  else onTap(x0, y0, heldMs >= 600);
}

static void handleTouch() {
  static bool wasDown = false;
  static int x0, y0, x1, y1;
  static uint32_t downAt = 0;
  touch.read();
  bool down = touch.isTouched && touch.touches > 0;
  if (down) {
    int x, y;
    mapTouch(touch.points[0].x, touch.points[0].y, x, y);
    if (!wasDown) {
      x0 = x;
      y0 = y;
      downAt = millis();
      // Start dragging the seek bar right away (screen must be fully awake)
      if (screen == Screen::Player && dimState == Dim::Awake && inSeekBand(y) && shown.durationMs) {
        scrubbing = true;
        scrubPos = seekPosFor(x);
        ui::progress(scrubPos, shown.durationMs, false, true);
      }
    } else if (scrubbing) {
      uint32_t p = seekPosFor(x);
      if (p / 1000 != scrubPos / 1000) {
        scrubPos = p;
        ui::progress(scrubPos, shown.durationMs, false, true);
      }
    }
    x1 = x;
    y1 = y;
  } else if (wasDown) {
    onRelease(x0, y0, x1, y1, millis() - downAt);
  }
  wasDown = down;
}

// ================================================================ backlight

static uint8_t baseBrightness() {
  uint8_t level = BACKLIGHT_FULL;
  if (brightMode == 1) level = 140;
  else if (brightMode == 2) level = 50;
  else if (AUTO_BRIGHTNESS && ldrSmooth >= 0) {
    float f = (ldrSmooth - LDR_BRIGHT) / (float)(LDR_DARK - LDR_BRIGHT);  // 0 bright .. 1 dark
    f = constrain(f, 0.0f, 1.0f);
    level = (uint8_t)(BACKLIGHT_FULL - f * (BACKLIGHT_FULL - 20));
  }
  struct tm t;
  if (localNow(t)) {
    bool night = NIGHT_START_HOUR > NIGHT_END_HOUR
                     ? (t.tm_hour >= NIGHT_START_HOUR || t.tm_hour < NIGHT_END_HOUR)
                     : (t.tm_hour >= NIGHT_START_HOUR && t.tm_hour < NIGHT_END_HOUR);
    if (night && level > NIGHT_MAX_LEVEL) level = NIGHT_MAX_LEVEL;
  }
  return level;
}

static void updateBacklight() {
  static uint32_t lastLdr = 0;
  uint32_t now = millis();
  if (AUTO_BRIGHTNESS && now - lastLdr > 500) {
    lastLdr = now;
    int raw = analogRead(LDR_PIN);
    ldrSmooth = ldrSmooth < 0 ? raw : ldrSmooth * 0.9f + raw * 0.1f;
#if LDR_DEBUG
    static uint32_t lastPrint = 0;
    if (now - lastPrint > 3000) {
      lastPrint = now;
      Serial.printf("[ldr] raw=%d smooth=%.0f\n", raw, ldrSmooth);
    }
#endif
  }
  bool keepAwake = ringing || screen == Screen::Ota || screen == Screen::Pair ||
                   (screen == Screen::Player && shown.isPlaying) ||
                   (screen == Screen::Message &&
                    (shown.status == AppStatus::NeedAuth || shown.status == AppStatus::WifiSetup));
  if (keepAwake) lastActivity = now;
  uint32_t idle = now - lastActivity;
  Dim want = idle > OFF_AFTER_MS ? Dim::Off : idle > DIM_AFTER_MS ? Dim::Dimmed : Dim::Awake;
  if (want == Dim::Off && screen == Screen::Home) want = Dim::Dimmed;  // home stays dim like a desk clock
  dimState = want;
  uint8_t base = baseBrightness();
  uint8_t level = want == Dim::Off ? 0 : want == Dim::Dimmed ? min<uint8_t>(BACKLIGHT_DIM, base) : base;
  if (abs((int)level - (int)blLevel) > 3 || (level == 0) != (blLevel == 0)) {
    blLevel = level;
    ui::backlight(level);
  }
  g_screenAsleep = (dimState == Dim::Off);
}

// ================================================================ Arduino

void setup() {
  Serial.begin(115200);
  pinMode(LED_R, OUTPUT);
  pinMode(LED_G, OUTPUT);
  pinMode(LED_B, OUTPUT);
  led(false, false, false);  // some boards light the RGB LED at boot
#if SPEAKER_CUES
  ledcSetup(SPK_CH, 2000, 8);
  ledcAttachPin(SPEAKER_PIN, SPK_CH);
  ledcWriteTone(SPK_CH, 0);
#endif
#if AUTO_BRIGHTNESS
  analogSetPinAttenuation(LDR_PIN, ADC_0db);
#endif

  g_stateMutex = xSemaphoreCreateMutex();
  g_actionQueue = xQueueCreate(12, sizeof(Action));
  loadSettings();

  ui::begin();
  ui::bootScreen();
  blLevel = BACKLIGHT_FULL;

  touch.begin();
  touch.setRotation(ROTATION_INVERTED);  // library's pass-through; mapping is done in mapTouch()

  lastActivity = millis();
  delay(1200);  // leave the colour check up for a moment
  net::start();
}

void loop() {
  // ---- firmware update in progress: show progress, nothing else
  int ota = g_otaProgress;
  if (ota >= 0) {
    screen = Screen::Ota;
    ui::otaScreen(ota);
    updateBacklight();
    delay(50);
    return;
  } else if (screen == Screen::Ota) {  // update failed / aborted
    openHome();
  }

  handleTouch();
  uint32_t now = millis();

  // ---- player state from the network task
  {
    PlayerState cur;
    bool changed = false;
    {
      StateLock lock;
      if (g_state.version != shownVersion) {
        cur = g_state;
        shownVersion = g_state.version;
        changed = true;
      }
    }
    if (changed && screen != Screen::Ring) applyState(cur);
  }

  // ---- album art: free the old cover on request, recolour on arrival
  bool artArrived = false;
  {
    StateLock lock;
    if (g_art.dropOld) {
      if (artData) free(artData);
      artData = nullptr;
      artLen = 0;
      g_art.dropOld = false;
    }
    if (g_art.ready) {
      if (artData) free(artData);
      artData = g_art.data;
      artLen = g_art.len;
      g_art.data = nullptr;
      g_art.len = 0;
      g_art.ready = false;
      artArrived = true;
    }
  }
  if (artArrived) {
    labelStale = true;
    bool recolour = false;
    if (artData) {
      uint16_t a = ui::accentFromJpeg(artData, artLen);
      int dr = abs(((a >> 11) & 31) - ((themeAccent >> 11) & 31)) * 8;
      int dg = abs(((a >> 5) & 63) - ((themeAccent >> 5) & 63)) * 4;
      int db = abs((a & 31) - (themeAccent & 31)) * 8;
      recolour = dr + dg + db > 48 || themeAccent == 0;
      if (recolour) {
        ui::setTheme(a);
        themeAccent = a;
      }
    }
    if (screen == Screen::Player) {
      if (recolour) drawPlayerFull();  // one full repaint with the new colours
      else if (artView == ui::ArtView::CoverFlow) drawCentre();  // just swap in the sharp cover
      else drawArtRegion();
    }
  }

  // ---- small covers changed (debounced: several updates arrive per track change)
  if (screen == Screen::Player || screen == Screen::Home) {
    uint32_t nbv;
    {
      StateLock lock;
      nbv = g_nb.version;
    }
    if (nbv != nbShownVersion) {
      if (!nbDirtyAt) nbDirtyAt = now;
      if (now - nbDirtyAt > 250) {
        nbDirtyAt = 0;
        bool optimistic = optTrackUntil && (int32_t)(optTrackUntil - now) > 0;
        if (screen == Screen::Home) {
          if (!optimistic) drawHomeNowPlaying();
          else nbShownVersion = nbv;
        } else if (optimistic) {
          nbShownVersion = nbv;  // keep the instant-skip picture until Spotify confirms
        } else if (artView == ui::ArtView::CoverFlow) {
          drawSideCards();  // never touches the centre card
          bool curThumb;
          {
            StateLock lock;
            curThumb = g_nb.cur.data != nullptr;
          }
          if (!artData && curThumb && centreState != Centre::Thumb) drawCentre();  // small cover arrived
        } else {
          if (!artData) {
            labelStale = true;
            drawArtRegion();
          }
          nbShownVersion = nbv;
        }
      }
    } else {
      nbDirtyAt = 0;
    }
  }

  if (screen == Screen::Player) {
    if (artView == ui::ArtView::Lyrics) {
      if (shown.uri[0] && strcmp(lyricsRequestedFor, shown.uri) != 0) {
        strlcpy(lyricsRequestedFor, shown.uri, sizeof lyricsRequestedFor);
        sendAction(ActionType::FetchLyrics);
      }
      drawLyrics(false);
    }
    if (artView == ui::ArtView::Vinyl && shown.isPlaying && dimState != Dim::Off) {
      uint32_t dt = now - lastSpin;
      if (dt >= 33) {
        spinAngle = fmodf(spinAngle + dt * (VINYL_RPM * 360.0f / 60000.0f), 360.0f);
        ui::vinylSpin((int)spinAngle);
        lastSpin = now;
      }
    } else {
      lastSpin = now;
    }
    if (!scrubbing && now - lastProgressDraw >= 250) {
      ui::progress(currentProgress(), shown.durationMs);  // only redraws what changed
      lastProgressDraw = now;
    }
  }

  if (screen == Screen::Library) {
    uint32_t bv;
    {
      StateLock lock;
      bv = g_browse.version;
    }
    if (bv != browseShownVersion) drawLibrary(false);
  }

  // ---- weather updates (home widget / weather page)
  if (screen == Screen::Home || screen == Screen::Weather) {
    uint32_t wv;
    {
      StateLock lock;
      wv = g_weather.version;
    }
    if (wv != weatherShownVersion) {
      if (screen == Screen::Home) drawHomeWeather();
      else drawWeatherPage();
    }
  }

  // ---- pages time out back to Home
  if (isPage() && now - lastTouchAt > LIBRARY_TIMEOUT_MS && screen != Screen::Focus) openHome();

  // ---- once a minute
  int minute = -2;
  struct tm tmv;
  if (localNow(tmv)) minute = tmv.tm_hour * 60 + tmv.tm_min;
  if (minute != lastMinute) {
    lastMinute = minute;
    if (screen == Screen::Player) drawStatusLine();
    else if (screen == Screen::Home) {
      drawHomeTime();
      if (!toastUntil) drawHomeBanner();
    }
  }

  // ---- QR pairing screen: show / refresh when the QR or the note changes
  if (shown.status == AppStatus::NeedAuth) {
    bool ready;
    uint32_t v;
    {
      StateLock lock;
      ready = g_pair.ready;
      v = g_pair.version;
    }
    if (ready && (screen != Screen::Pair || v != pairShownVersion) && screen != Screen::Ota) drawPair();
  }

  // ---- Wi-Fi icon follows the signal
  {
    static int shownBars = -1;
    int bars = ui::wifiBars(g_wifiRssi);
    if (bars != shownBars && !toastUntil) {
      shownBars = bars;
      if (screen == Screen::Home) drawHomeBanner();
      else if (screen == Screen::Player) drawStatusLine();
    }
  }

  // ---- timers
  alarmTick();
  focusTick();
  sleepTick();
  cueTick();

  if (toastUntil && (int32_t)(now - toastUntil) >= 0) {
    toastUntil = 0;
    if (screen == Screen::Player) drawStatusLine();
    else redrawPage();
  }
  if (flashUntil && (int32_t)(now - flashUntil) >= 0) {
    flashUntil = 0;
    if (screen == Screen::Player) ui::controls(shown.isPlaying);
  }
  updateBacklight();
  delay(artView == ui::ArtView::Vinyl && shown.isPlaying && screen == Screen::Player ? 5 : 12);
}
