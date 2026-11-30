#include "AIChatMenu.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/utils.h"
#include <interface.h>

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

// GEMINI_API_KEY is injected at build time from a GitHub Actions secret
// (see platformio.ini / the workflow's "Inject API secrets" step). This
// fallback only exists so the file still compiles if you forget that step
// -- it will just fail at runtime with an auth error, not expose anything.
#ifndef GEMINI_API_KEY
#define GEMINI_API_KEY "SET_ME"
#endif

static const char CHARSET[] = " abcdefghijklmnopqrstuvwxyz0123456789.,?!-";
static const int CHARSET_LEN = sizeof(CHARSET) - 1; // -1 drops the trailing '\0'

// Breaks a long reply into screen-width chunks so drawString (which doesn't
// wrap on its own) doesn't just run text off the edge.
static void drawWrapped(const String &text, int x, int yStart, int lineH, int maxChars, int maxLines) {
    int pos = 0;
    int line = 0;
    while (pos < (int)text.length() && line < maxLines) {
        int len = min(maxChars, (int)text.length() - pos);
        tft.drawString(text.substring(pos, pos + len), x, yStart + line * lineH, 1);
        pos += len;
        line++;
    }
}

static String askGemini(const String &prompt) {
    if (WiFi.status() != WL_CONNECTED) { return "No WiFi. Connect from the WiFi menu first, then try again."; }

    WiFiClientSecure client;
    client.setInsecure(); // skip certificate validation -- simplest option for a hobby project
    HTTPClient https;

    String url =
        String("https://generativelanguage.googleapis.com/v1beta/models/gemini-2.0-flash:generateContent?key="
        ) + GEMINI_API_KEY;

    if (!https.begin(client, url)) { return "Could not start the connection."; }
    https.addHeader("Content-Type", "application/json");

    DynamicJsonDocument reqDoc(1024);
    JsonArray contents = reqDoc.createNestedArray("contents");
    JsonObject c0 = contents.createNestedObject();
    JsonArray parts = c0.createNestedArray("parts");
    parts.createNestedObject()["text"] = prompt;
    String body;
    serializeJson(reqDoc, body);

    int code = https.POST(body);
    String result;
    if (code == 200) {
        String resp = https.getString();
        DynamicJsonDocument respDoc(8192);
        DeserializationError err = deserializeJson(respDoc, resp);
        if (!err) {
            const char *txt = respDoc["candidates"][0]["content"]["parts"][0]["text"];
            result = txt ? String(txt) : "(empty reply)";
        } else {
            result = "Could not read Gemini's reply.";
        }
    } else {
        result = "Request failed (HTTP " + String(code) + ").";
    }
    https.end();
    return result;
}

void AIChatMenu::optionsMenu() {
    typeScreen();
    addOptionToMainMenu();
}

void AIChatMenu::typeScreen() {
    String message = "";
    int charIndex = 1; // start on 'a', index 0 is space

    bool selHeld = false, escHeld = false;
    uint32_t selPressStart = 0, escPressStart = 0;
    const uint16_t LONG_MS = 600;

    bool typing = true;
    bool redraw = true;

    while (typing) {
        if (redraw) {
            tft.fillScreen(TFT_BLACK);
            tft.setTextColor(TFT_WHITE, TFT_BLACK);
            tft.setTextDatum(TL_DATUM);
            tft.drawString("AI Chat (Gemini)", 8, 6, 2);

            String preview = message;
            if (preview.length() > 30) preview = "..." + preview.substring(preview.length() - 27);
            tft.drawString(preview, 8, 32, 2);

            tft.drawRect(tftWidth / 2 - 22, tftHeight / 2 - 22, 44, 44, TFT_CYAN);
            tft.setTextDatum(MC_DATUM);
            String ch = (CHARSET[charIndex] == ' ') ? "_" : String(CHARSET[charIndex]);
            tft.drawString(ch, tftWidth / 2, tftHeight / 2, 4);

            tft.setTextDatum(TL_DATUM);
            tft.drawString("UP/DOWN: letter", 8, tftHeight - 52, 1);
            tft.drawString("OK: add   hold OK: send", 8, tftHeight - 36, 1);
            tft.drawString("BACK: del hold BACK: cancel", 8, tftHeight - 20, 1);
            redraw = false;
        }

        if (check(NextPress)) {
            charIndex = (charIndex + 1) % CHARSET_LEN;
            redraw = true;
            delay(120);
        }
        if (check(PrevPress)) {
            charIndex = (charIndex - 1 + CHARSET_LEN) % CHARSET_LEN;
            redraw = true;
            delay(120);
        }

        if (check(SelPress)) {
            if (!selHeld) {
                selHeld = true;
                selPressStart = millis();
            }
        } else if (selHeld) {
            selHeld = false;
            if (millis() - selPressStart >= LONG_MS) {
                // long press -> send to Gemini
                tft.fillScreen(TFT_BLACK);
                tft.setTextColor(TFT_WHITE, TFT_BLACK);
                tft.setTextDatum(MC_DATUM);
                tft.drawString("Asking Gemini...", tftWidth / 2, tftHeight / 2, 2);
                String reply = askGemini(message);
                replyScreen(reply);
                message = "";
            } else {
                // short press -> append the selected character
                message += CHARSET[charIndex];
            }
            redraw = true;
        }

        if (check(EscPress)) {
            if (!escHeld) {
                escHeld = true;
                escPressStart = millis();
            }
        } else if (escHeld) {
            escHeld = false;
            if (millis() - escPressStart >= LONG_MS) {
                typing = false; // cancel out of the whole screen
            } else if (message.length() > 0) {
                message.remove(message.length() - 1); // backspace
            }
            redraw = true;
        }

        delay(10);
    }
}

void AIChatMenu::replyScreen(const String &reply) {
    tft.fillScreen(TFT_BLACK);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.setTextDatum(TL_DATUM);
    tft.drawString("Gemini:", 8, 6, 2);
    drawWrapped(reply, 8, 30, 12, 26, 10);
    tft.drawString("BACK to continue", 8, tftHeight - 16, 1);

    bool waiting = true;
    while (waiting) {
        if (check(EscPress)) waiting = false;
        delay(10);
    }
}

void AIChatMenu::drawIcon(float scale) {
    clearIconArea();
    int r = max(6, (int)(scale * 25));
    tft.drawCircle(iconCenterX, iconCenterY, r, bruceConfig.priColor);
    tft.fillCircle(iconCenterX - r / 2, iconCenterY, 3, bruceConfig.priColor);
    tft.fillCircle(iconCenterX + r / 2, iconCenterY, 3, bruceConfig.priColor);
    tft.drawCircle(iconCenterX, iconCenterY + r / 3, r / 2, bruceConfig.priColor);
}
