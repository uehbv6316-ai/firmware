#include "phone_ui.h"
#include "core/display.h"
#include <ESPAsyncWebServer.h>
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
    if (name == "Alerts") return rgb(255, 59, 48);    // notification red
    if (name == "Games") return rgb(255, 204, 0);     // games yellow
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
static volatile bool g_newFlag = false;
static volatile bool g_homeRedraw = false;
static SemaphoreHandle_t g_lock = nullptr;

static void lockN() {
    if (!g_lock) g_lock = xSemaphoreCreateMutex();
    xSemaphoreTake(g_lock, portMAX_DELAY);
}
static void unlockN() { xSemaphoreGive(g_lock); }

void phoneNotify(const String &app, const String &title, const String &text) {
    lockN();
    g_notifs.insert(g_notifs.begin(), PhoneNotif{app, title, text, millis(), false});
    if (g_notifs.size() > 20) g_notifs.pop_back();
    unlockN();
    g_newFlag = true;
}
int phoneUnreadCount() {
    lockN();
    int n = 0;
    for (auto &x : g_notifs)
        if (!x.read) n++;
    unlockN();
    return n;
}
std::vector<PhoneNotif> phoneNotifsSnapshot() {
    lockN();
    std::vector<PhoneNotif> copy = g_notifs;
    unlockN();
    return copy;
}
void phoneMarkAllRead() {
    lockN();
    for (auto &x : g_notifs) x.read = true;
    unlockN();
}
void phoneClearAll() {
    lockN();
    g_notifs.clear();
    unlockN();
}
void phoneRequestHomeRedraw() { g_homeRedraw = true; }
bool phoneTakeHomeRedraw() {
    bool f = g_homeRedraw;
    g_homeRedraw = false;
    return f;
}

String phoneAgo(uint32_t atMs) {
    uint32_t s = (millis() - atMs) / 1000;
    if (s < 60) return "now";
    if (s < 3600) return String(s / 60) + "m";
    if (s < 86400) return String(s / 3600) + "h";
    return String(s / 86400) + "d";
}

String phoneScreenText(const String &in) {
    // count characters: plain ASCII vs everything else (Arabic, emoji...)
    int ascii = 0, other = 0;
    for (size_t i = 0; i < in.length(); i++) {
        uint8_t c = (uint8_t)in[i];
        if (c < 0x80) ascii++;
        else if (c >= 0xC0) other++;
    }
    if (other > 0 && other * 2 >= ascii) return "(Arabic / emoji message)";
    String out;
    for (size_t i = 0; i < in.length(); i++) {
        uint8_t c = (uint8_t)in[i];
        if (c == '\n' || c == '\r' || c == '\t') out += ' ';
        else if (c >= 32 && c < 127) out += (char)c;
        else if (c >= 0xC0) out += '?';
    }
    return out;
}

// ---- the listener (runs in the background, no matter which screen is open) --
static AsyncWebServer *g_server = nullptr;

static String param(AsyncWebServerRequest *req, const char *name) {
    if (req->hasParam(name, true)) return req->getParam(name, true)->value(); // POST form
    if (req->hasParam(name)) return req->getParam(name)->value();             // ?query
    return "";
}

static void startListener() {
    if (g_server) return;
    g_server = new AsyncWebServer(PHONE_NOTIFY_PORT);
    auto handler = [](AsyncWebServerRequest *req) {
        String app = param(req, "app"), title = param(req, "title"), text = param(req, "text");
        if (app == "" && title == "" && text == "") {
            req->send(400, "text/plain", "missing app/title/text");
            return;
        }
        if (app == "") app = "Phone";
        phoneNotify(app, title, text);
        req->send(200, "text/plain", "ok");
    };
    g_server->on("/notify", HTTP_GET, handler);
    g_server->on("/notify", HTTP_POST, handler);
    g_server->on("/", HTTP_GET, [](AsyncWebServerRequest *req) {
        req->send(200, "text/plain", "ESP32 notifications: send to /notify?app=..&title=..&text=..");
    });
    g_server->begin();
    Serial.println("[Notify] listening on port " + String(PHONE_NOTIFY_PORT));
}

String phoneNotifyUrl() {
    if (WiFi.status() != WL_CONNECTED) return "";
    return "http://" + WiFi.localIP().toString() + ":" + String(PHONE_NOTIFY_PORT) + "/notify";
}

