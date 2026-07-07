// ── Blobby Task Manager (see blobby.h) ───────────────────────────────────────
// Direct-TFT_eSPI port of game.py. Layout/colors/tuning are copied 1:1 from
// UI/PixelPet_TaskManager/game.py so the two stay visually identical.
#include "blobby.h"
#include "blobby_sprites.h"   // kBlobbySprites[] + per-sprite arrays
#include "fonts_lowres.h"     // lowres10/12/18_vlw[]
#include <string.h>
#include <ctype.h>
#include <math.h>

// ── Geometry (landscape 480x320, from game.py) ───────────────────────────────
#define WIN_W   480
#define WIN_H   320
#define PET_W   185
#define PANEL_X PET_W
#define PANEL_W (WIN_W - PET_W)   // 295

// Stat bars
#define BAR_X   (PANEL_X + 36)    // 221
#define BAR_W   (PANEL_W - 55)    // 240
#define BAR_H   11
#define BAR_GAP 22
#define BAR_Y0  48

// Task list
#define VISIBLE     5
#define TASK_H      24
#define TASK_LIST_Y 130
#define INPUT_Y     (TASK_LIST_Y + VISIBLE * TASK_H + 6)   // 256
#define MAX_TASKS   32
#define MAX_TEXT    30            // chars (matches game.py len<30)

// Keyboard
#define KB_TOP    172
#define KB_BAR_H  22
#define KEY_H     27
#define KEY_G     3
#define KB_ROW_Y0 (KB_TOP + KB_BAR_H + 3)   // 197

// "< Home" button — top-right corner of the panel (replaces the nav drawer),
// styled like the player's "< Home" / "< Songs" buttons in main.cpp.
#define HOME_BTN_W 72
#define HOME_BTN_H 32
#define HOME_BTN_X (WIN_W - 8 - HOME_BTN_W)   // 412
#define HOME_BTN_Y 4

// ── Palette (RGB888 -> RGB565) ───────────────────────────────────────────────
static constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
static const uint16_t C_BG       = rgb(253, 248, 234);
static const uint16_t C_BORDER   = rgb(160, 140, 190);
static const uint16_t C_TEXT     = rgb(148,  80, 200);
static const uint16_t C_WHITE    = rgb(255, 255, 255);
static const uint16_t C_HAPPY    = rgb(255, 100, 140);
static const uint16_t C_HUNGER   = rgb(255, 160,  60);
static const uint16_t C_ENERGY   = rgb(120, 210, 100);
static const uint16_t C_BAR_BG   = rgb(210, 200, 190);
static const uint16_t C_DONE     = rgb(100, 190, 110);
static const uint16_t C_DONE_TXT = rgb(180, 170, 160);
static const uint16_t C_INPUT_BG = rgb(255, 252, 242);
static const uint16_t C_KEY_BG   = rgb(220, 210, 235);
static const uint16_t C_KEY_ACT  = rgb(148,  80, 200);
static const uint16_t C_KEY_SHF  = rgb(255, 100, 140);
static const uint16_t C_KB_BG    = rgb(235, 225, 248);
static const uint16_t C_PANEL    = rgb(245, 238, 218);
static const uint16_t C_ROW_A    = rgb(240, 228, 198);
static const uint16_t C_ROW_B    = rgb(250, 244, 224);
static const uint16_t C_NAV_HOME = rgb(255, 100, 140);
static const uint16_t C_NAV_MUS  = rgb(120, 210, 100);

// ── Pet stat tuning (from game.py / pet.cpp) ─────────────────────────────────
static const float HUNGER_DECAY = 1.8f, HAPPY_DECAY = 0.7f, ENERGY_DECAY = 0.4f;
static const float ENERGY_REGEN = 3.5f;
static const float TASK_HUNGER = 35.0f, TASK_HAPPY = 25.0f, TASK_ENERGY = -15.0f;
static const float TASK_OVERDUE_SECS = 90.0f;

// Sprite ids — must match kBlobbySprites[] order in blobby_sprites.h.
enum { SPR_HAPPY, SPR_EXCITED, SPR_SAD, SPR_ANGRY, SPR_HUNGRY, SPR_SLEEP,
       SPR_EAT, SPR_HEART, SPR_FOOD, SPR_ENERGY, SPR_BG, SPR_FOOD_ICON };

