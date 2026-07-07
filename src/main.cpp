#include <Arduino.h>
#include <Wire.h>
#include <SD.h>
#include <nvs_flash.h>
#include <esp_bt.h>
#include <BluetoothA2DPSource.h>
#include <TFT_eSPI.h>
#include <atomic>

#include "minimp3.h"
#include "blobby.h"     // Blobby task-manager screen (landscape, paused-audio)

// ── Board pins ───────────────────────────────────────────────────────────────
#define SD_CS      5
#define TFT_BL    27
#define CTP_SDA   21
#define CTP_SCL   22
#define CTP_RST   33
#define CTP_INT   34
#define CTP_ADDR  0x38

#define SCR_W 320
#define SCR_H 480

static SPIClass        vspi(VSPI);
static TFT_eSPI        tft;
// Guards the shared VSPI bus: both SD reads (mp3Task, Core 0) and TFT writes
// (loop, Core 1) go through it, so they must not touch the bus simultaneously.
static SemaphoreHandle_t spiMutex = nullptr;

// ── Bluetooth A2DP ───────────────────────────────────────────────────────────
static BluetoothA2DPSource a2dp;
static A2DPLinearVolumeControl linearVol;

static volatile uint8_t volume     = 127;
static volatile bool    btConnected = false;
static volatile bool    playing     = false;   // boot silent on the song list

// ── Track list ───────────────────────────────────────────────────────────────
static String trackList[64];
static int    trackCount   = 0;
static volatile int currentTrack = 0;
static File   mp3File;

// Track whose art is currently on screen. When currentTrack differs, loop()
// runs the draw-before-play handler (mute → draw → resume). Track 0's art is
// drawn in setup(), so this starts at 0.
static volatile int  shownTrack   = 0;
// Set true when volume / play state changes; loop() redraws just the control bar.
static volatile bool needCtrlDraw = false;

// ── Screen / navigation ──────────────────────────────────────────────────────
// Boots into a song-list "home" screen so the user picks what to play. The decode
// task and SD handling are UNCHANGED from the player-only build — selecting a song
// just sets currentTrack (like prev/next), so mp3Task (re)opens it the proven way.
// screenDirty forces a full (re)draw of the active screen. Written from loop()/touch
// on Core 1 only.
enum Screen : uint8_t { SCREEN_LAUNCHER, SCREEN_HOME, SCREEN_PLAYER, SCREEN_PET };
static volatile Screen screen      = SCREEN_LAUNCHER;
static volatile bool   screenDirty = false;
// Set true around the album-art draw so get_audio emits silence instead of draining
// the ring. The draw then owns the shared SD/SPI bus for a few hundred ms ("one
// thing at a time"); a muted ring can't underrun, so the draw no longer knocks the
// A2DP source into its 30k stutter. Cost: a brief, clean gap on a track switch.
static volatile bool   artMuting   = false;
// True only if the touch controller answered at boot. If it didn't, we must NOT
// act on reads — a floating/missing panel produces phantom touches that would
// toggle play/pause and silence the audio every few seconds.
static bool touchPresent = false;

static void buildTrackList() {
  File root = SD.open("/");
  if (!root) return;
  while (true) {
    File f = root.openNextFile();
    if (!f) break;
    String name = String(f.name());
    int slash = name.lastIndexOf('/');
    String base = (slash >= 0) ? name.substring(slash + 1) : name;
    // Skip macOS AppleDouble / hidden files (e.g. "._Song.mp3"). They end in
    // .mp3 but hold no audio, so playing one causes dropouts and a bad-art draw.
    bool junk = base.startsWith(".");
    if (!f.isDirectory() && !junk && base.endsWith(".mp3") && trackCount < 64) {
      trackList[trackCount++] = "/" + base;
    }
    f.close();
  }
  root.close();
  Serial.printf("[SD] %d track(s) found\n", trackCount);
}

static bool openTrack(int idx) {
  if (mp3File) mp3File.close();
  mp3File = SD.open(trackList[idx]);
  if (!mp3File) {
    Serial.printf("[ERR] Cannot open %s\n", trackList[idx].c_str());
    return false;
  }
  Serial.printf("[MP3] Playing: %s\n", trackList[idx].c_str());
  return true;
}

// ── Ring buffer — lock-free SPSC with release/acquire atomics ────────────────
// Producer: mp3Task (writes pcmWrite). Consumer: get_audio A2DP callback
// (writes pcmRead). They run on different cores; each index has exactly one
// writer → no CAS needed, release/acquire makes the hand-off safe across cores.
// NOTE: mp3Task must NOT share a core with the BT controller (Core 0) — its
// blocking SD reads would stall the radio. It is pinned to Core 1 (see setup()).
//
// Size sets how long a producer stall (slow SD read, FAT cluster lookup, decode
// resync) we can ride out before the audio gaps:
//   8192  samples ≈  93 ms  (~38 KB heap free — BT connects reliably)
//   12288 samples ≈ 140 ms  (~30 KB heap — BT runs out of memory on connect:
//                            vQueueDelete assert. DO NOT raise without freeing heap.)
// This array is static DRAM, so it directly steals from the BT stack's heap. The
// BT connection needs ~35 KB+ free, so 8192 is the ceiling here. Fix audio gaps
// via the faster SD clock (no heap cost), not a bigger buffer.
//
// Lowered 8192 -> 6144 (≈70 ms) to hand ~4 KB back to the BT stack: minfree was
// ~18.7 KB (far below the 35 KB BT needs), which throttled the A2DP source to a
// choppy ~30 k frames/s. The producer sits at 70–96 % full, so it has the slack.
#define PCM_SIZE 6144
static int16_t               pcmRing[PCM_SIZE];
static std::atomic<int>      pcmRead {0};
static std::atomic<int>      pcmWrite{0};
// Set by the UI when a song is picked from the home list; serviced (cleared) by
// get_audio. The drain is done consumer-side so pcmRead keeps its single writer.
static std::atomic<bool>     pcmFlush{false};

