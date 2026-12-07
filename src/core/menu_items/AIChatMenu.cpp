#include "AIChatMenu.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/utils.h"
#include <interface.h>

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <vector>

// GEMINI_API_KEY is injected at build time from a GitHub Actions secret
// (see platformio.ini / the workflow's "Inject API secrets" step).
#ifndef GEMINI_API_KEY
#define GEMINI_API_KEY "SET_ME"
#endif

// Models to try, in order. "...-latest" are Google's aliases that always point
// at the current model, so they keep working when Google retires an old one.
// If one model is busy (HTTP 503 "high demand") or out of quota (429), the
// next one is tried automatically.
static const char *GEMINI_MODELS[] = {
    "gemini-flash-latest",
    "gemini-flash-lite-latest",
    "gemini-3.5-flash-lite",
};
static const int GEMINI_MODEL_COUNT = sizeof(GEMINI_MODELS) / sizeof(GEMINI_MODELS[0]);

// NOTE: Bruce only ships the small built-in font (font 1). Every text here is
// drawn with font 1 and made bigger with setTextSize().

// ============================================================================
// Look
// ============================================================================
static uint16_t C_BG, C_BUBBLE, C_TEXT, C_DIM, C_BLUE, C_PURPLE, C_PINK;

static void initColors() {
    C_BG = tft.color565(14, 16, 22);       // near-black, slightly blue
    C_BUBBLE = tft.color565(40, 44, 58);   // your question
    C_TEXT = tft.color565(232, 234, 237);  // answer text
    C_DIM = tft.color565(140, 146, 160);   // hints
    C_BLUE = tft.color565(66, 133, 244);
    C_PURPLE = tft.color565(155, 114, 203);
    C_PINK = tft.color565(217, 101, 112);
}

static const int HEADER_H = 28;
static const int FOOTER_H = 16;
static const int LINE_H = 11;
static const int TEXT_X = 10;

// Gemini-style four-point sparkle.
static void drawSparkle(int x, int y, int s) {
    int w = max(2, s / 4);
    tft.fillTriangle(x, y - s, x - w, y, x + w, y, C_BLUE);   // top
    tft.fillTriangle(x, y + s, x - w, y, x + w, y, C_BLUE);   // bottom
    tft.fillTriangle(x - s, y, x, y - w, x, y + w, C_PURPLE); // left
    tft.fillTriangle(x + s, y, x, y - w, x, y + w, C_PINK);   // right
}

static void drawHeader() {
    tft.fillRect(0, 0, tftWidth, HEADER_H, C_BG);
    drawSparkle(18, 14, 8);
    tft.setTextDatum(ML_DATUM);
    tft.setTextSize(2);
    tft.setTextColor(C_TEXT);
    tft.drawString("Gemini", 32, 15, 1);
    // thin blue -> purple -> pink line under the header
    int third = tftWidth / 2;
    tft.fillRectHGradient(0, HEADER_H - 2, third, 2, C_BLUE, C_PURPLE);
    tft.fillRectHGradient(third, HEADER_H - 2, tftWidth - third, 2, C_PURPLE, C_PINK);
}

static void drawFooter(const String &hint) {
    tft.fillRect(0, tftHeight - FOOTER_H, tftWidth, FOOTER_H, C_BG);
    tft.setTextDatum(MC_DATUM);
    tft.setTextSize(1);
    tft.setTextColor(C_DIM);
    tft.drawString(hint, tftWidth / 2, tftHeight - FOOTER_H / 2, 1);
}

// ============================================================================
// Text helpers
// ============================================================================

// The screen font only has plain ASCII. Replace anything else (emoji, curly
// quotes, Arabic...) and strip simple markdown so the reply stays readable.
static String cleanForScreen(const String &in) {
    String out;
    out.reserve(in.length());
    for (size_t i = 0; i < in.length(); i++) {
        uint8_t c = (uint8_t)in[i];
        if (c == '*' || c == '#' || c == '`') continue; // markdown noise
        if (c == '\r') continue;
        if (c == '\n' || (c >= 32 && c < 127)) out += (char)c;
        else if (c >= 0xC0) out += '?'; // first byte of a multi-byte UTF-8 char
    }
    return out;
}

