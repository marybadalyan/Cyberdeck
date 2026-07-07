/**
 * main.cpp — Cyberdeck Hoysonfd 4" build
 * ESP32-32E · ST7796S 480×320 · LVGL 8.x · TFT_eSPI
 *
 * ════════════════════════════════════════════════════════════════════════════
 * MEMORY BUDGET (ESP32 has 520 KB SRAM + 4 MB PSRAM on this module)
 * ════════════════════════════════════════════════════════════════════════════
 *
 * FLASH (4 MB total, ~1.5 MB usable after bootloader + partition table)
 * ──────────────────────────────────────────────────────────────────────────
 *  Scaled sprite pixel arrays (stored in PROGMEM / flash):
 *    happy      148×150  =  44,400 B   ( 43 KB)
 *    eat        148×150  =  44,400 B   ( 43 KB)
 *    excited    148×150  =  44,400 B   ( 43 KB)
 *    sad        148×150  =  44,400 B   ( 43 KB)
 *    sleep      148×149  =  44,104 B   ( 43 KB)
 *    angry      148×145  =  42,920 B   ( 41 KB)
 *    hungry     148×146  =  43,216 B   ( 42 KB)
 *    background 480×320  = 307,200 B  (300 KB)  — full-screen bg
 *    food icon   48× 48  =   4,608 B   (  4 KB)
 *    heart icon  26× 26  =   1,352 B   (  1 KB)
 *    energy icon 26× 26  =   1,352 B   (  1 KB)
 *    ─────────────────────────────────────────────
 *    Total sprites                    ≈ 622 KB
 *
 *  LowresPixel font bitmaps (3 sizes, ASCII + extras):
 *    font_lowres_10  ≈   4 KB
 *    font_lowres_12  ≈   6 KB
 *    font_lowres_18  ≈  10 KB
 *    ─────────────────────────────────────────────
 *    Total fonts                      ≈  20 KB
 *
 *  Firmware (LVGL + TFT_eSPI + Arduino + our code)  ≈ 700 KB
 *  ─────────────────────────────────────────────────────────
 *  Total flash estimate                             ≈ 1,342 KB  ✓ fits in 1.5 MB
 *
 * RAM (520 KB SRAM)
 * ──────────────────────────────────────────────────────────────────────────
 *  LVGL internal heap (lv_conf.h → LV_MEM_SIZE)     =  48 KB
 *  LVGL task + input bookkeeping                     ≈   8 KB
 *  Arduino / FreeRTOS overhead                       ≈  60 KB
 *  Serial buffers, task list structs, pet state      ≈   4 KB
 *  Stack (main task + LVGL task)                     ≈  16 KB
 *  ─────────────────────────────────────────────────────────
 *  Total SRAM estimate                              ≈ 136 KB  ✓ fits in 520 KB
 *
 * PSRAM (4 MB — for large pixel buffers)
 * ──────────────────────────────────────────────────────────────────────────
 *  LVGL draw buffer #1  480×40×2 B                  =  38.4 KB
 *  LVGL draw buffer #2  480×40×2 B                  =  38.4 KB
 *  ─────────────────────────────────────────────────────────
 *  Total PSRAM used                                 ≈  77 KB  (of 4 MB)
 *
 * NOTE: Sprite pixel arrays live in flash (PROGMEM). LVGL reads them
 * through its image decoder into its draw buffer one tile at a time —
 * no full sprite copy in RAM needed.
 * ════════════════════════════════════════════════════════════════════════════
 */

#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>
#include <TFT_eSPI.h>
#include <lvgl.h>
#include <TAMC_GT911.h>

#include "ui.h"
#include "pet.h"

// ── Display / touch ───────────────────────────────────────────────────────────
static TFT_eSPI tft;

// GT911 capacitive touch — I²C on pins 21(SDA) / 22(SCL)
// Pass the physical panel dimensions (portrait native: 320 wide × 480 tall).
// We rotate the coordinates manually in touch_read() to match TFT rotation 1.
#define CTP_SDA  21
#define CTP_SCL  22
#define CTP_INT  34
#define CTP_RST  33
static TAMC_GT911 tp(CTP_SDA, CTP_SCL, CTP_INT, CTP_RST,
                     /*width=*/320, /*height=*/480);

// Two LVGL draw buffers allocated in PSRAM (38.4 KB each)
static lv_color_t *draw_buf_1 = nullptr;
static lv_color_t *draw_buf_2 = nullptr;
static lv_disp_draw_buf_t disp_draw_buf;
static lv_disp_drv_t      disp_drv;
static lv_indev_drv_t     touch_drv;

// ── Serial (Music ESP bridge — same protocol as the old firmware) ─────────────
static String   serialBuf = "";
static String   s2Buf     = "";
#define UART_RX_PIN 14
#define UART_TX_PIN 12

// ── LVGL tick source ──────────────────────────────────────────────────────────
static void IRAM_ATTR lv_tick_cb() {
    lv_tick_inc(1);   // called by a 1 ms hardware timer
}
static hw_timer_t *lv_timer_handle = nullptr;

// ── TFT_eSPI flush callback ───────────────────────────────────────────────────
static void disp_flush(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_p) {
    uint32_t w = area->x2 - area->x1 + 1;
    uint32_t h = area->y2 - area->y1 + 1;
    tft.startWrite();
    tft.setAddrWindow(area->x1, area->y1, w, h);
    // lv_color_t is uint16_t RGB565 — push directly
    tft.pushColors((uint16_t *)color_p, w * h, true);
    tft.endWrite();
    lv_disp_flush_ready(drv);
}

