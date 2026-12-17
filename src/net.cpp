#include "net.h"

#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiMulti.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoOTA.h>
#include <Update.h>
#include <time.h>

#include "config.h"
#include "spotify.h"
#include "state.h"

using R = SpotifyClient::Result;

static SpotifyClient spotify;
static WebServer server(80);
static String portalNote;          // error shown on the setup page
static volatile bool pollNow = false;
static uint32_t followUpPollAt = 0;
static char lastArtUrl[160] = "";
static uint8_t failCount = 0;

// ------------------------------------------------------------ state helpers

static void setStatus(AppStatus st, const char* msg = "") {
  StateLock lock;
  if (g_state.status != st || strncmp(g_state.message, msg, sizeof(g_state.message) - 1) != 0) {
    g_state.status = st;
    strlcpy(g_state.message, msg, sizeof(g_state.message));
    g_state.version++;
  }
}

static void toast(const String& text) {
  StateLock lock;
  strlcpy(g_state.toast, text.c_str(), sizeof(g_state.toast));
  g_state.toastId++;
  g_state.version++;
}

static char artFailUrl[160] = "";
static uint8_t artFails = 0;
static uint32_t artRetryAt = 0;

// Ask the UI to free its copy of the previous cover (up to 300 ms) so two
// covers never sit in RAM at once.
static void releaseOldArt() {
  {
    StateLock lock;
    g_art.dropOld = true;
  }
  for (int i = 0; i < 30; ++i) {
    vTaskDelay(pdMS_TO_TICKS(10));
    StateLock lock;
    if (!g_art.dropOld) return;
  }
}

static void postArt(uint8_t* data, size_t len) {
  StateLock lock;
  if (g_art.data) free(g_art.data);
  g_art.data = data;
  g_art.len = len;
  g_art.ready = true;
}

// ------------------------------------------------------------ neighbours (cover-flow)

static Thumb hist[2];  // older history beyond g_nb.prev (net-owned)

static void freeThumb(Thumb& t) {
  if (t.data) free(t.data);
  t = Thumb();
}

// Track changed: move covers along. Going back (new == prev) pops history.
static void shiftNeighbours(const char* newUri) {
  StateLock lock;
  if (newUri[0] && strcmp(newUri, g_nb.prev.uri) == 0) {
    freeThumb(g_nb.next);
    g_nb.next = g_nb.cur;        // the track we left is now "up next"
    g_nb.cur = g_nb.prev;
    g_nb.prev = hist[0];
    hist[0] = hist[1];
    hist[1] = Thumb();
  } else {
    freeThumb(hist[1]);
    hist[1] = hist[0];
    hist[0] = g_nb.prev;
    g_nb.prev = g_nb.cur;
    g_nb.cur = Thumb();
    if (newUri[0] && strcmp(newUri, g_nb.next.uri) == 0) {
      g_nb.cur = g_nb.next;      // we already have its cover
      g_nb.next = Thumb();
    }
  }
  g_nb.version++;
}

static void fetchThumb(Thumb& dst, const char* url) {
  uint8_t* data = nullptr;
  size_t len = 0;
  if (url[0]) spotify.downloadImage(url, data, len);
  StateLock lock;
  if (dst.data) free(dst.data);
  dst.data = data;
  dst.len = len;
  g_nb.version++;
}

static void refreshNeighbours(const PlayerState& snap) {
  // Current track's small cover (becomes the "previous" card later)
  bool needCur;
  {
    StateLock lock;
    needCur = strcmp(g_nb.cur.uri, snap.uri) != 0 || !g_nb.cur.data;
    if (strcmp(g_nb.cur.uri, snap.uri) != 0) {
      if (g_nb.cur.data) free(g_nb.cur.data);
      g_nb.cur = Thumb();
      strlcpy(g_nb.cur.uri, snap.uri, sizeof g_nb.cur.uri);
    }
    strlcpy(g_nb.cur.title, snap.title, sizeof g_nb.cur.title);
    char a[48];
    copyAscii(a, sizeof a, snap.artist);
    strlcpy(g_nb.cur.artist, a, sizeof g_nb.cur.artist);
    g_nb.cur.durationMs = snap.durationMs;
  }
  if (needCur && snap.thumbUrl[0]) fetchThumb(g_nb.cur, snap.thumbUrl);

  // Up next
  char title[64], uri[64], thumb[160], artist[48];
  uint32_t dur = 0;
  R r = spotify.getQueueNext(title, sizeof title, uri, sizeof uri, thumb, sizeof thumb, artist, sizeof artist, &dur);
  bool needNext = false;
  {
    StateLock lock;
    if (r != R::Ok) {
      freeThumb(g_nb.next);
    } else if (strcmp(g_nb.next.uri, uri) != 0) {
      freeThumb(g_nb.next);
      strlcpy(g_nb.next.uri, uri, sizeof g_nb.next.uri);
      strlcpy(g_nb.next.title, title, sizeof g_nb.next.title);
      strlcpy(g_nb.next.artist, artist, sizeof g_nb.next.artist);
      g_nb.next.durationMs = dur;
      needNext = true;
    }
    g_nb.version++;
  }
  if (needNext) fetchThumb(g_nb.next, thumb);
}

// ------------------------------------------------------------ polling