// Splits text into lines of at most maxChars, on word boundaries and '\n'.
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
    // drop trailing empty lines
    while (!lines.empty() && lines.back().length() == 0) lines.pop_back();
    return lines;
}

// ============================================================================
// Gemini request
// ============================================================================

struct Turn {
    String question;
    String answer;
};
static std::vector<Turn> g_history; // last few exchanges, so Gemini remembers the chat
static const int HISTORY_KEEP = 3;

// One request to one model. `code` gets the HTTP status (or a negative
// connection error) so the caller can decide whether to try again.
static String askGeminiOnce(const char *model, const String &prompt, int &code) {
    WiFiClientSecure client;
    client.setInsecure(); // skip certificate validation -- simplest option for a hobby project
    HTTPClient https;
    https.setTimeout(60000); // newer models can "think" for a while before answering
    https.setConnectTimeout(15000);
    https.useHTTP10(true); // no chunked encoding -> we can parse straight from the stream

    String url = String("https://generativelanguage.googleapis.com/v1beta/models/") + model +
                 ":generateContent?key=" + GEMINI_API_KEY;

    if (!https.begin(client, url)) {
        code = -1;
        return "Could not start the connection.";
    }
    https.addHeader("Content-Type", "application/json");

    JsonDocument reqDoc;
    reqDoc["system_instruction"]["parts"][0]["text"] =
        "You are shown on a tiny 240x240 screen. Answer in plain English text only: "
        "no markdown, no emoji, no tables.";
    JsonArray contents = reqDoc["contents"].to<JsonArray>();
    for (auto &t : g_history) {
        JsonObject u = contents.add<JsonObject>();
        u["role"] = "user";
        u["parts"][0]["text"] = t.question;
        JsonObject m = contents.add<JsonObject>();
        m["role"] = "model";
        m["parts"][0]["text"] = t.answer;
    }
    JsonObject q = contents.add<JsonObject>();
    q["role"] = "user";
    q["parts"][0]["text"] = prompt;
    String body;
    serializeJson(reqDoc, body);

    code = https.POST(body);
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
                code = -100; // not a real answer
            }
        } else {
            result = String("Could not read Gemini's reply (") + err.c_str() + ").";
            code = -101;
        }
    } else if (code < 0) {
        result = "Connection failed (" + https.errorToString(code) + ").\nCheck WiFi and try again.";
    } else {
        // Show Google's own error message -- it says exactly what is wrong.
        String resp = https.getString();
        JsonDocument errDoc;
        String msg = "";
        if (!deserializeJson(errDoc, resp)) {
            const char *m = errDoc["error"]["message"];
            if (m) msg = m;
        }
        result = "Error HTTP " + String(code) + "\n" + msg;
        if (code == 400 || code == 403) result += "\n(Check the GEMINI_API_KEY secret.)";
        if (code == 429) result += "\n(Quota used up. Wait a bit.)";
    }
    https.end();
    Serial.println("[AIChat] " + String(model) + " HTTP " + String(code) + " -> " + result.substring(0, 200));
    return result;
}

static void drawThinking(const String &detail) {
    int y = tftHeight - FOOTER_H - 22;
    tft.fillRect(0, y - 10, tftWidth, 20, C_BG);
    drawSparkle(TEXT_X + 6, y, 6);
    tft.setTextDatum(ML_DATUM);
    tft.setTextSize(1);
    tft.setTextColor(C_DIM);
    tft.drawString("Thinking... " + detail, TEXT_X + 18, y, 1);
}

// Tries each model; busy/overloaded models get one quick retry, then we move
// on to the next model. Returns true if `out` is a real answer.
static bool askGemini(const String &prompt, String &out) {
    if (WiFi.status() != WL_CONNECTED) {
        out = "No WiFi.\nConnect from the WiFi menu first, then try again.";
        return false;
    }
    if (String(GEMINI_API_KEY) == "SET_ME" || String(GEMINI_API_KEY).startsWith("__")) {
        out = "No API key in this build.\nCheck the GEMINI_API_KEY secret on GitHub, then rebuild.";
        return false;
    }

    for (int m = 0; m < GEMINI_MODEL_COUNT; m++) {
        for (int attempt = 0; attempt < 2; attempt++) {
            drawThinking(m == 0 && attempt == 0 ? "" : "(retrying)");
            int code = 0;
            out = askGeminiOnce(GEMINI_MODELS[m], prompt, code);

            if (code == 200) return true;
            if (code == 400 || code == 401 || code == 403) return false; // key problem
            bool retryable = (code == 500 || code == 502 || code == 503 || code == 504 || code < 0);
            if (!retryable) break; // 404 / 429 / others -> next model
            if (attempt == 0) delay(2000);
        }
    }
    return false; // every model failed: `out` holds the last error
}

