/**
 * lv_conf.h — LVGL 8.x configuration for Cyberdeck Hoysonfd 4" build
 * Tuned for ESP32-32E with PSRAM, ST7796S 480x320, touch CST816S.
 */

#if 1  /* Set this to "1" to enable the content below */

#ifndef LV_CONF_H
#define LV_CONF_H

#include <stdint.h>

/* ── Color depth ──────────────────────────────────────────────────────────── */
#define LV_COLOR_DEPTH     16   /* RGB565 — matches ST7796S native format    */
#define LV_COLOR_16_SWAP    0   /* pushColors(buf, n, true) already swaps    */

/* ── Memory ───────────────────────────────────────────────────────────────── */
/* LVGL internal heap (object descriptors, animation state, etc.)
   We keep this small and allocate sprite pixel buffers from PSRAM manually. */
#define LV_MEM_CUSTOM       0
#define LV_MEM_SIZE        (48 * 1024U)   /* 48 KB in IRAM */

/* Enable PSRAM for large buffers (draw buf, sprite pixel data) */
#define LV_MEM_ADR          0            /* 0 = use lv_mem_buf (internal)    */

/* ── Display ──────────────────────────────────────────────────────────────── */
#define LV_HOR_RES_MAX     480
#define LV_VER_RES_MAX     320

/* Draw buffer: 2 × 40 lines = 2 × 480×40×2 B = 76.8 KB  (in PSRAM)        */
#define LV_DISP_DEF_REFR_PERIOD   16    /* ~60 fps target                    */

/* ── Input devices ────────────────────────────────────────────────────────── */
#define LV_INDEV_DEF_READ_PERIOD  30    /* ms between touch polls             */

/* ── Feature flags ────────────────────────────────────────────────────────── */
#define LV_USE_ANIMATION    1
#define LV_USE_SHADOW       0   /* too expensive without GPU                 */
#define LV_USE_BLEND_MODES  1
#define LV_USE_OPA_SCALE    1
#define LV_USE_IMG_TRANSFORM 1
#define LV_USE_GROUP        1
#define LV_USE_GPU          0

/* ── Widgets we actually use ─────────────────────────────────────────────── */
#define LV_USE_ARC          0
#define LV_USE_BAR          1   /* stat bars                                 */
#define LV_USE_BTN          1
#define LV_USE_BTNMATRIX    1   /* on-screen keyboard                        */
#define LV_USE_CANVAS       1   /* sprite blitting                           */
#define LV_USE_CHECKBOX     1   /* task checkboxes                           */
#define LV_USE_DROPDOWN     0
#define LV_USE_CALENDAR     0
#define LV_USE_CALENDAR_HEADER_ARROW   0
#define LV_USE_CALENDAR_HEADER_DROPDOWN 0
#define LV_USE_IMG          1   /* Blobby sprites                            */
#define LV_USE_LABEL        1
#define LV_USE_LINE         1
#define LV_USE_LIST         0
#define LV_USE_METER        0
#define LV_USE_MSGBOX       0
#define LV_USE_ROLLER       0
#define LV_USE_SLIDER       0
#define LV_USE_SPINBOX      0
#define LV_USE_SPINNER      0
#define LV_USE_TABLE        0
#define LV_USE_TABVIEW      0
#define LV_USE_TEXTAREA     1   /* task input field                          */
#define LV_USE_WIN          0

/* ── Fonts ────────────────────────────────────────────────────────────────── */
/* Disable all built-in fonts to save flash; we bake our own from LowresPixel */
#define LV_FONT_MONTSERRAT_8   0
#define LV_FONT_MONTSERRAT_10  0
#define LV_FONT_MONTSERRAT_12  0
#define LV_FONT_MONTSERRAT_14  0
#define LV_FONT_MONTSERRAT_16  0
#define LV_FONT_MONTSERRAT_18  0
#define LV_FONT_MONTSERRAT_20  0
#define LV_FONT_MONTSERRAT_22  0
#define LV_FONT_MONTSERRAT_24  0
#define LV_FONT_MONTSERRAT_26  0
#define LV_FONT_MONTSERRAT_28  0
#define LV_FONT_MONTSERRAT_30  0
#define LV_FONT_MONTSERRAT_32  0
#define LV_FONT_MONTSERRAT_34  0
#define LV_FONT_MONTSERRAT_36  0
#define LV_FONT_MONTSERRAT_38  0
#define LV_FONT_MONTSERRAT_40  0
#define LV_FONT_MONTSERRAT_42  0
#define LV_FONT_MONTSERRAT_44  0
#define LV_FONT_MONTSERRAT_46  0
#define LV_FONT_MONTSERRAT_48  0
#define LV_FONT_UNSCII_8       0
#define LV_FONT_UNSCII_16      0

/* The three LowresPixel sizes are declared extern in ui.h and defined in
   the generated font_lowres_NN.c files produced by bake_font_lvgl.py.      */
#define LV_FONT_CUSTOM_DECLARE \
    LV_FONT_DECLARE(font_lowres_10) \
    LV_FONT_DECLARE(font_lowres_12) \
    LV_FONT_DECLARE(font_lowres_18)

/* Default font used by LVGL for system widgets if we don't override         */
#define LV_FONT_DEFAULT  &font_lowres_12

/* ── Logging ──────────────────────────────────────────────────────────────── */
#define LV_USE_LOG          0

/* ── Asserts ──────────────────────────────────────────────────────────────── */
#define LV_USE_ASSERT_NULL          1
#define LV_USE_ASSERT_MALLOC        1
#define LV_USE_ASSERT_OBJ           0
#define LV_USE_ASSERT_STYLE         0

/* ── Performance ──────────────────────────────────────────────────────────── */
#define LV_ATTRIBUTE_FAST_MEM       IRAM_ATTR
#define LV_ATTRIBUTE_MEM_ALIGN_SIZE 4

/* ── Image decoder ────────────────────────────────────────────────────────── */
#define LV_IMG_CF_INDEXED_1_BIT  0
#define LV_IMG_CF_INDEXED_2_BIT  0
#define LV_IMG_CF_INDEXED_4_BIT  0
#define LV_IMG_CF_INDEXED_8_BIT  0
#define LV_IMG_CF_ALPHA_1_BIT    0
#define LV_IMG_CF_ALPHA_2_BIT    0
#define LV_IMG_CF_ALPHA_4_BIT    0
#define LV_IMG_CF_ALPHA_8_BIT    0

#endif /* LV_CONF_H */
#endif /* "1" guard */
