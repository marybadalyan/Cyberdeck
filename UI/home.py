#!/usr/bin/env python3
"""
Cyberdeck Home  —  480×320 navigation hub

Right-edge pull tab slides open a nav drawer for switching between:
  · Home (this screen)
  · Task Manager (Blobby pet)
  · Music (mp3)

UART commands sent on switch:
  APP:HOME  |  APP:TASKS  |  APP:MUSIC
"""

import argparse, glob, os, re, sys, time, threading, queue
import pygame
import pygame.font
from PIL import Image

TASK_MANAGER_DIR = os.path.join(os.path.dirname(__file__), "PixelPet_TaskManager")
sys.path.insert(0, TASK_MANAGER_DIR)
import game as task_manager   # in-process Blobby — keeps everything in one window

# ── Display ───────────────────────────────────────────────────────────────────
WIN_W, WIN_H = 480, 320
FPS          = 60

ASSET_DIR = os.path.join(os.path.dirname(__file__), "PixelPet_TaskManager", "Blobby")
FONT_PATH  = os.path.join(os.path.dirname(__file__), "PixelPet_TaskManager", "LowresPixel-Regular.otf")
# Album art now lives host-side — the Music ESP only streams audio, so the UI
# renders the cover itself from the same file that's flashed to the ESP's SPIFFS.
ART_PATH   = os.path.join(os.path.dirname(__file__), "..", "mp3", "data", "art.jpg")

TRANSPARENT = 0xF81F

# ── Palette (matches game.py) ──────────────────────────────────────────────────
C_BG       = (253, 248, 234)
C_BORDER   = (160, 140, 190)
C_TEXT     = (148,  80, 200)
C_WHITE    = (255, 255, 255)
C_HAPPY    = (255, 100, 140)
C_ENERGY   = (120, 210, 100)
C_BAR_BG   = (210, 200, 190)
C_KB_BG    = (235, 225, 248)

C_TILE_TASK = (255, 230, 248)
C_TILE_MUS  = (228, 245, 255)
C_DRAWER    = (235, 225, 248)
C_TAB       = (148,  80, 200)

# ── Screen IDs ────────────────────────────────────────────────────────────────
HOME  = "home"
TASKS = "tasks"
MUSIC = "music"

NAV_BUTTONS = {
    HOME:  {"label": "Home",   "color": C_HAPPY},
    TASKS: {"label": "Tasks",  "color": C_TEXT},
    MUSIC: {"label": "Music",  "color": C_ENERGY},
}

# ── Drawer geometry ───────────────────────────────────────────────────────────
DRAWER_W   = 128   # fully-open content width (excl. tab)
TAB_W      = 20    # always-visible pull tab
ANIM_SPD   = 900   # px/sec


# ── Asset helpers ─────────────────────────────────────────────────────────────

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


def load_album_art(size: tuple[int, int]) -> pygame.Surface | None:
    """Load the song's cover art from disk and scale it to fit `size`.

    Returns None if the art is missing so the caller can fall back to an icon.
    """
    try:
        img = Image.open(ART_PATH).convert("RGBA")
        surf = pygame.image.frombytes(img.tobytes(), img.size, "RGBA")
        return scale_to_fit(surf, *size)
    except Exception:
        return None


# ── Serial ────────────────────────────────────────────────────────────────────

def find_esp32_port() -> str | None:
    """Probe candidate ports for the Home ESP's boot banner (BLOBBY_READY).

    Multiple ESP32s can show up as /dev/cu.usbserial-*, so picking the first
    match risks connecting to the Music ESP instead of the Home ESP.
    """
    import serial
    candidates = (
        glob.glob("/dev/cu.usbserial-*") + glob.glob("/dev/cu.SLAB_USBtoUART*") +
        glob.glob("/dev/cu.wchusbserial*") + glob.glob("/dev/cu.usbmodem*") +
        glob.glob("/dev/ttyUSB*") + glob.glob("/dev/ttyACM*")
    )
    for path in candidates:
        try:
            with serial.Serial(path, 115200, timeout=0.5) as probe:
                probe.reset_input_buffer()
                deadline = time.time() + 3
                while time.time() < deadline:
                    line = probe.readline().decode("utf-8", errors="replace").strip()
                    if line == "BLOBBY_READY":
                        return path
        except Exception:
            continue
    return None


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


