#pragma once
// =====================================================================
//  Template for your personal settings.
//  Copy this file to include/secrets.h and fill it in.
//  secrets.h is listed in .gitignore, so it never gets uploaded.
// =====================================================================

// Wi-Fi networks (2.4 GHz). The remote joins whichever is in range.
// You can also add networks later from your phone (setup hotspot).
#define WIFI_NETWORKS {                          \
    {"YOUR_WIFI_NAME", "YOUR_WIFI_PASSWORD"},     \
    {"YOUR_PHONE_HOTSPOT", "HOTSPOT_PASSWORD"},   \
}

// developer.spotify.com/dashboard -> your app -> Settings
#define SPOTIFY_CLIENT_ID      "YOUR_CLIENT_ID"
// Only needed for the same-Wi-Fi login; QR pairing works without it.
#define SPOTIFY_CLIENT_SECRET  "YOUR_CLIENT_SECRET"

// Password for firmware updates over Wi-Fi ("" disables them).
// Put the same value in secrets.ini (see example-secrets.ini) for PlatformIO uploads.
#define OTA_PASSWORD "change-me"

// Optional: use a different pairing page than the one in config.h
// #define PAIR_PAGE_URL "https://yourname.github.io/your-repo/pair/"
