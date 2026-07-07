#pragma once
#include <lvgl.h>

// Fonts baked from LowresPixel-Regular.otf by bake_font_lvgl.py
// LV_FONT_DECLARE expands to: extern const lv_font_t <name>;
LV_FONT_DECLARE(font_lowres_10);
LV_FONT_DECLARE(font_lowres_12);
LV_FONT_DECLARE(font_lowres_18);

// Called once from setup() — builds every LVGL screen and wires callbacks.
void ui_init();

// Called every loop() iteration — syncs pet state (sprite, bars, mood label)
// to the LVGL objects without rebuilding the screen.
void ui_update_pet();

// Called from serial handler when the user taps "Done" on a task via UART.
void ui_complete_task_extern();