static uint32_t pollOnce() {
  PlayerState snap;
  R r = spotify.getPlayer(snap);

  if (r == R::Ok) {
    failCount = 0;
    bool trackChanged;
    char oldUri[64];
    {
      StateLock lock;
      strlcpy(oldUri, g_state.uri, sizeof oldUri);
      trackChanged = strcmp(g_state.uri, snap.uri) != 0;
      g_state.status = AppStatus::Active;
      g_state.message[0] = 0;
      g_state.hasItem = snap.hasItem;
      g_state.isPlaying = snap.isPlaying;
      g_state.progressMs = snap.progressMs;
      g_state.durationMs = snap.durationMs;
      g_state.fetchedAt = millis();
      g_state.volume = snap.volume;
      g_state.supportsVolume = snap.supportsVolume;
      g_state.shuffle = snap.shuffle;
      g_state.repeat = snap.repeat;
      strlcpy(g_state.title, snap.title, sizeof g_state.title);
      strlcpy(g_state.artist, snap.artist, sizeof g_state.artist);
      strlcpy(g_state.album, snap.album, sizeof g_state.album);
      strlcpy(g_state.device, snap.device, sizeof g_state.device);
      strlcpy(g_state.uri, snap.uri, sizeof g_state.uri);
      strlcpy(g_state.artUrl, snap.artUrl, sizeof g_state.artUrl);
      strlcpy(g_state.thumbUrl, snap.thumbUrl, sizeof g_state.thumbUrl);
      if (trackChanged) {
        g_state.liked = false;
        g_state.likedKnown = false;
      }
      g_state.version++;
    }

    if (trackChanged && oldUri[0]) shiftNeighbours(snap.uri);

    if (strcmp(lastArtUrl, snap.artUrl) != 0 && (int32_t)(millis() - artRetryAt) >= 0) {  // same album -> keep art
      if (strcmp(artFailUrl, snap.artUrl) != 0) {
        strlcpy(artFailUrl, snap.artUrl, sizeof artFailUrl);
        artFails = 0;
      }
      releaseOldArt();  // make room: the UI frees the previous cover first
      uint8_t* data = nullptr;
      size_t len = 0;
      bool ok = !snap.artUrl[0] || spotify.downloadImage(snap.artUrl, data, len);
      if (ok || ++artFails >= 3) {
        // After 3 failures give up; the UI falls back to the small cover.
        strlcpy(lastArtUrl, snap.artUrl, sizeof lastArtUrl);
        postArt(data, len);
      } else {
        artRetryAt = millis() + 1500;
        postArt(nullptr, 0);  // show the small-cover fallback meanwhile
      }
    }

    if (trackChanged && snap.uri[0]) {
      bool liked = false;
      if (spotify.checkLiked(snap.uri, liked) == R::Ok) {
        StateLock lock;
        if (strcmp(g_state.uri, snap.uri) == 0) {
          g_state.liked = liked;
          g_state.likedKnown = true;
          g_state.version++;
        }
      }
    }
    if (snap.uri[0]) {
      bool stale;
      {
        StateLock lock;
        stale = trackChanged || strcmp(g_nb.cur.uri, snap.uri) != 0;
      }
      if (stale) refreshNeighbours(snap);
    }
    if (g_screenAsleep) return POLL_SLEEP_MS;
    return snap.isPlaying ? POLL_ACTIVE_MS : POLL_IDLE_MS;
  }

  if (r == R::NoContent) {  // no active Spotify device
    failCount = 0;
    setStatus(AppStatus::NoDevice);
    return g_screenAsleep ? POLL_SLEEP_MS : POLL_IDLE_MS;
  }
  if (r == R::AuthLost) {
    setStatus(AppStatus::NeedAuth, spotify.lastError().c_str());
    return 1000;
  }
  if (r == R::RateLimited) {
    toast("Spotify rate limit - slowing down");
    return max<uint32_t>(spotify.retryAfterMs(), 5000);
  }
  if (++failCount >= 3) setStatus(AppStatus::NetError, spotify.lastError().c_str());
  return min<uint32_t>(2000UL * failCount, 30000);
}

// ------------------------------------------------------------ lyrics (LRCLIB) and weather (Open-Meteo)

static WiFiClientSecure extTls;  // for non-Spotify hosts

// "Song (feat. X) - Remastered 2011" -> "Song"
static String cleanTitle(const char* t) {
  String s(t);
  int cut = s.length();
  const char* marks[] = {" (feat", " (with", " - ", " [", " (Remaster", " (From"};
  for (const char* m : marks) {
    int i = s.indexOf(m);
    if (i > 0 && i < cut) cut = i;
  }
  s = s.substring(0, cut);
  s.trim();
  return s;
}

static void fetchLyrics() {
  char uri[64], title[96], artist[96], album[64];
  uint32_t durMs;
  {
    StateLock lock;
    strlcpy(uri, g_state.uri, sizeof uri);
    strlcpy(title, g_state.title, sizeof title);
    strlcpy(album, g_state.album, sizeof album);
    // first artist only
    strlcpy(artist, g_state.artist, sizeof artist);
    char* comma = strchr(artist, ',');
    if (comma) *comma = 0;
    durMs = g_state.durationMs;
    if (!uri[0] || strcmp(g_lyrics.uri, uri) == 0) return;  // nothing playing / already have it
    strlcpy(g_lyrics.uri, uri, sizeof g_lyrics.uri);
    g_lyrics.loading = true;
    g_lyrics.found = false;
    g_lyrics.instrumental = false;
    g_lyrics.count = 0;
    g_lyrics.version++;
  }

  String url = "https://lrclib.net/api/get?artist_name=" + urlEncode(artist) +
               "&track_name=" + urlEncode(cleanTitle(title)) +
               "&album_name=" + urlEncode(album) + "&duration=" + String(durMs / 1000);
  HTTPClient http;
  extTls.setInsecure();
  bool ok = false, instrumental = false;
  JsonDocument doc;
  if (http.begin(extTls, url)) {
    http.useHTTP10(true);
    http.setTimeout(10000);
    http.setUserAgent("CYD-Spotify-Remote/1.0 (github.com)");
    int code = http.GET();
    if (code == 200) {
      JsonDocument filter;
      filter["syncedLyrics"] = true;
      filter["instrumental"] = true;
      ok = !deserializeJson(doc, http.getStream(), DeserializationOption::Filter(filter));
    }
    Serial.printf("[lyrics] %s -> %d\n", title, code);
    http.end();
  }

  StateLock lock;
  if (strcmp(g_lyrics.uri, uri) != 0) return;  // track changed meanwhile
  g_lyrics.loading = false;
  if (ok) {
    instrumental = doc["instrumental"] | false;
    const char* lrc = doc["syncedLyrics"] | "";
    // Parse "[mm:ss.xx] text" lines
    size_t used = 0;
    const char* p = lrc;
    while (*p && g_lyrics.count < LYRIC_MAX_LINES) {
      const char* eol = strchr(p, '\n');
      size_t n = eol ? (size_t)(eol - p) : strlen(p);
      int mm = 0, ss = 0, cs = 0, consumed = 0;
      uint32_t frac = 0;
      bool tagged = false;
      if (n > 3 && p[0] == '[') {
        if (sscanf(p, "[%d:%d.%d]%n", &mm, &ss, &cs, &consumed) == 3 && consumed > 0) {
          // fraction may be written with 2 (centiseconds) or 3 (milliseconds) digits
          const char* dot = strchr(p, '.');
          const char* close = strchr(p, ']');
          int digits = (dot && close && dot < close) ? (int)(close - dot - 1) : 2;
          frac = digits >= 3 ? cs : cs * 10;
          tagged = true;
        } else if (sscanf(p, "[%d:%d]%n", &mm, &ss, &consumed) == 2 && consumed > 0) {
          tagged = true;
        }
      }
      if (tagged && (size_t)consumed <= n) {
        char raw[200];
        size_t rl = min(n - consumed, sizeof(raw) - 1);
        memcpy(raw, p + consumed, rl);
        raw[rl] = 0;
        String line(raw);
        line.trim();
        char folded[120];
        copyAscii(folded, sizeof folded, line.length() ? line.c_str() : "~");
        size_t len = strlen(folded);
        if (used + len + 1 >= LYRIC_TEXT_BYTES) break;
        g_lyrics.timeMs[g_lyrics.count] = (uint32_t)(mm * 60 + ss) * 1000 + frac;
        g_lyrics.offset[g_lyrics.count] = used;
        memcpy(g_lyrics.text + used, folded, len + 1);
        used += len + 1;
        g_lyrics.count++;
      }
      if (!eol) break;
      p = eol + 1;
    }
    g_lyrics.found = g_lyrics.count > 0;
    g_lyrics.instrumental = instrumental;
  }
  g_lyrics.version++;
}

