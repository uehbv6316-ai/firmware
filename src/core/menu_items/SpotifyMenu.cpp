#include "SpotifyMenu.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/utils.h"
#include <interface.h>

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <JPEGDecoder.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <math.h>
#include <vector>

// These three are injected at build time from GitHub Actions secrets (see
// platformio.ini / the workflow's "Inject API secrets" step).
#ifndef SPOTIFY_CLIENT_ID
#define SPOTIFY_CLIENT_ID "SET_ME"
#endif
#ifndef SPOTIFY_CLIENT_SECRET
#define SPOTIFY_CLIENT_SECRET "SET_ME"
#endif
#ifndef SPOTIFY_REFRESH_TOKEN
#define SPOTIFY_REFRESH_TOKEN "SET_ME"
#endif

// NOTE: Bruce only ships the small built-in font (font 1). Every text here is
// drawn with font 1 and made bigger with setTextSize().

// ============================================================================
// Layout (240x240 screen)
// ============================================================================
static const int DISC_CX = 120; // disc centre
static const int DISC_CY = 96;
static const int DISC_R = 66; // album-art radius (the "CD")
static const int DISC_D = DISC_R * 2;
static const int HOLE_R = 7;     // centre hole
static const int TITLE_Y = 182;  // song name
static const int ARTIST_Y = 200; // artist
static const int BAR_Y = 214;    // progress bar
static const int BAR_X = 34;
static const int BAR_W = 240 - 2 * BAR_X;

static const uint16_t RIM_COLOR = 0x2124;
static const uint32_t POLL_MS = 6000; // ask Spotify every 6 s

// ============================================================================
// Data from Spotify
// ============================================================================
struct NowPlaying {
    bool valid = false;
    bool isPlaying = false;
    String track = "";
    String artist = "";
    String trackId = "";
    String imageUrl = "";
    uint32_t progressMs = 0;
    uint32_t durationMs = 0;
    String error = "";
};

// Access tokens last 1 hour. We keep one and only ask for a new one after
// ~50 minutes, instead of on every poll.
static String g_accessToken = "";
static uint32_t g_tokenTime = 0;
static const uint32_t TOKEN_LIFETIME_MS = 50UL * 60UL * 1000UL;

static bool secretsMissing() {
    String id = SPOTIFY_CLIENT_ID, sec = SPOTIFY_CLIENT_SECRET, tok = SPOTIFY_REFRESH_TOKEN;
    return id == "SET_ME" || sec == "SET_ME" || tok == "SET_ME" || id.startsWith("__") ||
           sec.startsWith("__") || tok.startsWith("__") || id.length() == 0 || tok.length() == 0;
}

static String getAccessToken(String &err) {
    if (g_accessToken.length() && millis() - g_tokenTime < TOKEN_LIFETIME_MS) return g_accessToken;

    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient https;
    https.setTimeout(15000);
    https.setConnectTimeout(15000);
    if (!https.begin(client, "https://accounts.spotify.com/api/token")) {
        err = "Token: can't connect";
        return "";
    }
    https.addHeader("Content-Type", "application/x-www-form-urlencoded");

    String body = String("grant_type=refresh_token&refresh_token=") + SPOTIFY_REFRESH_TOKEN +
                  "&client_id=" + SPOTIFY_CLIENT_ID + "&client_secret=" + SPOTIFY_CLIENT_SECRET;

    int code = https.POST(body);
    String resp = https.getString();
    https.end();
    Serial.println("[Spotify] token HTTP " + String(code));

    JsonDocument doc;
    DeserializationError jerr = deserializeJson(doc, resp);

    if (code == 200 && !jerr) {
        const char *t = doc["access_token"];
        if (t) {
            g_accessToken = t;
            g_tokenTime = millis();
            return g_accessToken;
        }
        err = "Token: no access_token";
        return "";
    }

    if (code < 0) {
        err = "Token: " + HTTPClient::errorToString(code);
    } else {
        const char *e = jerr ? nullptr : (const char *)doc["error"];
        err = "Token HTTP " + String(code);
        if (e) err += String(" ") + e;
    }
    g_accessToken = "";
    return "";
}

