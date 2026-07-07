// ── Blobby Task Manager — a screen for the music player ───────────────────────
// A faithful port of UI/PixelPet_TaskManager/game.py (480x320 landscape) drawn
// directly with TFT_eSPI, sharing the player's display + FT6236 touch + SPI bus.
//
// The host (main.cpp) owns the TFT and the VSPI mutex and passes them in. While
// this screen is active the player pauses audio (playing=false) and switches the
// panel to landscape (setRotation(1)); touch coords are remapped to landscape by
// the host before calling blobby_touch().
#pragma once
#include <Arduino.h>
#include <TFT_eSPI.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

// What a touch asked the host to do. STAY = remain on the Blobby screen.
enum BlobbyAction { BLOBBY_STAY, BLOBBY_EXIT_MUSIC, BLOBBY_EXIT_HOME };

// Wire up the shared display + bus mutex (call once from setup()).
void blobby_init(TFT_eSPI* tft, SemaphoreHandle_t spiMutex);

// Reset transient UI state (keyboard/nav/input) and force a full redraw. Call on
// every entry to the screen. The pet's accumulated stats persist across entries.
void blobby_enter();

// Advance the pet simulation and UI animations by dt seconds.
void blobby_tick(float dt);

// Draw whatever changed since the last call. Cheap when idle. Call each loop().
void blobby_render();

// Handle a tap at landscape coords (480x320). Returns the nav action, if any.
BlobbyAction blobby_touch(int x, int y);

// ── Cyberdeck launcher hub (the home.py "choose your app" screen) ────────────
// Landscape too; shares the Blobby module's fonts/sprites/nav-drawer. Boot here.
enum LauncherAction { LAUNCH_STAY, LAUNCH_MUSIC, LAUNCH_TASKS };

void launcher_enter();
void launcher_tick(float dt);     // drives the nav-drawer slide animation
void launcher_render();
LauncherAction launcher_touch(int x, int y);
