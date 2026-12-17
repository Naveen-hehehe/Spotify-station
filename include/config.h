#pragma once
#define FW_VERSION "6.0"

// Personal settings (Wi-Fi, Spotify keys, update password) are kept out of git.
// Copy include/secrets.example.h to include/secrets.h and fill it in.
#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#endif
// =====================================================================
//  CYD Spotify Remote - your settings
// =====================================================================

// ---- Wi-Fi ----
// Your networks live in include/secrets.h (see secrets.example.h).

// If no known network is found for 30 s, the remote opens its own Wi-Fi
// so you can add one from your phone (captive page at http://192.168.4.1).
#define SETUP_AP_NAME      "Spotify-Remote"
#define SETUP_AP_PASSWORD  "spotify123"   // 8+ characters, or "" for an open network

// ---- Spotify app (developer.spotify.com/dashboard) ----
// Must match the Redirect URI in your Spotify app settings EXACTLY.
#define SPOTIFY_REDIRECT_URI   "http://127.0.0.1:8888/callback"

// ---- Pair from anywhere with a QR code (recommended) ----
// URL of your copy of pair/index.html (e.g. GitHub Pages). Add the SAME URL as a
// Redirect URI in your Spotify app. Leave "" to use only the same-Wi-Fi web login.
// With pairing, SPOTIFY_CLIENT_SECRET isn't needed. (Override in secrets.h if you host it elsewhere.)
#ifndef PAIR_PAGE_URL
#define PAIR_PAGE_URL "https://naveen-hehehe.github.io/Spotify-station/pair/"
#endif
// Public relay that carries the one-time login code from your phone to the remote.
// Safe to use publicly: the code is useless without a secret that never leaves the device.
#define NTFY_SERVER "https://ntfy.sh"

// Hostname for mDNS: http://spotify-remote.local
#define HOSTNAME "spotify-remote"

// ---- Clock ----
// POSIX TZ string. India: "IST-5:30" (UTC+5:30). Others: "GMT0BST,M3.5.0/1,M10.5.0", "EST5EDT,M3.2.0,M11.1.0"
#define TIMEZONE   "IST-5:30"
#define CLOCK_24H  0      // 1 = 18:05, 0 = 6:05 PM

// ---- Look ----
// Tap the album art to cycle views: 0 = cover flow, 1 = spinning record, 2 = synced lyrics
#define ART_VIEW_DEFAULT  0
#define VINYL_RPM        33
#define THEME_FROM_ART    1   // background colour taken from the album art

// ---- Weather on the clock screen (Open-Meteo, free, no key) ----
// Leave "" to detect your location automatically from your internet connection,
// or set your coordinates as strings, e.g. "12.97" / "77.59" (Bengaluru).
#define WEATHER_LAT ""
#define WEATHER_LON ""

// ---- Music alarm (set time/days/playlist on the device: Menu > Alarm) ----
#define ALARM_START_VOLUME  15    // %
#define ALARM_MAX_VOLUME    60    // ramps up to this over ~2 minutes
#define ALARM_SNOOZE_MIN     9
#define ALARM_RING_MAX_MIN  30    // stop by itself after this long

// ---- Focus timer (Menu > Focus) ----
#define FOCUS_MINUTES  25
#define BREAK_MINUTES   5

// ---- Brightness ----
// Onboard light sensor (LDR on GPIO34). Turn on after checking the values it
// prints in the serial monitor: set LDR_BRIGHT/LDR_DARK to readings in a bright
// room and in the dark (the CYD's reading usually goes UP as it gets darker).
#define AUTO_BRIGHTNESS   0
#define LDR_PIN          34
#define LDR_BRIGHT      100
#define LDR_DARK       1500
#define LDR_DEBUG         0
#define NIGHT_START_HOUR 23       // between these hours brightness is capped
#define NIGHT_END_HOUR    7
#define NIGHT_MAX_LEVEL  40

// ---- Feedback for timers/alarm ----
#define LED_CUES      1   // RGB LED blinks for alarm / focus end (it is kept off otherwise)
#define SPEAKER_CUES  1   // beeps on the speaker connector (GPIO26), if a speaker is attached
#define SPEAKER_PIN  26

// ---- Wi-Fi firmware updates ----
// Browser upload at http://<remote-ip>/update (user "admin" + this password),
// or from PlatformIO with the cyd32c_ota environment. Set OTA_PASSWORD in secrets.h; "" disables both.

// ---- Polling (ms). Spotify Personal-tier quotas are per account. ----
#define POLL_ACTIVE_MS  3000    // while music is playing
#define POLL_IDLE_MS   10000    // paused / nothing playing
#define POLL_SLEEP_MS  30000    // while the screen is off

// ---- Backlight ----
#define BACKLIGHT_FULL  255
#define BACKLIGHT_DIM    40
#define DIM_AFTER_MS   120000   // dim after 2 min paused & untouched
#define OFF_AFTER_MS   600000   // off after 10 min

// ---- Gestures ----
#define DOUBLE_TAP_WAKE  1     // screen off: double-tap to wake (single taps are ignored)
#define DOUBLE_TAP_MS    450   // max gap between the two taps
#define SWIPE_MIN_PX     45    // finger travel that counts as a swipe
#define LIBRARY_TIMEOUT_MS 45000  // leave the playlist browser after this long untouched

// ---- GT911 touch (ESP32-2432S032C) ----
#define TOUCH_SDA  33
#define TOUCH_SCL  32
#define TOUCH_INT  21
#define TOUCH_RST  25
#define TOUCH_RAW_W 240
#define TOUCH_RAW_H 320
// If taps land in the wrong place, watch the serial monitor (TOUCH_DEBUG)
// and flip these until "mapped" matches where you touched (0,0 = top-left).
#define TOUCH_SWAP_XY   0
#define TOUCH_INVERT_X  0
#define TOUCH_INVERT_Y  0
#define TOUCH_DEBUG     1

// Largest album-art JPEG we'll download (bytes). Spotify's 300px art is ~20-50 KB.
#define MAX_ART_BYTES 100000