static uint32_t lastWeatherAt = 0;
static String geoLat = WEATHER_LAT, geoLon = WEATHER_LON, geoCity = "";

// No coordinates configured: estimate location from the public IP (ip-api.com, free, no key).
static bool ensureLocation() {
  if (geoLat.length() && geoLon.length()) return true;
  WiFiClient plain;
  HTTPClient http;
  if (!http.begin(plain, "http://ip-api.com/json/?fields=status,city,lat,lon")) return false;
  http.setTimeout(8000);
  int code = http.GET();
  bool ok = false;
  if (code == 200) {
    JsonDocument doc;
    if (!deserializeJson(doc, http.getString()) && strcmp(doc["status"] | "", "success") == 0) {
      geoLat = String(doc["lat"].as<float>(), 3);
      geoLon = String(doc["lon"].as<float>(), 3);
      geoCity = doc["city"] | "";
      ok = true;
    }
  }
  http.end();
  Serial.printf("[weather] location %s: %s,%s %s\n", ok ? "found" : "failed", geoLat.c_str(), geoLon.c_str(),
                geoCity.c_str());
  return ok;
}

static void fetchWeather() {
  lastWeatherAt = millis();
  if (!ensureLocation()) return;
  String url = "https://api.open-meteo.com/v1/forecast?latitude=" + geoLat + "&longitude=" + geoLon +
               "&current=temperature_2m,apparent_temperature,relative_humidity_2m,wind_speed_10m,weather_code,is_day"
               "&daily=weather_code,temperature_2m_max,temperature_2m_min&timezone=auto&forecast_days=4";
  HTTPClient http;
  extTls.setInsecure();
  if (!http.begin(extTls, url)) return;
  http.useHTTP10(true);
  http.setTimeout(10000);
  int code = http.GET();
  if (code == 200) {
    JsonDocument filter;
    filter["current"] = true;
    filter["daily"] = true;
    JsonDocument doc;
    if (!deserializeJson(doc, http.getStream(), DeserializationOption::Filter(filter))) {
      StateLock lock;
      JsonObject c = doc["current"];
      g_weather.valid = true;
      g_weather.tempC = c["temperature_2m"] | 0.0f;
      g_weather.feelsC = c["apparent_temperature"] | 0.0f;
      g_weather.humidity = c["relative_humidity_2m"] | 0;
      g_weather.windKmh = c["wind_speed_10m"] | 0.0f;
      g_weather.code = c["weather_code"] | 0;
      g_weather.isDay = (c["is_day"] | 1) != 0;
      for (int i = 0; i < 4; ++i) {
        g_weather.dayCode[i] = doc["daily"]["weather_code"][i] | 0;
        g_weather.dayHi[i] = doc["daily"]["temperature_2m_max"][i] | 0.0f;
        g_weather.dayLo[i] = doc["daily"]["temperature_2m_min"][i] | 0.0f;
      }
      char city[32];
      copyAscii(city, sizeof city, geoCity.c_str());
      strlcpy(g_weather.city, city, sizeof g_weather.city);
      g_weather.updatedAt = millis();
      g_weather.version++;
    }
  }
  Serial.printf("[weather] -> %d\n", code);
  http.end();
}

// ------------------------------------------------------------ library browser

static ListItem scratch[BROWSE_CHUNK];
static uint32_t servedBrowseSeq = 0;

static void loadBrowse() {
  BrowseRequest req;
  {
    StateLock lock;
    req = g_browseReq;
    if (req.seq == servedBrowseSeq) return;  // duplicate trigger
    g_browse.loading = true;
    g_browse.version++;
  }
  servedBrowseSeq = req.seq;
  int count = 0, total = 0;
  R r = spotify.getList(req.kind, req.playlistId, req.offset, scratch, BROWSE_CHUNK, count, total);

  StateLock lock;
  if (g_browseReq.seq != req.seq) return;  // user already asked for something else
  g_browse.loading = false;
  g_browse.kind = req.kind;
  strlcpy(g_browse.playlistId, req.playlistId, sizeof g_browse.playlistId);
  g_browse.offset = req.offset;
  g_browse.error[0] = 0;
  if (r == R::Ok) {
    g_browse.count = count;
    g_browse.total = total;
    memcpy(g_browse.items, scratch, sizeof(ListItem) * count);
    g_browse.fetchedAt = millis();
  } else {
    g_browse.count = 0;
    g_browse.total = 0;
    int code = spotify.lastHttpCode();
    if (code == 401 || code == 403)
      snprintf(g_browse.error, sizeof g_browse.error,
               "No access to playlists. Reconnect Spotify at http://%s (new permission).", g_ipAddress);
    else if (code == 404)
      strlcpy(g_browse.error, "This playlist isn't available.", sizeof g_browse.error);
    else
      strlcpy(g_browse.error, spotify.lastError().c_str(), sizeof g_browse.error);
  }
  g_browse.version++;
}