// ── State ────────────────────────────────────────────────────────────────────
static TFT_eSPI*        tft = nullptr;
static SemaphoreHandle_t mtx = nullptr;

// pet
static float happiness = 75, hunger = 70, energy = 80;
static const char* pstate = "idle";
static float state_timer = 0;
static float anim_timer  = 0;
static bool  has_overdue = false;

// tasks
struct Task { char text[MAX_TEXT + 1]; bool done; uint32_t added_ms; };
static Task tasks[MAX_TASKS];
static int  taskCount = 0;
static int  scrollOff = 0;

// input / keyboard
static char inputText[MAX_TEXT + 1] = "";
static int  inputLen = 0;
static bool showKeyboard = false;
static bool shiftOn      = false;


// cursor blink
static uint32_t cursorMs = 0;
static bool     cursorOn = true;

// dirty tracking — partials redraw only the bits that actually changed, so the
// screen no longer flashes every frame. fullDirty forces a complete repaint.
static bool        fullDirty  = true;
static bool        inputDirty = false;   // input text/cursor changed (cheap repaint)
static bool        kbDirty    = false;   // full keyboard needs repaint (shift toggle)
static int         lastFont   = 0;
static int         lastSprite = -1;     // last pet sprite id drawn
static int         lastH = -1, lastHu = -1, lastE = -1;   // last stat ints drawn
static const char* lastMood = "";       // last mood string drawn (pointer compare ok)

// ── Keyboard key table (rects fixed; case applied at type time) ──────────────
enum KeyType { K_LETTER, K_SHIFT, K_BACK, K_ENTER, K_SPACE };
struct Key { int16_t x, y, w, h; KeyType type; char ch; };
static Key  keys[40];
static int  keyCount = 0;

static int rowLeft(const int* widths, int n) {
  int total = KEY_G * (n - 1);
  for (int i = 0; i < n; i++) total += widths[i];
  return (WIN_W - total) / 2;
}

static void buildKeys() {
  keyCount = 0;
  // row 0: QWERTYUIOP @ 43
  {
    const char* r = "QWERTYUIOP"; int w[10]; for (int i = 0; i < 10; i++) w[i] = 43;
    int x = rowLeft(w, 10), y = KB_ROW_Y0;
    for (int i = 0; i < 10; i++) { keys[keyCount++] = {(int16_t)x,(int16_t)y,43,KEY_H,K_LETTER,r[i]}; x += 43 + KEY_G; }
  }
  // row 1: ASDFGHJKL @ 46
  {
    const char* r = "ASDFGHJKL"; int w[9]; for (int i = 0; i < 9; i++) w[i] = 46;
    int x = rowLeft(w, 9), y = KB_ROW_Y0 + (KEY_H + KEY_G);
    for (int i = 0; i < 9; i++) { keys[keyCount++] = {(int16_t)x,(int16_t)y,46,KEY_H,K_LETTER,r[i]}; x += 46 + KEY_G; }
  }
  // row 2: ^(55) ZXCVBNM(43) <-(55)
  {
    const char* r = "ZXCVBNM"; int w[9] = {55,43,43,43,43,43,43,43,55};
    int x = rowLeft(w, 9), y = KB_ROW_Y0 + 2 * (KEY_H + KEY_G);
    keys[keyCount++] = {(int16_t)x,(int16_t)y,55,KEY_H,K_SHIFT,0}; x += 55 + KEY_G;
    for (int i = 0; i < 7; i++) { keys[keyCount++] = {(int16_t)x,(int16_t)y,43,KEY_H,K_LETTER,r[i]}; x += 43 + KEY_G; }
    keys[keyCount++] = {(int16_t)x,(int16_t)y,55,KEY_H,K_BACK,0};
  }
  // row 3: SPACE(280) OK(100)
  {
    int w[2] = {280, 100};
    int x = rowLeft(w, 2), y = KB_ROW_Y0 + 3 * (KEY_H + KEY_G);
    keys[keyCount++] = {(int16_t)x,(int16_t)y,280,KEY_H,K_SPACE,' '}; x += 280 + KEY_G;
    keys[keyCount++] = {(int16_t)x,(int16_t)y,100,KEY_H,K_ENTER,0};
  }
}