static void pushPCM(const int16_t *d, int n) {
  int wr = pcmWrite.load(std::memory_order_relaxed);
  int rd = pcmRead.load(std::memory_order_acquire);
  for (int i = 0; i < n; i++) {
    int nx = (wr + 1) % PCM_SIZE;
    if (nx == rd) break;          // full — drop remainder
    pcmRing[wr] = d[i];
    wr = nx;
  }
  pcmWrite.store(wr, std::memory_order_release);
}

static bool popPCM(int16_t &out) {
  int rd = pcmRead.load(std::memory_order_relaxed);
  if (rd == pcmWrite.load(std::memory_order_acquire)) return false;
  out = pcmRing[rd];
  pcmRead.store((rd + 1) % PCM_SIZE, std::memory_order_release);
  return true;
}

// ── MP3 decoder ──────────────────────────────────────────────────────────────
#define A2DP_RATE 44100          // fixed sample rate of the A2DP stream; off-rate
                                 // tracks are resampled to this in mp3Task.
static mp3dec_t mp3d;
static volatile int mp3Channels   = 2;
static volatile int mp3SampleRate = 44100;
static uint8_t  mp3InBuf[4096];
static int16_t  mp3PcmBuf[1152 * 2];

static volatile uint32_t underrunSamples = 0;
// Consumer-side instrumentation: how many frames the A2DP radio has pulled, and
// which core get_audio actually runs on. If gaFps (frames/sec, printed in DIAG)
// holds steady near 44100 the source is feeding the radio on time; if it dips
// periodically while buf% stays high, the radio is being starved (e.g. by work
// on its core) — that, not the PCM ring, is the cut you hear.
static volatile uint32_t getAudioFrames = 0;
static volatile int      getAudioCore   = -1;

// ── Album art: stream an RGB565 file from SD straight to the TFT ─────────────
// File format: header "RGB565" + uint16 width + uint16 height (little-endian),
// then width*height 16-bit pixels (little-endian). Centered, ~640 bytes RAM.
//
// The art file path is the mp3 path with its extension swapped to ".rgb565"
// (e.g. "/song.mp3" → "/song.rgb565").
//
// Drawn in row chunks, RELEASING the SPI bus between chunks so mp3Task can read
// the SD card and keep the audio buffer fed. TFT + SD share one bus, so a long
// uninterrupted draw would starve audio and drop the BT link.
//
// liveAudio=true  : audio is streaming, so yield the bus every 8 rows (slow, but
//                   keeps playback gap-free).
// liveAudio=false : audio is muted (a track change). No buffer to protect, so
//                   hold the bus for the whole draw — no per-chunk 10ms sleeps.
//                   This is ~5x faster and is what makes a track switch snappy.
static void drawAlbumArt(int idx, bool liveAudio = true) {
  String path = trackList[idx];
  int dot = path.lastIndexOf('.');
  if (dot >= 0) path = path.substring(0, dot);
  path += ".rgb565";

  xSemaphoreTake(spiMutex, portMAX_DELAY);
  File f = SD.open(path);
  if (!f) {
    tft.fillScreen(TFT_BLUE);            // file missing → blue
    xSemaphoreGive(spiMutex);
    Serial.printf("[ART] not found: %s\n", path.c_str());
    return;
  }

  char magic[6];
  if (f.read((uint8_t *)magic, 6) != 6 || memcmp(magic, "RGB565", 6) != 0) {
    f.close();
    tft.fillScreen(TFT_RED);             // wrong/missing header → red
    xSemaphoreGive(spiMutex);
    Serial.printf("[ART] bad header: %s\n", path.c_str());
    return;
  }
  uint8_t hb[4];
  f.read(hb, 4);
  uint16_t w = hb[0] | (hb[1] << 8);   // little-endian
  uint16_t h = hb[2] | (hb[3] << 8);
  if (w == 0 || w > SCR_W || h == 0 || h > SCR_H) {
    f.close();
    tft.fillScreen(TFT_YELLOW);          // header read but dims out of range → yellow
    xSemaphoreGive(spiMutex);
    Serial.printf("[ART] bad size %ux%u\n", w, h);
    return;
  }

  int ox = (SCR_W - w) / 2;
  int oy = (SCR_H - h) / 2;

  static uint16_t rowBuf[SCR_W];   // one row, max 320 px = 640 bytes
  tft.fillScreen(TFT_BLACK);
  tft.setSwapBytes(true);          // file is little-endian; display wants MSB-first

  for (int y = 0; y < h; y++) {
    int got = f.read((uint8_t *)rowBuf, w * 2);
    if (got != w * 2) break;
    tft.pushImage(ox, oy + y, w, 1, rowBuf);
    if (liveAudio && (y & 0x07) == 0x07) {  // every 8 rows: yield the bus to mp3Task
      xSemaphoreGive(spiMutex);
      vTaskDelay(pdMS_TO_TICKS(10));     // long enough to refill the audio buffer
      xSemaphoreTake(spiMutex, portMAX_DELAY);
    }
  }
  f.close();
  xSemaphoreGive(spiMutex);
  Serial.printf("[ART] drawn %ux%u (free=%u)\n", w, h, ESP.getFreeHeap());
}

// ── FT6236 capacitive touch (I2C — own bus, no SPI conflict) ─────────────────
static void touchReset() {
  pinMode(CTP_RST, OUTPUT);
  digitalWrite(CTP_RST, LOW);  delay(20);
  digitalWrite(CTP_RST, HIGH); delay(100);   // controller boots ~100ms after reset
}

