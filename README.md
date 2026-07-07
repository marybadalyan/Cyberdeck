# Cyberdeck

A handheld ESP32 "cyberdeck" built around a single 4" capacitive-touch TFT.
It ships as **two build variants** you flash from the same repo — pick one with
the PlatformIO `-e` flag:

| Variant | PlatformIO env | What it does | Sources |
|---------|:--------------:|--------------|---------|
| 🎵🐣 **Task + Music** | `Music` | Combined firmware. Boots into a **launcher hub**; tap a tile to enter the Bluetooth MP3 **music player** or the **Blobby** task-manager pet. | this repo's [`src/`](src/) |
| 🐣 **Task Manager only** | `Home` | Standalone **PixelPet** task manager (LVGL UI), no music player. | [`UI/PixelPet_TaskManager/`](UI/PixelPet_TaskManager/) |

Both target the same board, panel, and wiring — you just flash a different env.

---

<p>
  <img src="image.png" alt="Launcher hub" width="240">
  <img src="image-1.png" alt="Task Manager (Blobby)" width="240">
  <img src="image-2.png" alt="Music player" width="240">
</p>

---

## What's in this repo

```
Cyberdeck/
├── platformio.ini              # the two build variants: env:Music / env:Home
├── src/                        # 🎵🐣 TASK + MUSIC sources (built by env:Music)
│   ├── main.cpp                #    launcher + music player + Blobby, combined
│   ├── blobby.{cpp,h}          #    Blobby task-manager screen
│   ├── blobby_sprites.h        #    baked sprite atlas  (from tools/bake_sprites.py)
│   ├── fonts_lowres.h          #    baked TFT fonts      (from tools/bake_font_vlw.py)
│   ├── stb_image.h, lv_conf.h  #    helpers
│   └── main.cpp includes minimp3.h → borrowed from the mp3/ submodule
│
├── data/                       # MP3s + .rgb565 album art to copy onto the SD card
├── tools/                      # asset bakers: bake_sprites.py, bake_font_vlw.py
│
├── mp3/                        # 🔗 git submodule → ESP32_Music_Player (SEPARATE REPO)
│                               #    Music variant borrows its minimp3 decoder (mp3/lib)
├── UI/
│   ├── home.py                 # 🖥️ desktop simulator of the launcher hub (pygame)
│   └── PixelPet_TaskManager/   # 🐣 TASK-MANAGER-ONLY sources (built by env:Home)
└── OTA/                        # 🐍 Spotify → MP3 song-fetching pipeline (host-side)
```

### The `mp3/` submodule — which is which

