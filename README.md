# Cyberdeck

A handheld ESP32 "cyberdeck" built around a single 4" capacitive-touch TFT. It
boots into a **launcher hub** and lets you tap-to-switch between small apps that
share the same display, touch panel, and SD card:

| App | What it is | Where it lives |
|-----|-----------|----------------|
| 🎵 **Music** | Bluetooth A2DP MP3 player — plays tracks off the SD card, streams to any BT headphones, shows a touch song list + album art | [`mp3/`](mp3/) — its own repo: **[ESP32_Music_Player](https://github.com/marybadalyan/ESP32_Music_Player)** |
| 🐣 **Task Manager** | "Blobby" — a virtual pet that reflects your to-do state, rendered with LVGL | [`UI/PixelPet_TaskManager/`](UI/PixelPet_TaskManager/) (part of this repo) |
| 🎮 **Game** | An Apple-Knight-style platformer | *not published yet (see [Game](#game-not-yet-public))* |

Alongside the firmware there's **host-side tooling** to prototype the UI on your
desktop and to fill the SD card with music.

---

<p>
  <img src="image.png" alt="Launcher hub" width="240">
  <img src="image-1.png" alt="Task Manager (Blobby)" width="240">
  <img src="image-2.png" alt="Music player" width="240">
</p>


## What's in this repo

```
Cyberdeck/
├── platformio.ini            # build environments for every app (Music / Home / Game)
├── src/                      # empty anchor dir PlatformIO needs for build_src_filter
├── tools/game_include.py     # build helper for the Game env
│
├── mp3/                      # 🎵 Music firmware  → SEPARATE REPO (git submodule)
├── UI/
│   ├── home.py               # 🖥️ desktop simulator of the launcher hub (pygame)
│   └── PixelPet_TaskManager/ # 🐣 Task Manager firmware (lives in this repo)
└── OTA/                      # 🐍 Spotify → MP3 song-fetching pipeline (host-side)
```

> **The `mp3/` folder is a Git submodule** pointing at the separate
> **[ESP32_Music_Player](https://github.com/marybadalyan/ESP32_Music_Player)**
> repo. Everything else (Task Manager, tools) is committed directly here, so you
> only need the submodule if you want to build the **Music** app.
>
> **Clone with the submodule in one shot:**
> ```bash
> git clone --recurse-submodules https://github.com/marybadalyan/Cyberdeck.git
> ```
> **Already cloned without it?** Fetch it from the repo root:
> ```bash
> git submodule update --init
> ```
> Until you do, `mp3/` stays empty and only the Music build is affected.

---

## Hardware

One ESP32 drives everything. All apps target the same panel and wiring.

| Part | What it is | Link |
|------|-----------|------|
| **Display** | Hosyond 4" 320×480 capacitive-touch TFT (ST7796 driver, on-board microSD slot) | [Amazon](https://www.amazon.com/Hosyond-320x480-Capacitive-Display-Mega2560/dp/B0CRGQN58D) |
| **MCU** | Hosyond ESP32-WROOM-32 dev board (4 MB flash; PSRAM used by the LVGL task manager) | [Amazon](https://www.amazon.com/Hosyond-ESP-WROOM-32-Development-Microcontroller-Compatible/dp/B0C7C2HQ7P) |
| **Headphones** | Any Bluetooth A2DP sink (tested on Sony WH-1000XM4) — *Music app only* | — |
| **Storage** | microSD card, FAT32 formatted | — |

### Pin configuration

The SD card and TFT **share the VSPI bus** (a mutex serializes access so SD reads
and TFT writes never collide). Touch is on its own I²C bus.

**VSPI bus — SD + TFT (both apps):**

| Signal | ESP32 GPIO |
|--------|-----------|
| SCLK   | 18 |
| MISO   | 19 |
| MOSI   | 23 |
| SD CS  | 5  |
| TFT CS | 15 |
| TFT DC | 2  |
| TFT RST| 4  |

**Touch + backlight (differs per app):**

| Signal | 🎵 Music (FT6236) | 🐣 Task Manager (GT911) |
|--------|:-----------------:|:-----------------------:|
| I²C SDA | 21 | 21 |
| I²C SCL | 22 | 22 |
| Touch RST | 33 | 33 |
| Touch INT | 34 | 34 |
| I²C address | `0x38` | `0x5D`/`0x14` (auto) |
| TFT backlight (BL) | 27 | 32 |

> All display/SPI pins are set as build flags in [platformio.ini](platformio.ini)
> (they override TFT_eSPI's `User_Setup.h`). SD, touch, and backlight pins are
> defined at the top of each app's `main.cpp`. The Music app's full wiring,
> audio pipeline, and SD-card format are documented in its own repo:
> **[ESP32_Music_Player](https://github.com/marybadalyan/ESP32_Music_Player)**
> ([mp3/README.md](mp3/README.md)).

---

## Prerequisites

- **[PlatformIO](https://platformio.org/install)** — VS Code extension or CLI (`pip install platformio`)
- **Python 3** with `pygame` + `Pillow` — for the desktop simulator (`pip3 install pygame pillow`)
- **yt-dlp + FFmpeg** — for the song-fetching tools (`brew install yt-dlp ffmpeg`)

---

## Building and flashing the firmware

Each app is a separate PlatformIO **environment** in [platformio.ini](platformio.ini).
**Always run these from the Cyberdeck repo root** — PlatformIO reads the root
`platformio.ini` and reaches into the subfolders itself. Pick the env with `-e`:

```bash
# 🐣 Task Manager  (Blobby pet, LVGL) — no extra setup
pio run -e Home -t upload

# 🎵 Music player — needs the mp3/ submodule first (see step 0 below)
pio run -e Music -t upload

# watch serial output after flashing
pio device monitor
```

There is a single `src/` anchor directory that stays empty on purpose — every
environment uses `build_src_filter` to pull its real sources from the right
subfolder (`mp3/src`, `UI/PixelPet_TaskManager/src_lvgl`, …). See the comments
in [platformio.ini](platformio.ini) for the details.

> **Serial port:** the `Home` env pins `upload_port`/`monitor_port` to
> `/dev/cu.usbserial-3`. Change those two lines to match your board's port
> (`pio device list` will show it).

### Music player

The Music app is maintained in a **separate repo** and included here as the
`mp3/` submodule, so building it from Cyberdeck takes one extra step.

> [!IMPORTANT]
> **Step 0 — pull in the submodule (once, from the repo root):**
> ```bash
> git submodule update --init
> ```
> A fresh `git clone` leaves `mp3/` **empty**. Skip this and `pio run -e Music`
> fails with confusing *"file not found"* errors on `mp3/src` / `mp3/lib` —
> **not** a real build problem, just an un-fetched submodule.

```bash
git submodule update --init      # step 0: fetch mp3/  (skip if already done)
pio run -e Music -t upload       # build + flash — from the Cyberdeck root
```

**Why the two repos don't collide:** `mp3/` ships its *own* `platformio.ini` for
building ESP32_Music_Player standalone. PlatformIO only ever reads the
`platformio.ini` in the directory you run `pio` from, so from the Cyberdeck root
the submodule's config is ignored — no conflict. The trade-off: the Music
`build_flags`/`lib_deps` are duplicated in Cyberdeck's `[env:Music]`, so if the
upstream repo changes pins or lib versions, re-sync that block by hand.

The firmware's full hardware wiring, the SD-card audio/album-art format, and
troubleshooting all live in its own repo:
👉 **[ESP32_Music_Player](https://github.com/marybadalyan/ESP32_Music_Player)** ([mp3/README.md](mp3/README.md))

In short: MP3s + `.rgb565` album art go on a FAT32 SD card, and the firmware
decodes MP3 → PCM on one core while streaming SBC over Bluetooth on the other.

### Game *(not yet public)*

[platformio.ini](platformio.ini) also defines an `env:Game` that builds a
platformer from a `lemon dame/` folder. Those sources aren't part of this repo
yet, so `pio run -e Game` won't build until they're added. Everything else works
without them.

---

## Just want the Task Manager?

If you only care about the 🐣 Blobby Task Manager and want to strip the rest out,
delete the music/game pieces and their `platformio.ini` sections:

**Delete these files/folders:**

| Path | Why |
|------|-----|
| [`mp3/`](mp3/) + [`.gitmodules`](.gitmodules) | Music firmware submodule |
| [`OTA/`](OTA/) | Spotify → MP3 song pipeline (Music-only) |
| [`tools/game_include.py`](tools/game_include.py) | Build helper for the Game env |
| `lemon dame/` | Game sources (if present) |
| [`UI/home.py`](UI/home.py) | Launcher hub simulator — only needed to switch *between* apps |

```bash
git rm -r mp3 OTA tools UI/home.py .gitmodules
```

**Then edit [platformio.ini](platformio.ini):** delete the `[env:Music]` and
`[env:Game]` blocks (and the `extra_scripts = pre:tools/game_include.py` line),
keeping only `[env:Home]`.

What's left builds and flashes the Task Manager on its own:

```bash
pio run -e Home -t upload
```

Keep the empty [`src/`](src/) dir — `[env:Home]`'s `build_src_filter` still needs
it as an anchor.

---

## Host-side tools

### 🖥️ UI simulator — [`UI/home.py`](UI/home.py)

A pygame mock of the 480×320 launcher hub so you can iterate on the navigation
and screens on your laptop before flashing anything. A right-edge pull tab opens
a nav drawer to switch between Home / Tasks / Music, and it runs the Blobby pet
in-process.

```bash
python3 UI/home.py
```

### 🐍 Song pipeline — [`OTA/`](OTA/)

Python scripts to get music onto the device, sourced from your Spotify library:

- [`spotify_exporter.py`](OTA/spotify_exporter.py) — export your playlists to `Playlist | Artist | Title` CSV
- [`1_search.py`](OTA/1_search.py) / [`2_download.py`](OTA/2_download.py) — search + download matches for the exported tracks
- [`organize_playlists.py`](OTA/organize_playlists.py) — sort downloads into per-playlist folders

Downloaded MP3s are then converted to the SD-card format (MP3 + `.rgb565` art)
using the tooling documented in the
**[ESP32_Music_Player](https://github.com/marybadalyan/ESP32_Music_Player)** repo.

---

## License

See the [ESP32_Music_Player](https://github.com/marybadalyan/ESP32_Music_Player)
repo for the Music app's license; the rest of this repo is provided as-is.