static bool readTouch(uint16_t &x, uint16_t &y) {
  Wire.beginTransmission(CTP_ADDR);
  Wire.write(0x02);                          // touch-count register
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(CTP_ADDR, 5) != 5) return false;
  uint8_t n  = Wire.read();
  uint8_t xh = Wire.read(), xl = Wire.read();
  uint8_t yh = Wire.read(), yl = Wire.read();
  if (n == 0) return false;
  x = ((xh & 0x0F) << 8) | xl;
  y = ((yh & 0x0F) << 8) | yl;
  return true;
}

// ── Control bar UI ───────────────────────────────────────────────────────────
// A bottom strip with [vol−] [play/pause] [vol+] and a volume level indicator.
#define COL_BG     TFT_BLACK
#define COL_PANEL  0x10A4        // dark gray
#define COL_ACCENT 0xE26B        // pink/red
#define COL_TEXT   TFT_WHITE
#define COL_DIM    0x8410        // mid gray

#define BAR_Y      400           // control strip occupies y = 400..480
#define VOLIND_X   16
#define VOLIND_Y   404
#define VOLIND_W   288
#define VOLIND_H   10
// Five buttons in one row: [vol-] [prev] [play/pause] [next] [vol+]
#define BTN_Y      420
#define BTN_H      56
#define BTN_W      56
#define BTN_VDN_X  8             // volume down
#define BTN_PRV_X  70            // previous track
#define BTN_PLY_X  132           // play / pause
#define BTN_NXT_X  194           // next track
#define BTN_VUP_X  256           // volume up
#define VOL_STEP   12            // ~10% per tap (0..127)

static void drawControls() {
  xSemaphoreTake(spiMutex, portMAX_DELAY);
  tft.fillRect(0, BAR_Y, SCR_W, SCR_H - BAR_Y, COL_BG);

  // volume level indicator
  tft.drawRect(VOLIND_X, VOLIND_Y, VOLIND_W, VOLIND_H, COL_DIM);
  int fw = (int)((long)(VOLIND_W - 2) * volume / 127);
  if (fw > 0) tft.fillRect(VOLIND_X + 1, VOLIND_Y + 1, fw, VOLIND_H - 2, COL_ACCENT);

  // button backgrounds (play/pause accented, rest neutral)
  tft.fillRoundRect(BTN_VDN_X, BTN_Y, BTN_W, BTN_H, 8, COL_PANEL);
  tft.fillRoundRect(BTN_PRV_X, BTN_Y, BTN_W, BTN_H, 8, COL_PANEL);
  tft.fillRoundRect(BTN_PLY_X, BTN_Y, BTN_W, BTN_H, 8, COL_ACCENT);
  tft.fillRoundRect(BTN_NXT_X, BTN_Y, BTN_W, BTN_H, 8, COL_PANEL);
  tft.fillRoundRect(BTN_VUP_X, BTN_Y, BTN_W, BTN_H, 8, COL_PANEL);

  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(COL_TEXT);
  tft.setTextFont(4);
  tft.drawString("-", BTN_VDN_X + BTN_W / 2, BTN_Y + BTN_H / 2 - 2);
  tft.drawString("+", BTN_VUP_X + BTN_W / 2, BTN_Y + BTN_H / 2 - 2);

  int cy = BTN_Y + BTN_H / 2;

  // prev glyph: bar + left triangle  (|◀)
  {
    int cx = BTN_PRV_X + BTN_W / 2;
    tft.fillRect(cx - 13, cy - 11, 4, 22, COL_TEXT);
    tft.fillTriangle(cx + 11, cy - 11, cx + 11, cy + 11, cx - 7, cy, COL_TEXT);
  }
  // play/pause glyph
  {
    int cx = BTN_PLY_X + BTN_W / 2;
    if (playing) {                                     // two bars = pause
      tft.fillRect(cx - 10, cy - 13, 7, 26, COL_TEXT);
      tft.fillRect(cx + 3,  cy - 13, 7, 26, COL_TEXT);
    } else {                                           // triangle = play
      tft.fillTriangle(cx - 9, cy - 13, cx - 9, cy + 13, cx + 13, cy, COL_TEXT);
    }
  }
  // next glyph: right triangle + bar  (▶|)
  {
    int cx = BTN_NXT_X + BTN_W / 2;
    tft.fillTriangle(cx - 11, cy - 11, cx - 11, cy + 11, cx + 7, cy, COL_TEXT);
    tft.fillRect(cx + 9, cy - 11, 4, 22, COL_TEXT);
  }
  xSemaphoreGive(spiMutex);
}

// ── Home / song-list screen ──────────────────────────────────────────────────
#define HOME_TITLE_Y  24
#define HOME_LIST_Y   72
#define HOME_ROW_H    46
#define HOME_ROW_GAP  8
#define HOME_ROWS_MAX 7    // rows that fit; >7 tracks aren't shown yet (no scroll)
// Back-to-list button on the player screen (top-left strip, above the album art).
#define HOMEBTN_X 8
#define HOMEBTN_Y 8
#define HOMEBTN_W 92
#define HOMEBTN_H 40

// "Pet >" button on the home screen header — opens the Blobby task manager.
#define PETBTN_X 216
#define PETBTN_Y 16
#define PETBTN_W 92
#define PETBTN_H 40

