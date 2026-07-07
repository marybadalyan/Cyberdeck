#!/usr/bin/env python3
"""
Blobby – Task Manager Pet  (480×320 simulation)

Add tasks to keep Blobby fed. Complete them to make it happy!
Ignore tasks too long → angry. Let hunger decay → add more tasks.

Controls
────────
  Tap input field         show on-screen keyboard
  Keyboard letters        type task name
  [^] shift               toggle uppercase / lowercase
  [<-] backspace          delete last char
  [OK] or physical Enter  add task
  [X] on keyboard         close keyboard
  Click [Done]            complete a task
  Mouse wheel             scroll task list
  ESC                     quit
"""

import argparse, glob, os, queue, re, sys, threading, time
import pygame
import pygame.font   # explicit import required on Python 3.14+
from PIL import Image

# ── Display ───────────────────────────────────────────────────────────────────
WIN_W, WIN_H = 480, 320
FPS          = 30

PET_W   = 185
PANEL_X = PET_W
PANEL_W = WIN_W - PET_W   # 295 px

ASSET_DIR      = os.path.join(os.path.dirname(__file__), "Blobby")
ICON_SIZE      = (26, 26)
FOOD_ICON_SIZE = (48, 48)
TRANSPARENT    = 0xF81F

# ── Palette ───────────────────────────────────────────────────────────────────
C_BG       = (253, 248, 234)
C_BORDER   = (160, 140, 190)
C_TEXT     = (148,  80, 200)
C_WHITE    = (255, 255, 255)
C_HAPPY    = (255, 100, 140)
C_HUNGER   = (255, 160,  60)
C_ENERGY   = (120, 210, 100)
C_BAR_BG   = (210, 200, 190)
C_DONE     = (100, 190, 110)
C_DONE_TXT = (180, 170, 160)
C_INPUT_BG = (255, 252, 242)
C_KEY_BG   = (220, 210, 235)   # normal key
C_KEY_ACT  = (148,  80, 200)   # pressed / action key
C_KEY_SHF  = (255, 100, 140)   # shift-active tint
C_KB_BG    = (235, 225, 248)   # keyboard panel bg

# ── Stat tuning (keep in sync with src/main.cpp) ─────────────────────────────
HUNGER_DECAY  = 1.8
HAPPY_DECAY   = 0.7
ENERGY_DECAY  = 0.4
ENERGY_REGEN  = 3.5

TASK_HUNGER  = +35
TASK_HAPPY   = +25
TASK_ENERGY  = -15

TASK_OVERDUE_SECS = 90.0

# ── Nav drawer ────────────────────────────────────────────────────────────────
NAV_TAB_W   = 20
NAV_DRAW_W  = 110
NAV_ANIM    = 900   # px/sec

# exit codes home.py reads after subprocess.run()
EXIT_HOME  = 0
EXIT_MUSIC = 2

C_KB_BG    = (235, 225, 248)
C_NAV_HOME = (255, 100, 140)
C_NAV_MUS  = (120, 210, 100)
C_TAB      = (148,  80, 200)