// ── Pet simulation (1:1 with pet.cpp) ────────────────────────────────────────
static inline float clamp01(float v) { return v < 0 ? 0 : (v > 100 ? 100 : v); }
static inline bool  is_state(const char* s) { return strcmp(pstate, s) == 0; }

static void petUpdate(float dt) {
  if (is_state("sleeping")) {
    energy    = clamp01(energy    + ENERGY_REGEN * dt);
    happiness = clamp01(happiness + 0.05f * dt);
    if (energy >= 90) { pstate = "idle"; state_timer = 0; }
    return;
  }
  hunger    = clamp01(hunger    - HUNGER_DECAY * dt);
  happiness = clamp01(happiness - HAPPY_DECAY  * dt);
  energy    = clamp01(energy    - ENERGY_DECAY * dt);

  if (energy <= 0 && is_state("idle")) { pstate = "sleeping"; state_timer = 0; return; }
  if (!is_state("idle")) {
    state_timer -= dt;
    if (state_timer <= 0) { pstate = "idle"; state_timer = 0; }
    return;
  }
  anim_timer += dt;
  if (anim_timer >= 4.0f) anim_timer = 0;
}

static void petComplete() {
  hunger    = clamp01(hunger    + TASK_HUNGER);
  happiness = clamp01(happiness + TASK_HAPPY);
  energy    = clamp01(energy    + TASK_ENERGY);
  pstate = "eat"; state_timer = 2.5f;
}

static int petSprite() {
  if (is_state("sleeping")) return SPR_SLEEP;
  if (is_state("eat"))      return SPR_EAT;
  if (energy    < 15)       return SPR_SLEEP;
  if (has_overdue)          return SPR_ANGRY;
  if (hunger    < 20)       return SPR_HUNGRY;
  if (happiness < 25)       return SPR_SAD;
  if (happiness > 85 && energy > 60) return SPR_EXCITED;
  return SPR_HAPPY;
}

static const char* petMood() {
  if (is_state("sleeping")) return "Sleeping...";
  if (is_state("eat"))      return "Nom nom!";
  if (energy    < 15)       return "So sleepy...";
  if (has_overdue)          return "Do ur tasks!";
  if (hunger    < 20)       return "Add a task!";
  if (happiness < 25)       return "Sad...";
  if (happiness > 85)       return "So happy!";
  return "Chillin'";
}

// ── Font + draw helpers ──────────────────────────────────────────────────────
static void setFont(int size) {
  if (size == lastFont) return;
  lastFont = size;
  if      (size == 10) tft->loadFont(lowres10_vlw);
  else if (size == 12) tft->loadFont(lowres12_vlw);
  else                 tft->loadFont(lowres18_vlw);
}

// Centered / positioned text. bg must match the surface so smooth-font edges
// anti-alias correctly (TFT_eSPI blends glyph alpha against the text bg color).
static void text(const char* s, int x, int y, int size, uint16_t fg, uint16_t bg, uint8_t datum) {
  setFont(size);
  tft->setTextColor(fg, bg);
  tft->setTextDatum(datum);
  tft->drawString(s, x, y);
}

static void blit(int id, int x, int y) {
  const BlobbySprite& s = kBlobbySprites[id];
  tft->pushImage(x, y, s.w, s.h, s.data, (uint16_t)0xF81F);
}

// Opaque blit (no transparent key) — used for the background fill.
static void blitOpaque(int id, int x, int y) {
  const BlobbySprite& s = kBlobbySprites[id];
  tft->pushImage(x, y, s.w, s.h, s.data);
}

static void drawBar(int x, int y, int w, int h, float value, uint16_t color, int iconId) {
  int r = h / 2;
  tft->fillRoundRect(x, y, w, h, r, C_BAR_BG);
  int fill = (int)(value / 100.0f * w); if (fill < 4) fill = 4;
  tft->fillRoundRect(x, y, fill, h, r, color);
  tft->drawRoundRect(x, y, w, h, r, C_BORDER);   // 1px (game.py uses 2, close enough)
  const BlobbySprite& ic = kBlobbySprites[iconId];
  blit(iconId, x - ic.w - 4, y + h / 2 - ic.h / 2);
}