// DIAGNOSTIC TOGGLE: 0 = skip the album-art redraw on a track change (cover stays
// stale, controls still update). Tests whether the ~700 ms art SD/SPI burst is what
// rolls the A2DP pacing into the 30 k stutter. Flash with 0, switch tracks a bunch:
//   gaFps stays ~44k reliably  → the art draw is the trigger (real fix: cache art).
//   gaFps still flips to 30k    → it's pure IDF pacing; no app change fixes it.
// Set back to 1 for normal album art.
#define ART_ON_SWITCH 1

// Format a track's row label into `out` with NO heap allocation — avoids Arduino
// String churn during the redraw, which shares (and can fragment) the BT stack's
// heap. Strips a leading '/' and the trailing extension, clips with an ellipsis.
// (Non-Latin glyphs like the Armenian title won't render in TFT_eSPI's built-in
// fonts — the row is still tappable; rename the file for a clean label.)
static void displayName(const char *path, char *out, size_t outsz) {
  if (path[0] == '/') path++;                      // skip leading slash
  size_t n = strlen(path);
  const char *dot = strrchr(path, '.');            // drop the ".mp3" extension
  if (dot && dot > path) n = (size_t)(dot - path);
  bool clip = (n > outsz - 1);
  if (clip) n = outsz - 1;
  memcpy(out, path, n);
  out[n] = '\0';
  if (clip && n >= 3) { out[n - 1] = '.'; out[n - 2] = '.'; out[n - 3] = '.'; }
}

static void drawHome() {
  xSemaphoreTake(spiMutex, portMAX_DELAY);
  tft.fillScreen(COL_BG);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(COL_TEXT, COL_BG);
  tft.setTextFont(4);
  tft.drawString("Songs", 16, HOME_TITLE_Y);

  // "< Home" button (top-right) → back to the Cyberdeck launcher hub
  tft.fillRoundRect(PETBTN_X, PETBTN_Y, PETBTN_W, PETBTN_H, 8, COL_PANEL);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(COL_TEXT, COL_PANEL);
  tft.setTextFont(2);
  tft.drawString("< Home", PETBTN_X + PETBTN_W / 2, PETBTN_Y + PETBTN_H / 2);

  int rows = (trackCount < HOME_ROWS_MAX) ? trackCount : HOME_ROWS_MAX;
  for (int i = 0; i < rows; i++) {
    int y = HOME_LIST_Y + i * (HOME_ROW_H + HOME_ROW_GAP);
    tft.fillRoundRect(12, y, SCR_W - 24, HOME_ROW_H, 8, COL_PANEL);
    tft.setTextDatum(ML_DATUM);
    tft.setTextColor(COL_TEXT, COL_PANEL);
    tft.setTextFont(2);
    char label[36];
    displayName(trackList[i].c_str(), label, sizeof(label));
    tft.drawString(label, 26, y + HOME_ROW_H / 2);
  }
  xSemaphoreGive(spiMutex);
  Serial.printf("[HOME] drawn %d row(s)\n", rows);
}

// The back-to-list button. Drawn last in drawPlayer() so it lands on top of the
// art's full-screen clear, in the empty strip above the centered cover.
static void drawHomeButton() {
  xSemaphoreTake(spiMutex, portMAX_DELAY);
  tft.fillRoundRect(HOMEBTN_X, HOMEBTN_Y, HOMEBTN_W, HOMEBTN_H, 8, COL_PANEL);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(COL_TEXT, COL_PANEL);
  tft.setTextFont(2);
  tft.drawString("< Songs", HOMEBTN_X + HOMEBTN_W / 2, HOMEBTN_Y + HOMEBTN_H / 2);
  xSemaphoreGive(spiMutex);
}

// Full player draw: album art, control bar, back-to-list button. Used on entry to
// the player and on every track change.
static void drawPlayer(int idx, bool liveAudio) {
  (void)liveAudio;
#if ART_ON_SWITCH
  // Serialize the shared SD/SPI bus: mute audio, let the art draw own the bus and run
  // fast (liveAudio=false = no per-row yields), then unmute. A muted ring can't
  // underrun, so the draw no longer rolls the A2DP source into the 30k stutter.
  artMuting = true;
  drawAlbumArt(idx, false);
  artMuting = false;
#else
  (void)idx;
#endif
  drawControls();
  drawHomeButton();
}

// ── Screen navigation (Cyberdeck hub model, mirrors home.py) ─────────────────
// LAUNCHER and PET are landscape (rotation 1) and use the Blobby module's VLW
// smooth fonts; HOME/PLAYER (music) are portrait (rotation 0) and use the
// player's built-in fonts. Rotation writes the panel MADCTL over SPI, so it's
// guarded by the bus mutex like every other TFT write. Both landscape screens
// pause audio so their full-screen redraws don't have to protect the A2DP ring.
static void goLauncher() {
  playing = false;
  xSemaphoreTake(spiMutex, portMAX_DELAY);
  tft.setRotation(1);
  xSemaphoreGive(spiMutex);
  launcher_enter();
  screen = SCREEN_LAUNCHER;
}

static void goTasks() {
  playing = false;
  xSemaphoreTake(spiMutex, portMAX_DELAY);
  tft.setRotation(1);
  xSemaphoreGive(spiMutex);
  blobby_enter();
  screen = SCREEN_PET;
}

// Enter a music screen (HOME song list or PLAYER). Drops the VLW font and
// returns the panel to portrait.
static void goMusic(Screen to) {
  xSemaphoreTake(spiMutex, portMAX_DELAY);
  tft.unloadFont();
  tft.setRotation(0);
  xSemaphoreGive(spiMutex);
  if (to == SCREEN_PLAYER) playing = true;   // resume playback
  screen      = to;
  screenDirty = true;                        // force the destination's full redraw
}