// Start playback; if no device is active, pick one from /me/player/devices.
// shuffleMode: -1 leave as is, 0 off, 1 on. Sets handled=true if it already showed a message.
static R playWithFallback(const String& body, int shuffleMode, bool& handled) {
  handled = false;
  String dev;
  for (int attempt = 0; attempt < 2; ++attempt) {
    String q = dev.length() ? String("device_id=") + dev : String();
    R r = R::Ok;
    if (shuffleMode >= 0) {
      String path = String("/me/player/shuffle?state=") + (shuffleMode ? "true" : "false");
      if (q.length()) path += "&" + q;
      r = spotify.command("PUT", path);
    }
    if (r == R::Ok || r == R::NoContent) {
      String path = "/me/player/play";
      if (q.length()) path += "?" + q;
      r = spotify.commandJson("PUT", path, body);
    }
    if (r == R::HttpError && spotify.lastHttpCode() == 404 && attempt == 0) {
      if (spotify.firstDeviceId(dev) != R::Ok || !dev.length()) {
        toast("Open Spotify on your phone first");
        handled = true;
        return r;
      }
      continue;  // retry on that device
    }
    return r;
  }
  return R::HttpError;
}

static void playItem() {
  PlayRequest req;
  JsonDocument b;
  {
    StateLock lock;
    req = g_playReq;
    if (req.kind == BrowseKind::Liked) {
      // Liked Songs can't be a playback context, so send the loaded songs as a list.
      JsonArray uris = b["uris"].to<JsonArray>();
      if (g_browse.kind == BrowseKind::Liked) {
        int start = req.fromStart ? 0 : req.index;
        for (int i = max(start, 0); i < g_browse.count && uris.size() < 50; ++i)
          if (g_browse.items[i].uri[0]) uris.add(String(g_browse.items[i].uri));
      }
    }
  }
  if (req.kind != BrowseKind::Liked) {
    b["context_uri"] = String(req.contextUri);
    if (!req.fromStart && req.trackUri[0]) b["offset"]["uri"] = String(req.trackUri);
  } else if (b["uris"].size() == 0) {
    toast("Nothing to play");
    return;
  }
  String body;
  serializeJson(b, body);

  bool handled;
  int shuffleMode = req.shuffle ? 1 : (req.fromStart ? 0 : -1);
  R r = playWithFallback(body, shuffleMode, handled);
  if (!handled && (r == R::Ok || r == R::NoContent) && req.volume >= 0) {
    delay(300);
    spotify.command("PUT", "/me/player/volume?volume_percent=" + String(req.volume));
  }
  if (handled || r == R::Ok || r == R::NoContent) return;
  if (r == R::AuthLost) {
    setStatus(AppStatus::NeedAuth, spotify.lastError().c_str());
    return;
  }
  int code = spotify.lastHttpCode();
  if (code == 403) toast("Spotify refused (Premium needed?)");
  else toast("Couldn't start playback (" + String(code) + ")");
}

static void doAction(const Action& a) {
  if (a.type == ActionType::BrowseLoad) {
    loadBrowse();
    return;
  }
  if (a.type == ActionType::PlayItem) {
    playItem();
    return;
  }
  if (a.type == ActionType::FetchLyrics) {
    fetchLyrics();
    return;
  }
  if (a.type == ActionType::FetchWeather) {
    fetchWeather();
    return;
  }
  if (a.type == ActionType::FetchWeather) {
    fetchWeather();
    return;
  }
  if (a.type == ActionType::Transfer) {
    char id[48];
    {
      StateLock lock;
      strlcpy(id, g_transferId, sizeof id);
    }
    JsonDocument b;
    b["device_ids"][0] = String(id);
    b["play"] = true;
    String body;
    serializeJson(b, body);
    R t = spotify.commandJson("PUT", "/me/player", body);
    if (t == R::Ok || t == R::NoContent) toast("Switching device...");
    else toast("Couldn't switch (" + String(spotify.lastHttpCode()) + ")");
    return;
  }
  char uri[64];
  {
    StateLock lock;
    strlcpy(uri, g_state.uri, sizeof uri);
  }
  R r = R::Ok;
  switch (a.type) {
    case ActionType::Play:  r = spotify.command("PUT", "/me/player/play"); break;
    case ActionType::Pause: r = spotify.command("PUT", "/me/player/pause"); break;
    case ActionType::Next:  r = spotify.command("POST", "/me/player/next"); break;
    case ActionType::Prev:  r = spotify.command("POST", "/me/player/previous"); break;
    case ActionType::SetVolume: {
      {
        StateLock lock;
        g_state.volume = a.value;
      }
      r = spotify.command("PUT", "/me/player/volume?volume_percent=" + String(a.value));
      break;
    }
    case ActionType::Like:
    case ActionType::Unlike: {
      if (!uri[0]) return;
      bool like = a.type == ActionType::Like;
      r = spotify.setLiked(uri, like);
      if (r == R::Ok || r == R::NoContent) {
        StateLock lock;
        if (strcmp(g_state.uri, uri) == 0) {
          g_state.liked = like;
          g_state.likedKnown = true;
          g_state.version++;
        }
      }
      break;
    }
    case ActionType::Seek:
      r = spotify.command("PUT", "/me/player/seek?position_ms=" + String(max(a.value, 0)));
      break;
    case ActionType::Shuffle:
      r = spotify.command("PUT", String("/me/player/shuffle?state=") + (a.value ? "true" : "false"));
      if (r == R::Ok || r == R::NoContent) {
        StateLock lock;
        g_state.shuffle = a.value;
        g_state.version++;
      }
      break;
    case ActionType::Repeat: {
      const char* st = a.value == 2 ? "track" : a.value == 1 ? "context" : "off";
      r = spotify.command("PUT", String("/me/player/repeat?state=") + st);
      if (r == R::Ok || r == R::NoContent) {
        StateLock lock;
        g_state.repeat = a.value;
        g_state.version++;
      }
      break;
    }
    default:
      break;
  }
  if (r == R::Ok || r == R::NoContent) return;
  if (r == R::AuthLost) {
    setStatus(AppStatus::NeedAuth, spotify.lastError().c_str());
    return;
  }
  int code = spotify.lastHttpCode();
  if (r == R::RateLimited) toast("Rate limited - try again");
  else if (code == 403) toast("Not allowed on this device");
  else if (code == 404) toast("No active Spotify device");
  else toast("Command failed (" + String(code) + ")");
}