// ── GT911 capacitive touch read callback ─────────────────────────────────────
static void touch_read(lv_indev_drv_t *drv, lv_indev_data_t *data) {
    tp.read();
    if (tp.isTouched && tp.touches > 0) {
        // GT911 reports in physical portrait coordinates (0,0 = top-left in
        // portrait). TFT is rotated 90° (setRotation(1) = landscape, USB left).
        // Portrait (px, py) → landscape (lx, ly):
        //   lx = py
        //   ly = (320 - 1) - px
        uint16_t px = tp.points[0].x;
        uint16_t py = tp.points[0].y;
        data->point.x = (lv_coord_t)py;
        data->point.y = (lv_coord_t)(319 - px);
        data->state   = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

// ── Serial helpers (same protocol as old main.cpp) ────────────────────────────
static void handle_serial() {
    while (Serial.available()) {
        char c = (char)Serial.read();
        if (c == '\n') {
            serialBuf.trim();
            if      (serialBuf == "D" || serialBuf == "d") pet_complete_task();
            else if (serialBuf == "1")                      pet.has_overdue = true;
            else if (serialBuf == "0")                      pet.has_overdue = false;
            else if (serialBuf == "APP:MUSIC")              Serial2.println("Music");
            else if (serialBuf == "MUS:PAUSE")              Serial2.println("Pause");
            else if (serialBuf == "MUS:PLAY")               Serial2.println("Play");
            serialBuf = "";
        } else {
            serialBuf += c;
        }
    }
}

static void forward_music_status() {
    while (Serial2.available()) {
        char c = (char)Serial2.read();
        if (c == '\n') {
            s2Buf.trim();
            if (s2Buf.length()) Serial.println(s2Buf);
            s2Buf = "";
        } else {
            s2Buf += c;
        }
    }
}

// ── setup ─────────────────────────────────────────────────────────────────────
void setup() {
    Serial.begin(115200);
    Serial2.begin(115200, SERIAL_8N1, UART_RX_PIN, UART_TX_PIN);

    // ── Display init ──────────────────────────────────────────────────────────
    tft.init();
    tft.setRotation(1);          // landscape: 480 wide × 320 tall
    tft.fillScreen(TFT_BLACK);

    // ── GT911 capacitive touch init ───────────────────────────────────────────
    Wire.begin(CTP_SDA, CTP_SCL);
    tp.begin();

    // ── Backlight on ─────────────────────────────────────────────────────────
#ifdef TFT_BL
    pinMode(TFT_BL, OUTPUT);
    digitalWrite(TFT_BL, TFT_BACKLIGHT_ON);
#endif

    // ── LVGL init ─────────────────────────────────────────────────────────────
    lv_init();

    // Allocate draw buffers from PSRAM
    draw_buf_1 = (lv_color_t *)ps_malloc(LV_HOR_RES_MAX * 40 * sizeof(lv_color_t));
    draw_buf_2 = (lv_color_t *)ps_malloc(LV_HOR_RES_MAX * 40 * sizeof(lv_color_t));
    if (!draw_buf_1 || !draw_buf_2) {
        // PSRAM not available — fall back to a single smaller SRAM buffer
        static lv_color_t sram_buf[LV_HOR_RES_MAX * 10];
        draw_buf_1 = sram_buf;
        draw_buf_2 = nullptr;
        lv_disp_draw_buf_init(&disp_draw_buf, draw_buf_1, nullptr,
                              LV_HOR_RES_MAX * 10);
    } else {
        lv_disp_draw_buf_init(&disp_draw_buf, draw_buf_1, draw_buf_2,
                              LV_HOR_RES_MAX * 40);
    }

    // Register display driver
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res  = 480;
    disp_drv.ver_res  = 320;
    disp_drv.flush_cb = disp_flush;
    disp_drv.draw_buf = &disp_draw_buf;
    lv_disp_drv_register(&disp_drv);

    // Register touch input driver
    lv_indev_drv_init(&touch_drv);
    touch_drv.type    = LV_INDEV_TYPE_POINTER;
    touch_drv.read_cb = touch_read;
    lv_indev_drv_register(&touch_drv);

    // ── 1 ms tick via hardware timer ──────────────────────────────────────────
    lv_timer_handle = timerBegin(0, 80, true);   // timer 0, 80 MHz / 80 = 1 µs tick
    timerAttachInterrupt(lv_timer_handle, &lv_tick_cb, true);
    timerAlarmWrite(lv_timer_handle, 1000, true); // fire every 1000 µs = 1 ms
    timerAlarmEnable(lv_timer_handle);

    // ── Build UI ──────────────────────────────────────────────────────────────
    ui_init();

    Serial.println("BLOBBY_READY");
}

// ── loop ──────────────────────────────────────────────────────────────────────
static unsigned long last_pet_ms  = 0;
static unsigned long last_send_ms = 0;

void loop() {
    lv_timer_handler();   // run LVGL tasks (flush, animations, events)

    unsigned long now = millis();

    // Pet simulation tick (100 ms granularity — same as old firmware)
    float dt = (now - last_pet_ms) / 1000.0f;
    if (dt >= 0.1f) {
        if (dt > 0.1f) dt = 0.1f;
        pet_update(dt);
        last_pet_ms = now;
    }

    // Push pet state to UI (sprite swap, bar values, mood label)
    ui_update_pet();

    // Relay serial commands from laptop / Music ESP
    handle_serial();
    forward_music_status();

    // Broadcast pet state over USB serial (same format, same cadence)
    if (now - last_send_ms >= 100) {
        send_state();
        last_send_ms = now;
    }

    delay(5);   // yield to FreeRTOS / WiFi stack
}