static void drawButton(int x, int y, int w, int h, const char* label, uint16_t color, int size) {
  tft->fillRoundRect(x, y, w, h, 4, color);
  tft->drawRoundRect(x, y, w, h, 4, C_BORDER);
  text(label, x + w / 2, y + h / 2, size, C_WHITE, color, MC_DATUM);
}

// ── Component draws ──────────────────────────────────────────────────────────
static void drawPetColumn() {
  blitOpaque(SPR_BG, 0, 0);            // background slice (clears the column too)
  int id = petSprite();
  const BlobbySprite& s = kBlobbySprites[id];
  int sx = PET_W / 2 - s.w / 2; if (sx < 2) sx = 2;
  int sy = WIN_H / 2 - s.h / 2 - (id == SPR_HUNGRY ? 15 : 0);
  blit(id, sx, sy);
  if (is_state("eat")) {
    const BlobbySprite& f = kBlobbySprites[SPR_FOOD];
    blit(SPR_FOOD, sx + s.w - 8, sy + s.h - f.h);
  }
  // badge
  tft->fillRoundRect(4, 4, 34, 16, 3, rgb(80, 160, 80));
  text("PET", 8, 6, 10, C_WHITE, rgb(80, 160, 80), TL_DATUM);
  tft->drawFastVLine(PET_W, 0, WIN_H, C_BORDER);
}

static void drawMood() {
  tft->fillRect(PANEL_X + 1, 28, PANEL_W - 2, 13, C_PANEL);
  text(petMood(), PANEL_X + PANEL_W / 2, 28, 10, C_TEXT, C_PANEL, TC_DATUM);
}

static void drawStats() {
  // Each bar/value redraws in place (no big region clear) so refreshing them as
  // the stats decay doesn't flash the whole panel.
  static const uint16_t cols[3] = {C_HAPPY, C_HUNGER, C_ENERGY};
  static const int icons[3] = {SPR_HEART, SPR_FOOD_ICON, SPR_ENERGY};
  float vals[3] = {happiness, hunger, energy};
  char buf[8];
  for (int i = 0; i < 3; i++) {
    int y = BAR_Y0 + BAR_GAP * i;
    drawBar(BAR_X, y, BAR_W, BAR_H, vals[i], cols[i], icons[i]);
    tft->fillRect(BAR_X + BAR_W + 3, y - 1, 24, BAR_H + 3, C_PANEL);   // clear old digits
    snprintf(buf, sizeof(buf), "%d", (int)vals[i]);
    text(buf, BAR_X + BAR_W + 3, y + BAR_H / 2, 10, C_TEXT, C_PANEL, ML_DATUM);
  }
}

static void drawTasks() {
  tft->fillRect(PANEL_X + 1, 117, PANEL_W - 2, INPUT_Y - 117 - 4, C_PANEL);
  text("* TASKS *", PANEL_X + PANEL_W / 2, 119, 12, C_TEXT, C_PANEL, TC_DATUM);

  if (taskCount > VISIBLE) {
    int end = scrollOff + VISIBLE; if (end > taskCount) end = taskCount;
    char sc[16]; snprintf(sc, sizeof(sc), "%d-%d/%d", scrollOff + 1, end, taskCount);
    text(sc, WIN_W - 62, 119, 10, C_BORDER, C_PANEL, TR_DATUM);
    // scroll up/down buttons
    drawButton(WIN_W - 58, 118, 16, 14, "^", C_BORDER, 10);
    drawButton(WIN_W - 40, 118, 16, 14, "v", C_BORDER, 10);
  }

  setFont(12);
  for (int i = 0; i < VISIBLE && scrollOff + i < taskCount; i++) {
    int idx   = scrollOff + i;
    int row_y = TASK_LIST_Y + i * TASK_H;
    int row_x = PANEL_X + 8;
    int row_w = PANEL_W - 16;
    tft->fillRect(row_x, row_y, row_w, TASK_H - 1, (i % 2 == 0) ? C_ROW_A : C_ROW_B);

    // checkbox
    int cbx = row_x + 3, cby = row_y + 6;
    tft->drawRect(cbx, cby, 11, 11, C_BORDER);
    if (tasks[idx].done) {
      tft->drawLine(cbx + 2, cby + 5, cbx + 4, cby + 9, C_DONE);
      tft->drawLine(cbx + 4, cby + 9, cbx + 10, cby + 1, C_DONE);
    }

    // ellipsized label (drawButton below loads font 10, so re-assert 12 here)
    setFont(12);
    int max_w = row_w - 22 - (tasks[idx].done ? 4 : 50);
    char label[MAX_TEXT + 3];
    strncpy(label, tasks[idx].text, sizeof(label)); label[MAX_TEXT] = 0;
    int n = strlen(label);
    while (n > 0 && tft->textWidth(label) > max_w) { label[--n] = 0; }
    if (n < (int)strlen(tasks[idx].text) && n >= 2) { label[n - 1] = '.'; label[n] = '.'; label[n + 1] = 0; }
    uint16_t bg = (i % 2 == 0) ? C_ROW_A : C_ROW_B;
    tft->setTextColor(tasks[idx].done ? C_DONE_TXT : C_TEXT, bg);
    tft->setTextDatum(ML_DATUM);
    tft->drawString(label, row_x + 18, row_y + TASK_H / 2);

    if (!tasks[idx].done) {
      int bw = 44, bh = 16;
      int bx = PANEL_X + PANEL_W - 8 - bw;
      int by = row_y + TASK_H / 2 - bh / 2;
      drawButton(bx, by, bw, bh, "Done", C_DONE, 10);
    }
  }
}