static NowPlaying getCurrentlyPlaying(const String &accessToken) {
    NowPlaying np;

    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient https;
    https.setTimeout(15000);
    https.setConnectTimeout(15000);
    https.useHTTP10(true); // no chunked encoding -> safe to parse straight from the stream
    if (!https.begin(client, "https://api.spotify.com/v1/me/player/currently-playing")) {
        np.error = "API: can't connect";
        return np;
    }
    https.addHeader("Authorization", "Bearer " + accessToken);

    int code = https.GET();
    Serial.println("[Spotify] currently-playing HTTP " + String(code));

    if (code == 200) {
        // Keep only the fields we use (the full reply is several KB).
        JsonDocument filter;
        filter["is_playing"] = true;
        filter["progress_ms"] = true;
        filter["item"]["id"] = true;
        filter["item"]["name"] = true;
        filter["item"]["duration_ms"] = true;
        filter["item"]["artists"][0]["name"] = true;
        filter["item"]["album"]["images"][0]["url"] = true;
        filter["item"]["album"]["images"][0]["width"] = true;
        filter["item"]["show"]["name"] = true;    // podcasts
        filter["item"]["images"][0]["url"] = true; // podcast episode art
        filter["item"]["images"][0]["width"] = true;

        JsonDocument doc;
        DeserializationError err =
            deserializeJson(doc, https.getStream(), DeserializationOption::Filter(filter));
        if (!err) {
            np.valid = true;
            np.isPlaying = doc["is_playing"] | false;
            np.progressMs = doc["progress_ms"] | 0;
            np.durationMs = doc["item"]["duration_ms"] | 0;
            const char *id = doc["item"]["id"];
            if (id) np.trackId = id;
            const char *name = doc["item"]["name"];
            if (name) np.track = name;
            const char *artist = doc["item"]["artists"][0]["name"];
            const char *show = doc["item"]["show"]["name"];
            if (artist) np.artist = artist;
            else if (show) np.artist = show;
            if (np.trackId == "") np.trackId = np.track;

            // Spotify gives 640, 300 and 64 px versions. 300 px looks sharp
            // on our ~130 px disc; 64 px is the low-memory fallback.
            JsonArray imgs = doc["item"]["album"]["images"];
            if (imgs.isNull() || imgs.size() == 0) imgs = doc["item"]["images"];
            String best = "", smallest = "";
            int bestW = 0, smallW = 99999;
            for (JsonObject im : imgs) {
                int w = im["width"] | 0;
                const char *u = im["url"];
                if (!u) continue;
                if (w <= 320 && w > bestW) {
                    bestW = w;
                    best = u;
                }
                if (w < smallW) {
                    smallW = w;
                    smallest = u;
                }
            }
            // The big image needs ~60 KB of free RAM in one piece.
            if (best.length() && ESP.getMaxAllocHeap() > 60000) np.imageUrl = best;
            else np.imageUrl = smallest;
        } else {
            np.error = String("Bad reply: ") + err.c_str();
        }
    } else if (code == 204) {
        np.valid = true; // nothing is currently playing
    } else if (code == 401) {
        g_accessToken = "";
        np.error = "API HTTP 401 (token)";
    } else if (code == 403) {
        np.error = "API HTTP 403\nNeeds Spotify Premium";
    } else if (code == 429) {
        np.error = "API HTTP 429\nToo many requests";
    } else if (code < 0) {
        np.error = "API: " + HTTPClient::errorToString(code);
    } else {
        np.error = "API HTTP " + String(code);
    }
    https.end();
    return np;
}