// ------------------------------------------------------------ setup web page

static String htmlEscape(const String& s) {
  String o;
  for (size_t i = 0; i < s.length(); ++i) {
    char c = s[i];
    if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;";
    else if (c == '&') o += "&amp;";
    else if (c == '"') o += "&quot;";
    else if (c == '\'') o += "&#39;";
    else o += c;
  }
  return o;
}

static String pageWrap(const String& body) {
  String h = F(
      "<!doctype html><html><head><meta charset=utf-8>"
      "<meta name=viewport content='width=device-width,initial-scale=1'>"
      "<title>Spotify Remote</title><style>"
      "body{font-family:system-ui,sans-serif;background:#121212;color:#eee;max-width:560px;"
      "margin:auto;padding:20px;line-height:1.45}"
      "a{color:#1DB954}a.btn,button{display:inline-block;background:#1DB954;color:#000;"
      "font-weight:600;padding:12px 20px;border-radius:24px;text-decoration:none;border:0;"
      "font-size:16px}textarea{width:100%;height:90px;background:#222;color:#eee;"
      "border:1px solid #444;border-radius:8px;padding:8px;box-sizing:border-box;font-size:14px}"
      "input{width:100%;background:#222;color:#eee;border:1px solid #444;border-radius:8px;"
      "padding:10px;box-sizing:border-box;font-size:16px;margin:4px 0}"
      "li{margin-bottom:14px}.err{color:#ff6b6b}.ok{color:#1DB954}code{background:#222;"
      "padding:1px 4px;border-radius:4px}small{color:#999}</style></head><body>"
      "<h2>&#127925; Spotify Remote</h2>");
  h += body;
  h += F("</body></html>");
  return h;
}

// Finds key=value in a pasted URL / query string.
static String queryParam(const String& s, const char* key) {
  String k = String(key) + "=";
  int from = 0;
  while (true) {
    int i = s.indexOf(k, from);
    if (i < 0) return "";
    if (i == 0 || s[i - 1] == '?' || s[i - 1] == '&') {
      int st = i + k.length();
      int e = s.length();
      int amp = s.indexOf('&', st), hash = s.indexOf('#', st);
      if (amp >= 0 && amp < e) e = amp;
      if (hash >= 0 && hash < e) e = hash;
      String v = s.substring(st, e);
      v.trim();
      return v;
    }
    from = i + 1;
  }
}

static void handleRoot() {
  if (WiFi.status() != WL_CONNECTED) {  // no internet yet -> Wi-Fi page
    server.sendHeader("Location", "/wifi");
    server.send(302);
    return;
  }
  String b;
  if (spotify.authorized()) {
    b += F("<p class=ok>&#10003; Connected to Spotify.</p><p><a href='/logout'>Disconnect</a></p>"
           "<hr><h3>Reconnect</h3>");
  } else {
    b += F("<p>Connect this remote to your Spotify account (takes a minute, and again every 6 months "
           "when Spotify expires the login).</p>");
  }
  if (portalNote.length()) b += "<p class=err>" + htmlEscape(portalNote) + "</p>";
  b += F("<ol><li><a class=btn target=_blank rel=noopener href='");
  b += spotify.authorizeUrl();
  b += F("'>Log in with Spotify</a></li>"
         "<li>Approve the request. Your browser then tries to open "
         "<code>127.0.0.1:8888/callback?code=&hellip;</code> and shows a <i>can't connect</i> "
         "error. <b>That's expected.</b></li>"
         "<li>Copy the whole address from the address bar and paste it here:"
         "<form method=POST action='/auth'><textarea name=url "
         "placeholder='http://127.0.0.1:8888/callback?code=...&state=...'></textarea>"
         "<p><button type=submit>Connect</button></p></form></li></ol>"
         "<small>Your Spotify app's Redirect URI must be exactly <code>" SPOTIFY_REDIRECT_URI
         "</code></small><hr><p><a href='/wifi'>Wi-Fi networks &rarr;</a></p>"
         "<p><a href='/update'>Firmware update &rarr;</a></p>");
  server.send(200, "text/html; charset=utf-8", pageWrap(b));
}

static void handleAuth() {
  String input = server.arg("url");
  input.trim();
  String err;
  String code = queryParam(input, "code");
  String state = queryParam(input, "state");
  String spotifyErr = queryParam(input, "error");

  if (spotifyErr.length()) err = "Spotify returned an error: " + spotifyErr;
  else if (!code.length() && input.length() > 30 && input.indexOf('=') < 0 && input.indexOf(' ') < 0)
    code = input;  // they pasted just the code
  if (!err.length() && !code.length()) err = "Couldn't find a code in what you pasted.";

  if (!err.length() && spotify.exchangeCode(code, state, err)) {
    portalNote = "";
    failCount = 0;
    pollNow = true;
    setStatus(AppStatus::Loading);  // replaced by the first poll
    server.send(200, "text/html; charset=utf-8",
                pageWrap(F("<p class=ok>&#10003; Connected! The remote will show what's playing in a "
                           "few seconds.</p><p><a href='/'>Back</a></p>")));
    return;
  }
  portalNote = err;
  server.sendHeader("Location", "/");
  server.send(303);
}