def draw_nav_drawer(surf, drawer_x: int, font_sm, font_xs):
    """Overlay the slide-out nav drawer. Returns (nav_rects, tab_rect)."""
    visible_w = WIN_W - drawer_x

    if visible_w > NAV_TAB_W + 4:
        dim = pygame.Surface((drawer_x, WIN_H), pygame.SRCALPHA)
        dim.fill((30, 20, 50, 70))
        surf.blit(dim, (0, 0))

    panel = pygame.Surface((visible_w, WIN_H), pygame.SRCALPHA)
    panel.fill((*C_KB_BG, 248))
    surf.blit(panel, (drawer_x, 0))
    pygame.draw.line(surf, C_BORDER, (drawer_x, 0), (drawer_x, WIN_H), 2)

    arrow = "◄" if visible_w > NAV_TAB_W + 6 else "►"
    at = font_xs.render(arrow, True, C_WHITE)
    tab_rect = pygame.Rect(drawer_x, WIN_H // 2 - 32, NAV_TAB_W, 64)
    pygame.draw.rect(surf, C_TAB, tab_rect, border_radius=5)
    surf.blit(at, (tab_rect.centerx - at.get_width() // 2,
                   tab_rect.centery - at.get_height() // 2))

    nav_rects = []
    if visible_w > NAV_TAB_W + 16:
        cx = drawer_x + NAV_TAB_W + 4
        cw = WIN_W - cx - 6

        nt = font_xs.render("NAVIGATE", True, C_BORDER)
        surf.blit(nt, (cx + cw // 2 - nt.get_width() // 2, 10))
        pygame.draw.line(surf, C_BORDER, (drawer_x + NAV_TAB_W + 2, 24), (WIN_W - 4, 24), 1)

        btns = [("Home", EXIT_HOME, C_NAV_HOME), ("Music", EXIT_MUSIC, C_NAV_MUS)]
        btn_h, gap = 38, 8
        total = len(btns) * btn_h + (len(btns) - 1) * gap
        sy = WIN_H // 2 - total // 2
        for i, (label, code, color) in enumerate(btns):
            by = sy + i * (btn_h + gap)
            bs = pygame.Surface((cw, btn_h), pygame.SRCALPHA)
            r, g, b = color
            bs.fill((r, g, b, 220))
            surf.blit(bs, (cx, by))
            pygame.draw.rect(surf, C_WHITE, (cx, by, cw, btn_h), 1, border_radius=6)
            lt = font_sm.render(label, True, C_WHITE)
            surf.blit(lt, (cx + cw // 2 - lt.get_width() // 2,
                           by + btn_h // 2 - lt.get_height() // 2))
            nav_rects.append((code, pygame.Rect(cx, by, cw, btn_h)))

        cur = font_xs.render("on: tasks", True, C_BORDER)
        surf.blit(cur, (cx + cw // 2 - cur.get_width() // 2, WIN_H - 16))

    return nav_rects, tab_rect


# ── Keyboard layout ───────────────────────────────────────────────────────────
# Row definitions: each entry is either a letter string or a tuple (label, action, width)
_L = 43   # standard key width
_H = 27   # key height
_G = 3    # gap between keys

# (display_label, action_value, pixel_width)
# action_value: single char → type it; special strings handled below
KB_ROWS: list[list] = [
    [(c, c, _L) for c in "QWERTYUIOP"],
    [(c, c, 46) for c in "ASDFGHJKL"],
    [("^", "SHIFT", 55)] + [(c, c, _L) for c in "ZXCVBNM"] + [("<-", "BACK", 55)],
    [("SPACE", " ", 280), ("OK", "ENTER", 100)],
]

KB_TOP    = 172   # y where keyboard overlay begins
KB_BAR_H  = 22    # input-display bar height
_kb_row_start_y = KB_TOP + KB_BAR_H + 3   # first key row y

def _row_y(row: int) -> int:
    return _kb_row_start_y + row * (_H + _G)   # 195, 225, 255, 285

def _row_left(row_def: list) -> int:
    total = sum(kw for _, _, kw in row_def) + _G * (len(row_def) - 1)
    return (WIN_W - total) // 2


# ── Asset loading ─────────────────────────────────────────────────────────────

def load_sprite(name: str) -> pygame.Surface:
    path = os.path.join(ASSET_DIR, f"{name}.c")
    with open(path) as f:
        text = f.read()
    w = int(re.search(r"_WIDTH\s+(\d+)",  text).group(1))
    h = int(re.search(r"_HEIGHT\s+(\d+)", text).group(1))
    array_text = text[text.index("= {") + 3:]
    values = [int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]{4}", array_text)]
    pixels = []
    for val in values[:w * h]:
        if val == TRANSPARENT:
            pixels.append((0, 0, 0, 0))
        else:
            r = ((val >> 11) & 0x1F) * 255 // 31
            g = ((val >>  5) & 0x3F) * 255 // 63
            b = ( val        & 0x1F) * 255 // 31
            pixels.append((r, g, b, 255))
    img = Image.new("RGBA", (w, h))
    img.putdata(pixels)
    return pygame.image.frombytes(img.tobytes(), (w, h), "RGBA")


def scale_to_fit(surf: pygame.Surface, tw: int, th: int) -> pygame.Surface:
    sw, sh = surf.get_size()
    s = min(tw / sw, th / sh)
    return pygame.transform.smoothscale(surf, (max(1, int(sw * s)), max(1, int(sh * s))))


# ── Standalone Pet ────────────────────────────────────────────────────────────

class Pet:
    def __init__(self):
        self.happiness = 75.0
        self.hunger    = 70.0
        self.energy    = 80.0
        self.state     = "idle"
        self.state_timer = 0.0
        self._anim_timer = 0.0
        self._has_overdue = False
        self._sprite = "happy"
        self._mood   = "Chillin'"

    def set_overdue(self, v: bool):
        self._has_overdue = v

    def complete_task(self):
        self.hunger    = min(100, self.hunger    + TASK_HUNGER)
        self.happiness = min(100, self.happiness + TASK_HAPPY)
        self.energy    = max(0,   self.energy    + TASK_ENERGY)
        self.state     = "eat"
        self.state_timer = 2.5

    def update(self, dt: float):
        if self.state == "sleeping":
            self.energy    = min(100, self.energy    + ENERGY_REGEN * dt)
            self.happiness = min(100, self.happiness + 0.05 * dt)
            if self.energy >= 90:
                self.state = "idle"
            self._refresh(); return

        self.hunger    = max(0, self.hunger    - HUNGER_DECAY * dt)
        self.happiness = max(0, self.happiness - HAPPY_DECAY  * dt)
        self.energy    = max(0, self.energy    - ENERGY_DECAY * dt)

        if self.energy <= 0 and self.state == "idle":
            self.state = "sleeping"
            self._refresh(); return

        if self.state != "idle":
            self.state_timer -= dt
            if self.state_timer <= 0:
                self.state = "idle"
            self._refresh(); return

        self._anim_timer += dt
        if self._anim_timer >= 4.0:
            self._anim_timer = 0
        self._refresh()

    def _refresh(self):
        self._sprite = self._calc_sprite()
        self._mood   = self._calc_mood()

    def _calc_sprite(self) -> str:
        if self.state == "sleeping": return "sleep"
        if self.state == "eat":      return "eat"
        if self.energy      <  15:   return "sleep"
        if self._has_overdue:        return "angry"
        if self.hunger      <  20:   return "hungry"
        if self.happiness   <  25:   return "sad"
        if self.happiness   >  85 and self.energy > 60: return "excited"
        return "happy"

    def _calc_mood(self) -> str:
        if self.state == "sleeping": return "Sleeping..."
        if self.state == "eat":      return "Nom nom!"
        if self.energy      <  15:   return "So sleepy..."
        if self._has_overdue:        return "Do ur tasks!"
        if self.hunger      <  20:   return "Add a task!"
        if self.happiness   <  25:   return "Sad..."
        if self.happiness   >  85:   return "So happy!"
        return "Chillin'"

    def sprite_name(self) -> str: return self._sprite
    def mood_label(self)  -> str: return self._mood


# ── Serial Pet (ESP32 bridge) ─────────────────────────────────────────────────

class SerialPet:
    def __init__(self):
        self.happiness = 75.0
        self.hunger    = 70.0
        self.energy    = 80.0
        self.state     = "idle"
        self._sprite   = "happy"
        self._mood     = "Chillin'"

    def apply_line(self, line: str):
        """Parse  STATE:sprite:mood:hap:hun:ene:state"""
        if not line.startswith("STATE:"):
            return
        parts = line[6:].split(":")
        if len(parts) < 6:
            return
        self._sprite   = parts[0]
        self._mood     = parts[1]
        self.happiness = float(parts[2])
        self.hunger    = float(parts[3])
        self.energy    = float(parts[4])
        self.state     = parts[5]

    def update(self, _dt):     pass
    def set_overdue(self, _v): pass
    def complete_task(self):   pass

    def sprite_name(self) -> str: return self._sprite
    def mood_label(self)  -> str: return self._mood


def find_esp32_port() -> str | None:
    candidates = (
        glob.glob("/dev/cu.usbserial-*") + glob.glob("/dev/cu.SLAB_USBtoUART*") +
        glob.glob("/dev/cu.wchusbserial*") + glob.glob("/dev/cu.usbmodem*") +
        glob.glob("/dev/ttyUSB*") + glob.glob("/dev/ttyACM*")
    )
    return candidates[0] if candidates else None


def serial_reader(ser, q: queue.Queue):
    import serial
    buf = b""
    while True:
        try:
            chunk = ser.read(64)
            if chunk:
                buf += chunk
                while b"\n" in buf:
                    line, buf = buf.split(b"\n", 1)
                    q.put(line.decode("utf-8", errors="replace").strip())
        except serial.SerialException:
            break


# ── Drawing helpers ───────────────────────────────────────────────────────────

def draw_bar(surf, x, y, w, h, value, color, icon=None):
    pygame.draw.rect(surf, C_BAR_BG, (x, y, w, h), border_radius=h // 2)
    fill = max(4, int(value / 100 * w))
    pygame.draw.rect(surf, color,    (x, y, fill, h), border_radius=h // 2)
    pygame.draw.rect(surf, C_BORDER, (x, y, w, h), 2,  border_radius=h // 2)
    if icon:
        iw, ih = icon.get_size()
        surf.blit(icon, (x - iw - 4, y + h // 2 - ih // 2))


def draw_button(surf, x, y, w, h, label, color, font, active=True):
    s = pygame.Surface((w, h), pygame.SRCALPHA)
    r, g, b = color
    s.fill((r, g, b, 255 if active else 100))
    surf.blit(s, (x, y))
    pygame.draw.rect(surf, C_BORDER if active else C_BAR_BG, (x, y, w, h), 2, border_radius=4)
    t = font.render(label, True, C_WHITE)
    surf.blit(t, (x + w // 2 - t.get_width() // 2, y + h // 2 - t.get_height() // 2))
    return pygame.Rect(x, y, w, h)


def draw_keyboard(surf, font, shift_on: bool) -> list[tuple[str, pygame.Rect]]:
    """Draw the on-screen keyboard and return [(action, rect), ...]."""
    # Background panel
    kb_h = WIN_H - KB_TOP
    bg = pygame.Surface((WIN_W, kb_h), pygame.SRCALPHA)
    bg.fill((*C_KB_BG, 245))
    surf.blit(bg, (0, KB_TOP))
    pygame.draw.line(surf, C_BORDER, (0, KB_TOP), (WIN_W, KB_TOP), 2)

    key_rects: list[tuple[str, pygame.Rect]] = []

    for ri, row_def in enumerate(KB_ROWS):
        x = _row_left(row_def)
        y = _row_y(ri)

        for label, action, kw in row_def:
            # Determine display label and key colour
            if action == "SHIFT":
                disp  = label
                color = C_KEY_SHF if shift_on else C_KEY_BG
                tc    = C_WHITE if shift_on else C_TEXT
            elif action in ("BACK", "ENTER"):
                disp  = label
                color = C_KEY_ACT
                tc    = C_WHITE
            elif action == " ":
                disp  = label
                color = C_KEY_BG
                tc    = C_TEXT
            else:
                # Regular letter — apply shift
                disp  = label.upper() if shift_on else label.lower()
                color = C_KEY_BG
                tc    = C_TEXT

            r, g, b = color
            ks = pygame.Surface((kw, _H), pygame.SRCALPHA)
            ks.fill((r, g, b, 230))
            surf.blit(ks, (x, y))
            pygame.draw.rect(surf, C_BORDER, (x, y, kw, _H), 1, border_radius=3)

            kt = font.render(disp, True, tc)
            surf.blit(kt, (x + kw // 2 - kt.get_width()  // 2,
                           y + _H  // 2 - kt.get_height() // 2))

            # Store action with actual case applied for letter keys
            act_out = action.upper() if (shift_on and len(action) == 1 and action.isalpha()) \
                      else action.lower() if (not shift_on and len(action) == 1 and action.isalpha()) \
                      else action
            key_rects.append((act_out, pygame.Rect(x, y, kw, _H)))
            x += kw + _G

    return key_rects


# ── Main ──────────────────────────────────────────────────────────────────────

def run_task_manager(screen, clock, ser=None, line_queue=None, serial_mode=False) -> int:
    """Run Blobby on an already-initialized display surface, in the caller's
    own pygame loop/process — keeps the Task Manager in the same OS window as
    the home screen instead of spawning a second one.

    Returns EXIT_HOME or EXIT_MUSIC depending on which nav action the user picked.
    """
    pygame.display.set_caption(f'Blobby Task Manager  |  {"ESP32" if serial_mode else "Standalone"}')

    if line_queue is None:
        line_queue = queue.Queue()

    _fp = os.path.join(os.path.dirname(__file__), "LowresPixel-Regular.otf")
    font_xs = pygame.font.Font(_fp, 10)
    font_sm = pygame.font.Font(_fp, 12)
    font_lg = pygame.font.Font(_fp, 18)

    screen.fill(C_BG)
    m = font_lg.render("Loading Blobby...", True, C_TEXT)
    screen.blit(m, (WIN_W // 2 - m.get_width() // 2, WIN_H // 2 - 10))
    pygame.display.flip()

    NORMAL_SIZE = (148, 172)
    HUNGRY_SIZE = (170, 196)
    sprites = {
        n: scale_to_fit(load_sprite(n), *(HUNGRY_SIZE if n == "hungry" else NORMAL_SIZE))
        for n in ["happy", "excited", "sad", "angry", "hungry", "sleep", "eat"]
    }
    food_sprite = scale_to_fit(load_sprite("food"), *FOOD_ICON_SIZE)
    icons = {
        "happy":  scale_to_fit(load_sprite("heart"),  *ICON_SIZE),
        "hunger": scale_to_fit(load_sprite("food"),   *ICON_SIZE),
        "energy": scale_to_fit(load_sprite("energy"), *ICON_SIZE),
    }
    bg = load_sprite("background")

    pet    = SerialPet() if serial_mode else Pet()
    last_t = time.time()

    # ── Task manager state ────────────────────────────────────────────────────
    tasks:   list[dict] = []
    input_text   = ""
    scroll_off   = 0
    VISIBLE      = 5
    TASK_H       = 24
    TASK_LIST_Y  = 130
    INPUT_Y      = TASK_LIST_Y + VISIBLE * TASK_H + 6   # 256

    # ── Keyboard state ────────────────────────────────────────────────────────
    show_keyboard = False
    shift_on      = False
    kb_key_rects: list[tuple[str, pygame.Rect]] = []

    cursor_t  = 0.0
    cursor_on = True
    floats:   list = []
    done_rects: list[tuple[int, pygame.Rect]] = []

    # ── Nav drawer state ──────────────────────────────────────────────────────
    nav_drawer_x      = WIN_W - NAV_TAB_W   # current left edge (closed)
    nav_drawer_target = WIN_W - NAV_TAB_W
    nav_drawer_open   = False
    nav_rects_game: list  = []
    nav_tab_rect: pygame.Rect | None = None

    def open_nav():
        nonlocal nav_drawer_target, nav_drawer_open
        nav_drawer_target = WIN_W - NAV_TAB_W - NAV_DRAW_W
        nav_drawer_open   = True

    def close_nav():
        nonlocal nav_drawer_target, nav_drawer_open
        nav_drawer_target = WIN_W - NAV_TAB_W
        nav_drawer_open   = False

    def add_task(text: str):
        nonlocal scroll_off
        tasks.append({"text": text.strip(), "done": False, "added_at": time.time()})
        scroll_off = max(0, len(tasks) - VISIBLE)

    def do_complete(idx: int):
        if 0 <= idx < len(tasks) and not tasks[idx]["done"]:
            tasks[idx]["done"] = True
            if serial_mode and ser:
                ser.write(b"D")
            else:
                pet.complete_task()
            floats.append(["+happy  +hunger", PANEL_X + PANEL_W // 2, 58, 255, -0.65])

    # ── Game loop ─────────────────────────────────────────────────────────────
    while True:
        now   = time.time()
        dt    = min(now - last_t, 0.1)
        last_t = now

        if serial_mode:
            while not line_queue.empty():
                pet.apply_line(line_queue.get_nowait())   # type: ignore[attr-defined]

        pending = [t for t in tasks if not t["done"]]
        pet.set_overdue(any(now - t["added_at"] > TASK_OVERDUE_SECS for t in pending))

        # ── Events ────────────────────────────────────────────────────────────
        for event in pygame.event.get():
            if event.type == pygame.QUIT:
                return EXIT_HOME

            if event.type == pygame.MOUSEBUTTONDOWN:
                mx, my = event.pos

                if event.button == 1:
                    # Nav drawer hit-test (highest priority)
                    if nav_tab_rect and nav_tab_rect.collidepoint(mx, my):
                        open_nav() if not nav_drawer_open else close_nav()
                        continue
                    if nav_drawer_open:
                        hit = False
                        for exit_code, rect in nav_rects_game:
                            if rect.collidepoint(mx, my):
                                return exit_code
                        if mx < nav_drawer_x:
                            close_nav()
                        continue

                if event.button == 1:
                    if show_keyboard:
                        # Hit-test keyboard keys
                        for action, rect in kb_key_rects:
                            if rect.collidepoint(mx, my):
                                if action == "SHIFT":
                                    shift_on = not shift_on
                                elif action == "BACK":
                                    input_text = input_text[:-1]
                                elif action == "ENTER":
                                    if input_text.strip():
                                        add_task(input_text)
                                        input_text = ""
                                elif action == "CLOSE":
                                    show_keyboard = False
                                else:
                                    if len(input_text) < 30:
                                        input_text += action
                                break
                        # X button in input bar
                        x_rect = pygame.Rect(WIN_W - 28, KB_TOP + 3, 22, KB_BAR_H - 6)
                        if x_rect.collidepoint(mx, my):
                            show_keyboard = False
                    else:
                        # Done buttons in task list
                        for idx, rect in done_rects:
                            if rect.collidepoint(mx, my):
                                do_complete(idx)
                        # Input field → open keyboard
                        in_rect = pygame.Rect(PANEL_X + 8, INPUT_Y, 208, 22)
                        add_rect = pygame.Rect(PANEL_X + 220, INPUT_Y, 65, 22)
                        if in_rect.collidepoint(mx, my) or add_rect.collidepoint(mx, my):
                            show_keyboard = True

                if not show_keyboard:
                    if event.button == 4:
                        scroll_off = max(0, scroll_off - 1)
                    if event.button == 5:
                        scroll_off = min(max(0, len(tasks) - VISIBLE), scroll_off + 1)

            if event.type == pygame.KEYDOWN:
                if event.key == pygame.K_ESCAPE:
                    if nav_drawer_open:
                        close_nav()
                    elif show_keyboard:
                        show_keyboard = False
                    else:
                        return EXIT_HOME
                elif event.key == pygame.K_RETURN and input_text.strip():
                    add_task(input_text); input_text = ""
                    show_keyboard = False
                elif event.key == pygame.K_BACKSPACE:
                    input_text = input_text[:-1]
                elif event.unicode and event.unicode.isprintable() and len(input_text) < 30:
                    input_text += event.unicode

        pet.update(dt)

        # Animate nav drawer
        diff = nav_drawer_target - nav_drawer_x
        if abs(diff) > 1:
            nav_drawer_x += min(abs(diff), NAV_ANIM * dt) * (1 if diff > 0 else -1)
        else:
            nav_drawer_x = nav_drawer_target

        floats = [f for f in floats if f[3] > 0]
        for fx in floats:
            fx[2] += fx[4]; fx[3] -= 3

        cursor_t += dt
        if cursor_t >= 0.5:
            cursor_t = 0.0; cursor_on = not cursor_on

        # ── Draw ──────────────────────────────────────────────────────────────
        screen.blit(bg, (0, 0))

        # Pet sprite — centered in 185px column
        spr = sprites.get(pet.sprite_name(), sprites["happy"])
        sx  = max(2, PET_W // 2 - spr.get_width()  // 2)
        sy  = WIN_H // 2 - spr.get_height() // 2 - (15 if pet.sprite_name() == "hungry" else 0)
        screen.blit(spr, (sx, sy))

        if pet.state == "eat":
            screen.blit(food_sprite, (sx + spr.get_width() - 8,
                                      sy + spr.get_height() - food_sprite.get_height()))

        # Floating texts
        for fx in floats:
            t = font_xs.render(fx[0], True, C_TEXT)
            t.set_alpha(max(0, min(255, int(fx[3]))))
            screen.blit(t, (PANEL_X + PANEL_W // 2 - t.get_width() // 2, int(fx[2])))

        # SIM/ESP32 badge
        badge_txt = "ESP32" if serial_mode else "SIM"
        badge_c   = (80, 160, 80) if serial_mode else (160, 120, 80)
        b = font_xs.render(badge_txt, True, C_WHITE)
        pygame.draw.rect(screen, badge_c, (4, 4, b.get_width() + 8, b.get_height() + 4), border_radius=3)
        screen.blit(b, (8, 6))

        pygame.draw.line(screen, C_BORDER, (PET_W, 0), (PET_W, WIN_H), 2)

        # ── Right panel ───────────────────────────────────────────────────────
        panel = pygame.Surface((PANEL_W, WIN_H), pygame.SRCALPHA)
        panel.fill((245, 238, 218, 230))
        screen.blit(panel, (PANEL_X, 0))

        # Title + mood
        nt = font_lg.render("BLOBBY", True, C_TEXT)
        screen.blit(nt, (PANEL_X + PANEL_W // 2 - nt.get_width() // 2, 6))
        mt = font_xs.render(pet.mood_label(), True, C_TEXT)
        screen.blit(mt, (PANEL_X + PANEL_W // 2 - mt.get_width() // 2, 28))

        pygame.draw.line(screen, C_BORDER, (PANEL_X + 8, 42), (WIN_W - 8, 42), 1)

        # Stat bars
        BAR_X = PANEL_X + 36
        BAR_W = PANEL_W - 55
        BAR_H = 11
        GAP   = 22
        draw_bar(screen, BAR_X, 48,           BAR_W, BAR_H, pet.happiness, C_HAPPY,  icons["happy"])
        draw_bar(screen, BAR_X, 48 + GAP,     BAR_W, BAR_H, pet.hunger,    C_HUNGER, icons["hunger"])
        draw_bar(screen, BAR_X, 48 + GAP * 2, BAR_W, BAR_H, pet.energy,    C_ENERGY, icons["energy"])
        for i, val in enumerate([pet.happiness, pet.hunger, pet.energy]):
            vt = font_xs.render(f"{int(val)}", True, C_TEXT)
            screen.blit(vt, (BAR_X + BAR_W + 3, 48 + GAP * i + BAR_H // 2 - vt.get_height() // 2))

        pygame.draw.line(screen, C_BORDER, (PANEL_X + 8, 116), (WIN_W - 8, 116), 1)

        # Tasks header
        tl = font_sm.render("* TASKS *", True, C_TEXT)
        screen.blit(tl, (PANEL_X + PANEL_W // 2 - tl.get_width() // 2, 119))
        if len(tasks) > VISIBLE:
            end = min(scroll_off + VISIBLE, len(tasks))
            sc  = font_xs.render(f"{scroll_off+1}-{end}/{len(tasks)}", True, C_BORDER)
            screen.blit(sc, (WIN_W - sc.get_width() - 8, 119))

        # Task rows
        done_rects = []
        for i, task in enumerate(tasks[scroll_off : scroll_off + VISIBLE]):
            idx   = scroll_off + i
            row_y = TASK_LIST_Y + i * TASK_H
            row_x = PANEL_X + 8
            row_w = PANEL_W - 16

            rb = pygame.Surface((row_w, TASK_H - 1), pygame.SRCALPHA)
            rb.fill((240, 228, 198, 100) if i % 2 == 0 else (250, 244, 224, 60))
            screen.blit(rb, (row_x, row_y))

            cb = pygame.Rect(row_x + 3, row_y + 6, 11, 11)
            pygame.draw.rect(screen, C_BORDER, cb, 1, border_radius=2)
            if task["done"]:
                pygame.draw.line(screen, C_DONE, (cb.x+2, cb.centery), (cb.centerx-1, cb.bottom-2), 2)
                pygame.draw.line(screen, C_DONE, (cb.centerx-1, cb.bottom-2), (cb.right, cb.y+1), 2)

            max_w = row_w - 22 - (50 if not task["done"] else 4)
            label = task["text"]
            while font_sm.size(label)[0] > max_w and label:
                label = label[:-1]
            if label != task["text"]:
                label = label[:-2] + ".."
            ts = font_sm.render(label, True, C_DONE_TXT if task["done"] else C_TEXT)
            screen.blit(ts, (row_x + 18, row_y + TASK_H // 2 - ts.get_height() // 2))

            if not task["done"]:
                bw, bh = 44, 16
                bx = PANEL_X + PANEL_W - 8 - bw
                by = row_y + TASK_H // 2 - bh // 2
                r  = draw_button(screen, bx, by, bw, bh, "Done", C_DONE, font_xs)
                done_rects.append((idx, r))

        # ── Input row (hidden when keyboard is visible) ───────────────────────
        if not show_keyboard:
            pygame.draw.line(screen, C_BORDER, (PANEL_X + 8, INPUT_Y - 4), (WIN_W - 8, INPUT_Y - 4), 1)

            in_rect = pygame.Rect(PANEL_X + 8, INPUT_Y, 208, 22)
            pygame.draw.rect(screen, C_INPUT_BG, in_rect, border_radius=3)
            pygame.draw.rect(screen, C_BORDER, in_rect, 2, border_radius=3)
            display = input_text + ("|" if cursor_on else " ")
            if not input_text:
                ph = font_sm.render("tap to add task...", True, C_BAR_BG)
                screen.blit(ph, (in_rect.x + 5, in_rect.y + 4))
            else:
                it = font_sm.render(display, True, C_TEXT)
                screen.blit(it, (in_rect.x + 5, in_rect.y + 4))

            draw_button(screen, PANEL_X + 220, INPUT_Y, 65, 22, "Add", C_HAPPY, font_sm,
                        active=bool(input_text.strip()))

        # ── On-screen keyboard overlay ────────────────────────────────────────
        if show_keyboard:
            kb_key_rects = draw_keyboard(screen, font_xs, shift_on)

            # Input text bar at top of keyboard
            bar_rect = pygame.Rect(0, KB_TOP, WIN_W - 30, KB_BAR_H)
            pygame.draw.rect(screen, C_INPUT_BG, bar_rect)
            pygame.draw.rect(screen, C_BORDER, bar_rect, 1)

            display = input_text + ("|" if cursor_on else " ")
            if not input_text:
                it = font_sm.render("type a task...", True, C_BAR_BG)
            else:
                it = font_sm.render(display, True, C_TEXT)
            # Clip to bar width so long text doesn't overflow
            max_bar_w = bar_rect.w - 10
            if it.get_width() > max_bar_w:
                clip_surf = pygame.Surface((max_bar_w, it.get_height()), pygame.SRCALPHA)
                clip_surf.blit(it, (max_bar_w - it.get_width(), 0))  # show end of text
                it = clip_surf
            screen.blit(it, (bar_rect.x + 5, KB_TOP + KB_BAR_H // 2 - it.get_height() // 2))

            # X close button
            x_rect = pygame.Rect(WIN_W - 28, KB_TOP + 3, 22, KB_BAR_H - 6)
            pygame.draw.rect(screen, C_KEY_ACT, x_rect, border_radius=3)
            xt = font_xs.render("X", True, C_WHITE)
            screen.blit(xt, (x_rect.centerx - xt.get_width() // 2,
                             x_rect.centery - xt.get_height() // 2))

        # Nav drawer overlay (always on top)
        nav_rects_game, nav_tab_rect = draw_nav_drawer(screen, int(nav_drawer_x),
                                                       font_sm, font_xs)

        pygame.display.flip()
        clock.tick(FPS)


def _standalone():
    """Run Blobby as its own window — used when launched directly (`python3 game.py`)."""
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", default="auto")
    args = parser.parse_args()

    ser = None; line_queue = queue.Queue(); serial_mode = False
    port = args.port
    if port == "auto":
        port = find_esp32_port()
        if not port:
            print("[serial] No ESP32 found — running standalone")
    if port:
        try:
            import serial as pyserial
            ser = pyserial.Serial(port, 115200, timeout=0.1)
            threading.Thread(target=serial_reader, args=(ser, line_queue), daemon=True).start()
            serial_mode = True
            print(f"[serial] Connected on {port}")
        except Exception as e:
            print(f"[serial] {e} — running standalone")

    pygame.init()
    screen = pygame.display.set_mode((WIN_W, WIN_H))
    clock  = pygame.time.Clock()

    code = run_task_manager(screen, clock, ser, line_queue, serial_mode)
    pygame.quit()
    sys.exit(code)


if __name__ == "__main__":
    _standalone()
