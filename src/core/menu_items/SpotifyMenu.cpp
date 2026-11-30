#include "SpotifyMenu.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/utils.h"
#include <interface.h>

#include <ArduinoJson.h>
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
};

// Trades the long-lived refresh token for a short-lived (1 hour) access
// token. Called again on every poll rather than caching, which is simpler
// and avoids tracking expiry -- Spotify's token endpoint is cheap to call.
static String getAccessToken() {
    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient https;
    if (!https.begin(client, "https://accounts.spotify.com/api/token")) return "";
    https.addHeader("Content-Type", "application/x-www-form-urlencoded");

    String body = String("grant_type=refresh_token&refresh_token=") + SPOTIFY_REFRESH_TOKEN +
                   "&client_id=" + SPOTIFY_CLIENT_ID + "&client_secret=" + SPOTIFY_CLIENT_SECRET;

    int code = https.POST(body);
    String token = "";
    if (code == 200) {
        String resp = https.getString();
        DynamicJsonDocument doc(2048);
        if (!deserializeJson(doc, resp)) {
            const char *t = doc["access_token"];
            if (t) token = String(t);
        }
    }
    https.end();
    return token;
}

static NowPlaying getCurrentlyPlaying(const String &accessToken) {
    NowPlaying np;
    if (accessToken == "") return np;

    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient https;
    if (!https.begin(client, "https://api.spotify.com/v1/me/player/currently-playing")) return np;
    https.addHeader("Authorization", "Bearer " + accessToken);

    int code = https.GET();
    if (code == 200) {
        String resp = https.getString();
        DynamicJsonDocument doc(4096);
        if (!deserializeJson(doc, resp)) {
            np.valid = true;
            np.isPlaying = doc["is_playing"] | false;
            const char *name = doc["item"]["name"];
            np.track = name ? String(name) : "";
            const char *artist = doc["item"]["artists"][0]["name"];
            if (artist) np.artist = String(artist);
        }
    } else if (code == 204) {
        np.valid = true; // valid response, nothing is currently playing
    }
    https.end();
    return np;
}

void SpotifyMenu::optionsMenu() {
    nowPlayingScreen();
    addOptionToMainMenu();
}

void SpotifyMenu::nowPlayingScreen() {
    bool running = true;
    uint32_t lastFetch = 0;
    const uint32_t REFRESH_MS = 8000;
    NowPlaying np;
    bool noWifi = false;

    tft.fillScreen(TFT_BLACK);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.setTextDatum(MC_DATUM);
    tft.drawString("Connecting...", tftWidth / 2, tftHeight / 2, 2);

    while (running) {
        if (lastFetch == 0 || millis() - lastFetch > REFRESH_MS) {
            lastFetch = millis();

            if (WiFi.status() == WL_CONNECTED) {
                noWifi = false;
                String accessToken = getAccessToken();
                np = getCurrentlyPlaying(accessToken);
            } else {
                noWifi = true;
            }

            tft.fillScreen(TFT_BLACK);
            tft.setTextColor(TFT_WHITE, TFT_BLACK);
            tft.setTextDatum(MC_DATUM);

            if (noWifi) {
                tft.drawString("No WiFi", tftWidth / 2, tftHeight / 2 - 10, 2);
                tft.drawString("Connect from WiFi menu", tftWidth / 2, tftHeight / 2 + 14, 1);
            } else if (!np.valid) {
                tft.drawString("Spotify error", tftWidth / 2, tftHeight / 2, 2);
            } else if (np.track == "") {
                tft.drawString("Nothing playing", tftWidth / 2, tftHeight / 2, 2);
            } else {
                tft.drawString(np.isPlaying ? "Now Playing" : "Paused", tftWidth / 2, 30, 2);
                tft.drawString(np.track, tftWidth / 2, tftHeight / 2 - 10, 2);
                tft.drawString(np.artist, tftWidth / 2, tftHeight / 2 + 14, 1);
            }
            tft.drawString("BACK = exit", tftWidth / 2, tftHeight - 16, 1);
        }

        if (check(EscPress)) running = false;
        delay(10);
    }
}

void SpotifyMenu::drawIcon(float scale) {
    clearIconArea();
    int r = max(6, (int)(scale * 25));
    tft.fillCircle(iconCenterX, iconCenterY, r, bruceConfig.priColor);
    tft.drawArc(iconCenterX, iconCenterY, r - 6, r - 10, 200, 340, bruceConfig.bgColor, bruceConfig.priColor);
}