// Downloads a JPEG into RAM. Caller must free() the returned buffer.
static uint8_t *downloadImage(const String &url, size_t &len) {
    len = 0;
    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient https;
    https.setTimeout(15000);
    https.setConnectTimeout(15000);
    https.useHTTP10(true); // gives us Content-Length instead of chunks
    if (!https.begin(client, url)) return nullptr;
    int code = https.GET();
    int size = https.getSize();
    Serial.println("[Spotify] image HTTP " + String(code) + " size " + String(size));
    if (code != 200 || size <= 0 || size > 120000 || (size_t)size + 8000 > ESP.getMaxAllocHeap()) {
        https.end();
        return nullptr;
    }
    uint8_t *buf = (uint8_t *)malloc(size);
    if (!buf) {
        https.end();
        return nullptr;
    }
    WiFiClient *stream = https.getStreamPtr();
    size_t got = 0;
    uint32_t t0 = millis();
    while (got < (size_t)size && millis() - t0 < 15000) {
        int n = stream->available();
        if (n > 0) {
            got += stream->readBytes(buf + got, min((size_t)n, (size_t)size - got));
        } else if (!stream->connected()) {
            break;
        } else {
            delay(2);
        }
    }
    https.end();
    if (got != (size_t)size) {
        free(buf);
        return nullptr;
    }
    len = got;
    return buf;
}

// ============================================================================
// Drawing
// ============================================================================

// Background: a vertical gradient from a dark version of the album's main
// colour (top) down to almost black (bottom), like the Spotify app.
static uint8_t g_bgR = 18, g_bgG = 18, g_bgB = 18;

static uint16_t bgAt(int y) {
    float t = (float)y / (float)(tftHeight - 1); // 0 at top -> 1 at bottom
    float k = 1.0f - 0.85f * t;
    uint8_t r = 8 + (uint8_t)(g_bgR * k);
    uint8_t g = 8 + (uint8_t)(g_bgG * k);
    uint8_t b = 8 + (uint8_t)(g_bgB * k);
    return tft.color565(r, g, b);
}

static void fillBg(int x, int y, int w, int h) {
    for (int yy = y; yy < y + h && yy < tftHeight; yy++) tft.drawFastHLine(x, yy, w, bgAt(yy));
}

// Pass 1: average colour of the cover -> background tint.
static void computeTint(const uint8_t *jpg, size_t len) {
    if (!JpegDec.decodeArray(jpg, len)) return;
    uint32_t r = 0, g = 0, b = 0, n = 0;
    while (JpegDec.read()) {
        uint16_t *p = JpegDec.pImage;
        int cnt = JpegDec.MCUWidth * JpegDec.MCUHeight;
        for (int i = 0; i < cnt; i += 7) { // sample a few pixels per block
            uint16_t c = p[i];
            r += (c >> 11) & 0x1F;
            g += (c >> 5) & 0x3F;
            b += c & 0x1F;
            n++;
        }
    }
    if (!n) return;
    float rr = (r / (float)n) * 255.0f / 31.0f;
    float gg = (g / (float)n) * 255.0f / 63.0f;
    float bb = (b / (float)n) * 255.0f / 31.0f;
    float mx = max(rr, max(gg, bb));
    if (mx < 1) return;
    float scale = 120.0f / mx; // keep the hue, fix the brightness (dark enough for white text)
    g_bgR = (uint8_t)(rr * scale);
    g_bgG = (uint8_t)(gg * scale);
    g_bgB = (uint8_t)(bb * scale);
}

// Final colour of a disc pixel at (dx,dy) from the centre.
static inline uint16_t discPixel(int dx, int dy, int screenY, uint16_t art) {
    int d2 = dx * dx + dy * dy;
    if (d2 > DISC_R * DISC_R) return bgAt(screenY);       // outside -> background
    if (d2 <= HOLE_R * HOLE_R) return bgAt(screenY);      // centre hole
    if (d2 <= (HOLE_R + 4) * (HOLE_R + 4)) return 0x18E3; // dark ring around the hole
    if (d2 >= (DISC_R - 2) * (DISC_R - 2)) return RIM_COLOR; // thin dark rim
    return art;
}

