#include "phone_ui.h"
#include "core/display.h"
#include <WiFi.h>
#include <globals.h>
#include <math.h>

// ============================================================================
// Colour helpers
// ============================================================================
static inline uint16_t rgb(int r, int g, int b) {
    r = constrain(r, 0, 255);
    g = constrain(g, 0, 255);
    b = constrain(b, 0, 255);
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
static inline void split(uint16_t c, int &r, int &g, int &b) {
    r = ((c >> 11) & 0x1F) * 255 / 31;
    g = ((c >> 5) & 0x3F) * 255 / 63;
    b = (c & 0x1F) * 255 / 31;
}
static uint16_t shade(uint16_t c, float k) { // k<1 darker, k>1 lighter
    int r, g, b;
    split(c, r, g, b);
    if (k <= 1) return rgb(r * k, g * k, b * k);
    float t = k - 1;
    return rgb(r + (255 - r) * t, g + (255 - g) * t, b + (255 - b) * t);
}

// ============================================================================
// Wallpaper: deep indigo->ocean gradient with soft coloured glows
// ============================================================================
struct Glow {
    float x, y, r;
    float cr, cg, cb;
    float k;
};
static const Glow GLOWS[] = {
    {10, 30, 150, 255, 70, 140, 0.75f},   // pink, top-left
    {235, 10, 110, 255, 165, 60, 0.65f},  // orange, top-right
    {210, 235, 160, 0, 210, 225, 0.70f},  // cyan, bottom-right
    {40, 230, 120, 140, 90, 255, 0.60f},  // violet, bottom-left
};

uint16_t phoneWallpaperAt(int x, int y) {
    float t = (float)y / 240.0f;
    float r = 30 + (10 - 30) * t;
    float g = 18 + (40 - 18) * t;
    float b = 80 + (95 - 80) * t;
    for (const Glow &gl : GLOWS) {
        float dx = x - gl.x, dy = y - gl.y;
        float f = 1.0f - (dx * dx + dy * dy) / (gl.r * gl.r);
        if (f <= 0) continue;
        f = f * f * gl.k;
        r += (gl.cr - r) * f;
        g += (gl.cg - g) * f;
        b += (gl.cb - b) * f;
    }
    return rgb((int)r, (int)g, (int)b);
}

void phoneDrawWallpaper(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (x + w > tftWidth) w = tftWidth - x;
    if (y + h > tftHeight) h = tftHeight - y;
    if (w <= 0 || h <= 0) return;
    static uint16_t row[320];
    bool swap = tft.getSwapBytes();
    tft.setSwapBytes(true);
    for (int yy = y; yy < y + h; yy++) {
        for (int xx = 0; xx < w; xx++) row[xx] = phoneWallpaperAt(x + xx, yy);
        tft.pushImage(x, yy, w, 1, row);
    }
    tft.setSwapBytes(swap);
}

void phoneShadowText(const String &s, int x, int y, uint8_t size, uint16_t color, uint8_t datum) {
    tft.setTextSize(size);
    tft.setTextDatum(datum);
    tft.setTextColor(rgb(10, 10, 25));
    tft.drawString(s, x + 1, y + 1, 1);
    tft.setTextColor(color);
    tft.drawString(s, x, y, 1);
}

// ============================================================================
// Status bar
// ============================================================================
void phoneDrawStatusBar() {
    phoneDrawWallpaper(0, 0, tftWidth, PHONE_STATUS_H);

    // time (left)
    String t = "--:--";
#if !defined(HAS_RTC)
    if (clock_set) t = rtc.getTime("%H:%M");
#else
    if (clock_set) t = String(timeStr).substring(0, 5);
#endif
    phoneShadowText(t, 10, PHONE_STATUS_H / 2, 1, TFT_WHITE, ML_DATUM);

    // right side: notification badge, then WiFi bars
    int x = tftWidth - 10;
    bool wifi = WiFi.status() == WL_CONNECTED;
    for (int i = 3; i >= 0; i--) { // 4 bars, tallest on the right
        int h = 3 + i * 2;
        uint16_t c = wifi ? TFT_WHITE : rgb(120, 120, 150);
        tft.fillRoundRect(x - 3, PHONE_STATUS_H / 2 + 4 - h, 3, h, 1, c);
        x -= 5;
    }
    x -= 6;
    int unread = phoneUnreadCount();
    if (unread > 0) {
        String n = unread > 9 ? "9+" : String(unread);
        int w = max(12, (int)n.length() * 6 + 6);
        tft.fillRoundRect(x - w, PHONE_STATUS_H / 2 - 6, w, 12, 6, rgb(255, 59, 48));
        tft.setTextSize(1);
        tft.setTextDatum(MC_DATUM);
        tft.setTextColor(TFT_WHITE);
        tft.drawString(n, x - w / 2, PHONE_STATUS_H / 2 + 1, 1);
    }
}

// ============================================================================
// App tiles
// ============================================================================
uint16_t phoneAppColor(const String &name, int index) {
    if (name == "WiFi") return rgb(10, 132, 255);     // blue
    if (name == "BLE") return rgb(88, 86, 214);       // indigo
    if (name == "IR") return rgb(255, 69, 58);        // red
    if (name == "Files") return rgb(255, 159, 10);    // orange
    if (name == "Music") return rgb(255, 55, 95);     // pink
    if (name == "Spotify") return rgb(30, 215, 96);   // spotify green
    if (name == "AI Chat") return rgb(120, 90, 250);  // gemini violet
    if (name == "Clock") return rgb(40, 40, 48);      // graphite
    if (name == "Others") return rgb(0, 190, 190);    // teal
    if (name == "Config") return rgb(142, 142, 147);  // grey
    static const uint16_t fallback[] = {0xFD20, 0x07FF, 0xF81F, 0x87E0, 0xFBE0, 0x5D1F};
    return fallback[index % 6];
}

void phoneDrawAppTile(int x, int y, int s, uint16_t color) {
    int r = s / 4;
    // soft shadow under the tile
    uint16_t sh = shade(phoneWallpaperAt(x + s / 2, y + s), 0.45f);
    tft.fillRoundRect(x + 1, y + 3, s, s, r, sh);
    // the tile itself (flat colour: the menu icon is drawn on top of it)
    tft.fillRoundRect(x, y, s, s, r, color);
    // thin light line along the top edge for a bit of depth
    tft.drawFastHLine(x + r, y + 1, s - 2 * r, shade(color, 1.35f));
}

// ============================================================================
// Notifications
// ============================================================================
static std::vector<PhoneNotif> g_notifs;
static bool g_newFlag = false;

void phoneNotify(const String &app, const String &title, const String &text) {
    g_notifs.insert(g_notifs.begin(), PhoneNotif{app, title, text, millis(), false});
    if (g_notifs.size() > 20) g_notifs.pop_back();
    g_newFlag = true;
}
int phoneUnreadCount() {
    int n = 0;
    for (auto &x : g_notifs)
        if (!x.read) n++;
    return n;
}
std::vector<PhoneNotif> &phoneNotifs() { return g_notifs; }
void phoneMarkAllRead() {
    for (auto &x : g_notifs) x.read = true;
}
bool phoneTakeNewFlag() {
    bool f = g_newFlag;
    g_newFlag = false;
    return f;
}

static String fit(const String &s, int maxChars) {
    if ((int)s.length() <= maxChars) return s;
    return s.substring(0, maxChars - 2) + "..";
}

void phoneDrawBanner(const PhoneNotif &n) {
    const int x = 6, y = 4, w = tftWidth - 12, h = 56;
    uint16_t card = rgb(246, 246, 250);
    tft.fillRoundRect(x + 1, y + 3, w, h, 12, rgb(10, 10, 25)); // shadow
    tft.fillRoundRect(x, y, w, h, 12, card);

    // app tile with the app's first letter
    uint16_t c = n.app == "WhatsApp" ? rgb(37, 211, 102) : n.app == "Snapchat" ? rgb(255, 214, 0)
                                                                              : rgb(10, 132, 255);
    tft.fillRoundRect(x + 8, y + 10, 30, 30, 8, c);
    tft.setTextDatum(MC_DATUM);
    tft.setTextSize(2);
    tft.setTextColor(n.app == "Snapchat" ? TFT_BLACK : TFT_WHITE);
    tft.drawString(n.app.length() ? n.app.substring(0, 1) : "?", x + 23, y + 26, 1);

    tft.setTextDatum(TL_DATUM);
    tft.setTextSize(1);
    tft.setTextColor(rgb(120, 120, 130));
    tft.drawString(fit(n.app, 20), x + 46, y + 7, 1);
    tft.setTextDatum(TR_DATUM);
    tft.drawString("now", x + w - 8, y + 7, 1);
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(rgb(20, 20, 25));
    tft.drawString(fit(n.title, 28), x + 46, y + 20, 1);
    tft.setTextColor(rgb(70, 70, 80));
    tft.drawString(fit(n.text, 28), x + 46, y + 32, 1);
    if ((int)n.text.length() > 28) tft.drawString(fit(n.text.substring(26), 28), x + 46, y + 43, 1);
}