// ── Touch calibration ─────────────────────────────────────────────────────────
// TOUCH_DEBUG: print raw + mapped coords to Serial and drop a red crosshair where
// each tap lands. Tap a known target (e.g. the "Q" key or a Done button): if the
// dot sits under your finger the mapping is right; if it's mirrored/offset, change
// TOUCH_MAP until the dot tracks your finger, then set TOUCH_DEBUG 0.
#define TOUCH_DEBUG 1

// Landscape calibration. The panel was confirmed rotation-correct (lx comes from
// raw y, ly from raw x, inverted), but the FT6236's raw range doesn't match the
// 480x320 screen 1:1, so map it linearly through the measured corner extremes:
//   lx = 0..479  spans raw_y  RAW_Y_MIN..RAW_Y_MAX
//   ly = 0..319  spans raw_x  RAW_X_MAX..RAW_X_MIN  (inverted: high raw_x = top)
// Replace these with the corner-tap readings for a pixel-accurate map.
// Measured from corner taps. Vertical is a clean 1:1 (top=319, bottom=0). For the
// right edge, use the inner reading (~460 of the 460–478 spread) so right-side taps
// reach the edge — small over-scan just clamps.
#define RAW_Y_MIN  2
#define RAW_Y_MAX  460
#define RAW_X_MIN  0
#define RAW_X_MAX  319

static inline int mapAxis(int v, int inMin, int inMax, int outMax, bool invert) {
  if (inMax == inMin) return 0;
  int o = (int)((long)(v - inMin) * outMax / (inMax - inMin));
  if (invert) o = outMax - o;
  return o < 0 ? 0 : (o > outMax ? outMax : o);
}

// Fingertip bias: the capacitive sensor reports the centre of the contact patch,
// which sits below where you think you're pointing, so taps read a little low.
// Shift the mapped point up to match intent. Bump this if taps still feel low.
#define TOUCH_Y_OFFSET 12

static void mapLandscape(uint16_t rx, uint16_t ry, int& lx, int& ly) {
  lx = mapAxis(ry, RAW_Y_MIN, RAW_Y_MAX, SCR_H - 1, false);   // → 0..479
  ly = mapAxis(rx, RAW_X_MIN, RAW_X_MAX, SCR_W - 1, true);    // → 0..319 (inverted)
  ly -= TOUCH_Y_OFFSET;
  if (ly < 0) ly = 0; else if (ly > SCR_W - 1) ly = SCR_W - 1;
}

// Touch handling — called from loop() on Core 1. I2C only, so no SPI mutex.
static void handleTouch() {
  if (!touchPresent) return;                           // no panel → ignore noise
  static bool     wasDown = false;
  static uint32_t lastMs  = 0;
  uint16_t x, y;
  bool down = readTouch(x, y);
#if TOUCH_DEBUG
 // x=%u y=%u (scr=%d)\n", x, y, screen);
#endif
  // Reject only clearly-bogus reads. Bounding by the long axis (480) on BOTH means
  // a landscape panel that reports x up to 479 isn't silently clipped — that clip
  // was eating every right-side tap (Done / Add / right keyboard keys).
  if (down && (x >= SCR_H || y >= SCR_H)) down = false;

  if (down && !wasDown && millis() - lastMs > 200) {   // rising edge + debounce
    lastMs = millis();
    if (screen == SCREEN_LAUNCHER || screen == SCREEN_PET) {
      int lx, ly;
      mapLandscape(x, y, lx, ly);
#if TOUCH_DEBUG
      //Serial.printf("[TOUCH map] land=(%d,%d)\n", lx, ly);
      xSemaphoreTake(spiMutex, portMAX_DELAY);
      //tft.drawFastHLine(lx - 6, ly, 13, TFT_RED);
      //tft.drawFastVLine(lx, ly - 6, 13, TFT_RED);
      xSemaphoreGive(spiMutex);
#endif
      if (screen == SCREEN_LAUNCHER) {
        LauncherAction a = launcher_touch(lx, ly);
        if      (a == LAUNCH_TASKS) goTasks();
        else if (a == LAUNCH_MUSIC) goMusic(SCREEN_HOME);
      } else {
        BlobbyAction a = blobby_touch(lx, ly);
        if      (a == BLOBBY_EXIT_MUSIC) goMusic(SCREEN_HOME);   // → song list
        else if (a == BLOBBY_EXIT_HOME)  goLauncher();           // → hub
      }
    } else if (screen == SCREEN_HOME) {
      // "< Home" button → back to the Cyberdeck launcher hub
      if (x >= PETBTN_X && x < PETBTN_X + PETBTN_W &&
          y >= PETBTN_Y && y < PETBTN_Y + PETBTN_H) {
        Serial.println("[TAP] home");
        goLauncher();
        wasDown = down;
        return;
      }
      // Song list: a tap on a row selects that track and enters the player. This is
      // exactly a prev/next-style change, so mp3Task (re)opens it the proven way —
      // no SD re-init, no gating, no stack change.
      int rows = (trackCount < HOME_ROWS_MAX) ? trackCount : HOME_ROWS_MAX;
      for (int i = 0; i < rows; i++) {
        int ry = HOME_LIST_Y + i * (HOME_ROW_H + HOME_ROW_GAP);
        if (x >= 12 && x < SCR_W - 12 && y >= ry && y < ry + HOME_ROW_H) {
          currentTrack = i;
          pcmFlush.store(true, std::memory_order_release);  // wipe the old song's PCM
          playing      = true;
          screenDirty  = true;
          screen       = SCREEN_PLAYER;
          Serial.printf("[TAP] select %d -> player\n", i);
          break;
        }
      }
    } else if (x >= HOMEBTN_X && x < HOMEBTN_X + HOMEBTN_W &&
               y >= HOMEBTN_Y && y < HOMEBTN_Y + HOMEBTN_H) {
      playing     = false;             // back to the song list (silence; SD stays warm)
      screen      = SCREEN_HOME;
      screenDirty = true;
      Serial.println("[TAP] home");
    } else if (y >= BTN_Y && y < BTN_Y + BTN_H) {
      if (x >= BTN_VDN_X && x < BTN_VDN_X + BTN_W) {            // volume down
        volume = (volume > VOL_STEP) ? volume - VOL_STEP : 0;
        a2dp.set_volume(volume); needCtrlDraw = true;
        Serial.printf("[TAP] vol- -> %u\n", volume);
      } else if (x >= BTN_PRV_X && x < BTN_PRV_X + BTN_W) {     // previous track
        currentTrack = (currentTrack - 1 + trackCount) % trackCount;
        Serial.printf("[TAP] prev -> %d\n", currentTrack);
      } else if (x >= BTN_PLY_X && x < BTN_PLY_X + BTN_W) {     // play / pause
        playing = !playing; needCtrlDraw = true;
        Serial.printf("[TAP] %s (x=%u y=%u)\n", playing ? "play" : "pause", x, y);
      } else if (x >= BTN_NXT_X && x < BTN_NXT_X + BTN_W) {     // next track
        currentTrack = (currentTrack + 1) % trackCount;
        Serial.printf("[TAP] next -> %d\n", currentTrack);
      } else if (x >= BTN_VUP_X && x < BTN_VUP_X + BTN_W) {     // volume up
        volume = (volume + VOL_STEP < 127) ? volume + VOL_STEP : 127;
        a2dp.set_volume(volume); needCtrlDraw = true;
        Serial.printf("[TAP] vol+ -> %u\n", volume);
      }
    }
  }
  wasDown = down;
}

