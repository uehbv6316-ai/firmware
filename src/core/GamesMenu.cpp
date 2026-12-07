// ============================================================================
// Games app: five small, original arcade games for the 240x240 screen.
//
//   Crystal Stack  - falling-block puzzle (gem blocks, 10x20 board)
//   Comet Dash     - tap OK to keep a comet flying through crystal gates
//   Prism Break    - paddle + ball, smash the prism bricks
//   Orb Quest      - bouncy red orb platformer, 3 hand-made levels
//   Neon Worm      - snake that wraps around the screen edges
//
// Memory: everything is drawn into one 240x16 strip buffer (7.5 KB) that is
// pushed to the screen 15 times per frame. That keeps the picture flicker
// free without a full-screen buffer (which would need 115 KB of RAM). The
// strip is allocated when a game starts and freed when it ends.
//
// Buttons are read straight from the GPIO pins so that holding a button
// works (the normal menu input only gives one press every 200 ms).
// ============================================================================
#include "GamesMenu.h"
#include "core/display.h"
#include "core/utils.h"
#include <Preferences.h>
#include <globals.h>
#include <math.h>

// Button pins (same as boards/my-esp32/my-esp32.cpp). Pressed = LOW.
#ifndef GAME_PIN_LEFT
#define GAME_PIN_LEFT 16
#define GAME_PIN_RIGHT 17
#define GAME_PIN_UP 32
#define GAME_PIN_DOWN 33
#define GAME_PIN_OK 12
#define GAME_PIN_BACK 21
#endif