// Pass 2: decode again and draw it scaled into the round disc.
static bool drawCoverDisc(const uint8_t *jpg, size_t len) {
    if (!JpegDec.decodeArray(jpg, len)) return false;
    const int W = JpegDec.width, H = JpegDec.height;
    const int S = min(W, H); // square crop
    if (S <= 0) return false;
    const int offX = (W - S) / 2, offY = (H - S) / 2;
    const int left = DISC_CX - DISC_R, top = DISC_CY - DISC_R;

    std::vector<uint16_t> block;
    bool swap = tft.getSwapBytes();
    tft.setSwapBytes(true);

    while (JpegDec.read()) {
        const uint16_t *p = JpegDec.pImage;
        const int mw = JpegDec.MCUWidth, mh = JpegDec.MCUHeight;
        const int sx0 = JpegDec.MCUx * mw - offX, sy0 = JpegDec.MCUy * mh - offY;
        // which screen pixels this source block covers
        int tx0 = (int)ceilf(max(0, sx0) * (float)DISC_D / S);
        int ty0 = (int)ceilf(max(0, sy0) * (float)DISC_D / S);
        int tx1 = (int)ceilf(min(S, sx0 + mw) * (float)DISC_D / S);
        int ty1 = (int)ceilf(min(S, sy0 + mh) * (float)DISC_D / S);
        tx1 = min(tx1, DISC_D);
        ty1 = min(ty1, DISC_D);
        int bw = tx1 - tx0, bh = ty1 - ty0;
        if (bw <= 0 || bh <= 0) continue;

        block.resize(bw * bh);
        for (int ty = ty0; ty < ty1; ty++) {
            int sy = constrain((int)(ty * (float)S / DISC_D) - sy0, 0, mh - 1);
            for (int tx = tx0; tx < tx1; tx++) {
                int sx = constrain((int)(tx * (float)S / DISC_D) - sx0, 0, mw - 1);
                block[(ty - ty0) * bw + (tx - tx0)] =
                    discPixel(tx - DISC_R, ty - DISC_R, top + ty, p[sy * mw + sx]);
            }
        }
        tft.pushImage(left + tx0, top + ty0, bw, bh, block.data());
    }
    tft.setSwapBytes(swap);
    return true;
}

// ---------------------------------------------------------------------------
// Spinning cover: the album art is kept in RAM (132x132 pixels = ~35 KB) and
// redrawn rotated a few degrees at a time, so it turns like a real CD.
// If there is not enough RAM, the cover is drawn once, standing still.
// ---------------------------------------------------------------------------
static uint16_t *g_art = nullptr; // DISC_D x DISC_D pixels, plain square art
static uint16_t g_rowBg[DISC_D];  // background colour of every disc row
static float g_angle = 0;         // current rotation in degrees

static void freeArt() {
    if (g_art) free(g_art);
    g_art = nullptr;
}

// Decodes the JPEG into g_art (square, scaled to DISC_D).
static bool decodeToArt(const uint8_t *jpg, size_t len) {
    freeArt();
    g_art = (uint16_t *)malloc(DISC_D * DISC_D * sizeof(uint16_t));
    if (!g_art) return false;
    if (!JpegDec.decodeArray(jpg, len)) {
        freeArt();
        return false;
    }
    const int W = JpegDec.width, H = JpegDec.height;
    const int S = min(W, H);
    if (S <= 0) {
        freeArt();
        return false;
    }
    const int offX = (W - S) / 2, offY = (H - S) / 2;
    while (JpegDec.read()) {
        const uint16_t *p = JpegDec.pImage;
        const int mw = JpegDec.MCUWidth, mh = JpegDec.MCUHeight;
        const int sx0 = JpegDec.MCUx * mw - offX, sy0 = JpegDec.MCUy * mh - offY;
        int tx0 = (int)ceilf(max(0, sx0) * (float)DISC_D / S);
        int ty0 = (int)ceilf(max(0, sy0) * (float)DISC_D / S);
        int tx1 = min((int)ceilf(min(S, sx0 + mw) * (float)DISC_D / S), DISC_D);
        int ty1 = min((int)ceilf(min(S, sy0 + mh) * (float)DISC_D / S), DISC_D);
        for (int ty = ty0; ty < ty1; ty++) {
            int sy = constrain((int)(ty * (float)S / DISC_D) - sy0, 0, mh - 1);
            for (int tx = tx0; tx < tx1; tx++) {
                int sx = constrain((int)(tx * (float)S / DISC_D) - sx0, 0, mw - 1);
                g_art[ty * DISC_D + tx] = p[sy * mw + sx];
            }
        }
    }
    const int top = DISC_CY - DISC_R;
    for (int i = 0; i < DISC_D; i++) g_rowBg[i] = bgAt(top + i);
    return true;
}