// ── A2DP audio callback (Core 1) ─────────────────────────────────────────────
static int32_t get_audio(Frame *frame, int32_t count) {
  static int16_t lastL = 0, lastR = 0;
  getAudioCore    = xPortGetCoreID();   // confirm the consumer's core at runtime
  getAudioFrames += count;              // radio pull rate (≈44100/s when healthy)
  if (!playing || artMuting) {
    memset(frame, 0, count * sizeof(Frame));
    return count;
  }
  // Picked a new song from the list → drop the previous song's buffered PCM so it
  // doesn't bleed in (and so playback restarts from a clean ring). Consumer-side, so
  // pcmRead stays single-writer; reset the hold-sample too for clean silence.
  if (pcmFlush.load(std::memory_order_acquire)) {
    pcmRead.store(pcmWrite.load(std::memory_order_acquire), std::memory_order_release);
    pcmFlush.store(false, std::memory_order_release);
    lastL = lastR = 0;
  }
  int ch = mp3Channels;
  for (int i = 0; i < count; i++) {
    int16_t sL, sR;
    if (popPCM(sL)) {
      if (ch == 2) { if (!popPCM(sR)) sR = sL; } else sR = sL;
      lastL = sL; lastR = sR;
    } else {
      sL = lastL; sR = lastR;   // hold last sample — avoids silence click
      underrunSamples++;
    }
    frame[i].channel1 = sL;
    frame[i].channel2 = sR;
  }
  return count;
}

// ── MP3 decode task (Core 0) ─────────────────────────────────────────────────
static void mp3Task(void *) {
  int inLen = 0;
  int openedIdx = 0;                  // which track mp3File currently holds (setup opened 0)
  while (true) {
    if (!btConnected) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }

    // (Re)open whenever the selection changed — either a user skip (prev/next
    // button sets currentTrack) or the end-of-track advance below.
    if (openedIdx != currentTrack) {
      inLen = 0;
      mp3dec_init(&mp3d);
      xSemaphoreTake(spiMutex, portMAX_DELAY);
      bool ok = openTrack(currentTrack);
      xSemaphoreGive(spiMutex);
      openedIdx = currentTrack;
      // (loop() handles the art redraw via the draw-before-play handler)
      if (!ok) { vTaskDelay(pdMS_TO_TICKS(500)); continue; }
    }

    // Back off only when buffer is nearly full
    int wr   = pcmWrite.load(std::memory_order_relaxed);
    int rd   = pcmRead.load(std::memory_order_acquire);
    int used = (wr - rd + PCM_SIZE) % PCM_SIZE;
    if (PCM_SIZE - 1 - used < 1152 * 2) { vTaskDelay(1); continue; }

    // Fill input buffer from SD (guard the shared bus)
    int space = (int)sizeof(mp3InBuf) - inLen;
    if (space > 0 && mp3File && mp3File.available()) {
      xSemaphoreTake(spiMutex, portMAX_DELAY);
      inLen += mp3File.read(mp3InBuf + inLen, space);
      xSemaphoreGive(spiMutex);
    } else if (!mp3File || (!mp3File.available() && inLen < 4)) {
      // Track exhausted — advance; the reopen happens at the top of the loop.
      currentTrack = (currentTrack + 1) % trackCount;
      continue;
    }

    mp3dec_frame_info_t info;
    int samples = mp3dec_decode_frame(&mp3d, mp3InBuf, inLen, mp3PcmBuf, &info);
    if (info.frame_bytes > 0) {
      memmove(mp3InBuf, mp3InBuf + info.frame_bytes, inLen - info.frame_bytes);
      inLen -= info.frame_bytes;
    } else if (samples == 0 && info.frame_bytes == 0) {
      if (inLen > 0) { memmove(mp3InBuf, mp3InBuf + 1, inLen - 1); inLen--; }
    }
    if (samples > 0) {
      int ch = info.channels;
      if (ch != mp3Channels) mp3Channels = ch;
      if (info.hz != mp3SampleRate) {
        mp3SampleRate = info.hz;
        // Serial.printf("[MP3] rate=%d Hz, ch=%d%s\n", info.hz, ch,
        //               info.hz == A2DP_RATE ? "" : " -> resampling to 44100");
      }

      if (info.hz == A2DP_RATE) {
        pushPCM(mp3PcmBuf, samples * ch);
      } else {
        // The A2DP stream runs at a fixed rate (A2DP_RATE). A track encoded at a
        // different rate would otherwise play at the wrong speed/pitch, so
        // linear-resample this frame to A2DP_RATE before queueing it. Per-frame
        // (phase resets each frame); the tiny boundary error is inaudible. Q16
        // fixed-point — no floats in the hot path. resBuf lives on this task's
        // 32 KB stack, so it costs no heap (which the BT stack needs).
        int16_t resBuf[1152 * 2 * 2];           // room for up to 2x upsample, stereo
        int maxOut = (int)(sizeof(resBuf) / sizeof(resBuf[0])) / ch;
        int outN = (int)((int64_t)samples * A2DP_RATE / info.hz);
        if (outN > maxOut) outN = maxOut;        // clamp (only matters for <22 kHz)
        uint32_t step = ((uint32_t)info.hz << 16) / A2DP_RATE;
        uint32_t pos = 0;
        for (int j = 0; j < outN; j++) {
          int i0 = pos >> 16;
          int i1 = (i0 + 1 < samples) ? i0 + 1 : i0;
          uint32_t frac = pos & 0xFFFF;
          for (int c = 0; c < ch; c++) {
            int a = mp3PcmBuf[i0 * ch + c];
            int b = mp3PcmBuf[i1 * ch + c];
            resBuf[j * ch + c] = (int16_t)(a + (((b - a) * (int)frac) >> 16));
          }
          pos += step;
        }
        pushPCM(resBuf, outN * ch);
      }
    }
    taskYIELD();
  }
}