static void handleLogout() {
  spotify.logout("Disconnected from the setup page.");
  server.sendHeader("Location", "/");
  server.send(303);
}


// ------------------------------------------------------------ firmware update over Wi-Fi (browser upload)

static bool otaAuth() {
  if (!strlen(OTA_PASSWORD)) {
    server.send(403, "text/plain", "Wi-Fi updates are disabled (OTA_PASSWORD is empty in config.h)");
    return false;
  }
  if (!server.authenticate("admin", OTA_PASSWORD)) {
    server.requestAuthentication();
    return false;
  }
  return true;
}

static void handleUpdatePage() {
  if (!otaAuth()) return;
  String b = F("<h3>Firmware update</h3><p>Current version: <b>" FW_VERSION "</b></p>"
               "<p>Build in PlatformIO, then pick <code>.pio/build/cyd32c/firmware.bin</code>:</p>"
               "<form method=POST action='/update' enctype='multipart/form-data'>"
               "<input type=file name=fw accept='.bin' required>"
               "<p><button type=submit>Upload &amp; install</button></p></form>"
               "<small>Takes ~30 s. The screen shows progress; the remote restarts when done. "
               "Don't unplug it during the update.</small><hr><p><a href='/'>Back</a></p>");
  server.send(200, "text/html; charset=utf-8", pageWrap(b));
}

static void handleUpdateDone() {
  if (!otaAuth()) return;
  bool ok = !Update.hasError();
  server.send(200, "text/html; charset=utf-8",
              pageWrap(ok ? F("<p class=ok>&#10003; Update installed. Restarting...</p>")
                          : F("<p class=err>Update failed. Check the file and try again.</p><p><a href='/update'>Back</a></p>")));
  delay(800);
  if (ok) ESP.restart();
  g_otaProgress = -1;
}

static void handleUpdateUpload() {
  static bool authorised = false;
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    authorised = strlen(OTA_PASSWORD) && server.authenticate("admin", OTA_PASSWORD);
    if (!authorised) return;
    Serial.printf("[ota] upload %s\n", up.filename.c_str());
    g_otaProgress = 0;
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) Update.printError(Serial);
  } else if (!authorised) {
    return;
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (Update.write(up.buf, up.currentSize) != up.currentSize) Update.printError(Serial);
    // min_spiffs app slot is ~1.9 MB; good enough for a progress bar
    g_otaProgress = min(99, (int)(Update.progress() * 100 / 1900000));
  } else if (up.status == UPLOAD_FILE_END) {
    if (Update.end(true)) {
      g_otaProgress = 100;
      Serial.printf("[ota] done, %u bytes\n", up.totalSize);
    } else {
      Update.printError(Serial);
    }
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    g_otaProgress = -1;
  }
}

// ------------------------------------------------------------ Wi-Fi: networks + setup hotspot

struct WifiCred {
  const char* ssid;
  const char* pass;
};
static const WifiCred kConfigNetworks[] = WIFI_NETWORKS;
static const int kMaxSaved = 5;

static WiFiMulti wifiMulti;
static DNSServer dns;
static Preferences wifiPrefs;
static int knownNetworks = 0;
static bool apActive = false;
static uint32_t apStopAt = 0;
static uint32_t lastAttempt = 0;
static bool attemptNow = false;

static bool isPlaceholder(const char* s) {
  return !s || !*s || strncmp(s, "YOUR_", 5) == 0;
}

static String savedKey(char kind, int i) {
  return String(kind) + String(i);
}

static void loadNetworks() {
  knownNetworks = 0;
  for (const auto& n : kConfigNetworks) {
    if (isPlaceholder(n.ssid)) continue;
    wifiMulti.addAP(n.ssid, n.pass);
    knownNetworks++;
  }
  wifiPrefs.begin("wifi", false);
  for (int i = 0; i < kMaxSaved; ++i) {
    String ssid = wifiPrefs.getString(savedKey('s', i).c_str(), "");
    if (!ssid.length()) continue;
    String pass = wifiPrefs.getString(savedKey('p', i).c_str(), "");
    wifiMulti.addAP(ssid.c_str(), pass.c_str());
    knownNetworks++;
  }
  Serial.printf("[wifi] %d known network(s)\n", knownNetworks);
}

static void startSetupAP() {
  WiFi.mode(WIFI_AP_STA);
  const char* pass = strlen(SETUP_AP_PASSWORD) >= 8 ? SETUP_AP_PASSWORD : nullptr;
  WiFi.softAP(SETUP_AP_NAME, pass);
  dns.start(53, "*", WiFi.softAPIP());  // captive portal: every name -> us
  apActive = true;
  apStopAt = 0;
  lastAttempt = millis();
  Serial.printf("[wifi] setup hotspot '%s' up at %s\n", SETUP_AP_NAME, WiFi.softAPIP().toString().c_str());
  setStatus(AppStatus::WifiSetup, WiFi.softAPIP().toString().c_str());
}

static void stopSetupAP() {
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apActive = false;
  apStopAt = 0;
  Serial.println("[wifi] setup hotspot off");
}

static void handleWifiPage() {
  bool online = WiFi.status() == WL_CONNECTED;
  String b = F("<h3>Wi-Fi networks</h3>");
  if (online) {
    b += "<p class=ok>&#10003; Online via <b>" + htmlEscape(WiFi.SSID()) + "</b> (" +
         WiFi.localIP().toString() + ")</p>";
  } else {
    b += F("<p class=err>Not connected to the internet yet.</p>");
  }
  b += F("<p>The remote joins whichever saved network is in range. Add your phone's hotspot to use it "
         "away from home.</p><ul>");
  for (const auto& n : kConfigNetworks)
    if (!isPlaceholder(n.ssid)) b += "<li>" + htmlEscape(n.ssid) + " <small>(config.h)</small></li>";
  for (int i = 0; i < kMaxSaved; ++i) {
    String ssid = wifiPrefs.getString(savedKey('s', i).c_str(), "");
    if (ssid.length())
      b += "<li>" + htmlEscape(ssid) + " &nbsp;<a href='/wifi/forget?i=" + String(i) + "'>forget</a></li>";
  }
  if (!knownNetworks) b += F("<li><small>none yet</small></li>");
  b += F("</ul><h3>Add a network</h3><form method=POST action='/wifi'>"
         "<input name=ssid list=nets placeholder='Network name' autocapitalize=none required>"
         "<datalist id=nets>");
  int n = WiFi.scanNetworks();
  for (int i = 0; i < n && i < 20; ++i) {
    String s = WiFi.SSID(i);
    if (s.length()) b += "<option value='" + htmlEscape(s) + "'>";
  }
  WiFi.scanDelete();
  b += F("</datalist><input name=pass type=password placeholder='Password'>"
         "<p><button type=submit>Save &amp; connect</button></p></form>"
         "<small>The ESP32 only does 2.4 GHz. For a phone hotspot, set its band to 2.4 GHz "
         "(Android: Hotspot settings &rarr; AP band).</small>");
  if (online) b += F("<hr><p><a href='/'>Spotify connection &rarr;</a></p>");
  server.send(200, "text/html; charset=utf-8", pageWrap(b));
}

