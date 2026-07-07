#
# game_include.py — PlatformIO pre-script for env:Game
#
# The game lives under "lemon dame/game_esp32", and that SPACE in the folder name
# breaks a normal `-I"..."` build flag: PlatformIO tokenises build_flags on
# whitespace (even inside quotes), so the include path arrives at the compiler as
# two broken fragments ("-Ilemon" + "dame/game_esp32/include"). The headers — and
# critically the game's lv_conf.h — are then never found, and LVGL silently falls
# back to its template config.
#
# Adding the directory through SCons CPPPATH instead passes it as a single Python
# string, which SCons quotes correctly. This propagates to the library (LVGL,
# TFT_eSPI) builds too, so LVGL picks up the game's lv_conf.h.
#
Import("env")
import os

game_include = os.path.join(env["PROJECT_DIR"], "lemon dame", "game_esp32", "include")
env.Append(CPPPATH=[game_include])