static void drawInputBar(bool clearFirst) {
  if (clearFirst) tft->fillRect(PANEL_X + 1, INPUT_Y - 6, PANEL_W - 2, 30, C_PANEL);
  tft->drawFastHLine(PANEL_X + 8, INPUT_Y - 4, PANEL_W - 16, C_BORDER);
  // input field
  int ix = PANEL_X + 8, iw = 208;
  tft->fillRoundRect(ix, INPUT_Y, iw, 22, 3, C_INPUT_BG);
  tft->drawRoundRect(ix, INPUT_Y, iw, 22, 3, C_BORDER);
  if (inputLen == 0) {
    text("tap to add task...", ix + 5, INPUT_Y + 11, 12, C_BAR_BG, C_INPUT_BG, ML_DATUM);
  } else {
    char disp[MAX_TEXT + 2];
    snprintf(disp, sizeof(disp), "%s%s", inputText, cursorOn ? "|" : " ");
    text(disp, ix + 5, INPUT_Y + 11, 12, C_TEXT, C_INPUT_BG, ML_DATUM);
  }
  drawButton(PANEL_X + 220, INPUT_Y, 65, 22, "Add", inputLen ? C_HAPPY : C_BAR_BG, 12);
}

// Just the text/cursor bar atop the keyboard. Redrawn on every keystroke and on
// the cursor blink, so it must stay cheap — redrawing the whole keyboard here was
// the "keyboard flickers while typing" bug.
static void drawKbInputBar() {
  int barW = WIN_W - 30;
  tft->fillRect(0, KB_TOP, barW, KB_BAR_H, C_INPUT_BG);
  tft->drawRect(0, KB_TOP, barW, KB_BAR_H, C_BORDER);
  char disp[MAX_TEXT + 2];
  if (inputLen == 0) strcpy(disp, "type a task...");
  else snprintf(disp, sizeof(disp), "%s%s", inputText, cursorOn ? "|" : " ");
  text(disp, 5, KB_TOP + KB_BAR_H / 2, 12, inputLen ? C_TEXT : C_BAR_BG, C_INPUT_BG, ML_DATUM);
  // X close button
  tft->fillRoundRect(WIN_W - 28, KB_TOP + 3, 22, KB_BAR_H - 6, 3, C_KEY_ACT);
  text("X", WIN_W - 17, KB_TOP + KB_BAR_H / 2, 10, C_WHITE, C_KEY_ACT, MC_DATUM);
}