// Draws g_art rotated by `deg` degrees, one row at a time.
static void drawSpinFrame(float deg) {
    if (!g_art) return;
    static uint16_t row[DISC_D];
    const float rad = deg * 0.0174533f;
    const int32_t c = (int32_t)(cosf(rad) * 1024), s = (int32_t)(sinf(rad) * 1024); // fixed point
    const int left = DISC_CX - DISC_R, top = DISC_CY - DISC_R;
    const int R2 = DISC_R * DISC_R, RIM2 = (DISC_R - 2) * (DISC_R - 2);
    const int H2 = HOLE_R * HOLE_R, RING2 = (HOLE_R + 4) * (HOLE_R + 4);

    bool swap = tft.getSwapBytes();
    tft.setSwapBytes(true);
    for (int ty = 0; ty < DISC_D; ty++) {
        int dy = ty - DISC_R;
        // only the part of this row that is inside the disc
        int half = (int)sqrtf((float)(R2 - dy * dy));
        if (half <= 0) continue;
        int x0 = DISC_R - half, x1 = min(DISC_D, DISC_R + half + 1);
        for (int tx = x0; tx < x1; tx++) {
            int dx = tx - DISC_R;
            int d2 = dx * dx + dy * dy;
            uint16_t col;
            if (d2 > R2 || d2 <= H2) col = g_rowBg[ty];
            else if (d2 <= RING2) col = 0x18E3;
            else if (d2 >= RIM2) col = RIM_COLOR;
            else {
                // rotate back to find which art pixel lands here
                int sx = ((dx * c + dy * s) >> 10) + DISC_R;
                int sy = ((-dx * s + dy * c) >> 10) + DISC_R;
                sx = constrain(sx, 0, DISC_D - 1);
                sy = constrain(sy, 0, DISC_D - 1);
                col = g_art[sy * DISC_D + sx];
            }
            row[tx - x0] = col;
        }
        tft.pushImage(left + x0, top + ty, x1 - x0, 1, row);
    }
    tft.setSwapBytes(swap);
}

// Plain "vinyl" when there is no cover (or not enough memory).
static void drawPlainDisc() {
    tft.fillCircle(DISC_CX, DISC_CY, DISC_R, 0x18C3);
    for (int r = DISC_R - 6; r > HOLE_R + 18; r -= 5) tft.drawCircle(DISC_CX, DISC_CY, r, 0x2945);
    tft.fillCircle(DISC_CX, DISC_CY, HOLE_R + 14, tft.color565(29, 185, 84)); // Spotify-green label
    tft.fillCircle(DISC_CX, DISC_CY, HOLE_R, bgAt(DISC_CY));
}

// A bright highlight that travels around the rim while music plays.
static int g_shine = 0;
static void drawShine(bool erase) {
    uint16_t c = erase ? RIM_COLOR : (uint16_t)0xBDF7;
    int a = g_shine; // 0..319
    tft.drawArc(DISC_CX, DISC_CY, DISC_R, DISC_R - 2, a, a + 40, c, RIM_COLOR, false);
}