static void chime() {
    const int PIN = 22; // PAM8403 speaker input
    tone(PIN, 1319, 70);
    delay(90);
    tone(PIN, 1760, 110);
    delay(130);
    noTone(PIN);
}

static String fit(const String &s, int maxChars) {
    if ((int)s.length() <= maxChars) return s;
    return s.substring(0, maxChars - 2) + "..";
}

bool phoneService() {
    static uint32_t lastCheck = 0;
    if (!g_server && millis() - lastCheck > 2000) {
        lastCheck = millis();
        if (WiFi.status() == WL_CONNECTED) startListener();
    }
    if (!g_newFlag) return false;
    g_newFlag = false;

    std::vector<PhoneNotif> list = phoneNotifsSnapshot();
    if (list.empty()) return false;
    phoneDrawBanner(list.front());
    chime();
    // keep the banner up ~3.5 s, or until any button is pressed
    uint32_t t0 = millis();
    while (millis() - t0 < 3500) {
        if (check(AnyKeyPress)) break;
        delay(20);
    }
    // a button press used to dismiss the banner should not also move the menu
    check(SelPress);
    check(EscPress);
    check(NextPress);
    check(PrevPress);
    check(UpPress);
    check(DownPress);
    phoneRequestHomeRedraw();
    return true;
}

static uint16_t appColor(const String &app) {
    String a = app;
    a.toLowerCase();
    if (a.indexOf("whatsapp") >= 0) return rgb(37, 211, 102);
    if (a.indexOf("snap") >= 0) return rgb(255, 214, 0);
    if (a.indexOf("instagram") >= 0) return rgb(225, 48, 108);
    if (a.indexOf("messenger") >= 0 || a.indexOf("facebook") >= 0) return rgb(0, 132, 255);
    if (a.indexOf("telegram") >= 0) return rgb(42, 171, 238);
    if (a.indexOf("gmail") >= 0 || a.indexOf("mail") >= 0) return rgb(234, 67, 53);
    if (a.indexOf("tiktok") >= 0) return rgb(20, 20, 20);
    if (a.indexOf("phone") >= 0 || a.indexOf("call") >= 0) return rgb(52, 199, 89);
    return rgb(10, 132, 255);
}

// Small rounded square with the app's first letter (used by banner + list).
void phoneDrawAppBadge(int x, int y, int s, const String &app) {
    uint16_t c = appColor(app);
    tft.fillRoundRect(x, y, s, s, s / 4, c);
    String a = app;
    a.toLowerCase();
    bool dark = a.indexOf("snap") >= 0; // yellow badge -> black letter
    tft.setTextDatum(MC_DATUM);
    tft.setTextSize(s >= 26 ? 2 : 1);
    tft.setTextColor(dark ? TFT_BLACK : TFT_WHITE);
    String first = app.length() ? app.substring(0, 1) : "?";
    first.toUpperCase();
    tft.drawString(first, x + s / 2, y + s / 2 + 1, 1);
}

void phoneDrawBanner(const PhoneNotif &n) {
    const int x = 6, y = 4, w = tftWidth - 12, h = 56;
    tft.fillRoundRect(x + 1, y + 3, w, h, 12, rgb(10, 10, 25)); // shadow
    tft.fillRoundRect(x, y, w, h, 12, rgb(246, 246, 250));

    phoneDrawAppBadge(x + 8, y + 10, 30, n.app);

    String title = phoneScreenText(n.title), text = phoneScreenText(n.text);
    tft.setTextDatum(TL_DATUM);
    tft.setTextSize(1);
    tft.setTextColor(rgb(120, 120, 130));
    tft.drawString(fit(phoneScreenText(n.app), 20), x + 46, y + 7, 1);
    tft.setTextDatum(TR_DATUM);
    tft.drawString(phoneAgo(n.atMs), x + w - 8, y + 7, 1);
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(rgb(20, 20, 25));
    tft.drawString(fit(title, 28), x + 46, y + 20, 1);
    tft.setTextColor(rgb(70, 70, 80));
    tft.drawString(fit(text, 28), x + 46, y + 32, 1);
    if ((int)text.length() > 28) tft.drawString(fit(text.substring(26), 28), x + 46, y + 43, 1);
}
