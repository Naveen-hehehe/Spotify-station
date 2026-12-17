#pragma once
// Shared state between the network task (core 0) and the UI loop (core 1).
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/queue.h>

enum class AppStatus : uint8_t {
  WifiConnecting,
  WifiSetup,  // our own setup hotspot is up
  ConfigError,
  NeedAuth,
  Loading,
  NoDevice,   // nothing playing -> clock / favourites screen
  Active,
  NetError,
};

struct PlayerState {
  AppStatus status = AppStatus::WifiConnecting;
  bool hasItem = false;
  bool isPlaying = false;
  bool liked = false;
  bool likedKnown = false;
  bool supportsVolume = true;
  bool shuffle = false;
  uint8_t repeat = 0;  // 0 off, 1 context, 2 track
  int volume = -1;
  uint32_t progressMs = 0;
  uint32_t durationMs = 0;
  uint32_t fetchedAt = 0;  // millis() when progressMs was sampled
  char title[96] = "";
  char artist[96] = "";
  char album[64] = "";
  char device[48] = "";
  char uri[64] = "";
  char artUrl[160] = "";    // ~300 px cover
  char thumbUrl[160] = "";  // 64 px cover
  char message[128] = "";   // detail text for non-Active screens
  char toast[64] = "";      // short notification
  uint32_t toastId = 0;
  uint32_t version = 0;     // bumped on every change
};

// Big album art handed from the network task to the UI (UI takes ownership).
struct ArtBuffer {
  uint8_t* data = nullptr;
  size_t len = 0;
  bool ready = false;    // true = new art (data may be null = "no art")
  bool dropOld = false;  // net asks the UI to free the old cover before downloading
};

// Small (64 px) covers for the cover-flow side cards. Owned by the network
// task; the UI only reads them while holding the state lock.
struct Thumb {
  uint8_t* data = nullptr;
  size_t len = 0;
  char title[64] = "";
  char artist[48] = "";
  char uri[64] = "";
  uint32_t durationMs = 0;
};
struct Neighbours {
  Thumb prev, cur, next;
  uint32_t version = 0;
};

// Synced lyrics (LRC) for the current track
constexpr int LYRIC_MAX_LINES = 160;
constexpr int LYRIC_TEXT_BYTES = 6144;
struct Lyrics {
  char uri[64] = "";
  bool loading = false;
  bool found = false;
  bool instrumental = false;
  uint16_t count = 0;
  uint32_t timeMs[LYRIC_MAX_LINES];
  uint16_t offset[LYRIC_MAX_LINES];  // into text
  char text[LYRIC_TEXT_BYTES];
  uint32_t version = 0;
};

struct Weather {
  bool valid = false;
  char city[32] = "";
  float tempC = 0, feelsC = 0, windKmh = 0;
  int humidity = 0;
  int code = 0;  // WMO weather code
  bool isDay = true;
  int dayCode[4] = {0, 0, 0, 0};
  float dayHi[4] = {0, 0, 0, 0}, dayLo[4] = {0, 0, 0, 0};
  uint32_t updatedAt = 0;  // millis()
  uint32_t version = 0;
};

enum class ActionType : uint8_t {
  Play, Pause, Next, Prev, SetVolume, Like, Unlike,
  BrowseLoad, PlayItem,
  Seek,        // value = position ms
  Shuffle,     // value = 0/1
  Repeat,      // value = 0 off, 1 context, 2 track
  Transfer,    // device id in g_transferId
  FetchLyrics,
  FetchWeather,
};
struct Action {
  ActionType type;
  int value;
};

// ---- Library browser / device list ----
struct ListItem {
  char title[64];
  char subtitle[48];
  char uri[64];
  char id[48];
};
constexpr int BROWSE_CHUNK = 30;  // items fetched per request (multiple of the 6 rows on screen)

enum class BrowseKind : uint8_t { Playlists, Liked, PlaylistTracks, Devices };

struct BrowseData {  // written by the network task
  BrowseKind kind = BrowseKind::Playlists;
  char playlistId[24] = "";
  int offset = 0;  // index of items[0] in the full list
  int count = 0;   // valid entries in items
  int total = 0;   // size of the full list
  bool loading = false;
  char error[96] = "";
  uint32_t fetchedAt = 0;
  uint32_t version = 0;
  ListItem items[BROWSE_CHUNK];
};

struct BrowseRequest {  // written by the UI, then ActionType::BrowseLoad
  BrowseKind kind = BrowseKind::Playlists;
  int offset = 0;
  char playlistId[24] = "";
  uint32_t seq = 0;
};

struct PlayRequest {  // written by the UI, then ActionType::PlayItem
  BrowseKind kind = BrowseKind::PlaylistTracks;
  char contextUri[64] = "";  // playlist URI
  char trackUri[64] = "";    // start at this track (if not fromStart)
  int index = 0;             // index into g_browse.items (Liked Songs)
  bool fromStart = false;
  bool shuffle = false;
  int volume = -1;           // set this volume right after starting (alarm)
};

// Cross-network pairing: QR text shown on the device while waiting for login.
struct PairInfo {
  bool ready = false;
  char qr[256] = "";
  char note[96] = "";
  uint32_t version = 0;
};

extern PairInfo g_pair;
extern volatile int g_wifiRssi;  // dBm, 0 = not connected
extern PlayerState g_state;
extern ArtBuffer g_art;
extern Neighbours g_nb;
extern Lyrics g_lyrics;
extern Weather g_weather;
extern BrowseData g_browse;
extern BrowseRequest g_browseReq;
extern PlayRequest g_playReq;
extern char g_transferId[48];

extern SemaphoreHandle_t g_stateMutex;
extern QueueHandle_t g_actionQueue;
extern char g_ipAddress[20];
extern volatile bool g_screenAsleep;
extern volatile int g_otaProgress;  // -1 = no firmware update running, else 0..100

struct StateLock {
  StateLock() { xSemaphoreTake(g_stateMutex, portMAX_DELAY); }
  ~StateLock() { xSemaphoreGive(g_stateMutex); }
};