// Full keyboard — only on first show and on a shift toggle (key labels change).
static void drawKeyboard() {
  int kb_h = WIN_H - KB_TOP;
  tft->fillRect(0, KB_TOP, WIN_W, kb_h, C_KB_BG);
  tft->drawFastHLine(0, KB_TOP, WIN_W, C_BORDER);

  setFont(10);
  for (int i = 0; i < keyCount; i++) {
    const Key& k = keys[i];
    uint16_t color = C_KEY_BG, tc = C_TEXT;
    char disp[2] = {0, 0};
    switch (k.type) {
      case K_SHIFT: disp[0] = '^'; color = shiftOn ? C_KEY_SHF : C_KEY_BG; tc = shiftOn ? C_WHITE : C_TEXT; break;
      case K_BACK:  color = C_KEY_ACT; tc = C_WHITE; break;
      case K_ENTER: color = C_KEY_ACT; tc = C_WHITE; break;
      case K_SPACE: color = C_KEY_BG;  tc = C_TEXT;  break;
      case K_LETTER: disp[0] = shiftOn ? toupper(k.ch) : tolower(k.ch); break;
    }
    tft->fillRoundRect(k.x, k.y, k.w, k.h, 3, color);
    tft->drawRoundRect(k.x, k.y, k.w, k.h, 3, C_BORDER);
    const char* lbl = disp;
    if (k.type == K_BACK)  lbl = "<-";
    if (k.type == K_ENTER) lbl = "OK";
    if (k.type == K_SPACE) lbl = "SPACE";
    text(lbl, k.x + k.w / 2, k.y + k.h / 2, 10, tc, color, MC_DATUM);
  }
  drawKbInputBar();
}

static bool inRect(int px, int py, int x, int y, int w, int h);   // defined below

// "< Home" button in the panel's top-right corner. Tapping it returns to the
// launcher hub. Replaces the old slide-out nav drawer.
static void drawHomeButton() {
  tft->fillRoundRect(HOME_BTN_X, HOME_BTN_Y, HOME_BTN_W, HOME_BTN_H, 6, C_KEY_ACT);
  text("<  Home", HOME_BTN_X + HOME_BTN_W / 2, HOME_BTN_Y + HOME_BTN_H / 2,
       12, C_WHITE, C_KEY_ACT, MC_DATUM);
}

static bool homeButtonHit(int x, int y) {
  return inRect(x, y, HOME_BTN_X, HOME_BTN_Y, HOME_BTN_W, HOME_BTN_H);
}

static void drawFull() {
  drawPetColumn();
  // right panel
  tft->fillRect(PANEL_X, 0, PANEL_W, WIN_H, C_PANEL);
  text("BLOBBY", PANEL_X + PANEL_W / 2, 6, 18, C_TEXT, C_PANEL, TC_DATUM);
  drawMood();
  tft->drawFastHLine(PANEL_X + 8, 42, PANEL_W - 16, C_BORDER);
  drawStats();
  tft->drawFastHLine(PANEL_X + 8, 116, PANEL_W - 16, C_BORDER);
  drawTasks();
  if (!showKeyboard) drawInputBar(false);
  else               drawKeyboard();
  drawHomeButton();
}

// ── Public API ────────────────────────────────────────────────────────────────
void blobby_init(TFT_eSPI* t, SemaphoreHandle_t m) {
  tft = t; mtx = m;
  buildKeys();
}

void blobby_enter() {
  showKeyboard = false;
  shiftOn      = false;
  kbDirty      = false;
  fullDirty  = true;
  lastFont   = 0;          // force a loadFont on first text()
  lastSprite = -1;
  lastH = lastHu = lastE = -1;
  lastMood   = "";
}

void blobby_tick(float dt) {
  // overdue flag from pending tasks
  uint32_t now = millis();
  bool overdue = false;
  for (int i = 0; i < taskCount; i++)
    if (!tasks[i].done && (now - tasks[i].added_ms) > (uint32_t)(TASK_OVERDUE_SECS * 1000)) { overdue = true; break; }
  has_overdue = overdue;

  petUpdate(dt);

  // cursor blink — only while the keyboard is up (otherwise it needlessly redraws
  // the input row + Add button every 500 ms, which reads as flicker).
  if (showKeyboard && now - cursorMs >= 500) { cursorMs = now; cursorOn = !cursorOn; inputDirty = true; }
}