static String fmtTime(uint32_t ms) {
    uint32_t s = ms / 1000;
    char b[12];
    snprintf(b, sizeof(b), "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
    return String(b);
}

// Cuts text to fit maxW pixels at the current text size.
static String fitText(const String &text, int maxW) {
    if (tft.textWidth(text, 1) <= maxW) return text;
    String s = text;
    while (s.length() > 1 && tft.textWidth(s + "..", 1) > maxW) s.remove(s.length() - 1);
    return s + "..";
}

// Screen font is plain ASCII: replace other characters so nothing turns into garbage.
static String ascii(const String &in) {
    String out;
    for (size_t i = 0; i < in.length(); i++) {
        uint8_t c = (uint8_t)in[i];
        if (c >= 32 && c < 127) out += (char)c;
        else if (c >= 0xC0) out += '?';
    }
    return out;
}

static void drawTitleArea(const NowPlaying &np) {
    fillBg(0, TITLE_Y - 9, tftWidth, ARTIST_Y + 6 - (TITLE_Y - 9));
    tft.setTextDatum(MC_DATUM);
    tft.setTextSize(2);
    tft.setTextColor(TFT_WHITE);
    tft.drawString(fitText(ascii(np.track), tftWidth - 16), tftWidth / 2, TITLE_Y, 1);
    tft.setTextSize(1);
    tft.setTextColor(0xB596); // light grey
    tft.drawString(fitText(ascii(np.artist), tftWidth - 16), tftWidth / 2, ARTIST_Y, 1);
}

static void drawProgress(uint32_t pos, uint32_t dur) {
    fillBg(0, BAR_Y - 5, tftWidth, 15);
    float f = dur ? min(1.0f, (float)pos / dur) : 0.0f;
    int fillW = (int)(BAR_W * f);
    tft.fillRoundRect(BAR_X, BAR_Y, BAR_W, 4, 2, 0x4208); // empty track
    if (fillW > 0) tft.fillRoundRect(BAR_X, BAR_Y, fillW, 4, 2, TFT_WHITE);
    tft.fillCircle(BAR_X + fillW, BAR_Y + 1, 4, TFT_WHITE); // knob

    tft.setTextSize(1);
    tft.setTextColor(0xB596);
    tft.setTextDatum(MR_DATUM);
    tft.drawString(fmtTime(pos), BAR_X - 6, BAR_Y + 2, 1);
    tft.setTextDatum(ML_DATUM);
    tft.drawString(fmtTime(dur), BAR_X + BAR_W + 6, BAR_Y + 2, 1);
}

static void drawHeader(bool playing) {
    fillBg(0, 0, tftWidth, 24);
    tft.setTextSize(1);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(0xD69A);
    tft.drawString(playing ? "NOW PLAYING" : "PAUSED", tftWidth / 2 + 6, 12, 1);
    tft.fillCircle(tftWidth / 2 - (playing ? 32 : 20), 12, 3, playing ? tft.color565(29, 185, 84) : 0x7BEF);
}

// Pause sign over the centre of the disc.
static void drawPausedBadge() {
    tft.fillRoundRect(DISC_CX - 18, DISC_CY - 18, 36, 36, 8, 0x0000);
    tft.fillRect(DISC_CX - 8, DISC_CY - 10, 5, 20, TFT_WHITE);
    tft.fillRect(DISC_CX + 3, DISC_CY - 10, 5, 20, TFT_WHITE);
}

static void drawMessage(const String &msg) {
    g_bgR = g_bgG = g_bgB = 18;
    fillBg(0, 0, tftWidth, tftHeight);
    drawPlainDisc();
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(TFT_WHITE);
    int y = TITLE_Y - 4;
    int start = 0;
    for (int i = 0; i < 3; i++) { // up to 3 lines, split on '\n'
        int nl = msg.indexOf('\n', start);
        String line = nl < 0 ? msg.substring(start) : msg.substring(start, nl);
        tft.setTextSize(i == 0 ? 2 : 1);
        tft.drawString(fitText(line, tftWidth - 12), tftWidth / 2, y, 1);
        y += (i == 0) ? 20 : 12;
        if (nl < 0) break;
        start = nl + 1;
    }
}

// ============================================================================
// Screen
// ============================================================================

void SpotifyMenu::optionsMenu() {
    nowPlayingScreen();
    freeArt(); // give the RAM back to the rest of Bruce
    tft.setTextSize(FM); // give the rest of Bruce its normal text size back
    tft.setTextDatum(TL_DATUM);
}

// Controls: BACK = exit, OK = refresh now.
void SpotifyMenu::nowPlayingScreen() {
    uint32_t lastPoll = 0;
    bool first = true;
    NowPlaying np;
    String shownTrackId = "#"; // what is on screen right now
    String shownImage = "#";
    String shownError = "#";
    bool shownPlaying = false;

    uint32_t pollMillis = 0; // millis() when np.progressMs was measured
    uint32_t lastTick = 0;
    uint32_t lastShine = 0;

    drawMessage("Connecting...");

    while (true) {
        // ---- ask Spotify ---------------------------------------------------
        if (first || millis() - lastPoll > POLL_MS) {
            first = false;
            String status = "";
            if (WiFi.status() != WL_CONNECTED) {
                status = "No WiFi\nConnect from the WiFi menu";
            } else if (secretsMissing()) {
                status = "No Spotify keys\nCheck the GitHub secrets";
            } else {
                String err = "";
                String token = getAccessToken(err);
                if (token == "") status = "Login failed\n" + err;
                else {
                    np = getCurrentlyPlaying(token);
                    pollMillis = millis();
                    if (!np.valid) status = "Spotify error\n" + np.error;
                    else if (np.track == "") status = "Nothing playing\nPlay a song on your phone";
                }
            }
            lastPoll = millis();

            if (status.length()) {
                if (status != shownError) {
                    freeArt();
                    drawMessage(status);
                    shownError = status;
                    shownTrackId = "#";
                    shownImage = "#";
                }
            } else {
                bool wasError = shownError != "";
                bool newImage = np.imageUrl != shownImage || wasError;
                bool newTrack = np.trackId != shownTrackId || newImage;
                // coming back from pause: the still version needs a redraw to
                // remove the pause sign (the spinning one redraws itself)
                bool resumed = np.isPlaying && !shownPlaying && !g_art && shownTrackId != "#";
                shownError = "";

                if (newImage || resumed) {
                    // new album (or coming back from pause): download the cover,
                    // tint the background, draw the disc
                    size_t len = 0;
                    uint8_t *jpg = np.imageUrl.length() ? downloadImage(np.imageUrl, len) : nullptr;
                    g_bgR = g_bgG = g_bgB = 18;
                    if (jpg) computeTint(jpg, len);
                    fillBg(0, 0, tftWidth, tftHeight);
                    bool ok = false;
                    if (jpg) {
                        // spinning version first; if RAM is short, draw it once standing still
                        if (decodeToArt(jpg, len)) {
                            drawSpinFrame(g_angle);
                            ok = true;
                        } else {
                            ok = drawCoverDisc(jpg, len);
                        }
                        free(jpg);
                    } else {
                        freeArt();
                    }
                    if (!ok) drawPlainDisc();
                    shownImage = np.imageUrl;
                    newTrack = true;
                    pollMillis = millis(); // the download took a moment
                }
                if (newTrack) {
                    drawTitleArea(np);
                    shownTrackId = np.trackId;
                }
                if (newTrack || np.isPlaying != shownPlaying) {
                    drawHeader(np.isPlaying);
                    if (!np.isPlaying) drawPausedBadge();
                    shownPlaying = np.isPlaying;
                }
                drawProgress(np.progressMs, np.durationMs);
                lastTick = millis();
            }
        }

        bool showing = shownError == "" && np.valid && np.track != "";

        // ---- smooth progress bar between polls (every second) --------------
        if (showing && millis() - lastTick > 1000) {
            lastTick = millis();
            uint32_t pos = np.progressMs + (np.isPlaying ? (millis() - pollMillis) : 0);
            if (np.durationMs && pos > np.durationMs) pos = np.durationMs;
            drawProgress(pos, np.durationMs);
            // song probably ended -> ask Spotify sooner
            if (np.durationMs && pos >= np.durationMs && millis() - lastPoll > 1500) lastPoll = 0;
        }

        // ---- spin the CD while playing (or move the rim highlight) --------
        if (showing && np.isPlaying && millis() - lastShine > 40) {
            lastShine = millis();
            if (g_art) {
                g_angle += 4; // ~4 degrees per frame
                if (g_angle >= 360) g_angle -= 360;
                drawSpinFrame(g_angle);
            } else {
                drawShine(true);
                g_shine = (g_shine + 5) % 320;
                drawShine(false);
            }
        }

        if (check(EscPress)) break;
        if (check(SelPress)) lastPoll = 0, first = true; // OK = refresh now
        delay(5);
    }
}

void SpotifyMenu::drawIcon(float scale) {
    clearIconArea();
    int r = max(6, (int)(scale * 25));
    tft.fillCircle(iconCenterX, iconCenterY, r, bruceConfig.priColor);
    tft.drawArc(iconCenterX, iconCenterY, r - 6, r - 10, 200, 340, bruceConfig.bgColor, bruceConfig.priColor);
}
