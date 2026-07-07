/**
 * User_Setup.h — TFT_eSPI configuration
 * Board: Hoysonfd 4.0" 320x480, ESP32-32E, ST7796S driver
 *
 * Pin mapping is the standard layout used on this module.
 * The display is physically 320 wide × 480 tall (portrait native) but we
 * rotate 90° in software so the logical framebuffer is 480 wide × 320 tall.
 *
 * Touch controller: XPT2046 resistive (SPI shared with display, own CS).
 * If your board has a capacitive CST816S, comment out the XPT2046 block
 * and wire the I²C touch driver separately (see main.cpp).
 */

#define USER_SETUP_LOADED   // prevents TFT_eSPI from loading its own defaults

// ── Driver ────────────────────────────────────────────────────────────────────
#define ST7796_DRIVER

// ── Display dimensions (native portrait before rotation) ─────────────────────
#define TFT_WIDTH  320
#define TFT_HEIGHT 480

// ── SPI pins (VSPI — standard ESP32-32E module header) ───────────────────────
#define TFT_MOSI  23
#define TFT_SCLK  18
#define TFT_CS    15    // display chip-select
#define TFT_DC     2    // data/command
#define TFT_RST    4    // reset (tie to EN if unused)
#define TFT_MISO  19    // needed for touch readback

// ── Touch (XPT2046 / resistive — SPI shared with display) ────────────────────
// Pin 21 is the typical CS for the XPT2046 on this module.
// If your board routes it elsewhere, change this number.
#define TOUCH_CS   21

// ── Backlight (active-high PWM or GPIO) ──────────────────────────────────────
// Comment out if your board ties BL to 3.3 V permanently.
#define TFT_BL    32
#define TFT_BACKLIGHT_ON HIGH

// ── SPI clock speeds ──────────────────────────────────────────────────────────
#define SPI_FREQUENCY       40000000    // 40 MHz display writes
#define SPI_READ_FREQUENCY  20000000    // slower for reliable reads
#define SPI_TOUCH_FREQUENCY  2500000    // XPT2046 max 2.5 MHz

// ── Color / byte order ────────────────────────────────────────────────────────
#define TFT_RGB_ORDER TFT_RGB   // ST7796S default; swap to TFT_BGR if colors look wrong
#define TFT_INVERSION_ON        // required on most ST7796S modules for correct colors

// ── Font loading (we use our own, no built-in glyphs needed) ─────────────────
#define LOAD_GLCD   0
#define LOAD_FONT2  0
#define LOAD_FONT4  0
#define LOAD_FONT6  0
#define LOAD_FONT7  0
#define LOAD_FONT8  0
#define LOAD_GFXFF  0

#define SMOOTH_FONT 0
