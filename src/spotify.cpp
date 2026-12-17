#include "spotify.h"

#include <HTTPClient.h>
#include <StreamUtils.h>
#include <base64.h>
#include <mbedtls/sha256.h>
#include <mbedtls/version.h>

#include "config.h"

static const char* kApiBase = "https://api.spotify.com/v1";
static const char* kTokenUrl = "https://accounts.spotify.com/api/token";
static const char* kScopes =
    "user-read-playback-state user-modify-playback-state user-read-currently-playing "
    "user-library-read user-library-modify playlist-read-private playlist-read-collaborative";

// ---------------------------------------------------------------- helpers

String urlEncode(const String& s) {
  static const char* hex = "0123456789ABCDEF";
  String out;
  out.reserve(s.length() * 3);
  for (size_t i = 0; i < s.length(); ++i) {
    char c = s[i];
    if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += c;
    } else {
      out += '%';
      out += hex[((uint8_t)c) >> 4];
      out += hex[((uint8_t)c) & 0x0F];
    }
  }
  return out;
}

void copyAscii(char* dst, size_t n, const char* src) {
  // Latin-1 supplement U+00C0..U+00FF folded to plain letters.
  static const char latin1[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
  if (!n) return;
  const uint8_t* p = (const uint8_t*)(src ? src : "");
  size_t o = 0;
  while (*p && o + 1 < n) {
    uint32_t cp;
    int extra;
    if (*p < 0x80) { cp = *p; extra = 0; }
    else if ((*p & 0xE0) == 0xC0) { cp = *p & 0x1F; extra = 1; }
    else if ((*p & 0xF0) == 0xE0) { cp = *p & 0x0F; extra = 2; }
    else if ((*p & 0xF8) == 0xF0) { cp = *p & 0x07; extra = 3; }
    else { cp = '?'; extra = 0; }
    ++p;
    for (int i = 0; i < extra; ++i) {
      if ((*p & 0xC0) != 0x80) { cp = '?'; break; }
      cp = (cp << 6) | (*p & 0x3F);
      ++p;
    }
    char one[2] = {0, 0};
    const char* rep;
    if (cp < 0x80) { one[0] = (char)cp; rep = one; }
    else if (cp >= 0xC0 && cp <= 0xFF) { one[0] = latin1[cp - 0xC0]; rep = one; }
    else {
      switch (cp) {
        case 0x2018: case 0x2019: rep = "'"; break;
        case 0x201C: case 0x201D: rep = "\""; break;
        case 0x2013: case 0x2014: rep = "-"; break;
        case 0x2026: rep = "..."; break;
        case 0x00A0: rep = " "; break;
        default: rep = "?";
      }
    }
    if (rep[0] == '?' && rep[1] == 0 && o > 0 && dst[o - 1] == '?') continue;  // collapse ???
    for (const char* r = rep; *r && o + 1 < n; ++r) dst[o++] = *r;
  }
  dst[o] = 0;
}

static void joinArtists(JsonVariant t, String& out) {
  out = "";
  for (JsonVariant a : t["artists"].as<JsonArray>()) {
    if (out.length()) out += ", ";
    out += a["name"] | "";
  }
  if (!out.length()) out = t["show"]["name"] | "";
}

// ---------------------------------------------------------------- auth

void SpotifyClient::begin() {
  prefs_.begin("spotify", false);
  refreshToken_ = prefs_.getString("refresh", "");
  pkce_ = prefs_.getBool("pkce", false);
  // Hobby-grade TLS: encrypted but the server certificate isn't verified.
  // Three connections so the API one can stay open (keep-alive) between requests:
  // sharing one socket across hosts would send requests to the wrong server.
  api_.setInsecure();
  auth_.setInsecure();
  img_.setInsecure();
}

String SpotifyClient::authorizeUrl() {
  if (oauthState_.isEmpty()) {
    char buf[17];
    snprintf(buf, sizeof buf, "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
    oauthState_ = buf;
  }
  return String("https://accounts.spotify.com/authorize?response_type=code&client_id=") +
         SPOTIFY_CLIENT_ID + "&scope=" + urlEncode(kScopes) +
         "&redirect_uri=" + urlEncode(SPOTIFY_REDIRECT_URI) + "&state=" + oauthState_ +
         "&show_dialog=true";
}

bool SpotifyClient::exchangeCode(const String& code, const String& state, String& err) {
  if (state.length() && state != oauthState_) {
    err = "Login link is out of date (the remote restarted?). Tap 'Log in with Spotify' again.";
    return false;
  }
  String body = "grant_type=authorization_code&code=" + urlEncode(code) +
                "&redirect_uri=" + urlEncode(SPOTIFY_REDIRECT_URI);
  TokenResult r = tokenRequest(body, err, true);
  if (r != TokenResult::Ok) return false;
  if (!authorized()) {
    err = "Spotify didn't return a refresh token.";
    return false;
  }
  setPkce(false);
  oauthState_ = "";
  lastError_ = "";
  return true;
}

// ---- PKCE (used by QR pairing: no client secret, the code is useless without the verifier)

static String base64url(const uint8_t* data, size_t len) {
  static const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  String out;
  for (size_t i = 0; i < len; i += 3) {
    uint32_t v = (uint32_t)data[i] << 16;
    if (i + 1 < len) v |= (uint32_t)data[i + 1] << 8;
    if (i + 2 < len) v |= data[i + 2];
    out += tbl[(v >> 18) & 63];
    out += tbl[(v >> 12) & 63];
    if (i + 1 < len) out += tbl[(v >> 6) & 63];
    if (i + 2 < len) out += tbl[v & 63];
  }
  return out;
}

String SpotifyClient::startPkce() {
  static const char* cs = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~";
  verifier_ = "";
  for (int i = 0; i < 64; ++i) verifier_ += cs[esp_random() % 66];
  uint8_t hash[32];
#if MBEDTLS_VERSION_MAJOR >= 3
  mbedtls_sha256((const unsigned char*)verifier_.c_str(), verifier_.length(), hash, 0);
#else
  mbedtls_sha256_ret((const unsigned char*)verifier_.c_str(), verifier_.length(), hash, 0);
#endif
  return base64url(hash, sizeof hash);
}

bool SpotifyClient::exchangePkce(const String& code, const char* redirectUri, String& err) {
  if (!verifier_.length()) {
    err = "No pairing in progress";
    return false;
  }
  String body = "grant_type=authorization_code&code=" + urlEncode(code) + "&redirect_uri=" + urlEncode(redirectUri) +
                "&client_id=" + SPOTIFY_CLIENT_ID + "&code_verifier=" + verifier_;
  TokenResult r = tokenRequest(body, err, false);
  if (r != TokenResult::Ok) return false;
  if (!authorized()) {
    err = "Spotify didn't return a refresh token.";
    return false;
  }
  setPkce(true);
  verifier_ = "";
  lastError_ = "";
  return true;
}

void SpotifyClient::setPkce(bool on) {
  pkce_ = on;
  prefs_.putBool("pkce", on);
}

void SpotifyClient::logout(const String& reason) {
  refreshToken_ = "";
  accessToken_ = "";
  prefs_.remove("refresh");
  lastError_ = reason;
}

SpotifyClient::TokenResult SpotifyClient::tokenRequest(const String& body, String& err, bool basicAuth) {
  HTTPClient http;
  if (!http.begin(auth_, kTokenUrl)) {
    err = "connect failed";
    return TokenResult::NetError;
  }
  http.setReuse(false);
  http.setTimeout(10000);
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  if (basicAuth)
    http.addHeader("Authorization",
                   "Basic " + base64::encode(String(SPOTIFY_CLIENT_ID) + ":" + SPOTIFY_CLIENT_SECRET));
  int code = http.POST(body);
  String resp = code > 0 ? http.getString() : String();
  http.end();
  if (code <= 0) {
    err = HTTPClient::errorToString(code);
    return TokenResult::NetError;
  }

  JsonDocument doc;
  deserializeJson(doc, resp);
  if (code != 200) {
    err = String(code) + " " + (doc["error"] | "error") + ": " + (doc["error_description"] | "");
    Serial.printf("[auth] token request failed: %s\n", err.c_str());
    // 400 invalid_grant = expired/revoked (6-month lifetime), 401 invalid_client = bad id/secret.
    return (code == 400 || code == 401) ? TokenResult::Rejected : TokenResult::NetError;
  }

  accessToken_ = doc["access_token"].as<String>();
  uint32_t expiresIn = doc["expires_in"] | 3600;
  tokenObtainedAt_ = millis();
  tokenLifetimeMs_ = (expiresIn > 120 ? expiresIn - 60 : expiresIn) * 1000UL;
  const char* newRefresh = doc["refresh_token"];
  if (newRefresh && *newRefresh && refreshToken_ != newRefresh) {
    refreshToken_ = newRefresh;
    prefs_.putString("refresh", refreshToken_);
  }
  Serial.println("[auth] access token refreshed");
  return TokenResult::Ok;
}

SpotifyClient::Result SpotifyClient::ensureToken() {
  if (!authorized()) return Result::AuthLost;
  if (accessToken_.length() && (millis() - tokenObtainedAt_) < tokenLifetimeMs_) return Result::Ok;
  String err;
  String body = "grant_type=refresh_token&refresh_token=" + urlEncode(refreshToken_);
  if (pkce_) body += String("&client_id=") + SPOTIFY_CLIENT_ID;  // PKCE: client id instead of secret
  TokenResult t = tokenRequest(body, err, !pkce_);
  if (t == TokenResult::Ok) return Result::Ok;
  if (t == TokenResult::Rejected) {
    // Spotify asks clients not to retry a rejected refresh: drop it and re-login.
    logout("Spotify login expired or was revoked (" + err + "). Please connect again.");
    return Result::AuthLost;
  }
  lastError_ = "Token refresh failed: " + err;
  return Result::NetError;
}

// ---------------------------------------------------------------- API

// Counts bytes pulled from a stream so we can drain the rest of a fixed-length body.
class CountingStream : public Stream {
 public:
  explicit CountingStream(Stream& s) : s_(s) {}
  int available() override { return s_.available(); }
  int read() override {
    int c = s_.read();
    if (c >= 0) n++;
    return c;
  }
  int peek() override { return s_.peek(); }
  size_t readBytes(char* buf, size_t len) {
    size_t r = s_.readBytes(buf, len);
    n += r;
    return r;
  }
  size_t write(uint8_t) override { return 0; }
  void flush() override {}
  size_t n = 0;

 private:
  Stream& s_;
};

// Parse the JSON body and leave the connection clean for the next request.
// Returns false if the body couldn't be consumed completely (connection is then dropped).
static bool parseBody(HTTPClient& http, JsonDocument* out, JsonDocument* filter, DeserializationError& err) {
  Stream& raw = http.getStream();
  int size = http.getSize();  // -1 when chunked
  uint32_t t0 = millis();
  if (size < 0) {
    ReadBufferingStream buffered(raw, 512);  // whole TLS records instead of 1 byte at a time
    ChunkDecodingStream body(buffered);
    if (out) err = filter ? deserializeJson(*out, body, DeserializationOption::Filter(*filter)) : deserializeJson(*out, body);
    while (!body.ended() && !body.error() && millis() - t0 < 4000) {
      if (body.read() < 0) delay(1);
    }
    return body.ended();
  }
  CountingStream counted(raw);
  {
    ReadBufferingStream buffered(counted, 512);
    if (out) err = filter ? deserializeJson(*out, buffered, DeserializationOption::Filter(*filter)) : deserializeJson(*out, buffered);
  }
  while (counted.n < (size_t)size && millis() - t0 < 4000) {
    if (raw.available()) {
      raw.read();
      counted.n++;
    } else {
      delay(1);
    }
  }
  return counted.n >= (size_t)size;
}

SpotifyClient::Result SpotifyClient::request(const char* method, const String& path,
                                             JsonDocument* out, JsonDocument* filter,
                                             const String* body) {
  static const char* headerKeys[] = {"Retry-After"};
  for (int attempt = 0; attempt < 2; ++attempt) {
    Result t = ensureToken();
    if (t != Result::Ok) return t;

    uint32_t started = millis();
    bool reused = api_.connected();
    HTTPClient http;
    if (!http.begin(api_, String(kApiBase) + path)) {
      lastError_ = "connect failed";
      return Result::NetError;
    }
    http.setReuse(true);  // keep the TLS session open: saves ~1 s per request
    http.setTimeout(10000);
    http.collectHeaders(headerKeys, 1);
    http.addHeader("Authorization", "Bearer " + accessToken_);
    bool isGet = strcmp(method, "GET") == 0;
    int code;
    if (body && body->length()) {
      http.addHeader("Content-Type", "application/json");
      code = http.sendRequest(method, (uint8_t*)body->c_str(), body->length());
    } else {
      // Spotify answers 411 to body-less PUT/POST without an explicit length.
      if (!isGet) http.addHeader("Content-Length", "0");
      code = http.sendRequest(method, (uint8_t*)nullptr, 0);
    }
    lastHttpCode_ = code;

    if (code <= 0 && reused && attempt == 0) {  // server closed the idle connection: reconnect once
      http.end();
      api_.stop();
      continue;
    }
    if (code == 401 && attempt == 0) {  // access token expired early
      http.getString();
      http.end();
      accessToken_ = "";
      continue;
    }

    Result r;
    bool clean = true;
    if (code <= 0) {
      lastError_ = String("HTTP: ") + HTTPClient::errorToString(code);
      r = Result::NetError;
      clean = false;
    } else if (code == 429) {
      long s = http.header("Retry-After").toInt();
      retryAfterMs_ = (uint32_t)(s > 0 ? s : 5) * 1000UL;
      lastError_ = "Rate limited";
      http.getString();
      r = Result::RateLimited;
    } else if (code == 204) {
      r = Result::NoContent;
    } else if (code >= 200 && code < 300) {
      r = Result::Ok;
      DeserializationError e;
      clean = parseBody(http, out, filter, e);
      if (out && e) {
        lastError_ = String("JSON: ") + e.c_str();
        r = Result::NetError;
      }
    } else {
      lastError_ = "HTTP " + String(code) + ": " + http.getString().substring(0, 100);
      r = Result::HttpError;
    }
    if (r != Result::Ok && r != Result::NoContent)
      Serial.printf("[api] %s %s -> %s\n", method, path.c_str(), lastError_.c_str());
    http.end();
    if (!clean) api_.stop();
    Serial.printf("[api] %s %s %d in %lu ms%s\n", method, path.c_str(), code, (unsigned long)(millis() - started),
                  reused ? " (reused)" : "");
    return r;
  }
  return Result::AuthLost;
}

void SpotifyClient::dropApiConnection() { api_.stop(); }

SpotifyClient::Result SpotifyClient::getPlayer(PlayerState& out) {
  JsonDocument filter;
  filter["is_playing"] = true;
  filter["progress_ms"] = true;
  filter["currently_playing_type"] = true;
  filter["shuffle_state"] = true;
  filter["repeat_state"] = true;
  filter["device"]["name"] = true;
  filter["device"]["volume_percent"] = true;
  filter["device"]["supports_volume"] = true;
  filter["item"]["name"] = true;
  filter["item"]["uri"] = true;
  filter["item"]["duration_ms"] = true;
  filter["item"]["artists"][0]["name"] = true;
  filter["item"]["album"]["images"][0]["url"] = true;
  filter["item"]["album"]["images"][0]["width"] = true;
  filter["item"]["album"]["name"] = true;
  filter["item"]["images"][0]["url"] = true;  // podcast episodes
  filter["item"]["images"][0]["width"] = true;
  filter["item"]["show"]["name"] = true;

  JsonDocument doc;
  Result r = request("GET", "/me/player?additional_types=episode", &doc, &filter);
  if (r != Result::Ok) return r;

  out.isPlaying = doc["is_playing"] | false;
  out.progressMs = doc["progress_ms"] | 0;
  copyAscii(out.device, sizeof out.device, doc["device"]["name"] | "");
  JsonVariant vol = doc["device"]["volume_percent"];
  out.volume = vol.isNull() ? -1 : vol.as<int>();
  out.supportsVolume = doc["device"]["supports_volume"] | true;
  out.shuffle = doc["shuffle_state"] | false;
  const char* rep = doc["repeat_state"] | "off";
  out.repeat = strcmp(rep, "track") == 0 ? 2 : strcmp(rep, "context") == 0 ? 1 : 0;

  JsonVariant item = doc["item"];
  if (item.isNull()) {
    const char* type = doc["currently_playing_type"] | "";
    out.hasItem = false;
    copyAscii(out.title, sizeof out.title, strcmp(type, "ad") == 0 ? "Advertisement" : "Nothing playing");
    out.artist[0] = out.uri[0] = out.artUrl[0] = out.thumbUrl[0] = out.album[0] = 0;
    out.durationMs = 0;
    return Result::Ok;
  }

  out.hasItem = true;
  copyAscii(out.title, sizeof out.title, item["name"] | "");
  strlcpy(out.uri, item["uri"] | "", sizeof out.uri);
  out.durationMs = item["duration_ms"] | 0;

  String artists;
  for (JsonVariant a : item["artists"].as<JsonArray>()) {
    if (artists.length()) artists += ", ";
    artists += a["name"] | "";
  }
  if (!artists.length()) artists = item["show"]["name"] | "";
  copyAscii(out.artist, sizeof out.artist, artists.c_str());
  copyAscii(out.album, sizeof out.album, item["album"]["name"] | "");

  // Pick the smallest image that is still >= 150 px (usually the 300 px one).
  JsonArray imgs = item["album"]["images"].as<JsonArray>();
  if (imgs.isNull() || imgs.size() == 0) imgs = item["images"].as<JsonArray>();
  const char* best = nullptr;
  int bestW = 0;
  for (JsonVariant im : imgs) {
    const char* u = im["url"];
    int w = im["width"] | 0;
    if (!u) continue;
    if (!best) { best = u; bestW = w; continue; }
    bool wOk = w >= 150, bOk = bestW >= 150;
    if ((wOk && (!bOk || w < bestW)) || (!wOk && !bOk && w > bestW)) { best = u; bestW = w; }
  }
  strlcpy(out.artUrl, best ? best : "", sizeof out.artUrl);

  // Smallest image (64 px) for the cover-flow side cards and colour sampling.
  const char* small = nullptr;
  int smallW = 1 << 30;
  for (JsonVariant im : imgs) {
    const char* u = im["url"];
    int w = im["width"] | 0;
    if (u && w > 0 && w < smallW) { small = u; smallW = w; }
  }
  strlcpy(out.thumbUrl, small ? small : (best ? best : ""), sizeof out.thumbUrl);
  return Result::Ok;
}

SpotifyClient::Result SpotifyClient::getQueueNext(char* title, size_t tn, char* uri, size_t un,
                                                  char* thumbUrl, size_t thn, char* artist, size_t an,
                                                  uint32_t* durationMs) {
  title[0] = uri[0] = thumbUrl[0] = 0;
  if (artist && an) artist[0] = 0;
  JsonDocument filter;
  filter["queue"][0]["name"] = true;
  filter["queue"][0]["uri"] = true;
  filter["queue"][0]["duration_ms"] = true;
  filter["queue"][0]["artists"][0]["name"] = true;
  filter["queue"][0]["show"]["name"] = true;
  filter["queue"][0]["album"]["images"][0]["url"] = true;
  filter["queue"][0]["album"]["images"][0]["width"] = true;
  filter["queue"][0]["images"][0]["url"] = true;
  filter["queue"][0]["images"][0]["width"] = true;
  JsonDocument doc;
  Result r = request("GET", "/me/player/queue", &doc, &filter);
  if (r != Result::Ok) return r;
  JsonVariant q = doc["queue"][0];
  if (q.isNull()) return Result::NoContent;
  copyAscii(title, tn, q["name"] | "");
  strlcpy(uri, q["uri"] | "", un);
  if (artist && an) {
    String a;
    joinArtists(q, a);
    copyAscii(artist, an, a.c_str());
  }
  if (durationMs) *durationMs = q["duration_ms"] | 0;
  JsonArray imgs = q["album"]["images"].as<JsonArray>();
  if (imgs.isNull() || imgs.size() == 0) imgs = q["images"].as<JsonArray>();
  const char* small = nullptr;
  int smallW = 1 << 30;
  for (JsonVariant im : imgs) {
    const char* u = im["url"];
    int w = im["width"] | 0;
    if (u && (w < smallW || !small)) { small = u; smallW = w ? w : smallW; }
  }
  strlcpy(thumbUrl, small ? small : "", thn);
  return Result::Ok;
}

SpotifyClient::Result SpotifyClient::command(const char* method, const String& path) {
  return request(method, path);
}

SpotifyClient::Result SpotifyClient::commandJson(const char* method, const String& path,
                                                 const String& body) {
  return request(method, path, nullptr, nullptr, &body);
}

SpotifyClient::Result SpotifyClient::getList(BrowseKind kind, const char* playlistId, int offset,
                                             ListItem* items, int maxItems, int& count, int& total) {
  count = 0;
  total = 0;
  JsonDocument filter;
  filter["total"] = true;
  String path;
  int limit = min(maxItems, 50);
  if (kind == BrowseKind::Playlists) {
    path = "/me/playlists?limit=" + String(limit) + "&offset=" + String(offset);
    filter["items"][0]["name"] = true;
    filter["items"][0]["uri"] = true;
    filter["items"][0]["id"] = true;
    filter["items"][0]["owner"]["display_name"] = true;
    filter["items"][0]["items"]["total"] = true;
    filter["items"][0]["tracks"]["total"] = true;  // deprecated name, kept as fallback
  } else if (kind == BrowseKind::Liked) {
    path = "/me/tracks?limit=" + String(limit) + "&offset=" + String(offset);
    for (const char* key : {"track", "item"}) {
      filter["items"][0][key]["name"] = true;
      filter["items"][0][key]["uri"] = true;
      filter["items"][0][key]["artists"][0]["name"] = true;
    }
  } else if (kind == BrowseKind::Devices) {
    path = "/me/player/devices";
    filter.clear();
    filter["devices"][0]["id"] = true;
    filter["devices"][0]["name"] = true;
    filter["devices"][0]["type"] = true;
    filter["devices"][0]["is_active"] = true;
    filter["devices"][0]["is_restricted"] = true;
  } else {
    path = "/playlists/" + String(playlistId) + "/items?limit=" + String(min(maxItems, 100)) +
           "&offset=" + String(offset) + "&additional_types=track,episode&fields=" +
           urlEncode("total,items(is_local,item(name,uri,artists(name),show(name)))");
    filter["items"][0]["is_local"] = true;
    filter["items"][0]["item"]["name"] = true;
    filter["items"][0]["item"]["uri"] = true;
    filter["items"][0]["item"]["artists"][0]["name"] = true;
    filter["items"][0]["item"]["show"]["name"] = true;
  }

  JsonDocument doc;
  Result r = request("GET", path, &doc, &filter);
  if (r != Result::Ok) return r;

  if (kind == BrowseKind::Devices) {
    for (JsonVariant d : doc["devices"].as<JsonArray>()) {
      if (count >= maxItems) break;
      ListItem& li = items[count];
      li.title[0] = li.subtitle[0] = li.uri[0] = li.id[0] = 0;
      copyAscii(li.title, sizeof li.title, d["name"] | "Device");
      strlcpy(li.id, d["id"] | "", sizeof li.id);
      bool active = d["is_active"] | false, restricted = d["is_restricted"] | false;
      snprintf(li.subtitle, sizeof li.subtitle, "%s%s", d["type"] | "", active ? " - playing now" : restricted ? " - can't control" : "");
      if (!restricted) strlcpy(li.uri, "device", sizeof li.uri);  // non-empty = tappable
      count++;
    }
    total = count;
    return Result::Ok;
  }

  total = doc["total"] | 0;
  String artists;
  for (JsonVariant it : doc["items"].as<JsonArray>()) {
    if (count >= maxItems) break;
    ListItem& li = items[count];
    li.title[0] = li.subtitle[0] = li.uri[0] = li.id[0] = 0;
    if (kind == BrowseKind::Playlists) {
      copyAscii(li.title, sizeof li.title, it["name"] | "");
      strlcpy(li.uri, it["uri"] | "", sizeof li.uri);
      strlcpy(li.id, it["id"] | "", sizeof li.id);
      int n = it["items"]["total"].isNull() ? (it["tracks"]["total"] | 0) : it["items"]["total"].as<int>();
      char owner[40];
      copyAscii(owner, sizeof owner, it["owner"]["display_name"] | "");
      if (owner[0]) snprintf(li.subtitle, sizeof li.subtitle, "%d songs - %s", n, owner);
      else snprintf(li.subtitle, sizeof li.subtitle, "%d songs", n);
    } else {
      JsonVariant t = it["item"];
      if (t.isNull()) t = it["track"];
      if (t.isNull()) {
        copyAscii(li.title, sizeof li.title, "(unavailable)");
      } else {
        copyAscii(li.title, sizeof li.title, t["name"] | "");
        strlcpy(li.uri, t["uri"] | "", sizeof li.uri);
        joinArtists(t, artists);
        if (it["is_local"] | false) {
          artists = "Local file - can't play here";
          li.uri[0] = 0;
        }
        copyAscii(li.subtitle, sizeof li.subtitle, artists.c_str());
      }
    }
    count++;
  }
  return Result::Ok;
}

SpotifyClient::Result SpotifyClient::firstDeviceId(String& id) {
  id = "";
  JsonDocument filter;
  filter["devices"][0]["id"] = true;
  filter["devices"][0]["is_active"] = true;
  filter["devices"][0]["is_restricted"] = true;
  JsonDocument doc;
  Result r = request("GET", "/me/player/devices", &doc, &filter);
  if (r != Result::Ok) return r;
  for (JsonVariant d : doc["devices"].as<JsonArray>()) {
    if (d["is_restricted"] | false) continue;
    const char* did = d["id"];
    if (!did) continue;
    if (!id.length() || (d["is_active"] | false)) id = did;
  }
  return Result::Ok;
}

SpotifyClient::Result SpotifyClient::checkLiked(const char* uri, bool& liked) {
  JsonDocument doc;
  Result r = request("GET", "/me/library/contains?uris=" + urlEncode(uri), &doc);
  if (r == Result::Ok) liked = doc[0] | false;
  return r;
}

SpotifyClient::Result SpotifyClient::setLiked(const char* uri, bool liked) {
  return request(liked ? "PUT" : "DELETE", "/me/library?uris=" + urlEncode(uri));
}

bool SpotifyClient::downloadImage(const char* url, uint8_t*& data, size_t& len) {
  data = nullptr;
  len = 0;
  if (ESP.getMaxAllocHeap() < 110000) api_.stop();  // two TLS sessions + a cover won't fit
  HTTPClient http;
  if (!http.begin(img_, url)) return false;
  http.useHTTP10(true);
  http.setTimeout(10000);
  int code = http.GET();
  int size = http.getSize();
  Serial.printf("[art] GET %d, %d bytes, free heap %u, largest block %u\n", code, size, ESP.getFreeHeap(),
                ESP.getMaxAllocHeap());
  if (code != 200 || size <= 0 || size > MAX_ART_BYTES || ESP.getMaxAllocHeap() < (uint32_t)size + 6000) {
    Serial.println("[art] skipped (HTTP error, too big, or not enough memory)");
    http.end();
    return false;
  }
  uint8_t* buf = (uint8_t*)malloc(size);
  if (!buf) { http.end(); return false; }
  WiFiClient* s = http.getStreamPtr();
  size_t got = 0;
  uint32_t last = millis();
  while (got < (size_t)size && millis() - last < 10000) {
    size_t avail = s->available();
    if (avail) {
      got += s->readBytes(buf + got, min(avail, (size_t)size - got));
      last = millis();
    } else if (!s->connected()) {
      break;
    } else {
      delay(2);
    }
  }
  http.end();
  if (got != (size_t)size) {
    free(buf);
    return false;
  }
  data = buf;
  len = got;
  return true;
}