// ── Setup ─────────────────────────────────────────────────────────────────────
void setup() {
  Serial.begin(115200);
  delay(200);

  spiMutex = xSemaphoreCreateMutex();

  esp_err_t r = nvs_flash_init();
  if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    ESP_ERROR_CHECK(nvs_flash_init());
  } else ESP_ERROR_CHECK(r);

  vspi.begin(18, 19, 23, -1);
  // 20 MHz SD clock (default is a conservative 4 MHz). Faster reads — and faster
  // FAT cluster-boundary lookups — keep the latency spike that occurs ~every 2 s
  // (at ~124 kbps over 32 KB clusters) shorter than the audio buffer can cover.
  if (!SD.begin(SD_CS, vspi, 20000000)) { Serial.println("[ERR] SD"); while (true) delay(1000); }
  Serial.println("[SD] OK");

  buildTrackList();
  if (trackCount == 0) { Serial.println("[ERR] No MP3s on SD"); while (true) delay(1000); }
  mp3dec_init(&mp3d);
  openTrack(0);

  touchReset();                       // pulse RST so the FT6236 wakes up
  Wire.begin(CTP_SDA, CTP_SCL, 400000);
  delay(50);
  Wire.beginTransmission(CTP_ADDR);
  touchPresent = (Wire.endTransmission() == 0);
  Serial.println(touchPresent ? "[TOUCH] OK" : "[TOUCH] NOT found — input disabled");

  // NOTE: do NOT call esp_bt_controller_mem_release(ESP_BT_MODE_BLE) here.
  // This library brings up Bluedroid in dual mode (BTDM) and still creates BLE
  // queues, so releasing that memory makes the stack vQueueDelete a freed queue
  // and crash on connect. Freeing BLE RAM would require a BR/EDR-only sdkconfig.

  // Bluetooth — start BEFORE tft.init() so the APB clock settles at BT's
  // frequency first; tft.init() then registers its APB-change callback at the
  // stable frequency and avoids the SPI corruption that blanks the screen.
  a2dp.set_on_connection_state_changed([](esp_a2d_connection_state_t st, void *) {
    btConnected = (st == ESP_A2D_CONNECTION_STATE_CONNECTED);
    Serial.println(btConnected ? "[BT] Connected" : "[BT] Disconnected");
  }, nullptr);
  a2dp.set_data_callback_in_frames(get_audio);
  a2dp.set_event_stack_size(6144);   // was 8192 — free ~2 KB heap for BT TX buffers
  a2dp.set_volume_control(&linearVol);
  a2dp.set_volume(volume);
  a2dp.set_auto_reconnect(true);
  a2dp.start("WH-1000XM4");
  // (Tried esp_bt_sleep_disable() here — built and ran fine at 8192, but did not
  // change the periodic silence, so it's not the controller's modem sleep.)
  Serial.println("[BT] scanning...");

  // Display — init after BT so the SPI APB clock is already stable.
  tft.init();
  tft.setRotation(0);
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);
  tft.fillScreen(TFT_BLACK);
  Serial.println("[TFT] OK");

  // Blobby task-manager screen shares this TFT + the VSPI bus mutex.
  blobby_init(&tft, spiMutex);

  // Boot into the Cyberdeck launcher hub (landscape) — the user picks Music or the
  // Task Manager, exactly like home.py. Drawn now, before the decode task starts
  // and before BT connects: no bus contention yet. Track 0 is still opened above
  // (SD stays warm) and the decoder fills the ring; audio stays muted
  // (playing=false) until a song is tapped in the music app.
  goLauncher();
  launcher_render();   // paint it now so boot isn't a black screen before loop()

  // Pin mp3Task to Core 1, NOT Core 0. The BT controller (radio) lives on Core 0;
  // mp3Task's blocking SD reads (a ~tens-of-ms stall every ~2s at FAT cluster
  // boundaries) would otherwise hog Core 0 and make the radio miss its transmit
  // window — an audible cut even though the PCM ring never underruns. Core 1 also
  // hosts loop()/TFT, but that's near-idle and the SPI mutex already serializes
  // SD vs TFT, so there's no new contention.
  // Keep the 32768-byte stack. mp3Task needs it: the resampler's resBuf (~9 KB) plus
  // minimp3's IMDCT/synthesis exceed 24 KB peak — a smaller stack overflows into the
  // BT heap and the link starts dropping. A task stack is not spare heap to reclaim.
  xTaskCreatePinnedToCore(mp3Task, "mp3", 32768, nullptr, 1, nullptr, 1);
  Serial.printf("[SETUP] done, free=%u\n", ESP.getFreeHeap());
}