// ============================================================================
// Chat screen
// ============================================================================

struct ChatLine {
    String text;
    uint8_t kind; // 0 = your question (bubble), 1 = gap, 2 = answer, 3 = error
};

static std::vector<ChatLine> buildLines(const String &question, const String &answer, bool ok) {
    std::vector<ChatLine> out;
    const int bubbleChars = 28;
    const int answerChars = (tftWidth - TEXT_X - 14) / 6;
    for (auto &l : wrapLines(cleanForScreen(question), bubbleChars)) out.push_back({l, 0});
    out.push_back({"", 1});
    if (answer.length()) {
        for (auto &l : wrapLines(cleanForScreen(answer), answerChars)) out.push_back({l, (uint8_t)(ok ? 2 : 3)});
    }
    return out;
}

// Draws the conversation starting at line `scroll`.
static void drawChat(const std::vector<ChatLine> &lines, int scroll, int visible) {
    const int top = HEADER_H + 6;
    tft.fillRect(0, HEADER_H, tftWidth, tftHeight - HEADER_H - FOOTER_H, C_BG);

    // your question: a rounded bubble on the right
    int qFirst = -1, qLast = -1, qMaxLen = 0;
    for (int i = 0; i < (int)lines.size(); i++) {
        if (lines[i].kind != 0) continue;
        if (qFirst < 0) qFirst = i;
        qLast = i;
        qMaxLen = max(qMaxLen, (int)lines[i].text.length());
    }
    int bubbleW = qMaxLen * 6 + 16;
    int bubbleX = tftWidth - 8 - bubbleW;
    if (qFirst >= 0) {
        int y0 = top + (qFirst - scroll) * LINE_H - 4;
        int y1 = top + (qLast - scroll + 1) * LINE_H + 2;
        int clipTop = HEADER_H + 2, clipBot = tftHeight - FOOTER_H - 2;
        y0 = max(y0, clipTop);
        y1 = min(y1, clipBot);
        if (y1 > y0) tft.fillRoundRect(bubbleX, y0, bubbleW, y1 - y0, 8, C_BUBBLE);
    }

    bool sparkleDrawn = false;
    for (int i = 0; i < visible && scroll + i < (int)lines.size(); i++) {
        const ChatLine &l = lines[scroll + i];
        int y = top + i * LINE_H;
        tft.setTextSize(1);
        tft.setTextDatum(TL_DATUM);
        if (l.kind == 0) {
            tft.setTextColor(C_TEXT);
            tft.drawString(l.text, bubbleX + 8, y, 1);
        } else if (l.kind == 2 || l.kind == 3) {
            if (!sparkleDrawn && scroll + i > 0 && lines[scroll + i - 1].kind == 1) {
                drawSparkle(TEXT_X - 2, y + 3, 4); // small sparkle before the answer
                sparkleDrawn = true;
            }
            tft.setTextColor(l.kind == 2 ? C_TEXT : C_PINK);
            tft.drawString(l.text, TEXT_X + 6, y, 1);
        }
    }

    // scrollbar
    int total = lines.size();
    if (total > visible) {
        int trackTop = HEADER_H + 4, trackH = tftHeight - HEADER_H - FOOTER_H - 8;
        int thumbH = max(10, trackH * visible / total);
        int thumbY = trackTop + (trackH - thumbH) * scroll / max(1, total - visible);
        tft.fillRoundRect(tftWidth - 4, trackTop, 3, trackH, 1, C_BUBBLE);
        tft.fillRoundRect(tftWidth - 4, thumbY, 3, thumbH, 1, C_PURPLE);
    }
}