def send_serial(ser, cmd: str):
    if ser:
        try:
            ser.write((cmd + "\n").encode())
        except Exception:
            pass


def pump_music_state(line_queue: queue.Queue, st: dict):
    """Drain the serial queue, updating now-playing state from MUS: lines.

    The Music ESP reports over UART (relayed by the Home ESP):
        MUS:NOW:<name>  MUS:STATE:PLAY  MUS:LEN:<sec>  MUS:POS:<sec>
    Non-music lines are dropped — the pet sim only runs on the Tasks screen,
    which drains the queue itself.
    """
    while True:
        try:
            line = line_queue.get_nowait()
        except queue.Empty:
            return
        if not line.startswith("MUS:"):
            continue
        body = line[4:]
        if   body.startswith("NOW:"):   st["track"] = body[4:]
        elif body.startswith("STATE:"): st["state"] = body[6:]
        elif body.startswith("POS:"):
            try: st["pos"] = int(body[4:])
            except ValueError: pass
        elif body.startswith("LEN:"):
            try: st["len"] = int(body[4:])
            except ValueError: pass


# ── Drawing ───────────────────────────────────────────────────────────────────

def draw_pixel_grid(surf: pygame.Surface, t: float):
    """Animated subtle dot-grid background decoration."""
    off = int(t * 10) % 32
    for px in range(-32 + off % 16, WIN_W, 16):
        for py in range(off % 16, WIN_H, 16):
            if 0 <= px < WIN_W and 0 <= py < WIN_H:
                pygame.draw.rect(surf, C_BORDER, (px, py, 2, 2))