static void handleWifiSave() {
  String ssid = server.arg("ssid"), pass = server.arg("pass");
  ssid.trim();
  if (!ssid.length()) {
    server.sendHeader("Location", "/wifi");
    server.send(303);
    return;
  }
  // Reuse the slot with the same name, else the first free one, else the last.
  int slot = -1, freeSlot = -1;
  for (int i = 0; i < kMaxSaved; ++i) {
    String s = wifiPrefs.getString(savedKey('s', i).c_str(), "");
    if (s == ssid) { slot = i; break; }
    if (!s.length() && freeSlot < 0) freeSlot = i;
  }
  bool replaced = slot >= 0;
  if (slot < 0) slot = freeSlot >= 0 ? freeSlot : kMaxSaved - 1;
  wifiPrefs.putString(savedKey('s', slot).c_str(), ssid);
  wifiPrefs.putString(savedKey('p', slot).c_str(), pass);

  server.send(200, "text/html; charset=utf-8",
              pageWrap("<p class=ok>&#10003; Saved <b>" + htmlEscape(ssid) +
                       "</b>.</p><p>The remote is connecting now. If your phone is on the remote's setup "
                       "Wi-Fi it may drop off in a minute - that's normal. The screen will show the new "
                       "address.</p><p><a href='/wifi'>Back</a></p>"));
  if (replaced) {  // WiFiMulti can't update a password in place
    delay(500);
    ESP.restart();
  }
  wifiMulti.addAP(ssid.c_str(), pass.c_str());
  knownNetworks++;
  attemptNow = true;
}

static void handleWifiForget() {
  int i = server.arg("i").toInt();
  if (i >= 0 && i < kMaxSaved) {
    wifiPrefs.remove(savedKey('s', i).c_str());
    wifiPrefs.remove(savedKey('p', i).c_str());
  }
  server.send(200, "text/html; charset=utf-8",
              pageWrap(F("<p>Forgotten. Restarting the remote...</p>")));
  delay(500);
  ESP.restart();
}

static void handleNotFound() {
  // Captive portal: phones probe random URLs when joining our hotspot.
  if (apActive) {
    String host = server.hostHeader();
    String apIp = WiFi.softAPIP().toString();
    if (host != apIp && host != String(g_ipAddress) && host != HOSTNAME ".local") {
      server.sendHeader("Location", "http://" + apIp + "/wifi");
      server.send(302);
      return;
    }
  }
  server.send(404, "text/plain", "Not found");
}

// ------------------------------------------------------------ QR pairing (any network)
//
// 1. The device makes a PKCE verifier + a random ntfy topic and shows a QR code that opens
//    PAIR_PAGE_URL?c=<client id>&p=<code challenge>&t=<topic>.
// 2. That static page sends the phone to Spotify's login; Spotify redirects back to the page.
// 3. The page posts the one-time code to <NTFY_SERVER>/<topic>; the device polls that topic.
// 4. The device swaps code + verifier for tokens. The code alone is useless to anyone else.

static String pairTopic;
static uint32_t pairStartedAt = 0, pairLastPoll = 0;
static long pairSince = 0;

static void pairNote(const char* note) {
  StateLock lock;
  strlcpy(g_pair.note, note, sizeof g_pair.note);
  g_pair.version++;
}