namespace {

// ============================================================================
// Colours
// ============================================================================
inline uint16_t C(int r, int g, int b) {
    r = constrain(r, 0, 255);
    g = constrain(g, 0, 255);
    b = constrain(b, 0, 255);
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
uint16_t shadeC(uint16_t c, float k) { // k<1 darker, k>1 lighter
    int r = ((c >> 11) & 0x1F) * 255 / 31;
    int g = ((c >> 5) & 0x3F) * 255 / 63;
    int b = (c & 0x1F) * 255 / 31;
    if (k <= 1) return C(r * k, g * k, b * k);
    float t = k - 1;
    return C(r + (255 - r) * t, g + (255 - g) * t, b + (255 - b) * t);
}
uint16_t mixC(uint16_t a, uint16_t b, float t) {
    int ar = ((a >> 11) & 0x1F) * 255 / 31, ag = ((a >> 5) & 0x3F) * 255 / 63, ab = (a & 0x1F) * 255 / 31;
    int br = ((b >> 11) & 0x1F) * 255 / 31, bg = ((b >> 5) & 0x3F) * 255 / 63, bb = (b & 0x1F) * 255 / 31;
    return C(ar + (br - ar) * t, ag + (bg - ag) * t, ab + (bb - ab) * t);
}

const uint16_t COL_WHITE = 0xFFFF;
const uint16_t COL_INK = 0x10A3; // near-black navy for shadows

// ============================================================================
// Strip canvas
// ============================================================================
const int SW = 240, SH = 240, STRIP = 16;
uint16_t *g_buf = nullptr;
int g_y0 = 0; // screen y of the strip being drawn
uint16_t g_bg[SH]; // background colour per row (vertical gradient)

inline bool rowsHit(int y, int h) { return y < g_y0 + STRIP && y + h > g_y0; }

void fillR(int x, int y, int w, int h, uint16_t c) {
    int x1 = x + w, y1 = y + h;
    if (y < g_y0) y = g_y0;
    if (y1 > g_y0 + STRIP) y1 = g_y0 + STRIP;
    if (x < 0) x = 0;
    if (x1 > SW) x1 = SW;
    if (x >= x1 || y >= y1) return;
    for (int yy = y; yy < y1; yy++) {
        uint16_t *p = g_buf + (yy - g_y0) * SW + x;
        for (int xx = x; xx < x1; xx++) *p++ = c;
    }
}
inline void pix(int x, int y, uint16_t c) {
    if (x < 0 || x >= SW || y < g_y0 || y >= g_y0 + STRIP) return;
    g_buf[(y - g_y0) * SW + x] = c;
}
void circleF(int cx, int cy, int r, uint16_t c) {
    if (r <= 0 || !rowsHit(cy - r, 2 * r + 1)) return;
    int ya = max(cy - r, g_y0), yb = min(cy + r, g_y0 + STRIP - 1);
    for (int y = ya; y <= yb; y++) {
        int dy = y - cy;
        int dx = (int)sqrtf((float)(r * r - dy * dy) + r * 0.6f);
        fillR(cx - dx, y, 2 * dx + 1, 1, c);
    }
}
void roundF(int x, int y, int w, int h, int r, uint16_t c) {
    if (!rowsHit(y, h)) return;
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    int ya = max(y, g_y0), yb = min(y + h, g_y0 + STRIP);
    for (int yy = ya; yy < yb; yy++) {
        int ry = yy - y, inset = 0;
        float d = -1;
        if (ry < r) d = r - ry - 0.5f;
        else if (ry >= h - r) d = ry - (h - r) + 0.5f;
        if (d >= 0) inset = r - (int)(sqrtf(max(0.0f, r * r - d * d)) + 0.5f);
        fillR(x + inset, yy, w - 2 * inset, 1, c);
    }
}
// Upward spike: apex at (x + w/2, y), base row at y + h - 1.
void spikeF(int x, int y, int w, int h, uint16_t c) {
    if (!rowsHit(y, h)) return;
    for (int i = 0; i < h; i++) {
        int ww = max(1, (w * (i + 1)) / h);
        fillR(x + (w - ww) / 2, y + i, ww, 1, c);
    }
}
// Spike pointing down: wide base at y, apex at y + h - 1.
void spikeDownF(int x, int y, int w, int h, uint16_t c) {
    if (!rowsHit(y, h)) return;
    for (int i = 0; i < h; i++) {
        int ww = max(1, (w * (h - i)) / h);
        fillR(x + (w - ww) / 2, y + i, ww, 1, c);
    }
}
void diamondF(int cx, int cy, int r, uint16_t c) {
    if (!rowsHit(cy - r, 2 * r + 1)) return;
    for (int dy = -r; dy <= r; dy++) {
        int w = r - abs(dy);
        fillR(cx - w, cy + dy, 2 * w + 1, 1, c);
    }
}
void background() {
    for (int y = g_y0; y < g_y0 + STRIP; y++) {
        uint16_t c = g_bg[y], *p = g_buf + (y - g_y0) * SW;
        for (int x = 0; x < SW; x++) *p++ = c;
    }
}
void setGradient(uint16_t top, uint16_t bottom) {
    for (int y = 0; y < SH; y++) g_bg[y] = mixC(top, bottom, (float)y / (SH - 1));
}

// ---- 3x5 pixel font (digits, A-Z, a few symbols) -----------------------
#define G5(a, b, c, d, e) (uint16_t)(((a) << 12) | ((b) << 9) | ((c) << 6) | ((d) << 3) | (e))
const uint16_t FONT_DIG[10] = {
    G5(7, 5, 5, 5, 7), G5(2, 6, 2, 2, 7), G5(7, 1, 7, 4, 7), G5(7, 1, 3, 1, 7), G5(5, 5, 7, 1, 1),
    G5(7, 4, 7, 1, 7), G5(7, 4, 7, 5, 7), G5(7, 1, 1, 2, 2), G5(7, 5, 7, 5, 7), G5(7, 5, 7, 1, 7),
};
const uint16_t FONT_AZ[26] = {
    G5(2, 5, 7, 5, 5), G5(6, 5, 6, 5, 6), G5(3, 4, 4, 4, 3), G5(6, 5, 5, 5, 6), G5(7, 4, 6, 4, 7),
    G5(7, 4, 6, 4, 4), G5(3, 4, 5, 5, 3), G5(5, 5, 7, 5, 5), G5(7, 2, 2, 2, 7), G5(1, 1, 1, 5, 2),
    G5(5, 5, 6, 5, 5), G5(4, 4, 4, 4, 7), G5(5, 7, 7, 5, 5), G5(6, 5, 5, 5, 5), G5(2, 5, 5, 5, 2),
    G5(6, 5, 6, 4, 4), G5(2, 5, 5, 6, 3), G5(6, 5, 6, 5, 5), G5(3, 4, 2, 1, 6), G5(7, 2, 2, 2, 2),
    G5(5, 5, 5, 5, 7), G5(5, 5, 5, 5, 2), G5(5, 5, 7, 7, 5), G5(5, 5, 2, 5, 5), G5(5, 5, 2, 2, 2),
    G5(7, 1, 2, 4, 7),
};
uint16_t glyph(char ch) {
    if (ch >= '0' && ch <= '9') return FONT_DIG[ch - '0'];
    if (ch >= 'a' && ch <= 'z') ch -= 32;
    if (ch >= 'A' && ch <= 'Z') return FONT_AZ[ch - 'A'];
    switch (ch) {
        case ':': return G5(0, 2, 0, 2, 0);
        case '!': return G5(2, 2, 2, 0, 2);
        case '-': return G5(0, 0, 7, 0, 0);
        case '.': return G5(0, 0, 0, 0, 2);
        case '/': return G5(1, 1, 2, 4, 4);
        case '?': return G5(6, 1, 2, 0, 2);
        case '+': return G5(0, 2, 7, 2, 0);
        case 'x': return G5(0, 5, 2, 5, 0);
        case '<': return G5(1, 2, 4, 2, 1);
        case '>': return G5(4, 2, 1, 2, 4);
        case '*': return G5(5, 2, 7, 2, 5);
    }
    return 0;
}
int textW(const char *s, int sc) {
    int n = strlen(s);
    return n ? n * 4 * sc - sc : 0;
}
// align: 0 = left, 1 = centre, 2 = right
void text(const char *s, int x, int y, int sc, uint16_t c, int align = 0) {
    if (!rowsHit(y, 5 * sc)) return;
    if (align == 1) x -= textW(s, sc) / 2;
    else if (align == 2) x -= textW(s, sc);
    for (; *s; s++, x += 4 * sc) {
        uint16_t g = glyph(*s);
        if (!g) continue;
        for (int r = 0; r < 5; r++) {
            int bits = (g >> (12 - r * 3)) & 7;
            for (int col = 0; col < 3; col++)
                if (bits & (4 >> col)) fillR(x + col * sc, y + r * sc, sc, sc, c);
        }
    }
}
void textS(const char *s, int x, int y, int sc, uint16_t c, int align = 0) {
    text(s, x + 1, y + 1, sc, COL_INK, align);
    text(s, x, y, sc, c, align);
}
void textN(long n, int x, int y, int sc, uint16_t c, int align = 0) {
    char b[16];
    snprintf(b, sizeof(b), "%ld", n);
    textS(b, x, y, sc, c, align);
}

// ---- overlay card (pause / game over), phone banner style ----------------
struct Overlay {
    bool on = false;
    char title[20];
    char l1[28];
    char l2[28];
    char hint[28];
    uint16_t accent;
} g_ov;

void showOverlay(const char *title, const char *l1, const char *l2, const char *hint, uint16_t accent) {
    g_ov.on = true;
    strncpy(g_ov.title, title, sizeof(g_ov.title) - 1);
    g_ov.title[sizeof(g_ov.title) - 1] = 0;
    strncpy(g_ov.l1, l1, sizeof(g_ov.l1) - 1);
    g_ov.l1[sizeof(g_ov.l1) - 1] = 0;
    strncpy(g_ov.l2, l2, sizeof(g_ov.l2) - 1);
    g_ov.l2[sizeof(g_ov.l2) - 1] = 0;
    strncpy(g_ov.hint, hint, sizeof(g_ov.hint) - 1);
    g_ov.hint[sizeof(g_ov.hint) - 1] = 0;
    g_ov.accent = accent;
}
void drawOverlay() {
    if (!g_ov.on) return;
    const int x = 24, y = 62, w = 192, h = 116;
    roundF(x + 2, y + 4, w, h, 14, COL_INK);
    roundF(x, y, w, h, 14, C(246, 246, 250));
    roundF(x, y, w, 30, 14, g_ov.accent);
    fillR(x, y + 16, w, 14, g_ov.accent);
    textS(g_ov.title, SW / 2, y + 8, 3, COL_WHITE, 1);
    text(g_ov.l1, SW / 2, y + 42, 2, C(30, 30, 40), 1);
    text(g_ov.l2, SW / 2, y + 64, 2, C(90, 90, 105), 1);
    text(g_ov.hint, SW / 2, y + 94, 2, g_ov.accent, 1);
}

// Top bar used by every game: game name on the left, a value on the right.
void topBar(const char *name, uint16_t accent) {
    if (!rowsHit(0, 22)) return;
    for (int y = 0; y < 22; y++) fillR(0, y, SW, 1, mixC(shadeC(accent, 0.55f), shadeC(accent, 0.30f), y / 21.0f));
    fillR(0, 21, SW, 1, shadeC(accent, 1.4f));
    textS(name, 8, 6, 2, COL_WHITE);
}

void (*g_draw)() = nullptr;
void present() {
    bool sw = tft.getSwapBytes();
    tft.setSwapBytes(true);
    for (g_y0 = 0; g_y0 < SH; g_y0 += STRIP) {
        g_draw();
        tft.pushImage(0, g_y0, SW, STRIP, g_buf);
    }
    tft.setSwapBytes(sw);
}

// ============================================================================
// Input
// ============================================================================
struct Pad {
    bool l, r, u, d, ok, back;
};
Pad g_held = {}, g_prev = {};
void readPad() {
    g_prev = g_held;
    g_held.l = digitalRead(GAME_PIN_LEFT) == LOW;
    g_held.r = digitalRead(GAME_PIN_RIGHT) == LOW;
    g_held.u = digitalRead(GAME_PIN_UP) == LOW;
    g_held.d = digitalRead(GAME_PIN_DOWN) == LOW;
    g_held.ok = digitalRead(GAME_PIN_OK) == LOW;
    g_held.back = digitalRead(GAME_PIN_BACK) == LOW;
    if (g_held.l || g_held.r || g_held.u || g_held.d || g_held.ok || g_held.back) previousMillis = millis();
}
#define PRESSED(k) (g_held.k && !g_prev.k)

void clearMenuFlags() {
    NextPress = false;
    PrevPress = false;
    UpPress = false;
    DownPress = false;
    SelPress = false;
    EscPress = false;
    NextPagePress = false;
    PrevPagePress = false;
    AnyKeyPress = false;
}
void waitRelease() {
    uint32_t t0 = millis();
    do {
        readPad();
        delay(5);
    } while ((g_held.l || g_held.r || g_held.u || g_held.d || g_held.ok || g_held.back) && millis() - t0 < 3000);
    readPad();
    clearMenuFlags();
}

// Fixed frame pacing (~30 fps). Returns false if BACK was pressed.
uint32_t g_nextFrame = 0;
void frameWait(uint32_t ms = 33) {
    uint32_t now = millis();
    if ((int32_t)(g_nextFrame - now) > 0) delay(g_nextFrame - now);
    else delay(1);
    g_nextFrame = max(g_nextFrame + ms, (uint32_t)millis());
}

// ============================================================================
// High scores (NVS, a few bytes)
// ============================================================================
long loadBest(const char *key) {
    Preferences p;
    p.begin("games", true);
    long v = p.getLong(key, 0);
    p.end();
    return v;
}
void saveBest(const char *key, long v) {
    Preferences p;
    p.begin("games", false);
    p.putLong(key, v);
    p.end();
}

// Pause card. Returns true if the player chose to quit.
bool pauseMenu(uint16_t accent) {
    showOverlay("PAUSED", "OK: RESUME", "BACK: QUIT", "", accent);
    present();
    waitRelease();
    bool quit = false;
    while (true) {
        readPad();
        if (PRESSED(ok)) break;
        if (PRESSED(back)) {
            quit = true;
            break;
        }
        delay(15);
    }
    g_ov.on = false;
    waitRelease();
    g_nextFrame = millis();
    return quit;
}
// Game over card. Returns true to play again.
bool gameOverMenu(const char *title, long score, const char *bestKey, uint16_t accent) {
    long best = loadBest(bestKey);
    bool rec = score > best;
    if (rec) saveBest(bestKey, score);
    char l1[28], l2[28];
    snprintf(l1, sizeof(l1), "SCORE %ld", score);
    if (rec) snprintf(l2, sizeof(l2), "NEW BEST!");
    else snprintf(l2, sizeof(l2), "BEST %ld", best);
    showOverlay(title, l1, l2, "OK AGAIN  BACK EXIT", accent);
    present();
    delay(400);
    waitRelease();
    bool again = false;
    while (true) {
        readPad();
        if (PRESSED(ok)) {
            again = true;
            break;
        }
        if (PRESSED(back)) break;
        delay(15);
    }
    g_ov.on = false;
    waitRelease();
    g_nextFrame = millis();
    return again;
}

// ============================================================================
// 1) CRYSTAL STACK - falling gem blocks
// ============================================================================
namespace g_stack {
const int COLS = 10, ROWS = 20, CELL = 10, BX = 12, BY = 30;
const uint16_t ACCENT = 0x8A1F;
// Pieces as 4x4 masks (bit = y*4+x). n = rotation box size.
const char *const SHAPES[7] = {
    "....XXXX........", // bar
    "XX..XX..........", // square
    ".X..XXX.........", // tee
    "..X.XXX.........", // hook R
    "X...XXX.........", // hook L
    ".XX.XX..........", // zig
    "XX...XX.........", // zag
};
const uint8_t BOXN[7] = {4, 2, 3, 3, 3, 3, 3};
uint16_t gemColor(int t) {
    static const uint16_t pal[7] = {
        0x07FF, // aqua
        0xFE60, // amber
        0xB01F, // amethyst
        0xFB00, // tangerine
        0x2C9F, // sapphire
        0x47E8, // emerald
        0xF8C9, // ruby
    };
    return pal[t % 7];
}
uint8_t board[ROWS][COLS]; // 0 empty, else type+1
uint16_t shapeMask[7];
int cur, nxt, rot, px, py;
long score;
int lines, level;
uint8_t bag[7];
int bagPos;
uint32_t clearFlashUntil;
uint32_t fullRows; // bitmask of rows being cleared
bool over;
long best;

uint16_t rotMask(uint16_t m, int n) {
    uint16_t o = 0;
    for (int y = 0; y < 4; y++)
        for (int x = 0; x < 4; x++)
            if (m & (1 << (y * 4 + x))) {
                int nx = n - 1 - y, ny = x;
                o |= 1 << (ny * 4 + nx);
            }
    return o;
}
uint16_t maskOf(int t, int r) {
    uint16_t m = shapeMask[t];
    for (int i = 0; i < (r & 3); i++) m = rotMask(m, BOXN[t]);
    return m;
}
bool fits(int t, int r, int x, int y) {
    uint16_t m = maskOf(t, r);
    for (int i = 0; i < 16; i++)
        if (m & (1 << i)) {
            int cx = x + (i & 3), cy = y + (i >> 2);
            if (cx < 0 || cx >= COLS || cy >= ROWS) return false;
            if (cy >= 0 && board[cy][cx]) return false;
        }
    return true;
}
int nextFromBag() {
    if (bagPos >= 7) {
        for (int i = 0; i < 7; i++) bag[i] = i;
        for (int i = 6; i > 0; i--) {
            int j = random(i + 1);
            uint8_t t = bag[i];
            bag[i] = bag[j];
            bag[j] = t;
        }
        bagPos = 0;
    }
    return bag[bagPos++];
}
void spawn() {
    cur = nxt;
    nxt = nextFromBag();
    rot = 0;
    px = 3;
    py = cur == 0 ? -1 : 0;
    if (!fits(cur, rot, px, py)) over = true;
}
void reset() {
    memset(board, 0, sizeof(board));
    for (int t = 0; t < 7; t++) {
        uint16_t m = 0;
        for (int i = 0; i < 16; i++)
            if (SHAPES[t][i] == 'X') m |= 1 << i;
        shapeMask[t] = m;
    }
    score = 0;
    lines = 0;
    level = 1;
    bagPos = 7;
    nxt = nextFromBag();
    fullRows = 0;
    over = false;
    spawn();
}
int ghostY() {
    int y = py;
    while (fits(cur, rot, px, y + 1)) y++;
    return y;
}
void lockPiece() {
    uint16_t m = maskOf(cur, rot);
    for (int i = 0; i < 16; i++)
        if (m & (1 << i)) {
            int cx = px + (i & 3), cy = py + (i >> 2);
            if (cy < 0) {
                over = true;
                continue;
            }
            board[cy][cx] = cur + 1;
        }
    fullRows = 0;
    for (int y = 0; y < ROWS; y++) {
        bool full = true;
        for (int x = 0; x < COLS; x++)
            if (!board[y][x]) full = false;
        if (full) fullRows |= 1UL << y;
    }
    if (fullRows) clearFlashUntil = millis() + 220;
    else if (!over) spawn();
}
void finishClear() {
    int n = 0;
    for (int y = 0; y < ROWS; y++) {
        if (!(fullRows & (1UL << y))) continue;
        n++;
        for (int yy = y; yy > 0; yy--) memcpy(board[yy], board[yy - 1], COLS);
        memset(board[0], 0, COLS);
    }
    static const int pts[5] = {0, 100, 300, 500, 800};
    score += pts[min(n, 4)] * level;
    lines += n;
    level = 1 + lines / 10;
    fullRows = 0;
    spawn();
}
void gem(int x, int y, int s, uint16_t c) {
    fillR(x, y, s, s, c);
    fillR(x, y, s, 1, shadeC(c, 1.45f));
    fillR(x, y, 1, s, shadeC(c, 1.3f));
    fillR(x, y + s - 1, s, 1, shadeC(c, 0.55f));
    fillR(x + s - 1, y, 1, s, shadeC(c, 0.65f));
    fillR(x + 2, y + 2, 2, 2, shadeC(c, 1.7f));
}
void card(int x, int y, int w, int h, const char *label) {
    roundF(x, y, w, h, 8, C(28, 22, 70));
    text(label, x + 7, y + 6, 1, C(170, 160, 230));
}
void draw() {
    background();
    topBar("CRYSTAL STACK", ACCENT);
    // board well
    roundF(BX - 4, BY - 4, COLS * CELL + 8, ROWS * CELL + 8, 6, C(70, 60, 150));
    fillR(BX, BY, COLS * CELL, ROWS * CELL, C(14, 12, 36));
    if (rowsHit(BY, ROWS * CELL)) {
        for (int x = 1; x < COLS; x++) fillR(BX + x * CELL, BY, 1, ROWS * CELL, C(24, 22, 54));
        for (int y = 1; y < ROWS; y++) fillR(BX, BY + y * CELL, COLS * CELL, 1, C(24, 22, 54));
    }
    bool flash = fullRows && ((millis() / 60) & 1);
    for (int y = 0; y < ROWS; y++) {
        int sy = BY + y * CELL;
        if (!rowsHit(sy, CELL)) continue;
        for (int x = 0; x < COLS; x++) {
            if (!board[y][x]) continue;
            uint16_t c = gemColor(board[y][x] - 1);
            if (fullRows & (1UL << y)) c = flash ? COL_WHITE : shadeC(c, 1.5f);
            gem(BX + x * CELL, sy, CELL, c);
        }
    }
    if (!fullRows && !over) {
        uint16_t m = maskOf(cur, rot);
        int gy = ghostY();
        uint16_t gc = shadeC(gemColor(cur), 0.4f);
        for (int i = 0; i < 16; i++)
            if (m & (1 << i)) {
                int cx = px + (i & 3), cy = gy + (i >> 2);
                if (cy >= 0) {
                    int sx = BX + cx * CELL, sy = BY + cy * CELL;
                    fillR(sx + 1, sy + 1, CELL - 2, CELL - 2, gc);
                    fillR(sx + 3, sy + 3, CELL - 6, CELL - 6, C(14, 12, 36));
                }
            }
        for (int i = 0; i < 16; i++)
            if (m & (1 << i)) {
                int cx = px + (i & 3), cy = py + (i >> 2);
                if (cy >= 0) gem(BX + cx * CELL, BY + cy * CELL, CELL, gemColor(cur));
            }
    }
    // side cards
    const int CX = 128, CW = 104;
    card(CX, 30, CW, 62, "NEXT");
    {
        uint16_t m = shapeMask[nxt];
        int n = BOXN[nxt];
        int ox = CX + CW / 2 - n * 6, oy = 52 + (nxt == 0 ? -4 : 0);
        for (int i = 0; i < 16; i++)
            if (m & (1 << i)) gem(ox + (i & 3) * 12, oy + (i >> 2) * 12, 12, gemColor(nxt));
    }
    card(CX, 98, CW, 36, "SCORE");
    textN(score, CX + CW - 8, 112, 2, COL_WHITE, 2);
    card(CX, 140, CW, 36, "LINES");
    textN(lines, CX + CW - 8, 154, 2, COL_WHITE, 2);
    card(CX, 182, CW, 36, "LEVEL");
    textN(level, CX + CW - 8, 196, 2, C(255, 214, 90), 2);
    char b[20];
    snprintf(b, sizeof(b), "BEST %ld", max(best, score));
    text(b, CX + CW / 2, 226, 1, C(170, 160, 230), 1);
    drawOverlay();
}
void play() {
    setGradient(C(34, 20, 90), C(12, 40, 95));
    g_draw = draw;
    best = loadBest("stack");
    reset();
    uint32_t lastFall = millis();
    uint32_t dasT = 0;
    int dasDir = 0;
    while (true) {
        readPad();
        uint32_t now = millis();
        if (PRESSED(back)) {
            if (pauseMenu(ACCENT)) return;
            lastFall = millis();
        }
        if (fullRows) {
            if (now >= clearFlashUntil) finishClear();
        } else if (!over) {
            int dir = g_held.l ? -1 : g_held.r ? 1 : 0;
            if (dir != dasDir) {
                dasDir = dir;
                if (dir && fits(cur, rot, px + dir, py)) px += dir;
                dasT = now + 170;
            } else if (dir && now >= dasT) {
                if (fits(cur, rot, px + dir, py)) px += dir;
                dasT = now + 55;
            }
            if (PRESSED(u)) {
                static const int kicks[5] = {0, -1, 1, -2, 2};
                for (int k : kicks)
                    if (fits(cur, rot + 1, px + k, py)) {
                        rot = (rot + 1) & 3;
                        px += k;
                        break;
                    }
            }
            if (PRESSED(ok)) {
                int gy = ghostY();
                score += 2 * (gy - py);
                py = gy;
                lockPiece();
                lastFall = now;
            } else {
                uint32_t speed = max(90, 720 - (level - 1) * 65);
                if (g_held.d) speed = min(speed, (uint32_t)40);
                if (now - lastFall >= speed) {
                    lastFall = now;
                    if (fits(cur, rot, px, py + 1)) {
                        py++;
                        if (g_held.d) score += 1;
                    } else lockPiece();
                }
            }
        }
        if (over) {
            present();
            delay(500);
            if (!gameOverMenu("GAME OVER", score, "stack", ACCENT)) return;
            best = loadBest("stack");
            reset();
            lastFall = millis();
            continue;
        }
        present();
        frameWait(30);
    }
}
} // namespace g_stack

// ============================================================================
// 2) COMET DASH - tap OK (or UP) to boost through crystal gates
// ============================================================================
namespace g_comet {
const uint16_t ACCENT = 0xFC08;
const int GATES = 3, GW = 26, SPACING = 128, PX = 64;
struct Gate {
    float x;
    int gapY, gapH;
    bool scored;
    uint16_t col;
};
Gate gates[GATES];
float y, vy, speed;
float trail[12];
long score;
int state; // 0 ready, 1 flying, 2 crashed
uint32_t tick;
long best;
int16_t starX[40];
uint8_t starY[40], starL[40];

uint16_t gateColor(int i) {
    static const uint16_t pal[4] = {0x901F, 0x05FF, 0xF81F, 0x3E7F};
    return pal[i & 3];
}
void newGate(Gate &g, float x) {
    g.x = x;
    g.gapH = max(58, 82 - (int)score);
    g.gapY = 40 + random(SH - 40 - g.gapH - 16);
    g.scored = false;
    g.col = gateColor(random(4));
}
void reset() {
    y = 120;
    vy = 0;
    speed = 2.0f;
    score = 0;
    state = 0;
    tick = 0;
    for (int i = 0; i < GATES; i++) newGate(gates[i], SW + 40 + i * SPACING);
    for (int i = 0; i < 12; i++) trail[i] = y;
}
void drawGate(const Gate &g) {
    int x = (int)g.x;
    if (x > SW || x + GW < 0) return;
    uint16_t c = g.col, lt = shadeC(c, 1.5f), dk = shadeC(c, 0.5f);
    int topH = g.gapY - 22, botY = g.gapY + g.gapH;
    // upper crystal column, tip pointing down into the gap
    if (topH > 0) {
        fillR(x, 22, GW, topH, c);
        fillR(x, 22, 5, topH, lt);
        fillR(x + GW - 5, 22, 5, topH, dk);
    }
    spikeDownF(x, g.gapY - 10, GW, 10, c);
    spikeDownF(x + 4, g.gapY - 10, GW - 8, 7, lt);
    // lower column, tip pointing up
    spikeF(x, botY, GW, 10, c);
    spikeF(x + 4, botY + 3, GW - 8, 7, lt);
    fillR(x, botY + 10, GW, SH - botY - 10, c);
    fillR(x, botY + 10, 5, SH - botY - 10, lt);
    fillR(x + GW - 5, botY + 10, 5, SH - botY - 10, dk);
}
void draw() {
    background();
    for (int i = 0; i < 40; i++) {
        int sx = starX[i];
        uint16_t c = starL[i] == 2 ? C(255, 255, 255) : starL[i] == 1 ? C(160, 170, 230) : C(90, 90, 150);
        pix(sx, starY[i], c);
        if (starL[i] == 2) pix(sx + 1, starY[i], c);
    }
    // a big soft planet low on the right
    circleF(196, 214, 46, C(70, 40, 120));
    circleF(190, 206, 40, C(95, 55, 150));
    for (int i = 0; i < GATES; i++) drawGate(gates[i]);
    // comet tail (older positions trail off to the left)
    static const uint16_t tailC[6] = {0xFFE0, 0xFD20, 0xFB00, 0xF8A0, 0xB00F, 0x600C};
    for (int i = 5; i >= 0; i--) circleF(PX - 6 - i * 5, (int)trail[i * 2 + 1], 6 - i, tailC[i]);
    if (state == 2 && (tick & 2)) circleF(PX, (int)y, 11, C(255, 80, 60));
    circleF(PX, (int)y, 8, C(255, 150, 40));
    circleF(PX, (int)y, 6, C(255, 236, 140));
    circleF(PX - 2, (int)y - 2, 2, COL_WHITE);
    topBar("COMET DASH", ACCENT);
    textN(score, SW - 10, 6, 2, COL_WHITE, 2);
    if (state == 0) {
        textS("PRESS OK", SW / 2, 150, 3, COL_WHITE, 1);
        textS("TO LAUNCH", SW / 2, 178, 2, C(255, 200, 120), 1);
    }
    drawOverlay();
}
bool hitGate(const Gate &g) {
    const int r = 5;
    if (PX + r < g.x || PX - r > g.x + GW) return false;
    return y - r < g.gapY - 3 || y + r > g.gapY + g.gapH + 3;
}
void play() {
    setGradient(C(8, 6, 30), C(40, 18, 70));
    g_draw = draw;
    best = loadBest("comet");
    for (int i = 0; i < 40; i++) {
        starX[i] = random(SW);
        starY[i] = 22 + random(SH - 22);
        starL[i] = random(3);
    }
    reset();
    while (true) {
        readPad();
        if (PRESSED(back)) {
            if (pauseMenu(ACCENT)) return;
        }
        tick++;
        bool flap = PRESSED(ok) || PRESSED(u);
        for (int i = 11; i > 0; i--) trail[i] = trail[i - 1];
        trail[0] = y;
        for (int i = 0; i < 40; i++) {
            if (state != 2 && (tick % (3 - starL[i])) == 0) starX[i]--;
            if (starX[i] < 0) starX[i] = SW - 1;
        }
        if (state == 0) {
            y = 120 + sinf(tick * 0.12f) * 6;
            if (flap) {
                state = 1;
                vy = -4.6f;
            }
        } else if (state == 1) {
            if (flap) vy = -4.6f;
            vy = min(vy + 0.32f, 6.5f);
            y += vy;
            speed = min(3.4f, 2.0f + score * 0.04f);
            for (int i = 0; i < GATES; i++) {
                Gate &g = gates[i];
                g.x -= speed;
                if (!g.scored && g.x + GW < PX) {
                    g.scored = true;
                    score++;
                }
                if (g.x + GW < -4) {
                    float far = 0;
                    for (int k = 0; k < GATES; k++) far = max(far, gates[k].x);
                    newGate(g, far + SPACING);
                }
                if (hitGate(g)) state = 2;
            }
            if (y < 28 || y > SH - 6) state = 2;
            if (state == 2) tick = 0;
        } else {
            vy = min(vy + 0.4f, 7.0f);
            y = min(y + vy, (float)SH - 6);
            if (tick > 30) {
                present();
                if (!gameOverMenu("CRASHED!", score, "comet", ACCENT)) return;
                reset();
                continue;
            }
        }
        present();
        frameWait(30);
    }
}
} // namespace g_comet

// ============================================================================
// 3) PRISM BREAK - paddle and ball
// ============================================================================
namespace g_prism {
const uint16_t ACCENT = 0x05DF;
const int BCOLS = 12, BROWS = 8, BW = 20, BH = 10, TOP = 40;
const int PADY = 224, PADH = 6, BALL_R = 3;
const char *const LEVELS[3][BROWS] = {
    {"............", "111111111111", "222222222222", "333333333333", "444444444444", "555555555555",
     "............", "............"},
    {".....11.....", "....2222....", "...333333...", "..44XXXX44..", "...555555...", "....1111....",
     ".....22.....", "............"},
    {"X.X.X..X.X.X", "1X1X1X1X1X1X", "222222222222", "3.3.3.3.3.3.", ".4.4.4.4.4.4", "555555555555",
     "XX........XX", "............"},
};
uint8_t bricks[BROWS][BCOLS]; // 0 none, 1..5 colour, 6 = tough (2 hits), 7 = tough cracked
float bx, by, vx, vy, padX;
int padW = 44;
long score;
int lives, level, left;
bool stuck;
long best;

uint16_t brickColor(int v) {
    static const uint16_t pal[8] = {0, 0xF8C9, 0xFC40, 0xFFA0, 0x47E8, 0x2C9F, 0xC618, 0x9CD3};
    return pal[v & 7];
}
void loadLevel() {
    left = 0;
    const char *const *L = LEVELS[(level - 1) % 3];
    for (int r = 0; r < BROWS; r++)
        for (int c = 0; c < BCOLS; c++) {
            char ch = L[r][c];
            bricks[r][c] = ch == 'X' ? 6 : (ch >= '1' && ch <= '5') ? ch - '0' : 0;
            if (bricks[r][c]) left++;
        }
    padX = SW / 2 - padW / 2;
    stuck = true;
}
void reset() {
    score = 0;
    lives = 3;
    level = 1;
    loadLevel();
}
float ballSpeed() { return min(4.6f, 2.8f + (level - 1) * 0.35f + score * 0.0008f); }
// Returns true if the ball box touches a brick (and breaks/cracks it).
bool hitBrickAt(float x, float y) {
    int c0 = (int)((x - BALL_R) / BW), c1 = (int)((x + BALL_R) / BW);
    int r0 = (int)floorf((y - BALL_R - TOP) / BH), r1 = (int)floorf((y + BALL_R - TOP) / BH);
    for (int r = r0; r <= r1; r++)
        for (int c = c0; c <= c1; c++) {
            if (r < 0 || r >= BROWS || c < 0 || c >= BCOLS || !bricks[r][c]) continue;
            if (bricks[r][c] == 6) {
                bricks[r][c] = 7;
                score += 5;
            } else {
                score += bricks[r][c] == 7 ? 20 : 10;
                bricks[r][c] = 0;
                left--;
            }
            return true;
        }
    return false;
}
void draw() {
    background();
    // soft diagonal light bands
    for (int i = 0; i < 3; i++) {
        uint16_t c = C(30 + i * 6, 28, 80 + i * 8);
        for (int y = g_y0; y < g_y0 + STRIP; y++) fillR(i * 90 - y / 2 + 40, y, 26, 1, c);
    }
    for (int r = 0; r < BROWS; r++) {
        int y = TOP + r * BH;
        if (!rowsHit(y, BH)) continue;
        for (int c = 0; c < BCOLS; c++) {
            int v = bricks[r][c];
            if (!v) continue;
            int x = c * BW;
            uint16_t col = brickColor(v);
            roundF(x + 1, y + 1, BW - 2, BH - 2, 3, col);
            fillR(x + 3, y + 2, BW - 6, 2, shadeC(col, 1.45f));
            fillR(x + 3, y + BH - 3, BW - 6, 1, shadeC(col, 0.6f));
            if (v == 7) {
                fillR(x + 8, y + 2, 1, 3, COL_INK);
                fillR(x + 9, y + 4, 1, 3, COL_INK);
                fillR(x + 10, y + 6, 1, 2, COL_INK);
            }
        }
    }
    int p = (int)padX;
    roundF(p, PADY, padW, PADH, 3, C(255, 255, 255));
    roundF(p + 2, PADY + 2, padW - 4, PADH - 3, 2, C(80, 200, 255));
    circleF((int)bx, (int)by, BALL_R + 1, C(255, 120, 200));
    circleF((int)bx, (int)by, BALL_R - 1, COL_WHITE);
    topBar("PRISM BREAK", ACCENT);
    textN(score, SW - 10, 6, 2, COL_WHITE, 2);
    for (int i = 0; i < lives; i++) circleF(SW - 76 + i * 10, 11, 3, C(255, 120, 200));
    if (stuck && !g_ov.on) textS("OK TO LAUNCH", SW / 2, 196, 2, COL_WHITE, 1);
    drawOverlay();
}
void play() {
    setGradient(C(20, 16, 60), C(10, 30, 70));
    g_draw = draw;
    best = loadBest("prism");
    reset();
    while (true) {
        readPad();
        if (PRESSED(back)) {
            if (pauseMenu(ACCENT)) return;
        }
        float ps = 4.5f;
        if (g_held.l) padX -= ps;
        if (g_held.r) padX += ps;
        padX = constrain(padX, 0.0f, (float)(SW - padW));
        if (stuck) {
            bx = padX + padW / 2;
            by = PADY - BALL_R - 1;
            if (PRESSED(ok) || PRESSED(u)) {
                stuck = false;
                float s = ballSpeed();
                vx = s * 0.45f * (random(2) ? 1 : -1);
                vy = -s * 0.89f;
            }
        } else {
            // move in 2 half-steps so a fast ball can't skip through a brick
            for (int step = 0; step < 2; step++) {
                bx += vx / 2;
                if (bx < BALL_R) {
                    bx = BALL_R;
                    vx = fabsf(vx);
                } else if (bx > SW - BALL_R) {
                    bx = SW - BALL_R;
                    vx = -fabsf(vx);
                } else if (hitBrickAt(bx, by)) {
                    bx -= vx / 2;
                    vx = -vx;
                }
                by += vy / 2;
                if (by < 22 + BALL_R) {
                    by = 22 + BALL_R;
                    vy = fabsf(vy);
                } else if (hitBrickAt(bx, by)) {
                    by -= vy / 2;
                    vy = -vy;
                }
            }
            // paddle: bounce angle depends on where it hits
            if (vy > 0 && by + BALL_R >= PADY && by + BALL_R <= PADY + PADH + 4 && bx >= padX - BALL_R && bx <= padX + padW + BALL_R) {
                float hit = (bx - (padX + padW / 2)) / (padW / 2); // -1..1
                hit = constrain(hit, -1.0f, 1.0f);
                float ang = hit * 1.05f; // radians from vertical
                float s = ballSpeed();
                vx = s * sinf(ang);
                vy = -s * cosf(ang);
                by = PADY - BALL_R - 1;
            }
            if (by > SH + 6) {
                lives--;
                if (lives <= 0) {
                    present();
                    if (!gameOverMenu("GAME OVER", score, "prism", ACCENT)) return;
                    reset();
                    continue;
                }
                stuck = true;
            }
            if (left <= 0) {
                level++;
                char l1[28];
                snprintf(l1, sizeof(l1), "LEVEL %d", level);
                showOverlay("CLEARED!", l1, "", "OK TO GO", ACCENT);
                present();
                waitRelease();
                while (true) {
                    readPad();
                    if (PRESSED(ok) || PRESSED(back)) break;
                    delay(15);
                }
                g_ov.on = false;
                waitRelease();
                loadLevel();
                g_nextFrame = millis();
            }
        }
        present();
        frameWait(30);
    }
}
} // namespace g_prism

// ============================================================================
// 4) ORB QUEST - bouncy red orb platformer
// ============================================================================
namespace g_orb {
const uint16_t ACCENT = 0xF9A6;
const int ORB_ROWS = 18, ORB_COLS = 72, TILE = 12, OY = 24, R = 5;
// Map legend: # ground  B brick  ^ spikes  o gem  S spring  F portal
//             e enemy (start)  P player start  . empty
// Level 1: MEADOW
const char *const ORB_L1[ORB_ROWS] = {
    "........................................................................",
    "........................................................................",
    "........................................................................",
    "........................................................................",
    "........................................................................",
    ".................................................o.o.o..................",
    "................................................BBBBBB..................",
    "........................................................................",
    "........................................................................",
    "........................................................................",
    "................o.o............oooo.....................................",
    "...........................oo..BBBB..........................ooo........",
    ".....o.o.o.....######...................................................",
    "..P............######..^............e...^^....S...........e.........F...",
    "###########################..###########################################",
    "###########################..###########################################",
    "###########################..###########################################",
    "###########################..###########################################",
};
// Level 2: CRYSTAL CAVES
const char *const ORB_L2[ORB_ROWS] = {
    "########################################################################",
    "........................................................................",
    "........................................................................",
    "........................................................................",
    ".............................................o.o.o......................",
    "............................................BBBBBBB.....................",
    "........................................................................",
    "........................................................................",
    "...............................o.o.o.o..................................",
    "..............................BB.BBBBB......................oo..........",
    ".......o............oo.....o..............................BBBBBB........",
    "......BBB..........####....BB...........................................",
    "..........B........####.................................................",
    "..P............e...####.^..........e..^...S.^^^^^^^....e....^^......F...",
    "#########...##############......########################################",
    "#########...##############......########################################",
    "#########...##############......########################################",
    "#########...##############......########################################",
};
// Level 3: SKY STEPS
const char *const ORB_L3[ORB_ROWS] = {
    "........................................................................",
    "........................................................................",
    "........................................................................",
    ".................................oooo...................................",
    "................................BBBBBB..................................",
    "........................................................................",
    "........................................................................",
    "........................................................................",
    "......................................................oo................",
    ".....................o.........................o....BBBBBB..............",
    "....................BBB.......................BBB.......................",
    "................o........................o....................o.........",
    "..........o....###.........e..S....^^...####.........e..^....###.....F..",
    "..P......###...###.......######...####..####.......########..###..######",
    "######...###...###.......######...####..####.......########..###..######",
    "######...###...###.......######...####..####.......########..###..######",
    "######...###...###.......######...####..####.......########..###..######",
    "######...###...###.......######...####..####.......########..###..######",
};
const char *const *const LEVELS[3] = {ORB_L1, ORB_L2, ORB_L3};
const char *const NAMES[3] = {"MEADOW", "CAVES", "SKY STEPS"};
const uint16_t SKY_TOP[3] = {0xFB2F, 0x2006, 0x3B5F};
const uint16_t SKY_BOT[3] = {0xFE6C, 0x4010, 0xBEDF};
const uint16_t HILL[3] = {0xB16F, 0x3009, 0x5C1D};
const uint16_t DIRT[3] = {0x8A49, 0x4229, 0x7B0F};
const uint16_t GRASS[3] = {0x5F0A, 0x05DD, 0xFFFF};

char map[ORB_ROWS][ORB_COLS];
struct Enemy {
    float x, y, vx;
    bool alive;
};
Enemy en[8];
int nEn;
float x, y, vx, vy, camX;
int startX, startY;
int gems, lives, level, coyote, jumpBuf;
bool canCut; // true while a player jump can still be shortened
long score;
uint32_t tick;
int state; // 0 play, 1 dying, 2 level done
int deathTick;
long best;
int16_t hillH[SW];

inline char at(int tx, int ty) {
    if (tx < 0 || tx >= ORB_COLS) return '#';
    if (ty < 0) return '.';
    if (ty >= ORB_ROWS) return '.';
    return map[ty][tx];
}
inline bool solid(char c) { return c == '#' || c == 'B'; }

void loadLevel() {
    const char *const *L = LEVELS[level];
    nEn = 0;
    for (int r = 0; r < ORB_ROWS; r++)
        for (int c = 0; c < ORB_COLS; c++) {
            char ch = L[r][c];
            if (ch == 'P') {
                startX = c * TILE + TILE / 2;
                startY = r * TILE + TILE - R - 1;
                ch = '.';
            } else if (ch == 'e') {
                if (nEn < 8) en[nEn++] = {(float)(c * TILE + TILE / 2), (float)(r * TILE + TILE - R - 1), -0.6f, true};
                ch = '.';
            }
            map[r][c] = ch;
        }
    setGradient(SKY_TOP[level], SKY_BOT[level]);
}
void respawn() {
    x = startX;
    y = startY;
    vx = vy = 0;
    camX = 0;
    state = 0;
    coyote = jumpBuf = 0;
    canCut = false;
}
void reset() {
    score = 0;
    gems = 0;
    lives = 3;
    level = 0;
    loadLevel();
    respawn();
}
// Does the orb's box overlap a solid tile?
bool boxSolid(float cx, float cy) {
    int x0 = (int)floorf((cx - R) / TILE), x1 = (int)floorf((cx + R - 0.01f) / TILE);
    int y0 = (int)floorf((cy - R) / TILE), y1 = (int)floorf((cy + R - 0.01f) / TILE);
    for (int ty = y0; ty <= y1; ty++)
        for (int tx = x0; tx <= x1; tx++)
            if (solid(at(tx, ty))) return true;
    return false;
}
void die() {
    if (state != 0) return;
    state = 1;
    deathTick = 0;
    vy = -4;
}
void physics() {
    // horizontal: accelerate / friction
    float acc = 0.28f, maxv = 2.3f;
    if (g_held.l) vx = max(vx - acc, -maxv);
    else if (g_held.r) vx = min(vx + acc, maxv);
    else vx *= 0.82f;
    if (fabsf(vx) < 0.05f) vx = 0;

    x += vx;
    if (boxSolid(x, y)) {
        if (vx > 0) x = floorf((x + R) / TILE) * TILE - R - 0.01f;
        else if (vx < 0) x = floorf((x - R) / TILE) * TILE + TILE + R;
        vx = 0;
    }
    if (x < R) x = R;

    if (PRESSED(u) || PRESSED(ok)) jumpBuf = 6;
    else if (jumpBuf > 0) jumpBuf--;

    vy = min(vy + 0.30f, 7.0f);
    float oldVy = vy;
    y += vy;
    bool grounded = false;
    if (boxSolid(x, y)) {
        if (vy > 0) {
            y = floorf((y + R) / TILE) * TILE - R - 0.01f;
            grounded = true;
            // a little bounce when landing hard: it's a ball after all
            vy = oldVy > 3.2f ? -oldVy * 0.32f : 0;
        } else {
            y = floorf((y - R) / TILE) * TILE + TILE + R;
            vy = 0;
        }
    }
    if (grounded) coyote = 6;
    else if (coyote > 0) coyote--;
    if (jumpBuf && coyote) {
        vy = -5.5f;
        jumpBuf = 0;
        coyote = 0;
        canCut = true;
    }
    // variable jump height: let go early for a short hop
    if (vy >= 0) canCut = false;
    if (canCut && !g_held.u && !g_held.ok && vy < -2.5f) vy += 0.35f;

    // tiles the orb touches
    int x0 = (int)floorf((x - R) / TILE), x1 = (int)floorf((x + R) / TILE);
    int y0 = (int)floorf((y - R) / TILE), y1 = (int)floorf((y + R) / TILE);
    for (int ty = y0; ty <= y1; ty++)
        for (int tx = x0; tx <= x1; tx++) {
            char c = at(tx, ty);
            if (c == 'o') {
                map[ty][tx] = '.';
                gems++;
                score += 10;
            } else if (c == 'S' && vy >= 0 && y + R > ty * TILE + 6) {
                vy = -8.6f;
                coyote = 0;
                canCut = false;
            } else if (c == '^') {
                // only the pointy part hurts
                if (y + R > ty * TILE + 5 && x + R > tx * TILE + 2 && x - R < tx * TILE + TILE - 2) die();
            } else if (c == 'F') {
                state = 2;
                deathTick = 0;
            }
        }
    if (y > ORB_ROWS * TILE + 20) die();

    // enemies
    for (int i = 0; i < nEn; i++) {
        Enemy &e = en[i];
        if (!e.alive) continue;
        float nx = e.x + e.vx;
        int ahead = (int)floorf((nx + (e.vx > 0 ? R : -R)) / TILE);
        int row = (int)floorf(e.y / TILE);
        if (solid(at(ahead, row)) || !solid(at(ahead, row + 1)) || at(ahead, row) == '^') e.vx = -e.vx;
        else e.x = nx;
        float dx = x - e.x, dy = y - e.y;
        if (dx * dx + dy * dy < (2 * R) * (2 * R)) {
            if (vy > 0.5f && y < e.y - 2) { // stomp
                e.alive = false;
                vy = -4.5f;
                score += 50;
            } else die();
        }
    }
    float target = x - 100;
    camX += (target - camX) * 0.2f;
    camX = constrain(camX, 0.0f, (float)(ORB_COLS * TILE - SW));
}
void drawTile(char c, int sx, int sy, int tx, int ty) {
    switch (c) {
        case '#': {
            uint16_t d = DIRT[level];
            fillR(sx, sy, TILE, TILE, d);
            if (((tx * 7 + ty * 3) % 5) == 0) fillR(sx + 3, sy + 6, 2, 2, shadeC(d, 0.7f));
            if (((tx * 5 + ty * 11) % 7) == 0) fillR(sx + 8, sy + 3, 2, 2, shadeC(d, 1.25f));
            if (!solid(at(tx, ty - 1))) {
                fillR(sx, sy, TILE, 4, GRASS[level]);
                fillR(sx, sy + 4, TILE, 1, shadeC(GRASS[level], 0.6f));
                if (tx & 1) fillR(sx + 3, sy - 2, 2, 2, GRASS[level]);
            }
            break;
        }
        case 'B': {
            uint16_t b = C(235, 140, 60), m = C(150, 70, 30);
            fillR(sx, sy, TILE, TILE, b);
            fillR(sx, sy + 5, TILE, 1, m);
            fillR(sx, sy + 11, TILE, 1, m);
            fillR(sx + ((ty & 1) ? 3 : 8), sy, 1, 5, m);
            fillR(sx + ((ty & 1) ? 8 : 3), sy + 6, 1, 5, m);
            fillR(sx, sy, TILE, 1, shadeC(b, 1.4f));
            break;
        }
        case '^':
            spikeF(sx, sy + 4, 6, 8, C(220, 225, 240));
            spikeF(sx + 6, sy + 4, 6, 8, C(220, 225, 240));
            spikeF(sx + 1, sy + 7, 2, 5, C(140, 145, 170));
            spikeF(sx + 7, sy + 7, 2, 5, C(140, 145, 170));
            break;
        case 'o': {
            int bob = ((tick / 6 + tx) & 3) == 0 ? 1 : 0;
            diamondF(sx + 6, sy + 6 - bob, 5, C(30, 200, 255));
            diamondF(sx + 5, sy + 5 - bob, 2, C(200, 250, 255));
            break;
        }
        case 'S':
            fillR(sx + 1, sy + 9, 10, 3, C(90, 90, 110));
            fillR(sx + 3, sy + 5, 6, 4, C(200, 200, 215));
            fillR(sx + 3, sy + 7, 6, 1, C(120, 120, 140));
            roundF(sx, sy + 2, 12, 4, 2, C(255, 70, 90));
            break;
        case 'F': {
            int cx = sx + 6, cy = sy + 2;
            static const uint16_t ring[4] = {0xF81F, 0x07FF, 0xFFE0, 0x781F};
            for (int i = 0; i < 4; i++) circleF(cx, cy, 11 - i * 3, ring[(i + tick / 4) & 3]);
            circleF(cx, cy, 2, COL_WHITE);
            break;
        }
    }
}
void draw() {
    background();
    // far hills (parallax)
    for (int sxx = 0; sxx < SW; sxx++) {
        int top = hillH[sxx];
        if (top < g_y0 + STRIP) fillR(sxx, max(top, g_y0), 1, g_y0 + STRIP - max(top, g_y0), HILL[level]);
    }
    int cam = (int)camX;
    int c0 = cam / TILE, c1 = (cam + SW) / TILE;
    int r0 = max(0, (g_y0 - OY) / TILE - 1), r1 = min(ORB_ROWS - 1, (g_y0 + STRIP - OY) / TILE + 1);
    for (int ty = r0; ty <= r1; ty++)
        for (int tx = c0; tx <= c1 && tx < ORB_COLS; tx++) {
            char c = map[ty][tx];
            if (c != '.') drawTile(c, tx * TILE - cam, OY + ty * TILE, tx, ty);
        }
    // enemies: purple spiky rollers with eyes
    for (int i = 0; i < nEn; i++) {
        const Enemy &e = en[i];
        if (!e.alive) continue;
        int ex = (int)e.x - cam, ey = (int)e.y + OY;
        if (ex < -10 || ex > SW + 10) continue;
        int k = (tick / 4) & 1;
        fillR(ex - 7, ey - 1 + k, 14, 2, C(110, 40, 160));
        fillR(ex - 1 + k, ey - 7, 2, 14, C(110, 40, 160));
        circleF(ex, ey, R, C(160, 70, 210));
        fillR(ex - 3 + (e.vx > 0 ? 1 : -1), ey - 2, 2, 3, COL_WHITE);
        fillR(ex + 1 + (e.vx > 0 ? 1 : -1), ey - 2, 2, 3, COL_WHITE);
    }
    // the orb
    if (!(state == 1 && (tick & 2))) {
        int ox = (int)x - cam, oy = (int)y + OY;
        circleF(ox + 1, oy + 2, R, shadeC(C(200, 20, 40), 0.5f));
        circleF(ox, oy, R, C(235, 30, 50));
        circleF(ox - 1, oy - 1, R - 2, C(255, 80, 90));
        fillR(ox - 3, oy - 3, 2, 2, COL_WHITE);
    }
    // HUD
    if (rowsHit(0, OY)) {
        topBar(NAMES[level], ACCENT);
        diamondF(SW - 86, 11, 5, C(30, 200, 255));
        textN(gems, SW - 76, 6, 2, COL_WHITE);
        for (int i = 0; i < lives; i++) circleF(SW - 34 + i * 11, 11, 4, C(255, 70, 80));
    }
    drawOverlay();
}
void computeHills() {
    float off = camX * 0.3f;
    for (int i = 0; i < SW; i++) {
        float h = 150 + sinf((i + off) * 0.025f) * 18 + sinf((i + off) * 0.061f) * 8;
        hillH[i] = (int16_t)h;
    }
}
void play() {
    g_draw = draw;
    best = loadBest("orb");
    reset();
    while (true) {
        readPad();
        if (PRESSED(back)) {
            if (pauseMenu(ACCENT)) return;
        }
        tick++;
        if (state == 0) physics();
        else if (state == 1) {
            deathTick++;
            vy = min(vy + 0.3f, 6.0f);
            y += vy;
            if (deathTick > 45) {
                lives--;
                if (lives <= 0) {
                    present();
                    if (!gameOverMenu("GAME OVER", score, "orb", ACCENT)) return;
                    reset();
                    continue;
                }
                respawn();
            }
        } else if (state == 2) {
            score += 100;
            if (level + 1 >= 3) {
                score += lives * 200;
                present();
                if (!gameOverMenu("YOU WIN!", score, "orb", ACCENT)) return;
                reset();
                continue;
            }
            level++;
            char l1[28];
            snprintf(l1, sizeof(l1), "NEXT: %s", NAMES[level]);
            showOverlay("PORTAL!", l1, "", "OK TO GO", ACCENT);
            present();
            waitRelease();
            while (true) {
                readPad();
                if (PRESSED(ok) || PRESSED(back)) break;
                delay(15);
            }
            g_ov.on = false;
            waitRelease();
            loadLevel();
            respawn();
            g_nextFrame = millis();
        }
        computeHills();
        present();
        frameWait(30);
    }
}
} // namespace g_orb

// ============================================================================
// 5) NEON WORM - snake that wraps around the edges
// ============================================================================
namespace g_worm {
const uint16_t ACCENT = 0xF972;
const int CELL = 12, COLS = 20, ROWS = 18, OY = 24, MAXLEN = COLS * ROWS;
uint8_t sx[MAXLEN], sy[MAXLEN]; // ring buffer, head at index head
int head, len, dir, nextDir[2], nQ;
int foodX, foodY, starX, starY;
uint32_t starUntil, lastStep, stepMs;
long score;
bool dead;
uint32_t tick;
long best;

bool onSnake(int x, int y) {
    for (int i = 0; i < len; i++) {
        int k = (head - i + MAXLEN) % MAXLEN;
        if (sx[k] == x && sy[k] == y) return true;
    }
    return false;
}
void placeFood(int &fx, int &fy) {
    do {
        fx = random(COLS);
        fy = random(ROWS);
    } while (onSnake(fx, fy) || (fx == foodX && fy == foodY && &fx != &foodX));
}
void reset() {
    head = 3;
    len = 4;
    for (int i = 0; i < 4; i++) {
        sx[i] = 4 + i;
        sy[i] = ROWS / 2;
    }
    dir = 1; // 0 up 1 right 2 down 3 left
    nQ = 0;
    score = 0;
    dead = false;
    stepMs = 150;
    starUntil = 0;
    starX = starY = -1;
    foodX = foodY = -1;
    placeFood(foodX, foodY);
    lastStep = millis();
}
void queueDir(int d) {
    int last = nQ ? nextDir[nQ - 1] : dir;
    if (d == last || ((d + 2) & 3) == last || nQ >= 2) return;
    nextDir[nQ++] = d;
}
void step() {
    if (nQ) {
        dir = nextDir[0];
        nextDir[0] = nextDir[1];
        nQ--;
    }
    static const int DX[4] = {0, 1, 0, -1}, DY[4] = {-1, 0, 1, 0};
    int nx = (sx[head] + DX[dir] + COLS) % COLS;
    int ny = (sy[head] + DY[dir] + ROWS) % ROWS;
    int grow = 0;
    if (nx == foodX && ny == foodY) {
        grow = 1;
        score += 10;
        stepMs = max((uint32_t)70, stepMs - 3);
    }
    bool starNow = starX >= 0 && millis() < starUntil;
    if (starNow && nx == starX && ny == starY) {
        grow = 1;
        score += 50;
        starX = starY = -1;
    }
    // moving into the current tail cell is fine unless we're growing
    int tailK = (head - len + 1 + MAXLEN) % MAXLEN;
    for (int i = 0; i < len; i++) {
        int k = (head - i + MAXLEN) % MAXLEN;
        if (k == tailK && !grow) continue;
        if (sx[k] == nx && sy[k] == ny) {
            dead = true;
            return;
        }
    }
    head = (head + 1) % MAXLEN;
    sx[head] = nx;
    sy[head] = ny;
    if (grow) {
        len = min(len + 1, MAXLEN - 1);
        if (nx == foodX && ny == foodY) {
            placeFood(foodX, foodY);
            if (starX < 0 && random(100) < 30) {
                placeFood(starX, starY);
                starUntil = millis() + 6000;
            }
        }
    }
    if (starX >= 0 && millis() >= starUntil) starX = starY = -1;
}
void draw() {
    // checker floor
    for (int y = g_y0; y < g_y0 + STRIP; y++) {
        int ry = y - OY;
        uint16_t *p = g_buf + (y - g_y0) * SW;
        for (int x = 0; x < SW; x++) {
            bool alt = ry >= 0 && (((x / CELL) + (ry / CELL)) & 1);
            *p++ = alt ? C(22, 18, 48) : C(16, 13, 38);
        }
    }
    int pulse = (tick / 4) & 1;
    if (foodX >= 0) {
        int fx = foodX * CELL + CELL / 2, fy = OY + foodY * CELL + CELL / 2;
        circleF(fx, fy, 5 + pulse, C(40, 120, 40));
        circleF(fx, fy, 4, C(120, 255, 90));
        pix(fx - 1, fy - 2, COL_WHITE);
    }
    if (starX >= 0) {
        int fx = starX * CELL + CELL / 2, fy = OY + starY * CELL + CELL / 2;
        bool blink = (starUntil - millis() < 1500) && ((tick / 3) & 1);
        if (!blink) {
            diamondF(fx, fy, 6, C(255, 200, 40));
            diamondF(fx, fy, 3, C(255, 250, 180));
        }
    }
    for (int i = len - 1; i >= 0; i--) {
        int k = (head - i + MAXLEN) % MAXLEN;
        float t = len > 1 ? (float)i / (len - 1) : 0;
        uint16_t c = mixC(C(255, 60, 160), C(110, 80, 255), t);
        int px = sx[k] * CELL, py = OY + sy[k] * CELL;
        if (i == 0) {
            roundF(px, py, CELL, CELL, 4, c);
            // eyes look where we're going
            static const int EX[4][4] = {{3, 3, 7, 3}, {7, 3, 7, 7}, {3, 7, 7, 7}, {3, 3, 3, 7}};
            fillR(px + EX[dir][0], py + EX[dir][1], 2, 2, COL_WHITE);
            fillR(px + EX[dir][2], py + EX[dir][3], 2, 2, COL_WHITE);
        } else {
            roundF(px + 1, py + 1, CELL - 2, CELL - 2, 3, c);
            fillR(px + 3, py + 3, 3, 2, shadeC(c, 1.4f));
        }
    }
    topBar("NEON WORM", ACCENT);
    textN(score, SW - 10, 6, 2, COL_WHITE, 2);
    drawOverlay();
}
void play() {
    g_draw = draw;
    best = loadBest("worm");
    reset();
    while (true) {
        readPad();
        if (PRESSED(back)) {
            if (pauseMenu(ACCENT)) return;
            lastStep = millis();
        }
        if (PRESSED(u)) queueDir(0);
        if (PRESSED(r)) queueDir(1);
        if (PRESSED(d)) queueDir(2);
        if (PRESSED(l)) queueDir(3);
        if (PRESSED(ok)) {
            if (pauseMenu(ACCENT)) return;
            lastStep = millis();
        }
        tick++;
        if (millis() - lastStep >= stepMs) {
            lastStep = millis();
            step();
        }
        if (dead) {
            for (int i = 0; i < 12; i++) {
                tick++;
                present();
                delay(40);
            }
            if (!gameOverMenu("OUCH!", score, "worm", ACCENT)) return;
            reset();
            continue;
        }
        present();
        frameWait(25);
    }
}
} // namespace g_worm

// Runs one game with the shared strip buffer.
void runGame(void (*fn)()) {
    g_buf = (uint16_t *)malloc(SW * STRIP * sizeof(uint16_t));
    if (!g_buf) {
        displayError("Not enough memory", true);
        return;
    }
    randomSeed(esp_random());
    g_ov.on = false;
    waitRelease();
    g_nextFrame = millis();
    fn();
    free(g_buf);
    g_buf = nullptr;
    waitRelease();
    tft.fillScreen(bruceConfig.bgColor);
}

} // namespace

// ============================================================================
// Menu
// ============================================================================
void GamesMenu::optionsMenu() {
    int idx = 0;
    while (true) {
        bool played = false;
        options = {
            {"Crystal Stack", [&]() { runGame(g_stack::play); played = true; }},
            {"Comet Dash", [&]() { runGame(g_comet::play); played = true; }},
            {"Prism Break", [&]() { runGame(g_prism::play); played = true; }},
            {"Orb Quest", [&]() { runGame(g_orb::play); played = true; }},
            {"Neon Worm", [&]() { runGame(g_worm::play); played = true; }},
        };
        addOptionToMainMenu();
        idx = loopOptions(options, MENU_TYPE_SUBMENU, "Games", idx);
        if (!played || returnToMenu) break;
    }
}

// Gamepad icon
void GamesMenu::drawIcon(float scale) {
    clearIconArea();
    int w = scale * 74, h = scale * 40;
    int x = iconCenterX - w / 2, y = iconCenterY - h / 2;
    uint16_t fg = bruceConfig.priColor, bg = bruceConfig.bgColor;
    tft.fillRoundRect(x, y, w, h, h / 2, fg);
    // d-pad
    int u = max(2, (int)(scale * 6));
    int dx = x + h / 2, dy = iconCenterY;
    tft.fillRect(dx - u * 3 / 2, dy - u / 2, u * 3, u, bg);
    tft.fillRect(dx - u / 2, dy - u * 3 / 2, u, u * 3, bg);
    // buttons
    int bx = x + w - h / 2;
    int r = max(2, (int)(scale * 4));
    tft.fillCircle(bx - u, dy + u / 2, r, bg);
    tft.fillCircle(bx + u, dy - u / 2, r, bg);
}
