#include "AIChatMenu.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/utils.h"
#include <interface.h>

#include <ArduinoJson.h>
#include <vector>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

// GEMINI_API_KEY is injected at build time from a GitHub Actions secret
// (see platformio.ini / the workflow's "Inject API secrets" step).
#ifndef GEMINI_API_KEY
#define GEMINI_API_KEY "SET_ME"
#endif

// "gemini-flash-latest" is Google's alias that always points at the current
// Flash model, so this keeps working when Google retires an old model.
// (The old "gemini-2.0-flash" was shut down in 2026 -> HTTP 404.)
#ifndef GEMINI_MODEL
#define GEMINI_MODEL "gemini-flash-latest"
#endif

static const char CHARSET[] = " abcdefghijklmnopqrstuvwxyz0123456789.,?!-'";
static const int CHARSET_LEN = sizeof(CHARSET) - 1; // -1 drops the trailing '\0'

// ---------------------------------------------------------------------------
// Text helpers
// ---------------------------------------------------------------------------

// The screen font only has plain ASCII. Replace anything else (emoji, curly
// quotes, Arabic...) and strip simple markdown so the reply stays readable.
static String cleanForScreen(const String &in) {
    String out;
    out.reserve(in.length());
    for (size_t i = 0; i < in.length(); i++) {
        uint8_t c = (uint8_t)in[i];
        if (c == '*' || c == '#' || c == '`') continue; // markdown noise
        if (c == '\r') continue;
        if (c == '\n' || (c >= 32 && c < 127)) {
            out += (char)c;
        } else if (c >= 0xC0) {
            out += '?'; // first byte of a multi-byte UTF-8 char
        }
        // continuation bytes (0x80-0xBF) are dropped
    }
    return out;
}

// Splits text into screen lines: breaks on '\n' and wraps on word boundaries.
static std::vector<String> wrapLines(const String &text, int maxChars) {
    std::vector<String> lines;
    String line = "";
    String word = "";
    auto flushWord = [&]() {
        while ((int)word.length() > maxChars) { // very long word: hard split
            if (line.length()) {
                lines.push_back(line);
                line = "";
            }
            lines.push_back(word.substring(0, maxChars));
            word = word.substring(maxChars);
        }
        if (word.length() == 0) return;
        if (line.length() == 0) line = word;
        else if ((int)(line.length() + 1 + word.length()) <= maxChars) line += " " + word;
        else {
            lines.push_back(line);
            line = word;
        }
        word = "";
    };
    for (size_t i = 0; i < text.length(); i++) {
        char c = text[i];
        if (c == '\n') {
            flushWord();
            lines.push_back(line);
            line = "";
        } else if (c == ' ') {
            flushWord();
        } else {
            word += c;
        }
    }
    flushWord();
    if (line.length()) lines.push_back(line);
    return lines;
}

// ---------------------------------------------------------------------------
// Gemini request
// ---------------------------------------------------------------------------

static String askGemini(const String &prompt) {
    if (WiFi.status() != WL_CONNECTED) { return "No WiFi.\nConnect from the WiFi menu first, then try again."; }
    if (String(GEMINI_API_KEY) == "SET_ME" || String(GEMINI_API_KEY).startsWith("__")) {
        return "No API key in this build.\nCheck the GEMINI_API_KEY secret on GitHub, then rebuild.";
    }

    WiFiClientSecure client;
    client.setInsecure(); // skip certificate validation -- simplest option for a hobby project
    HTTPClient https;
    https.setTimeout(60000);        // newer models can "think" for a while before answering
    https.setConnectTimeout(15000);
    https.useHTTP10(true);          // no chunked encoding -> we can parse straight from the stream

    String url = String("https://generativelanguage.googleapis.com/v1beta/models/") + GEMINI_MODEL +
                 ":generateContent?key=" + GEMINI_API_KEY;

    if (!https.begin(client, url)) { return "Could not start the connection."; }
    https.addHeader("Content-Type", "application/json");

    JsonDocument reqDoc;
    reqDoc["system_instruction"]["parts"][0]["text"] =
        "You are shown on a tiny 240x240 screen. Answer in plain English text only: "
        "no markdown, no emoji, no tables.";
    reqDoc["contents"][0]["role"] = "user";
    reqDoc["contents"][0]["parts"][0]["text"] = prompt;
    String body;
    serializeJson(reqDoc, body);

    int code = https.POST(body);
    String result;

    if (code == 200) {
        // Only keep the fields we need -- the full reply has lots of metadata.
        JsonDocument filter;
        filter["candidates"][0]["content"]["parts"][0]["text"] = true;
        filter["candidates"][0]["content"]["parts"][0]["thought"] = true;
        filter["candidates"][0]["finishReason"] = true;
        filter["promptFeedback"]["blockReason"] = true;

        JsonDocument respDoc;
        DeserializationError err =
            deserializeJson(respDoc, https.getStream(), DeserializationOption::Filter(filter));
        if (!err) {
            JsonArray parts = respDoc["candidates"][0]["content"]["parts"];
            for (JsonObject p : parts) {
                if (p["thought"] | false) continue; // skip "thinking" parts, show only the answer
                const char *t = p["text"];
                if (t) result += t;
            }
            if (result.length() == 0) {
                const char *block = respDoc["promptFeedback"]["blockReason"];
                const char *fin = respDoc["candidates"][0]["finishReason"];
                result = "(empty reply";
                if (block) result += String(", blocked: ") + block;
                if (fin) result += String(", ") + fin;
                result += ")";
            }
        } else {
            result = String("Could not read Gemini's reply (") + err.c_str() + ").";
        }
    } else if (code < 0) {
        result = "Connection failed (" + https.errorToString(code) + ").\nCheck WiFi and try again.";
    } else {
        // Show Google's own error message -- it says exactly what is wrong
        // (bad key, model not found, quota, ...).
        String resp = https.getString();
        JsonDocument errDoc;
        String msg = "";
        if (!deserializeJson(errDoc, resp)) {
            const char *m = errDoc["error"]["message"];
            if (m) msg = m;
        }
        result = "Gemini error HTTP " + String(code) + "\n" + msg;
        if (code == 400 || code == 403) result += "\n(Check the GEMINI_API_KEY secret.)";
        if (code == 404) result += "\n(Model name not found.)";
        if (code == 429) result += "\n(Too many requests / quota. Wait a bit.)";
    }
    https.end();
    Serial.println("[AIChat] HTTP " + String(code) + " -> " + result.substring(0, 200));
    return result;
}