def draw_app_tile(surf, x, y, w, h, bg_color, icon, label, sublabel,
                  font_lg, font_sm, font_xs, hover=False):
    """Draw a big launcher tile card."""
    s = pygame.Surface((w, h), pygame.SRCALPHA)
    r, g, b = bg_color
    s.fill((r, g, b, 230 if hover else 200))
    surf.blit(s, (x, y))

    bw = 3 if hover else 2
    pygame.draw.rect(surf, C_BORDER, (x, y, w, h), bw, border_radius=10)

    # Icon area (top 60%)
    icon_zone_h = int(h * 0.60)
    if icon:
        iw, ih = icon.get_size()
        surf.blit(icon, (x + w // 2 - iw // 2, y + icon_zone_h // 2 - ih // 2 + 4))

    pygame.draw.line(surf, C_BORDER, (x + 10, y + icon_zone_h), (x + w - 10, y + icon_zone_h), 1)

    lt = font_sm.render(label, True, C_TEXT)
    surf.blit(lt, (x + w // 2 - lt.get_width() // 2, y + icon_zone_h + 16))

    st = font_xs.render(sublabel, True, C_BAR_BG)
    surf.blit(st, (x + w // 2 - st.get_width() // 2, y + icon_zone_h + 32))

    return pygame.Rect(x, y, w, h)


def draw_music_note(surf: pygame.Surface, cx: int, cy: int, size: int, color):
    """Draw a pixel-style half note — hollow notehead with a stem, no flag."""
    head_w = max(6, int(size * 0.58))
    head_h = max(5, int(size * 0.40))
    head = pygame.Rect(cx, cy - head_h // 2, head_w, head_h)
    pygame.draw.ellipse(surf, color, head, 2)
    # Stem rises from the right edge of the notehead
    stem_h = int(size * 1.05)
    pygame.draw.rect(surf, color, (cx + head_w - 2, cy - stem_h, 2, stem_h))


def draw_music_icon(size=(80, 80)) -> pygame.Surface:
    """Build a music-note icon surface."""
    s = pygame.Surface(size, pygame.SRCALPHA)
    w, h = size
    draw_music_note(s, w // 2 - 14, h // 2 + 10, 28, C_TEXT)
    draw_music_note(s, w // 2 + 6,  h // 2 + 16, 22, (*C_BORDER, 200))
    return s


# ── Nav drawer ────────────────────────────────────────────────────────────────

def draw_drawer(surf, drawer_x: int, current: str, font_sm, font_xs) -> list:
    """Render the pull-out nav drawer. Returns [(screen_id, Rect)] for hit-testing."""
    visible_w = WIN_W - drawer_x

    # Dim background
    if visible_w > TAB_W + 4:
        dim = pygame.Surface((drawer_x, WIN_H), pygame.SRCALPHA)
        dim.fill((30, 20, 50, 70))
        surf.blit(dim, (0, 0))

    # Panel body
    panel = pygame.Surface((visible_w, WIN_H), pygame.SRCALPHA)
    panel.fill((*C_DRAWER, 248))
    surf.blit(panel, (drawer_x, 0))
    pygame.draw.line(surf, C_BORDER, (drawer_x, 0), (drawer_x, WIN_H), 2)

    # Pull tab (always on far-left edge of drawer)
    arrow = "◄" if visible_w > TAB_W + 6 else "►"
    at = font_xs.render(arrow, True, C_WHITE)
    tab_rect = pygame.Rect(drawer_x, WIN_H // 2 - 32, TAB_W, 64)
    pygame.draw.rect(surf, C_TAB, tab_rect, border_radius=5)
    surf.blit(at, (tab_rect.centerx - at.get_width() // 2,
                   tab_rect.centery - at.get_height() // 2))

    nav_rects = []

    if visible_w > TAB_W + 16:
        cx = drawer_x + TAB_W + 4
        cw = WIN_W - cx - 6

        # Header
        nt = font_xs.render("NAVIGATE", True, C_BORDER)
        surf.blit(nt, (cx + cw // 2 - nt.get_width() // 2, 10))
        pygame.draw.line(surf, C_BORDER, (drawer_x + TAB_W + 2, 24), (WIN_W - 4, 24), 1)

        btns = [(sid, info) for sid, info in NAV_BUTTONS.items() if sid != current]
        btn_h = 38
        gap   = 8
        total = len(btns) * btn_h + (len(btns) - 1) * gap
        sy    = WIN_H // 2 - total // 2

        for i, (sid, info) in enumerate(btns):
            by = sy + i * (btn_h + gap)
            bs = pygame.Surface((cw, btn_h), pygame.SRCALPHA)
            r, g, b = info["color"]
            bs.fill((r, g, b, 220))
            surf.blit(bs, (cx, by))
            pygame.draw.rect(surf, C_WHITE, (cx, by, cw, btn_h), 1, border_radius=6)

            lt = font_sm.render(info["label"], True, C_WHITE)
            surf.blit(lt, (cx + cw // 2 - lt.get_width() // 2,
                           by + btn_h // 2 - lt.get_height() // 2))
            nav_rects.append((sid, pygame.Rect(cx, by, cw, btn_h)))

        # "now on" label at bottom
        cur_t = font_xs.render(f"on: {NAV_BUTTONS[current]['label'].lower()}", True, C_BORDER)
        surf.blit(cur_t, (cx + cw // 2 - cur_t.get_width() // 2, WIN_H - 16))

    return nav_rects, tab_rect


# ── Screen renderers ──────────────────────────────────────────────────────────

def render_home(surf, sprites, music_icon, t, font_lg, font_sm, font_xs,
                hover_tile, tile_rects):
    surf.fill(C_BG)

    # Subtle animated dot grid at very low opacity
    dots = pygame.Surface((WIN_W, WIN_H), pygame.SRCALPHA)
    draw_pixel_grid(dots, t * 0.3)
    dots.set_alpha(18)
    surf.blit(dots, (0, 0))

    # Title
    title = font_lg.render("CYBERDECK", True, C_TEXT)
    surf.blit(title, (WIN_W // 2 - title.get_width() // 2, 14))

    sub = font_xs.render("choose your app", True, C_BORDER)
    surf.blit(sub, (WIN_W // 2 - sub.get_width() // 2, 34))

    pygame.draw.line(surf, C_BORDER, (20, 52), (WIN_W - TAB_W - 6, 52), 1)

    # Two tiles side by side
    pad  = 16
    gap  = 12
    tile_w = (WIN_W - TAB_W - 6 - pad * 2 - gap) // 2
    tile_y = 82
    tile_h = WIN_H - tile_y - 40

    # Task tile (left)
    blobby = scale_to_fit(sprites["happy"], tile_w - 24, tile_h - 60)
    r1 = draw_app_tile(surf, pad, tile_y, tile_w, tile_h,
                       C_TILE_TASK, blobby,
                       "TASK MGR", "blobby pet",
                       font_lg, font_sm, font_xs, hover=hover_tile == 0)

    # Music tile (right)
    mus_icon = scale_to_fit(music_icon, tile_w - 24, tile_h - 60)
    r2 = draw_app_tile(surf, pad + tile_w + gap, tile_y, tile_w, tile_h,
                       C_TILE_MUS, mus_icon,
                       "MUSIC", "mp3",
                       font_lg, font_sm, font_xs, hover=hover_tile == 1)

    tile_rects.clear()
    tile_rects.extend([(TASKS, r1), (MUSIC, r2)])

    # Footer hint
    hint = font_xs.render("pull ► to navigate", True, C_BAR_BG)
    surf.blit(hint, (WIN_W // 2 - hint.get_width() // 2, WIN_H - 20))


def run_task_manager_screen(screen, clock, ser, line_queue, serial_mode) -> str:
    """Run Blobby in-place on the shared window/loop, return the next screen id.

    Runs `game.run_task_manager` directly in this process — sharing the same
    display surface, clock, and serial connection — instead of spawning game.py
    as a subprocess (which opened a second OS window and fought over the serial port).
    """
    exit_code = task_manager.run_task_manager(screen, clock, ser, line_queue, serial_mode)
    pygame.display.set_caption("Cyberdeck Home")
    return MUSIC if exit_code == task_manager.EXIT_MUSIC else HOME


def draw_transport_button(surf, cx, cy, r, kind, active):
    """Draw a round play/pause button. Returns its hit-test Rect."""
    if active:
        pygame.draw.circle(surf, C_TEXT,   (cx, cy), r)
        pygame.draw.circle(surf, C_BORDER, (cx, cy), r, 2)
        ic = C_WHITE
    else:
        pygame.draw.circle(surf, C_WHITE,  (cx, cy), r)
        pygame.draw.circle(surf, C_BORDER, (cx, cy), r, 2)
        ic = C_TEXT
    if kind == "play":
        pygame.draw.polygon(surf, ic, [(cx - 5, cy - 8), (cx - 5, cy + 8), (cx + 8, cy)])
    else:  # pause
        pygame.draw.rect(surf, ic, (cx - 6, cy - 8, 4, 16))
        pygame.draw.rect(surf, ic, (cx + 2, cy - 8, 4, 16))
    return pygame.Rect(cx - r, cy - r, 2 * r, 2 * r)


def render_music(surf, t: float, font_lg, font_sm, font_xs, st: dict, art) -> list:
    """Now-playing screen. The Music ESP only streams audio; everything drawn
    here (album art + track + live progress + transport) is rendered host-side
    from the state it reports over UART. Returns [(cmd, Rect)] for the buttons."""
    surf.fill(C_BG)

    dots = pygame.Surface((WIN_W, WIN_H), pygame.SRCALPHA)
    draw_pixel_grid(dots, t * 0.25)
    dots.set_alpha(14)
    surf.blit(dots, (0, 0))

    # ── Album art cover (loaded host-side) ──────────────────────────────────
    cover = 116
    cx = WIN_W // 2 - cover // 2
    cy = 22
    pygame.draw.rect(surf, C_WHITE, (cx - 3, cy - 3, cover + 6, cover + 6), border_radius=8)
    if art is not None:
        aw, ah = art.get_size()
        surf.blit(art, (WIN_W // 2 - aw // 2, cy + cover // 2 - ah // 2))
    else:
        pulse_y = int(3 * abs((t % 1.0) - 0.5))
        note_surf = pygame.Surface((cover, cover), pygame.SRCALPHA)
        draw_music_note(note_surf, cover // 2 - 16, cover // 2 + 16 - pulse_y, 40, C_TEXT)
        surf.blit(note_surf, (cx, cy))
    pygame.draw.rect(surf, C_BORDER, (cx - 3, cy - 3, cover + 6, cover + 6), 2, border_radius=8)

    # ── Track title + subtitle ──────────────────────────────────────────────
    title = font_lg.render(st["track"], True, C_TEXT)
    surf.blit(title, (WIN_W // 2 - title.get_width() // 2, cy + cover + 8))

    sub = font_xs.render("bluetooth music streamer", True, C_BORDER)
    surf.blit(sub, (WIN_W // 2 - sub.get_width() // 2, cy + cover + 26))

    # ── Progress bar — real position when the ESP reports a length ──────────
    pos, length = st["pos"], st["len"]
    bar_x, bar_y, bar_w, bar_h = WIN_W // 2 - 150, 190, 300, 9
    pygame.draw.rect(surf, C_BAR_BG, (bar_x, bar_y, bar_w, bar_h), border_radius=4)
    frac = max(0.0, min(1.0, pos / length)) if length > 0 else (t % 30) / 30
    pygame.draw.rect(surf, C_TEXT, (bar_x, bar_y, max(4, int(frac * bar_w)), bar_h), border_radius=4)
    pygame.draw.rect(surf, C_BORDER, (bar_x, bar_y, bar_w, bar_h), 1, border_radius=4)

    def mmss(s): return f"{s // 60:02d}:{s % 60:02d}"
    surf.blit(font_xs.render(mmss(pos), True, C_BORDER), (bar_x, bar_y + 12))
    if length > 0:
        tl = font_xs.render(mmss(length), True, C_BORDER)
        surf.blit(tl, (bar_x + bar_w - tl.get_width(), bar_y + 12))

    # ── Playback state label ────────────────────────────────────────────────
    state = st["state"]
    if   state == "PLAY":  lbl, col = "PLAYING",           C_ENERGY
    elif state == "PAUSE": lbl, col = "PAUSED",            C_HAPPY
    else:                  lbl, col = "waiting for ESP...", C_BAR_BG
    sl = font_sm.render(lbl, True, col)
    surf.blit(sl, (WIN_W // 2 - sl.get_width() // 2, 222))

    # ── Transport buttons (play / pause) ────────────────────────────────────
    btn_r, gap, cyb = 17, 14, 260
    play_rect  = draw_transport_button(surf, WIN_W // 2 - gap - btn_r, cyb, btn_r,
                                       "play",  state == "PLAY")
    pause_rect = draw_transport_button(surf, WIN_W // 2 + gap + btn_r, cyb, btn_r,
                                       "pause", state == "PAUSE")

    note2 = font_xs.render("rendered by UI - ESP32 streams audio only", True, C_BAR_BG)
    surf.blit(note2, (WIN_W // 2 - note2.get_width() // 2, WIN_H - 16))

    return [("MUS:PLAY", play_rect), ("MUS:PAUSE", pause_rect)]


# ── Main ──────────────────────────────────────────────────────────────────────

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", default="/dev/cu.usbserial-3")
    args = parser.parse_args()

    ser = None
    line_queue: queue.Queue = queue.Queue()
    serial_mode = False
    port = args.port
    if port == "auto":
        port = find_esp32_port()
        if not port:
            print("[serial] No ESP32 found — standalone mode")
    if port:
        try:
            import serial as pyserial
            ser = pyserial.Serial(port, 115200, timeout=0.1)
            threading.Thread(target=serial_reader, args=(ser, line_queue), daemon=True).start()
            serial_mode = True
            print(f"[serial] Connected on {port}")
        except Exception as e:
            print(f"[serial] {e} — standalone mode")

    pygame.init()
    screen = pygame.display.set_mode((WIN_W, WIN_H))
    pygame.display.set_caption("Cyberdeck Home")
    clock  = pygame.time.Clock()

    font_xs = pygame.font.Font(FONT_PATH, 10)
    font_sm = pygame.font.Font(FONT_PATH, 12)
    font_lg = pygame.font.Font(FONT_PATH, 18)

    # Loading splash
    screen.fill(C_BG)
    m = font_lg.render("Loading...", True, C_TEXT)
    screen.blit(m, (WIN_W // 2 - m.get_width() // 2, WIN_H // 2 - 10))
    pygame.display.flip()

    sprites = {
        n: load_sprite(n)
        for n in ["happy", "excited", "sad", "angry", "hungry", "sleep", "eat"]
    }
    music_icon = draw_music_icon((88, 88))
    album_art  = load_album_art((118, 118))

    # ── State ─────────────────────────────────────────────────────────────────
    music_state = {"track": "song.mp3", "state": "WAIT", "pos": 0, "len": 0}
    current_screen = HOME
    drawer_x       = WIN_W - TAB_W        # current left edge of drawer (closed = WIN_W - TAB_W)
    drawer_target  = WIN_W - TAB_W        # target position
    drawer_open    = False
    nav_rects: list  = []
    tab_rect: pygame.Rect | None = None
    tile_rects: list = []
    music_btn_rects: list = []
    hover_tile       = -1
    t                = 0.0

    def open_drawer():
        nonlocal drawer_target, drawer_open
        drawer_target = WIN_W - TAB_W - DRAWER_W
        drawer_open   = True

    def close_drawer():
        nonlocal drawer_target, drawer_open
        drawer_target = WIN_W - TAB_W
        drawer_open   = False

    def switch_screen(sid: str):
        nonlocal current_screen
        if sid == current_screen:
            close_drawer(); return
        close_drawer()
        send_serial(ser, f"APP:{sid.upper()}")
        print(f"[nav] → {sid}")
        if sid == TASKS:
            current_screen = run_task_manager_screen(screen, clock, ser, line_queue, serial_mode)
            return
        current_screen = sid

    # ── Game loop ──────────────────────────────────────────────────────────────
    last_t = time.time()
    while True:
        now    = time.time()
        dt     = min(now - last_t, 0.05)
        last_t = now
        t     += dt

        # Animate drawer
        diff = drawer_target - drawer_x
        if abs(diff) > 1:
            drawer_x += min(abs(diff), ANIM_SPD * dt) * (1 if diff > 0 else -1)
        else:
            drawer_x = drawer_target

        mx, my = pygame.mouse.get_pos()

        # ── Events ────────────────────────────────────────────────────────────
        for event in pygame.event.get():
            if event.type == pygame.QUIT:
                pygame.quit(); sys.exit()

            if event.type == pygame.KEYDOWN and event.key == pygame.K_ESCAPE:
                if drawer_open:
                    close_drawer()
                else:
                    pygame.quit(); sys.exit()

            if event.type == pygame.MOUSEBUTTONDOWN and event.button == 1:
                # Tab toggle
                if tab_rect and tab_rect.collidepoint(mx, my):
                    open_drawer() if not drawer_open else close_drawer()

                elif drawer_open:
                    # Nav buttons inside drawer
                    hit = False
                    for sid, rect in nav_rects:
                        if rect.collidepoint(mx, my):
                            switch_screen(sid); hit = True; break
                    # Click outside drawer to close
                    if not hit and mx < drawer_x:
                        close_drawer()

                elif current_screen == HOME:
                    # Home tile clicks
                    for sid, rect in tile_rects:
                        if rect.collidepoint(mx, my):
                            switch_screen(sid); break

                elif current_screen == MUSIC:
                    # Play / pause transport — send the command and optimistically
                    # flip state so the button responds before the ESP confirms.
                    for cmd, rect in music_btn_rects:
                        if rect.collidepoint(mx, my):
                            send_serial(ser, cmd)
                            music_state["state"] = "PLAY" if cmd == "MUS:PLAY" else "PAUSE"
                            break

        # Hover detection (home screen tiles)
        hover_tile = -1
        if current_screen == HOME and not drawer_open:
            for i, (_, rect) in enumerate(tile_rects):
                if rect.collidepoint(mx, my):
                    hover_tile = i; break

        # Keep now-playing state fresh from the ESP (Tasks drains its own queue)
        pump_music_state(line_queue, music_state)

        # ── Draw current screen ───────────────────────────────────────────────
        if current_screen == HOME:
            render_home(screen, sprites, music_icon, t, font_lg, font_sm, font_xs,
                        hover_tile, tile_rects)
        elif current_screen == MUSIC:
            music_btn_rects = render_music(screen, t, font_lg, font_sm, font_xs,
                                           music_state, album_art)

        # ── Drawer overlay ────────────────────────────────────────────────────
        nav_rects, tab_rect = draw_drawer(screen, int(drawer_x), current_screen,
                                          font_sm, font_xs)

        # Serial badge
        badge_txt = "ESP32" if serial_mode else "SIM"
        badge_c   = (80, 160, 80) if serial_mode else (160, 120, 80)
        b = font_xs.render(badge_txt, True, C_WHITE)
        pygame.draw.rect(screen, badge_c, (4, 4, b.get_width() + 8, b.get_height() + 4),
                         border_radius=3)
        screen.blit(b, (8, 6))

        pygame.display.flip()
        clock.tick(FPS)


if __name__ == "__main__":
    main()