void blobby_render() {
  if (!tft) return;
  xSemaphoreTake(mtx, portMAX_DELAY);
  tft->setSwapBytes(true);    // match the album-art path: little-endian RGB565

  if (fullDirty) {
    drawFull();
    fullDirty = false; inputDirty = false;
    lastSprite = petSprite();
    lastH = (int)happiness; lastHu = (int)hunger; lastE = (int)energy;
    lastMood = petMood();
  } else if (showKeyboard) {
    // Keyboard up: only touch the keyboard. The pet/stats behind it are frozen
    // (they catch up when the keyboard closes via a full redraw).
    if (kbDirty)    { drawKeyboard();    kbDirty = false; }      // shift toggled
    if (inputDirty) { drawKbInputBar();  inputDirty = false; }   // typing / cursor
  } else {
    // No keyboard: redraw only what actually changed (no flashing). The home arrow
    // sits at the top-right, clear of the pet/stat regions, so it needs no repaint.
    int sid = petSprite();
    if (sid != lastSprite) { drawPetColumn(); lastSprite = sid; }
    if ((int)happiness != lastH || (int)hunger != lastHu || (int)energy != lastE) {
      drawStats();
      lastH = (int)happiness; lastHu = (int)hunger; lastE = (int)energy;
    }
    const char* m = petMood();
    if (m != lastMood) { drawMood(); lastMood = m; }
    if (inputDirty) { drawInputBar(true); inputDirty = false; }
  }
  xSemaphoreGive(mtx);
}

// ── Touch (landscape coords) ─────────────────────────────────────────────────
static bool inRect(int px, int py, int x, int y, int w, int h) {
  return px >= x && px < x + w && py >= y && py < y + h;
}

static void addTask() {
  if (inputLen == 0 || taskCount >= MAX_TASKS) return;
  strncpy(tasks[taskCount].text, inputText, MAX_TEXT); tasks[taskCount].text[MAX_TEXT] = 0;
  tasks[taskCount].done = false;
  tasks[taskCount].added_ms = millis();
  taskCount++;
  scrollOff = (taskCount > VISIBLE) ? taskCount - VISIBLE : 0;
  inputText[0] = 0; inputLen = 0;
}

static void completeTask(int idx) {
  if (idx < 0 || idx >= taskCount || tasks[idx].done) return;
  tasks[idx].done = true;
  petComplete();   // pet switches to the eat sprite + stats jump (redrawn on change)
}

BlobbyAction blobby_touch(int x, int y) {
  // 1. "< Home" button (top-right) → back to the launcher hub
  if (homeButtonHit(x, y)) return BLOBBY_EXIT_HOME;

  // 2. keyboard
  if (showKeyboard) {
    for (int i = 0; i < keyCount; i++) {
      const Key& k = keys[i];
      if (!inRect(x, y, k.x, k.y, k.w, k.h)) continue;
      switch (k.type) {
        case K_SHIFT: shiftOn = !shiftOn; kbDirty = true; break;   // relabel keys only
        case K_BACK:  if (inputLen) inputText[--inputLen] = 0; inputDirty = true; break;
        case K_ENTER: if (inputLen) { addTask(); fullDirty = true; } break;  // refresh the list
        case K_SPACE:
        case K_LETTER:
          if (inputLen < MAX_TEXT) {
            inputText[inputLen++] = (k.type == K_SPACE) ? ' '
                                    : (shiftOn ? toupper(k.ch) : tolower(k.ch));
            inputText[inputLen] = 0; inputDirty = true;
          }
          break;
      }
      return BLOBBY_STAY;
    }
    if (inRect(x, y, WIN_W - 28, KB_TOP + 3, 22, KB_BAR_H - 6)) { showKeyboard = false; fullDirty = true; }
    return BLOBBY_STAY;
  }

  // 3. task list — scroll buttons, Done buttons, input field
  if (taskCount > VISIBLE) {
    if (inRect(x, y, WIN_W - 58, 118, 16, 14)) { if (scrollOff > 0) { scrollOff--; fullDirty = true; } return BLOBBY_STAY; }
    if (inRect(x, y, WIN_W - 40, 118, 16, 14)) { if (scrollOff < taskCount - VISIBLE) { scrollOff++; fullDirty = true; } return BLOBBY_STAY; }
  }
  for (int i = 0; i < VISIBLE && scrollOff + i < taskCount; i++) {
    int idx = scrollOff + i;
    if (tasks[idx].done) continue;
    int row_y = TASK_LIST_Y + i * TASK_H;
    int bw = 44, bh = 16, bx = PANEL_X + PANEL_W - 8 - bw, by = row_y + TASK_H / 2 - bh / 2;
    if (inRect(x, y, bx, by, bw, bh)) { completeTask(idx); fullDirty = true; return BLOBBY_STAY; }
  }
  if (inRect(x, y, PANEL_X + 8, INPUT_Y, 208, 22) || inRect(x, y, PANEL_X + 220, INPUT_Y, 65, 22)) {
    showKeyboard = true; fullDirty = true;
  }
  return BLOBBY_STAY;
}