static void pairStart() {
  char topic[40];
  snprintf(topic, sizeof topic, "cydpair-%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
  pairTopic = topic;
  String challenge = spotify.startPkce();
  time_t now = time(nullptr);
  pairSince = now > 1700000000 ? (long)now - 5 : 0;
  pairStartedAt = millis();
  String qr = String(PAIR_PAGE_URL) + "?c=" + SPOTIFY_CLIENT_ID + "&p=" + challenge + "&t=" + pairTopic;
  StateLock lock;
  strlcpy(g_pair.qr, qr.c_str(), sizeof g_pair.qr);
  g_pair.ready = true;
  g_pair.version++;
  Serial.printf("[pair] %s\n", g_pair.qr);
}

static void pairTick() {
  if (!pairTopic.length() || millis() - pairStartedAt > 10UL * 60 * 1000) pairStart();  // fresh code every 10 min
  if (millis() - pairLastPoll < 3000) return;
  pairLastPoll = millis();

  String url = String(NTFY_SERVER) + "/" + pairTopic + "/json?poll=1&since=" + (pairSince ? String(pairSince) : String("all"));
  HTTPClient http;
  extTls.setInsecure();
  if (!http.begin(extTls, url)) return;
  http.setReuse(false);
  http.setTimeout(8000);
  int code = http.GET();
  String body = code == 200 ? http.getString() : String();
  http.end();
  if (code != 200) {
    Serial.printf("[pair] poll -> %d\n", code);
    return;
  }
  // One JSON object per line; take the newest "message" event.
  String msg;
  int from = 0;
  while (from < (int)body.length()) {
    int eol = body.indexOf('\n', from);
    if (eol < 0) eol = body.length();
    JsonDocument doc;
    if (!deserializeJson(doc, body.substring(from, eol)) && strcmp(doc["event"] | "", "message") == 0)
      msg = doc["message"] | "";
    from = eol + 1;
  }
  if (!msg.length()) return;
  if (msg.startsWith("error:")) {
    pairNote(("Spotify said: " + msg.substring(6) + ". Scan again.").c_str());
    pairTopic = "";
    return;
  }
  pairNote("Got it - finishing login...");
  String err;
  if (spotify.exchangePkce(msg, PAIR_PAGE_URL, err)) {
    Serial.println("[pair] paired");
    pairTopic = "";
    {
      StateLock lock;
      g_pair.ready = false;
      g_pair.note[0] = 0;
      g_pair.version++;
    }
    failCount = 0;
    pollNow = true;
    setStatus(AppStatus::Loading);
  } else {
    pairNote(("Login failed: " + err).c_str());
    pairTopic = "";  // new QR
  }
}

// ------------------------------------------------------------ task

static void netTask(void*) {
  if (isPlaceholder(SPOTIFY_CLIENT_ID) || (isPlaceholder(SPOTIFY_CLIENT_SECRET) && !strlen(PAIR_PAGE_URL))) {
    setStatus(AppStatus::ConfigError,
              "Edit include/config.h: add your Spotify client ID (and the secret or a PAIR_PAGE_URL).");
    vTaskDelete(nullptr);
  }

  spotify.begin();
  loadNetworks();
  WiFi.setHostname(HOSTNAME);  // must come before WiFi.mode() on core 2.x
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);        // snappier responses; we're on USB power
  WiFi.setAutoReconnect(true);

  server.on("/", HTTP_GET, handleRoot);
  server.on("/auth", HTTP_POST, handleAuth);
  server.on("/logout", HTTP_GET, handleLogout);
  server.on("/wifi", HTTP_GET, handleWifiPage);
  server.on("/wifi", HTTP_POST, handleWifiSave);
  server.on("/wifi/forget", HTTP_GET, handleWifiForget);
  server.on("/update", HTTP_GET, handleUpdatePage);
  server.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  server.onNotFound(handleNotFound);
  server.begin();

  bool wasConnected = false, mdnsStarted = false;
  uint32_t offlineSince = millis(), nextPoll = 0;

  for (;;) {
    if (apActive) dns.processNextRequest();
    server.handleClient();

    if (WiFi.status() != WL_CONNECTED) {
      g_wifiRssi = 0;
      if (wasConnected) {
        wasConnected = false;
        offlineSince = millis();
      }
      if (!apActive && (knownNetworks == 0 || millis() - offlineSince > 30000)) startSetupAP();

      // Without the hotspot: keep trying. With it: try rarely (a scan briefly
      // disturbs the hotspot) or right after a network was added.
      uint32_t gap = apActive ? 60000 : 1000;
      if (knownNetworks && (attemptNow || millis() - lastAttempt > gap)) {
        attemptNow = false;
        if (!apActive) setStatus(AppStatus::WifiConnecting, "Looking for a saved network...");
        wifiMulti.run(8000);
        lastAttempt = millis();
      }
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }

    if (!wasConnected) {
      wasConnected = true;
      strlcpy(g_ipAddress, WiFi.localIP().toString().c_str(), sizeof g_ipAddress);
      Serial.printf("[wifi] connected to '%s', setup page: http://%s/\n", WiFi.SSID().c_str(), g_ipAddress);
      configTzTime(TIMEZONE, "pool.ntp.org", "time.google.com");
      if (!mdnsStarted) {
        MDNS.begin(HOSTNAME);
        MDNS.addService("http", "tcp", 80);
        mdnsStarted = true;
      }
      if (apActive) apStopAt = millis() + 60000;  // give the phone time to see the result
      static bool otaStarted = false;
      if (!otaStarted && strlen(OTA_PASSWORD)) {
        ArduinoOTA.setHostname(HOSTNAME);
        ArduinoOTA.setPassword(OTA_PASSWORD);
        ArduinoOTA.onStart([]() { g_otaProgress = 0; });
        ArduinoOTA.onProgress([](unsigned int done, unsigned int total) {
          g_otaProgress = total ? (int)(done * 100ULL / total) : 0;
        });
        ArduinoOTA.onError([](ota_error_t) { g_otaProgress = -1; });
        ArduinoOTA.begin();
        otaStarted = true;
      }
      lastWeatherAt = millis() - 30UL * 60 * 1000 + 5000;  // weather ~5 s after connecting
      nextPoll = millis();
      if (spotify.authorized()) setStatus(AppStatus::Loading);
    }
    if (apActive && apStopAt && (int32_t)(millis() - apStopAt) >= 0) stopSetupAP();
    if (strlen(OTA_PASSWORD)) ArduinoOTA.handle();
    static uint32_t lastRssi = 0;
    if (millis() - lastRssi > 2000) {
      lastRssi = millis();
      g_wifiRssi = WiFi.RSSI();
    }
    if (millis() - lastWeatherAt > 30UL * 60 * 1000) fetchWeather();

    Action a;
    if (xQueueReceive(g_actionQueue, &a, 0) == pdTRUE) {
      doAction(a);
      if (a.type == ActionType::Next || a.type == ActionType::Prev) {
        nextPoll = millis() + 150;  // Spotify updates within a few hundred ms
        followUpPollAt = millis() + 1200;
      } else if (a.type != ActionType::BrowseLoad && a.type != ActionType::FetchLyrics &&
                 a.type != ActionType::FetchWeather) {
        nextPoll = millis() + (a.type == ActionType::PlayItem ? 600 : 300);
      }
    }

    if (!spotify.authorized()) {
      setStatus(AppStatus::NeedAuth, spotify.lastError().c_str());
      if (strlen(PAIR_PAGE_URL)) pairTick();
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    if (followUpPollAt && (int32_t)(millis() - followUpPollAt) >= 0) {
      followUpPollAt = 0;
      pollNow = true;
    }
    if (pollNow || (int32_t)(millis() - nextPoll) >= 0) {
      pollNow = false;
      nextPoll = millis() + pollOnce();
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void net::start() {
  xTaskCreatePinnedToCore(netTask, "net", 16384, nullptr, 1, nullptr, 0);
}
