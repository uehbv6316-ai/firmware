#include "SpotifyMenu.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/utils.h"
#include <interface.h>

#include <ArduinoJson.h>
#include <vector>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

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

struct NowPlaying {
    bool valid = false;
    bool isPlaying = false;
    String track = "";
    String artist = "";
    String error = ""; // shown on screen when something goes wrong
};

// Access tokens last 1 hour. We keep one and only ask for a new one after
// ~50 minutes, instead of on every poll (saves one HTTPS connection = less
// RAM pressure and faster updates).
static String g_accessToken = "";
static uint32_t g_tokenTime = 0;
static const uint32_t TOKEN_LIFETIME_MS = 50UL * 60UL * 1000UL;

static bool secretsMissing() {
    String id = SPOTIFY_CLIENT_ID, sec = SPOTIFY_CLIENT_SECRET, tok = SPOTIFY_REFRESH_TOKEN;
    return id == "SET_ME" || sec == "SET_ME" || tok == "SET_ME" || id.startsWith("__") ||
           sec.startsWith("__") || tok.startsWith("__") || id.length() == 0 || tok.length() == 0;
}

// Trades the long-lived refresh token for a short-lived access token.
// On failure returns "" and puts a readable reason in `err`.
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
        // e.g. 400 invalid_grant = refresh token revoked/expired,
        //      400/401 invalid_client = wrong client id/secret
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
        // The real reply is several KB (images, device info, ...). Only keep
        // the few fields we show, and read it straight from the network
        // stream instead of copying the whole thing into RAM first.
        JsonDocument filter;
        filter["is_playing"] = true;
        filter["item"]["name"] = true;
        filter["item"]["artists"][0]["name"] = true;
        filter["item"]["show"]["name"] = true; // podcasts have a show, not artists

        JsonDocument doc;
        DeserializationError err =
            deserializeJson(doc, https.getStream(), DeserializationOption::Filter(filter));
        if (!err) {
            np.valid = true;
            np.isPlaying = doc["is_playing"] | false;
            const char *name = doc["item"]["name"];
            if (name) np.track = name;
            const char *artist = doc["item"]["artists"][0]["name"];
            const char *show = doc["item"]["show"]["name"];
            if (artist) np.artist = artist;
            else if (show) np.artist = show;
        } else {
            np.error = String("Bad reply: ") + err.c_str();
        }
    } else if (code == 204) {
        np.valid = true; // valid response, nothing is currently playing
    } else if (code == 401) {
        g_accessToken = ""; // token expired early -> get a fresh one next time
        np.error = "API HTTP 401 (token)";
    } else if (code == 403) {
        // Since March 2026 Spotify only allows "Development Mode" apps whose
        // owner has an active Premium subscription.
        np.error = "API HTTP 403\nNeeds Spotify Premium\non the app owner acct";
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

// Draws a line centered, cut to fit the screen width.
static void drawFit(const String &text, int y, int font) {
    int maxW = tftWidth - 12;
    String s = text;
    while (s.length() > 1 && tft.textWidth(s, font) > maxW) s.remove(s.length() - 1);
    if (s.length() < text.length() && s.length() > 2) s = s.substring(0, s.length() - 2) + "..";
    tft.drawString(s, tftWidth / 2, y, font);
}

// Draws a message that may contain '\n' as several centered lines.
static void drawMultiline(const String &text, int yCenter, int font) {
    std::vector<String> lines;
    int start = 0;
    while (true) {
        int nl = text.indexOf('\n', start);
        if (nl < 0) {
            lines.push_back(text.substring(start));
            break;
        }
        lines.push_back(text.substring(start, nl));
        start = nl + 1;
    }
    int lineH = (font == 1) ? 12 : 18;
    int y = yCenter - ((int)lines.size() - 1) * lineH / 2;
    for (auto &l : lines) {
        drawFit(l, y, font);
        y += lineH;
    }
}

void SpotifyMenu::optionsMenu() {
    nowPlayingScreen();
    addOptionToMainMenu();
}

void SpotifyMenu::nowPlayingScreen() {
    const uint32_t REFRESH_MS = 8000;
    uint32_t lastFetch = 0;
    bool first = true;
    NowPlaying np;

    tft.fillScreen(TFT_BLACK);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.setTextDatum(MC_DATUM);
    tft.drawString("Connecting...", tftWidth / 2, tftHeight / 2, 2);

    while (true) {
        if (first || millis() - lastFetch > REFRESH_MS) {
            first = false;

            String status = ""; // non-empty -> show as an error screen
            if (WiFi.status() != WL_CONNECTED) {
                status = "No WiFi\nConnect from WiFi menu";
            } else if (secretsMissing()) {
                status = "No Spotify keys\nin this build.\nCheck GitHub secrets";
            } else {
                String err = "";
                String token = getAccessToken(err);
                if (token == "") {
                    status = "Spotify login failed\n" + err;
                } else {
                    np = getCurrentlyPlaying(token);
                    if (!np.valid) status = "Spotify error\n" + np.error;
                }
            }
            lastFetch = millis(); // count from the END of the request

            tft.fillScreen(TFT_BLACK);
            tft.setTextColor(TFT_WHITE, TFT_BLACK);
            tft.setTextDatum(MC_DATUM);

            if (status.length()) {
                Serial.println("[Spotify] " + status);
                drawMultiline(status, tftHeight / 2, 2);
            } else if (np.track == "") {
                tft.drawString("Nothing playing", tftWidth / 2, tftHeight / 2, 2);
            } else {
                tft.setTextColor(bruceConfig.priColor, TFT_BLACK);
                tft.drawString(np.isPlaying ? "Now Playing" : "Paused", tftWidth / 2, 30, 2);
                tft.setTextColor(TFT_WHITE, TFT_BLACK);
                drawFit(np.track, tftHeight / 2 - 10, 2);
                drawFit(np.artist, tftHeight / 2 + 14, 2);
            }
            tft.setTextColor(TFT_DARKGREY, TFT_BLACK);
            tft.drawString("BACK = exit", tftWidth / 2, tftHeight - 16, 1);
        }

        if (check(EscPress)) break;
        delay(10);
    }
}

void SpotifyMenu::drawIcon(float scale) {
    clearIconArea();
    int r = max(6, (int)(scale * 25));
    tft.fillCircle(iconCenterX, iconCenterY, r, bruceConfig.priColor);
    tft.drawArc(iconCenterX, iconCenterY, r - 6, r - 10, 200, 340, bruceConfig.bgColor, bruceConfig.priColor);
}
