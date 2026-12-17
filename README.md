# CYD Spotify Station

A phone-free music and desk companion for the **ESP32-2432S032C** (3.2" Cheap Yellow Display).
Spotify keeps playing on your phone, PC or speaker. This screen is the remote, so the phone can stay in another room.

**Pair from anywhere:** scan a QR code with your phone on any network (mobile data is fine). Same Wi-Fi is no longer needed.

**Home screen** (what you see by default, neo-brutalist style)
- Big clock and date, plus a weather widget. Your location is detected automatically, no setup needed.
- Now-playing card with the cover and a play/pause button.
- 8 apps: **Music, Library, Favs, Weather, Alarm, Focus, Sleep, Settings**.

**Music player**
- Cover flow with the previous / next tracks, or a spinning vinyl record, or synced lyrics.
- Album-coloured background and a frosted control bar.
- **Drag the progress bar** to seek, with a live preview.

**Other apps**
- **Weather:** now, feels-like, humidity, wind, 4-day forecast.
- **Alarm:** wake to music. **Focus:** Pomodoro timer. **Sleep:** fade-out timer.
- **Favs:** 4 pinned playlists.
- **Settings:** art view, brightness, shuffle/repeat, playback device, Wi-Fi, firmware.

**Firmware updates over Wi-Fi:** from your browser, or from PlatformIO.

## Setup

### 1. Spotify app
1. Go to https://developer.spotify.com/dashboard → **Create app**.
2. **Redirect URI:** `http://127.0.0.1:8888/callback`, exactly as written.
3. Tick **Web API** and save.
4. Copy the **Client ID** and **Client secret** from Settings.

Spotify Premium is required for playback control.

### 2. Get the code and add your secrets
```bash
git clone https://github.com/Naveen-hehehe/Spotify-station.git
cd Spotify-station
cp include/secrets.example.h include/secrets.h      # Wi-Fi, Spotify client ID/secret, OTA password
cp example-secrets.ini secrets.ini                   # same OTA password, for wireless uploads
```
`secrets.h` and `secrets.ini` are in `.gitignore`, so your passwords never reach GitHub. Everything else (timezone, alarm, brightness...) is in `include/config.h`.

To update later: `git pull`, then build and flash. To go back a version: `git log --oneline`, then `git checkout <commit>` (and `git checkout main` to return).

### 3. Flash
```bash
pio run -t upload && pio device monitor
```
### Updating over Wi-Fi (no USB cable)
You only need USB for the very first flash. After that, use either method:
- **Browser:**
  1. Build in PlatformIO (✓ button).
  2. Open `http://<remote-ip>/update`. The IP is at the bottom of the Home screen and in Settings.
  3. Log in with user `admin` and your `OTA_PASSWORD`.
  4. Choose `.pio/build/cyd32c/firmware.bin` → **Upload & install**.
  The screen shows a progress bar and the remote restarts by itself.
- **PlatformIO:** `pio run -e cyd32c_ota -t upload`. This uses the same password, set in `upload_flags`.

If the build ever says the program is too big for the partition, change `min_spiffs.csv` to `huge_app.csv` in `platformio.ini`. You lose Wi-Fi updates but get 3 MB of space.

### 4. Connect Spotify

#### Option A: QR pairing, from any network (recommended)
You do this setup once. It takes about 5 minutes and is free.
1. **Host the pairing page:**
   1. This repo already contains it at `pair/index.html`.
   2. On GitHub, go to **Settings → Pages → Build and deployment → Deploy from a branch → `main` / `(root)` → Save**. Pages needs a public repo on a free account.
   3. After a minute it's live at **`https://naveen-hehehe.github.io/Spotify-station/pair/`**. Open it: it shows the exact URL to copy.
2. In the Spotify dashboard, open your app → **Settings → Redirect URIs** and add that exact URL (keep the existing `127.0.0.1` one too).
3. `PAIR_PAGE_URL` in `include/config.h` already points at that address, so just build and flash. If you host the page somewhere else, override it in `secrets.h`.
4. The remote now shows a **QR code**. Scan it with your phone camera and log in to Spotify. The remote starts by itself a few seconds later.

**How it works:**
- The QR code opens your page, which sends you to Spotify's real login.
- Spotify hands a one-time code back to your page. The page drops it on a random, single-use channel on **ntfy.sh** (a free public message relay).
- The remote picks the code up from there and exchanges it for a login using a secret that never leaves the device (**PKCE**). The code is useless to anyone else, and your Spotify client secret isn't needed.
- The QR code refreshes every 10 minutes. If you run your own ntfy server, change `NTFY_SERVER` in `config.h` and `NTFY` in `pair/index.html`.

Why not a "spotify.com/pair" code like Android TV? Spotify uses that device-code flow for its own TV apps, but doesn't offer it to third-party developers, so this page-and-relay setup is the closest equivalent.

#### Option B: same Wi-Fi (no GitHub needed)
If `PAIR_PAGE_URL` is empty, the remote shows an address instead.
1. Open that address on a phone or PC on the same Wi-Fi.
2. Tap **Log in with Spotify**.
3. Copy the "can't be reached" page's address and paste it into the box.

This option needs the client secret in `config.h`. It's also always available from the QR screen ("Same Wi-Fi? Open http://…").

Spotify expires logins after 6 months; the remote shows the QR or address again when that happens.

### 5. First-boot checks
- **Colours:** the boot screen should show RED/GREEN/BLUE on black. If not, see the comments in `platformio.ini` (inversion / BGR / ILI9341).
- **Touch:** the serial monitor prints `down=(x,y)` for every tap. The top-left corner should be about (0,0) and the bottom-right about (239,319). Otherwise flip `TOUCH_SWAP_XY` / `TOUCH_INVERT_X` / `TOUCH_INVERT_Y`.

## Using it

### Home (neo-brutalist)
Cream graph paper, thick black outlines, hard shadows and flat colour blocks.

```
 THU 17 DEC  ALARM 7:00          ▂▄▆█   ← day / alarm · Wi-Fi strength (✕ = offline)
┏━━━━━━━━━━━━━━━━━━━━━━━━━━━━┓
┃  7:18 [PM]        ┏━━━━━━┓  ┃   yellow time card · weather box
┃                   ┃ ☀ 27°┃  ┃
┗━━━━━━━━━━━━━━━━━━━┗━━━━━━┛━━┛
 [NOW PLAYING]
┏━━━━━━━━━━━━━━━━━━━━━━━━━━━━┓
┃ ┏━━━━┓ Song title          ┃   cover · title · artist
┃ ┃art ┃ Artist              ┃
┃ ┗━━━━┛ [◀][ ❚❚ ][▶][♥]     ┃   previous · play/pause · next · like
┗━━━━━━━━━━━━━━━━━━━━━━━━━━━━┛
 [MUSIC][LIBRARY][FAVS][WEATHER]   app tiles
 [ALARM][FOCUS ][SLEEP][ SETUP ]
```
| Tap | Does |
|---|---|
| Time card / weather box | Alarm / Weather |
| Now-playing card | open the player (Favs if nothing is playing) |
| ◀ ❚❚ ▶ ♥ | previous, play/pause, next, like — without leaving Home |
| App tiles | open the app |
| Swipe up / left | Library / player |

Messages (focus timer, errors, toasts) appear in the top strip as a black tag.

### Music player
| Gesture | Does |
|---|---|
| Tap the centre art | cycle **Cover flow → Vinyl → Lyrics** |
| Tap a side card, or swipe right / left | previous / next track |
| **Press and drag the progress bar** | seek. The knob grows and the time updates live; it jumps when you let go |
| Tap ♥ | add to / remove from Liked Songs |
| Bottom bar | volume −, previous, play/pause, next, volume + |
| Tap the house icon (top-left), or swipe down | Home |
| Top-right bars | Wi-Fi signal strength (✕ = offline) |
| Tap "On <device>" in the status bar | switch playback device |
| Swipe up | Library |

### Library and Favs
- **Library:** tap a playlist to see its songs, and tap a song to play from there. In a playlist, ▶ plays from the top and the shuffle icon shuffle-plays. **Long-press a playlist to pin it** to Favs.
- **Favs:** tap a tile to play it, long-press to unpin.
- When playback starts, the remote switches to the player by itself.

### Weather
- Shows current conditions, feels-like, humidity, wind and a 4-day forecast. Tap the page to refresh.
- Location comes from your internet connection (ip-api.com). Set `WEATHER_LAT` / `WEATHER_LON` if it guesses the wrong city.

### Settings
| Row | Tap does |
|---|---|
| Art view | cover flow / vinyl / lyrics |
| Brightness | Auto (or High) / Medium / Low |
| Shuffle / Repeat | toggle (while music is playing) |
| Play on | pick a Spotify device |
| Wi-Fi | shows the network; manage networks at `http://<ip>/wifi` |
| Firmware | shows the update address |

### Sleep
Pick 15 / 30 / 45 / 60 / 90 min or Off. The music fades over the last 20 s, pauses, and the volume is restored for next time.

### Alarm
- Use H−/H+/M−/M+ to set the time. Changing the time also turns the alarm on.
- Tap the rows to toggle **On/Off**, change **Days** (every day / weekdays / weekends) and pick the **Music** (one of your favourites, or chime only).
- When it rings, the screen lights up and the favourite starts at `ALARM_START_VOLUME`. The volume rises by 5% every 15 s up to `ALARM_MAX_VOLUME`.
- **Snooze** pauses for 9 minutes. **Stop** keeps the music playing.
- The alarm needs Spotify open somewhere (for example, your phone on the charger). The beep and LED work regardless, if a speaker is attached.

### Focus timer
- **Start** begins a 25-minute session (`FOCUS_MINUTES`) and plays your chosen focus favourite. Tap "Music" to pick one.
- When the session ends, the music pauses for a 5-minute break and you get a chime and a green blink. When the break ends, you get another chime.
- Today's session count is kept on the device.

### Lyrics
Synced lyrics come from LRCLIB (lrclib.net), a free community database. Popular songs are usually there. When there's no match, you'll see "No synced lyrics". The display only has Latin characters, so lyrics in other scripts show as `?`.

## Away from home
The remote talks to Spotify's servers, never directly to your phone, so **they don't need to share a network**. The remote just needs internet:
- Add your phone hotspot to `WIFI_NETWORKS` in `secrets.h` (set the hotspot band to **2.4 GHz**).
- Or: if no saved network is in range for 30 s, the remote opens its own Wi-Fi **Spotify-Remote** (password `spotify123`). Join it from your phone, and a page pops up where you can add networks. Manage them later at `http://<remote-ip>/wifi`.

## Brightness
- **Auto-dim:** dims after 2 min of inactivity and turns off after 10 min. The home screen stays dim instead of turning off. While off, a **double-tap** wakes it (`DOUBLE_TAP_WAKE`).
- **Night cap:** between `NIGHT_START_HOUR` and `NIGHT_END_HOUR`, brightness is capped at `NIGHT_MAX_LEVEL`.
- **Light sensor:**
  1. Set `LDR_DEBUG 1` and `AUTO_BRIGHTNESS 1`.
  2. Note the readings in a bright room and in the dark.
  3. Enter them as `LDR_BRIGHT` / `LDR_DARK`.
- **RGB LED:** forced off at boot. It only blinks for alarm and focus cues (`LED_CUES`).

## Files
```
platformio.ini     board, display pins, partitions, OTA env
include/config.h   all settings
src/main.cpp       screens, gestures, alarm/focus/sleep timers, brightness (core 1)
src/net.cpp        Wi-Fi + setup pages, Spotify polling, history/queue, lyrics, weather, OTA (core 0)
src/spotify.cpp    Spotify Web API client
src/ui.cpp         all drawing: theme gradient, cover flow, vinyl, lyrics, lists, menu, alarm, focus
src/state.h        data shared between the two cores
```

## Hardware upgrades worth doing
- **Rotary encoder (KY-040):** a real volume knob, and the most "phone-free" upgrade.
- **Small 8 Ω speaker** on the SPEAK connector, for alarm and focus chimes without Spotify.
- **MPU6050:** flip the device face-down to pause.
- **LiPo + TP4056:** take it to another room.

## Speed notes
- **Skipping is instant.** The player switches straight to the up-next song (title, artist, cover) from the queue; Spotify confirms in the background. The sharp cover replaces the small one about a second later, in one swap.
- **One connection stays open.** The remote keeps its connection to Spotify open between requests, which saves about a second per command. Replies are read in blocks instead of byte by byte.
- **Serial timings:** the monitor prints `[api] GET /me/player 200 in 180 ms (reused)`, so you can see how long each request takes.

## Troubleshooting
- **QR scans but the remote never pairs:** check that the Redirect URI in the Spotify dashboard is *exactly* your page URL, trailing slash included, and that the serial monitor shows `[pair]` polls. If the phone shows "Couldn't reach the remote", its network is blocking ntfy.sh.
- **Cover art missing:** check the serial monitor for `[art]` lines. They show the HTTP result, the image size and free memory. The remote retries 3 times, then shows an enlarged version of the small cover instead.
- **Weather shows "..." forever:** check the serial monitor for `[weather]` lines. Location detection needs internet access to ip-api.com.

## Known limits
- Built-in fonts are ASCII only, so non-Latin titles and lyrics show `?`.
- TLS doesn't verify certificates (`setInsecure`).
- On the Personal tier, Liked Songs can't be played as a single list, so the remote queues up to 30 songs from the one you tap.