// ── Launcher hub (Cyberdeck "choose your app", from home.py) ──────────────────
static const uint16_t C_TILE_TASK = rgb(255, 230, 248);
static const uint16_t C_TILE_MUS  = rgb(228, 245, 255);

// Tile geometry (matches home.py's two side-by-side cards).
#define TILE_PAD 16
#define TILE_GAP 12
#define TILE_W   ((WIN_W - TILE_PAD * 2 - TILE_GAP) / 2)   // 218 (full width, no drawer)
#define TILE_Y   82
#define TILE_H   (WIN_H - TILE_Y - 40)                                     // 198
#define TILE_TASK_X TILE_PAD                                               // 16
#define TILE_MUS_X  (TILE_PAD + TILE_W + TILE_GAP)                         // 233

static void drawMusicNote(int cx, int cy, int size, uint16_t color) {
  int hw = size * 58 / 100; if (hw < 6) hw = 6;
  int hh = size * 40 / 100; if (hh < 5) hh = 5;
  tft->drawEllipse(cx + hw / 2, cy, hw / 2, hh / 2, color);   // hollow notehead
  int stem = size * 105 / 100;
  tft->fillRect(cx + hw - 2, cy - stem, 2, stem, color);      // stem
}

static void drawTile(int x, int y, int w, int h, uint16_t bg, int spriteId,
                     const char* label, const char* sub) {
  tft->fillRoundRect(x, y, w, h, 10, bg);
  tft->drawRoundRect(x, y, w, h, 10, C_BORDER);
  if (spriteId >= 0) {
    const BlobbySprite& s = kBlobbySprites[spriteId];
    blit(spriteId, x + w / 2 - s.w / 2, y + 8);
  } else {
    int cxc = x + w / 2, cyc = y + 60;        // music-note icon (two notes)
    drawMusicNote(cxc - 14, cyc + 6,  28, C_TEXT);
    drawMusicNote(cxc + 6,  cyc + 12, 22, C_BORDER);
  }
  tft->drawFastHLine(x + 10, y + h - 40, w - 20, C_BORDER);
  text(label, x + w / 2, y + h - 34, 12, C_TEXT,   bg, TC_DATUM);
  text(sub,   x + w / 2, y + h - 18, 10, C_BAR_BG, bg, TC_DATUM);
}

static void drawLauncherFull() {
  tft->fillScreen(C_BG);
  text("CYBERDECK", WIN_W / 2, 14, 18, C_TEXT, C_BG, TC_DATUM);
  text("choose your app", WIN_W / 2, 38, 10, C_BORDER, C_BG, TC_DATUM);
  tft->drawFastHLine(20, 56, WIN_W - 40, C_BORDER);
  drawTile(TILE_TASK_X, TILE_Y, TILE_W, TILE_H, C_TILE_TASK, SPR_HAPPY, "TASK MGR", "blobby pet");
  drawTile(TILE_MUS_X,  TILE_Y, TILE_W, TILE_H, C_TILE_MUS,  -1,        "MUSIC",    "mp3");
  text("tap an app to start", WIN_W / 2, WIN_H - 14, 10, C_BAR_BG, C_BG, TC_DATUM);
}

void launcher_enter() {
  fullDirty = true;
  lastFont  = 0;
}

void launcher_tick(float) { /* nothing animates */ }

void launcher_render() {
  if (!tft) return;
  if (!fullDirty) return;                      // static unless something changed
  xSemaphoreTake(mtx, portMAX_DELAY);
  tft->setSwapBytes(true);                     // match the album-art path
  drawLauncherFull();
  fullDirty = false;
  xSemaphoreGive(mtx);
}

LauncherAction launcher_touch(int x, int y) {
  if (inRect(x, y, TILE_TASK_X, TILE_Y, TILE_W, TILE_H)) return LAUNCH_TASKS;
  if (inRect(x, y, TILE_MUS_X,  TILE_Y, TILE_W, TILE_H)) return LAUNCH_MUSIC;
  return LAUNCH_STAY;
}