The `mp3/` folder is a **git submodule** pointing at a separate repo,
**[ESP32_Music_Player](https://github.com/marybadalyan/ESP32_Music_Player)**.
It matters *only for the Music variant*, and only in a small way:

- **Cyberdeck's combined firmware lives in this repo's own [`src/`](src/)** — not
  in the submodule. `env:Music` builds `src/main.cpp` (launcher + player + Blobby).
- From the submodule, Cyberdeck borrows **just the `minimp3` decoder library**
  (`mp3/lib`), wired in via `lib_extra_dirs = mp3/lib` in `platformio.ini`.
- The submodule *also* contains its own standalone `src/main.cpp` (the plain
  music player). **Cyberdeck never builds that file** — the two `main.cpp`s look
  similar but are independent, so editing one never affects the other.

> [!IMPORTANT]
> **`env:Home` (task-manager-only) needs no submodule at all.**
> **`env:Music` needs the submodule fetched** (for `minimp3`). A fresh
> `git clone` leaves `mp3/` empty; until you fetch it, `pio run -e Music` fails
> with confusing *"file not found"* errors on `mp3/lib` — that's just the
> un-fetched submodule, not a real build error.

**Clone with the submodule in one shot:**
```bash
git clone --recurse-submodules https://github.com/marybadalyan/Cyberdeck.git
```
**Already cloned without it?** From the repo root:
```bash
git submodule update --init
```

---

## Hardware

One ESP32 drives everything; both variants target the same panel and wiring.

| Part | What it is | Link |
|------|-----------|------|
| **Display** | Hosyond 4" 320×480 capacitive-touch TFT (ST7796 driver, on-board microSD slot) | [Amazon](https://www.amazon.com/Hosyond-320x480-Capacitive-Display-Mega2560/dp/B0CRGQN58D) |
| **MCU** | Hosyond ESP32-WROOM-32 dev board (4 MB flash; PSRAM used by the LVGL task manager) | [Amazon](https://www.amazon.com/Hosyond-ESP-WROOM-32-Development-Microcontroller-Compatible/dp/B0C7C2HQ7P) |
| **Headphones** | Any Bluetooth A2DP sink (tested on Sony WH-1000XM4) — *Music variant only* | — |
| **Storage** | microSD card, FAT32 formatted — *Music variant only* | — |

### Pin configuration

The SD card and TFT **share the VSPI bus** (a mutex serializes access so SD reads
and TFT writes never collide). Touch is on its own I²C bus.

**VSPI bus — SD + TFT:**

| Signal | ESP32 GPIO |
|--------|-----------|
| SCLK   | 18 |
| MISO   | 19 |
| MOSI   | 23 |
| SD CS  | 5  |
| TFT CS | 15 |
| TFT DC | 2  |
| TFT RST| 4  |

**Touch + backlight (differs per variant):**

| Signal | 🎵 Music (FT6236) | 🐣 Task Manager (GT911) |
|--------|:-----------------:|:-----------------------:|
| I²C SDA | 21 | 21 |
| I²C SCL | 22 | 22 |
| Touch RST | 33 | 33 |
| Touch INT | 34 | 34 |
| I²C address | `0x38` | `0x5D`/`0x14` (auto) |
| TFT backlight (BL) | 27 | 32 |

> **Where each pin is set:** the display/SPI pins are `build_flags` in
> [platformio.ini](platformio.ini) (they override TFT_eSPI's `User_Setup.h`).
> SD, touch, and backlight pins are `#define`d at the top of the source
> (`src/main.cpp` for Music, `UI/PixelPet_TaskManager/src_lvgl/` for the task
> manager). See [Configuration](#configuration--changing-things) below.

---

## Prerequisites

- **[PlatformIO](https://platformio.org/install)** — VS Code extension or CLI (`pip install platformio`)
- **Python 3** with `pygame` + `Pillow` — for the desktop simulator (`pip3 install pygame pillow`)
- **yt-dlp + FFmpeg** — for the song-fetching tools (`brew install yt-dlp ffmpeg`)

---

## Building and running

Both variants are PlatformIO environments in [platformio.ini](platformio.ini).
**Always run `pio` from the Cyberdeck repo root** — PlatformIO reads the root
`platformio.ini` and reaches into the subfolders itself. Choose the variant with `-e`:

```bash
# 🐣 TASK MANAGER ONLY  — no submodule needed
pio run -e Home  -t upload

# 🎵🐣 TASK + MUSIC     — fetch the submodule first (see below)
git submodule update --init          # once, gets minimp3 into mp3/lib
pio run -e Music -t upload

# watch serial output after flashing (either variant)
pio device monitor
```

> **Serial port:** `env:Home` pins `upload_port`/`monitor_port` to
> `/dev/cu.usbserial-3`. Change those two lines in `platformio.ini` to match your
> board (`pio device list` shows the port). `env:Music` uses PlatformIO's
> auto-detect.

Each env uses `build_src_filter` to compile only its own sources: `env:Music`
takes everything in `src/`; `env:Home` ignores `src/` and pulls
`UI/PixelPet_TaskManager/src_lvgl/` instead. See the comments in
[platformio.ini](platformio.ini).

---

## Configuration — changing things

Everything you'd commonly tweak, and where it lives:

| Want to change… | Where | How |
|-----------------|-------|-----|
| **Bluetooth headphone name** (Music) | [src/main.cpp](src/main.cpp) `a2dp.start("WH-1000XM4")` | Set it to your headphones' name **exactly** as it appears in your phone's Bluetooth list. |
| **Upload / monitor serial port** | [platformio.ini](platformio.ini) → `[env:Home]` `upload_port` / `monitor_port` | Match your board (`pio device list`). `env:Music` auto-detects. |
| **Display / SPI pins & driver** | [platformio.ini](platformio.ini) `build_flags` (`-DTFT_*`, `-DST7796_DRIVER`, …) | Override once per env; these replace TFT_eSPI's `User_Setup.h`. |
| **SD / touch / backlight pins** | top of [src/main.cpp](src/main.cpp) (`SD_CS`, `CTP_SDA/SCL/RST/INT`) for Music; `src_lvgl/` for the task manager | Plain `#define`s. |
| **The music itself** | [data/](data/) → SD card | See [Adding your own music](#adding-your-own-music). |
| **Blobby sprites / fonts** (Music) | [tools/bake_sprites.py](tools/bake_sprites.py), [tools/bake_font_vlw.py](tools/bake_font_vlw.py) | Re-bake to regenerate `src/blobby_sprites.h` / `src/fonts_lowres.h`. |

---

## Adding your own music

The Music firmware reads tracks from the **SD card root** — it scans for `.mp3`
files and shows the matching album art from a `.rgb565` file **with the same base
name** (`/song.mp3` → `/song.rgb565`). [`data/`](data/) is the staging folder on
your computer:

```bash
# copy the audio + art onto a FAT32 card (files must be in the card's ROOT)
cp data/*.mp3 data/*.rgb565 /Volumes/<SD_CARD>/
```

> macOS AppleDouble files (`._Name.mp3`) are skipped by the firmware but waste
> space — clean them off the card. `data/*.rgb565` is git-ignored (it's generated
> art), so it isn't committed.

To fetch new songs from Spotify and convert album art to `.rgb565`, use the
[host-side tools](#host-side-tools) plus the conversion tooling documented in the
**[ESP32_Music_Player](https://github.com/marybadalyan/ESP32_Music_Player)** repo
([mp3/README.md](mp3/README.md)), which also covers the full audio pipeline and
troubleshooting.

---

## Just want the Task Manager?

`env:Home` already builds standalone (it never touches `src/` or the submodule),
so you can flash it as-is. To *strip the repo down* to only the task manager,
delete the Music/host pieces and the `[env:Music]` block:

**Delete these:**

| Path | Why |
|------|-----|
| [`src/`](src/), [`data/`](data/), [`tools/`](tools/) | Music variant sources, audio staging, asset bakers |
| [`mp3/`](mp3/) + [`.gitmodules`](.gitmodules) | Music-player submodule |
| [`OTA/`](OTA/) | Spotify → MP3 song pipeline (Music-only) |
| [`UI/home.py`](UI/home.py) | Launcher-hub simulator — only needed to switch *between* apps |

```bash
git rm -r src data tools mp3 OTA UI/home.py .gitmodules
```

**Then edit [platformio.ini](platformio.ini):** delete the `[env:Music]` block,
keeping only `[env:Home]`. What's left builds and flashes the task manager:

```bash
pio run -e Home -t upload
```

---

## Host-side tools

### 🖥️ UI simulator — [`UI/home.py`](UI/home.py)

A pygame mock of the 480×320 launcher hub so you can iterate on navigation and
screens on your laptop before flashing. A right-edge pull tab opens a nav drawer
to switch between Home / Tasks / Music, and it runs the Blobby pet in-process.

```bash
python3 UI/home.py
```

### 🐍 Song pipeline — [`OTA/`](OTA/)

Python tooling to get music onto the device, sourced from your Spotify library:

- [`pipeline.py`](OTA/pipeline.py) — the whole flow in one script: parse your
  Spotify playlists → `spotify_playlists.csv`, find each track on YouTube, and
  download `mp3` + thumbnail + `mapping.json` into `playlists/<name>/`.
  ```bash
  python OTA/pipeline.py            # all playlists
  python OTA/pipeline.py <name>     # just one
  ```
  Run it once from a terminal first so the Spotify login is cached.
- [`bot.py`](OTA/bot.py) — a Telegram bot that drives `pipeline.py`
  (`/add`, `/sync`, `/list`, `/status`) and serves the downloaded files to the
  ESP32 over HTTP.

Downloaded MP3s are then converted to the SD-card format (MP3 + `.rgb565` art)
using the tooling documented in the
**[ESP32_Music_Player](https://github.com/marybadalyan/ESP32_Music_Player)** repo.

---

## License

See the [ESP32_Music_Player](https://github.com/marybadalyan/ESP32_Music_Player)
repo for the Music variant's license; the rest of this repo is provided as-is.