// ---------------------------------------------------------------------------
// Screens
// ---------------------------------------------------------------------------

void AIChatMenu::optionsMenu() {
    typeScreen();
    addOptionToMainMenu();
}

// Controls (all single presses, no long-press needed):
//   UP / DOWN  : change letter
//   RIGHT      : add the letter
//   LEFT       : delete last letter
//   OK         : send to Gemini
//   BACK       : exit
void AIChatMenu::typeScreen() {
    String message = "";
    int charIndex = 1; // start on 'a', index 0 is space

    bool typing = true;
    bool redraw = true;

    // Ignore the OK press that opened this menu.
    delay(200);
    check(SelPress);

    while (typing) {
        if (redraw) {
            tft.fillScreen(TFT_BLACK);
            tft.setTextColor(TFT_WHITE, TFT_BLACK);
            tft.setTextDatum(TL_DATUM);
            tft.drawString("AI Chat (Gemini)", 8, 6, 2);

            // last 2 lines of what has been typed so far
            String preview = message + "_";
            const int LINE_CHARS = 26;
            if ((int)preview.length() > LINE_CHARS * 2)
                preview = preview.substring(preview.length() - LINE_CHARS * 2);
            tft.drawString(preview.substring(0, min((int)preview.length(), LINE_CHARS)), 8, 30, 2);
            if ((int)preview.length() > LINE_CHARS) tft.drawString(preview.substring(LINE_CHARS), 8, 48, 2);

            tft.drawRect(tftWidth / 2 - 22, tftHeight / 2 - 12, 44, 44, TFT_CYAN);
            tft.setTextDatum(MC_DATUM);
            String ch = (CHARSET[charIndex] == ' ') ? "_" : String(CHARSET[charIndex]);
            tft.drawString(ch, tftWidth / 2, tftHeight / 2 + 10, 4);

            tft.setTextDatum(TL_DATUM);
            tft.drawString("UP/DOWN: letter  RIGHT: add", 8, tftHeight - 52, 1);
            tft.drawString("LEFT: delete     OK: send", 8, tftHeight - 36, 1);
            tft.drawString("BACK: exit", 8, tftHeight - 20, 1);
            redraw = false;
        }

        if (check(UpPress)) {
            charIndex = (charIndex - 1 + CHARSET_LEN) % CHARSET_LEN;
            redraw = true;
        }
        if (check(DownPress)) {
            charIndex = (charIndex + 1) % CHARSET_LEN;
            redraw = true;
        }
        if (check(NextPress)) { // RIGHT -> add letter
            message += CHARSET[charIndex];
            redraw = true;
        }
        if (check(PrevPress)) { // LEFT -> backspace
            if (message.length() > 0) message.remove(message.length() - 1);
            redraw = true;
        }
        if (check(SelPress)) { // OK -> send
            String toSend = message;
            toSend.trim();
            if (toSend.length() > 0) {
                tft.fillScreen(TFT_BLACK);
                tft.setTextColor(TFT_WHITE, TFT_BLACK);
                tft.setTextDatum(MC_DATUM);
                tft.drawString("Asking Gemini...", tftWidth / 2, tftHeight / 2, 2);
                String reply = askGemini(toSend);
                replyScreen(reply);
                message = "";
            }
            redraw = true;
        }
        if (check(EscPress)) typing = false;

        delay(10);
    }
}

// Scrollable reply: UP/DOWN scroll, BACK (or OK) returns to typing.
void AIChatMenu::replyScreen(const String &reply) {
    const int LINE_H = 12;
    const int TOP = 26;
    const int MAX_CHARS = (tftWidth - 16) / 6; // font 1 is 6px wide
    const int VISIBLE = (tftHeight - TOP - 20) / LINE_H;

    std::vector<String> lines = wrapLines(cleanForScreen(reply), MAX_CHARS);
    int maxScroll = max(0, (int)lines.size() - VISIBLE);
    int scroll = 0;
    bool redraw = true;

    while (true) {
        if (redraw) {
            tft.fillScreen(TFT_BLACK);
            tft.setTextColor(TFT_WHITE, TFT_BLACK);
            tft.setTextDatum(TL_DATUM);
            tft.drawString("Gemini:", 8, 6, 2);
            for (int i = 0; i < VISIBLE && scroll + i < (int)lines.size(); i++) {
                tft.drawString(lines[scroll + i], 8, TOP + i * LINE_H, 1);
            }
            String footer = "BACK: done";
            if (maxScroll > 0) footer += "  UP/DOWN: scroll " + String(scroll + 1) + "/" + String(maxScroll + 1);
            tft.drawString(footer, 8, tftHeight - 14, 1);
            redraw = false;
        }

        if (check(DownPress) || check(NextPress)) {
            if (scroll < maxScroll) {
                scroll++;
                redraw = true;
            }
        }
        if (check(UpPress) || check(PrevPress)) {
            if (scroll > 0) {
                scroll--;
                redraw = true;
            }
        }
        if (check(EscPress) || check(SelPress)) break;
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