// ── Draw-before-play track-change handler (Core 1 / loop) ────────────────────
// When the selected track changes, mute the audio FIRST, redraw the screen while
// it's silent, then resume. The screen redraw is a big SPI/CPU burst that, done
// during live streaming, starves the A2DP send task and stutters the audio. By
// muting around it, the burst lands in silence — so playback is clean. A short
// gap on a track change is expected and unobjectionable.
// ── Track-change bisection switch ────────────────────────────────────────────
// We're isolating WHY the A2DP pull rate (gaFps in DIAG) collapses after a track
// switch — same heap before/after, so it's the switch ACTION, not memory or the
// file (both tracks are 44100/stereo). A switch does two things: reopen the file
// (mp3Task, Core 1) and redraw the cover (TFT, this task). This flag turns OFF
// only the redraw so we can tell which one kills the radio:
//   0 → DIAGNOSTIC: do not redraw on switch (cover stays stale on purpose).
//        gaFps stays ~44100 after a switch  ⇒ the COVER REDRAW disrupts the radio.
//        gaFps still collapses              ⇒ it's the FILE REOPEN / BT state.
//   1 → normal behavior (redraw the cover on every switch).
#define DRAW_ON_CHANGE 0

static void serviceTrackChange() {
  int t = currentTrack;
  if (t == shownTrack) return;          // nothing changed
  // Do NOT mute, and do NOT drain the ring. Muting around the draw WAS the long
  // silence on a track switch: the bus-heavy art draw takes ~1-2s on this SD card
  // (320 per-row reads + two full-screen fills), and a muted draw makes that whole
  // span dead air — which doesn't even register as a ring underrun, since get_audio
  // emits silence while muted (that's why DIAG looked clean).
  //
  // Instead, keep playing through the switch. The previous track's last ~93ms still
  // in the ring plays out while mp3Task (Core 1) reopens the new file and refills,
  // so the hand-off is near-seamless (a brief tail of the old track, not silence).
  // Draw with liveAudio=true so the draw releases the SPI bus every 8 rows, letting
  // mp3Task keep the buffer fed straight through the redraw. Touching `playing` is
  // unnecessary and would clobber an intentional pause, so we leave it alone.
  drawPlayer(t, true);
  shownTrack = t;
}

void loop() {
  handleTouch();

  if (screen == SCREEN_LAUNCHER || screen == SCREEN_PET) {
    // Both landscape, audio paused — they own the bus. Tick animations + redraw
    // what changed; the module takes the SPI mutex around its own TFT writes.
    static uint32_t lastLand = 0;
    uint32_t ln = millis();
    float ldt = (ln - lastLand) / 1000.0f;
    if (ldt > 0.1f) ldt = 0.1f;
    lastLand = ln;
    if (screen == SCREEN_LAUNCHER) { launcher_tick(ldt); launcher_render(); }
    else                           { blobby_tick(ldt);   blobby_render();   }
  } else if (screen == SCREEN_HOME) {
    if (screenDirty) { screenDirty = false; drawHome(); }
  } else {
    if (screenDirty) {                 // just entered the player → full draw
      screenDirty = false;
      drawPlayer(currentTrack, true);
      shownTrack = currentTrack;
    } else {
      serviceTrackChange();            // prev/next within the player
      if (needCtrlDraw) {              // volume / play state changed
        needCtrlDraw = false;
        drawControls();
      }
    }
  }

  // Diagnostic: every second, print the buffer fill level AND the underrun delta.
  //   buf% drops toward 0 right before a silence  -> producer (SD/decode) stalls
  //   buf% stays high but audio still cuts         -> it's the BT link, not us
  static uint32_t lastReport = 0, lastUnderrun = 0, lastGaFrames = 0;
  if (millis() - lastReport > 1000) {
    lastReport = millis();
    int wr = pcmWrite.load(std::memory_order_relaxed);
    int rd = pcmRead.load(std::memory_order_acquire);
    int used = (wr - rd + PCM_SIZE) % PCM_SIZE;
    uint32_t u  = underrunSamples;
    uint32_t gf = getAudioFrames;
    // gaFps = frames the radio pulled this second. Steady ~44100 = source feeds
    // the radio on time; periodic dips (while buf% stays high) = the radio is
    // being starved on its core → the cut. gaCore shows which core runs get_audio.
    // free heap trend is the leak detector: a steady downward drift starves A2DP.
    // Serial.printf("[DIAG] buf=%d%% underruns+%u gaFps=%u gaCore=%d play=%d free=%u minfree=%u\n",
    //               used * 100 / PCM_SIZE, u - lastUnderrun, gf - lastGaFrames,
    //               getAudioCore, playing, ESP.getFreeHeap(), ESP.getMinFreeHeap());
    lastUnderrun = u;
    lastGaFrames = gf;
  }
  delay(20);
}
