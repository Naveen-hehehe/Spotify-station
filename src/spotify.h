#pragma once
#include <Arduino.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include "state.h"

// Minimal Spotify Web API client: auth-code login, token refresh,
// player state, playback commands and "Liked Songs" (/me/library).
class SpotifyClient {
 public:
  enum class Result : uint8_t { Ok, NoContent, AuthLost, RateLimited, HttpError, NetError };

  void begin();
  bool authorized() const { return refreshToken_.length() > 0; }

  String authorizeUrl();
  bool exchangeCode(const String& code, const String& state, String& err);
  void logout(const String& reason = "");

  // QR pairing (PKCE): startPkce() returns the code_challenge for the authorize URL.
  String startPkce();
  bool exchangePkce(const String& code, const char* redirectUri, String& err);
  void dropApiConnection();

  const String& lastError() const { return lastError_; }
  int lastHttpCode() const { return lastHttpCode_; }
  uint32_t retryAfterMs() const { return retryAfterMs_; }

  Result getPlayer(PlayerState& out);
  Result command(const char* method, const String& path);
  Result commandJson(const char* method, const String& path, const String& body);
  Result getList(BrowseKind kind, const char* playlistId, int offset, ListItem* items, int maxItems,
                 int& count, int& total);
  Result firstDeviceId(String& id);
  // First item of the queue ("up next"): title, uri, 64 px cover URL.
  Result getQueueNext(char* title, size_t tn, char* uri, size_t un, char* thumbUrl, size_t thn,
                      char* artist = nullptr, size_t an = 0, uint32_t* durationMs = nullptr);
  Result checkLiked(const char* uri, bool& liked);
  Result setLiked(const char* uri, bool liked);
  bool downloadImage(const char* url, uint8_t*& data, size_t& len);

 private:
  enum class TokenResult : uint8_t { Ok, Rejected, NetError };
  Result ensureToken();
  TokenResult tokenRequest(const String& body, String& err, bool basicAuth);
  void setPkce(bool on);
  Result request(const char* method, const String& path, JsonDocument* out = nullptr,
                 JsonDocument* filter = nullptr, const String* body = nullptr);

  WiFiClientSecure api_;   // api.spotify.com, kept alive
  WiFiClientSecure auth_;  // accounts.spotify.com (token)
  WiFiClientSecure img_;   // i.scdn.co covers
  String verifier_;
  bool pkce_ = false;
  Preferences prefs_;
  String refreshToken_;
  String accessToken_;
  String oauthState_;
  String lastError_;
  uint32_t tokenObtainedAt_ = 0;
  uint32_t tokenLifetimeMs_ = 0;
  uint32_t retryAfterMs_ = 0;
  int lastHttpCode_ = 0;
};

String urlEncode(const String& s);
// Copy UTF-8 into ASCII for the built-in fonts (folds accents, smart quotes).
void copyAscii(char* dst, size_t n, const char* src);