// Welcome screen shown before the first question.
static void drawWelcome() {
    tft.fillScreen(C_BG);
    drawHeader();
    drawSparkle(tftWidth / 2, tftHeight / 2 - 22, 22);
    tft.setTextDatum(MC_DATUM);
    tft.setTextSize(2);
    tft.setTextColor(C_TEXT);
    tft.drawString("Hello!", tftWidth / 2, tftHeight / 2 + 18, 1);
    tft.setTextSize(1);
    tft.setTextColor(C_DIM);
    tft.drawString("Press OK to ask anything", tftWidth / 2, tftHeight / 2 + 40, 1);
    drawFooter("OK: ask   BACK: exit");
}

void AIChatMenu::optionsMenu() {
    typeScreen();
    tft.setTextSize(FM); // give the rest of Bruce its normal text size back
    tft.setTextDatum(TL_DATUM);
}

// Flow: OK opens Bruce's normal on-screen keyboard (same as the WiFi
// password one). After the answer: UP/DOWN scroll, LEFT/RIGHT jump a page,
// OK asks a follow-up question, BACK leaves.
void AIChatMenu::typeScreen() {
    initColors();
    g_history.clear(); // new chat every time the menu is opened

    // Ignore the OK press that opened this menu.
    delay(200);
    check(SelPress);

    drawWelcome();
    std::vector<ChatLine> lines;
    const int visible = (tftHeight - HEADER_H - FOOTER_H - 10) / LINE_H;
    int scroll = 0;
    bool hasChat = false;

    while (true) {
        if (check(EscPress)) break;

        if (check(SelPress)) {
            // give the keyboard Bruce's normal text settings
            tft.setTextSize(FM);
            tft.setTextDatum(TL_DATUM);
            tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
            String q = keyboard("", 200, "Ask Gemini:");
            if (q == "\x1B") { // cancelled the keyboard
                if (hasChat) {
                    tft.fillScreen(C_BG);
                    drawHeader();
                    drawChat(lines, scroll, visible);
                    drawFooter("OK: ask   BACK: exit");
                } else {
                    drawWelcome();
                }
                continue;
            }
            q.trim();
            if (q.length() == 0) {
                if (!hasChat) drawWelcome();
                continue;
            }

            // show the question right away, then wait for the answer
            tft.fillScreen(C_BG);
            drawHeader();
            lines = buildLines(q, "", true);
            scroll = 0;
            drawChat(lines, scroll, visible);
            drawFooter("please wait");

            String answer;
            bool ok = askGemini(q, answer);
            if (ok) {
                g_history.push_back({q, answer.substring(0, 800)});
                if ((int)g_history.size() > HISTORY_KEEP) g_history.erase(g_history.begin());
            }
            lines = buildLines(q, answer, ok);
            scroll = 0;
            hasChat = true;
            drawChat(lines, scroll, visible);
            drawFooter("OK: ask more   BACK: exit");
            continue;
        }

        if (hasChat) {
            int maxScroll = max(0, (int)lines.size() - visible);
            int old = scroll;
            if (check(DownPress)) scroll = min(maxScroll, scroll + 1);
            if (check(UpPress)) scroll = max(0, scroll - 1);
            if (check(NextPress)) scroll = min(maxScroll, scroll + visible - 1);
            if (check(PrevPress)) scroll = max(0, scroll - (visible - 1));
            if (scroll != old) drawChat(lines, scroll, visible);
        }
        delay(10);
    }
}

// Kept for the header file; the answer is now shown inside typeScreen().
void AIChatMenu::replyScreen(const String &reply) { (void)reply; }

void AIChatMenu::drawIcon(float scale) {
    clearIconArea();
    int r = max(6, (int)(scale * 25));
    tft.drawCircle(iconCenterX, iconCenterY, r, bruceConfig.priColor);
    tft.fillCircle(iconCenterX - r / 2, iconCenterY, 3, bruceConfig.priColor);
    tft.fillCircle(iconCenterX + r / 2, iconCenterY, 3, bruceConfig.priColor);
    tft.drawCircle(iconCenterX, iconCenterY + r / 3, r / 2, bruceConfig.priColor);
}
