#include "ChatMenu.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/phone_ui.h"
#include <globals.h>
#include <interface.h>

#include <ArduinoJson.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <vector>

// ============================================================================
// Settings you may want to change
// ============================================================================

// Free public broker by EMQX. Port 8883 = encrypted (TLS), no account needed.
// You can switch to your own HiveMQ Cloud / EMQX Cloud broker from the
// Chat -> Settings screen (no rebuild needed).
static const char *DEFAULT_HOST = "broker.emqx.io";
static const uint16_t DEFAULT_PORT = 8883;

// All messages go to  TOPIC_PREFIX + <room code>
static const char *TOPIC_PREFIX = "bruce-pager/";

// LED that blinks on a new message. GPIO 2 is the small blue LED on most
// ESP32 boards (it is also the IR transmitter pin -- blinking it is harmless).
// Put -1 here to turn the LED blinking off.
#ifndef CHAT_LED_PIN
#define CHAT_LED_PIN 2
#endif

// Speaker (PAM8403 input), same pin the notification chime uses.
#ifndef CHAT_BUZZER_PIN
#define CHAT_BUZZER_PIN 22
#endif

// Quick messages (RIGHT button). Plain ASCII only: the screen font has no Arabic.
static const char *QUICK_MSGS[] = {
    "Kalemni",          // call me
    "Ana gai",          // on my way
    "Ana wasalt",       // I arrived
    "Tamam",            // ok
    "Mashy",            // alright
    "Estana shwaya",    // wait a bit
    "Mesh fady dlw2ty", // busy now
    "Enta fein?",       // where are you?
    "Rod 3alaya",       // answer me
    "Ok",
};
static const int QUICK_COUNT = sizeof(QUICK_MSGS) / sizeof(QUICK_MSGS[0]);

// ============================================================================
// Shared state (UI task <-> MQTT background task)
// ============================================================================
struct ChatCfg {
    String name;
    String room;
    String host;
    String user;
    String pass;
    uint16_t port = DEFAULT_PORT;
    bool on = true;
};

struct ChatMsg {
    String from;
    String text;
    uint32_t atMs;
    bool mine;
};

enum ChatState : uint8_t { ST_OFF, ST_NO_ROOM, ST_NO_WIFI, ST_CONNECTING, ST_ONLINE, ST_ERROR };

static ChatCfg g_cfg;
static std::vector<ChatMsg> g_msgs;     // oldest first, last MAX_MSGS kept
static std::vector<String> g_outbox;    // JSON payloads waiting to be published
static const int MAX_MSGS = 30;
static SemaphoreHandle_t g_lock = nullptr;
static TaskHandle_t g_task = nullptr;
static volatile ChatState g_state = ST_OFF;
static volatile int g_lastRc = 0;           // PubSubClient state() after a failed connect
static volatile bool g_reconnect = false;   // settings changed -> reconnect
static volatile bool g_newIncoming = false; // for the open Chat screen
static volatile bool g_chatOpen = false;    // Chat screen open -> no home banner
static volatile int g_blinkLeft = 0;        // LED toggles left
static String g_myId;                       // unique per device, to skip our own echo

static void chatLock() {
    if (!g_lock) g_lock = xSemaphoreCreateMutex();
    xSemaphoreTake(g_lock, portMAX_DELAY);
}
static void chatUnlock() { xSemaphoreGive(g_lock); }

static ChatCfg cfgCopy() {
    chatLock();
    ChatCfg c = g_cfg;
    chatUnlock();
    return c;
}

static void loadCfg() {
    Preferences p;
    p.begin("mqttchat", true);
    ChatCfg c;
    c.name = p.getString("name", "");
    c.room = p.getString("room", "");
    c.host = p.getString("host", DEFAULT_HOST);
    c.port = p.getUShort("port", DEFAULT_PORT);
    c.user = p.getString("user", "");
    c.pass = p.getString("pass", "");
    c.on = p.getBool("on", true);
    p.end();
    if (c.host.length() == 0) c.host = DEFAULT_HOST;
    if (c.port == 0) c.port = DEFAULT_PORT;
    chatLock();
    g_cfg = c;
    chatUnlock();
}

static void saveCfg(const ChatCfg &c) {
    Preferences p;
    p.begin("mqttchat", false);
    p.putString("name", c.name);
    p.putString("room", c.room);
    p.putString("host", c.host);
    p.putUShort("port", c.port);
    p.putString("user", c.user);
    p.putString("pass", c.pass);
    p.putBool("on", c.on);
    p.end();
    chatLock();
    g_cfg = c;
    chatUnlock();
    g_reconnect = true;
}

static String topicFor(const String &room) { return String(TOPIC_PREFIX) + room; }

static void addMsg(const String &from, const String &text, bool mine) {
    chatLock();
    g_msgs.push_back({from, text, (uint32_t)millis(), mine});
    if ((int)g_msgs.size() > MAX_MSGS) g_msgs.erase(g_msgs.begin());
    chatUnlock();
}

static std::vector<ChatMsg> msgsCopy() {
    chatLock();
    std::vector<ChatMsg> c = g_msgs;
    chatUnlock();
    return c;
}

// ============================================================================
// MQTT background task
// ============================================================================

// Message format: {"id":"<device>","from":"<name>","text":"<message>"}
// Anything that is not that JSON (e.g. typed in a phone app) is shown as is.
static void onMqttMessage(char *topic, uint8_t *payload, unsigned int len) {
    (void)topic;
    String raw;
    raw.reserve(len);
    for (unsigned int i = 0; i < len; i++) raw += (char)payload[i];

    String from = "Phone", text = raw;
    JsonDocument doc;
    if (raw.length() && raw[0] == '{' && !deserializeJson(doc, raw)) {
        const char *id = doc["id"];
        if (id && g_myId == id) return; // our own message coming back
        const char *f = doc["from"];
        const char *t = doc["text"];
        if (f && strlen(f)) from = f;
        if (t) text = t;
    }
    text.trim();
    if (text.length() == 0) return;

    addMsg(from, text, false);
    g_newIncoming = true;
    if (CHAT_LED_PIN >= 0) g_blinkLeft = 12; // 6 blinks
    // Not inside the Chat screen: use the phone-style banner + chime
    // (shows on the home screen, and in the Alerts app).
    if (!g_chatOpen) phoneNotify("Chat", from, text);
}

static void serviceLed() {
    static uint32_t last = 0;
    static bool ledOn = false;
    if (CHAT_LED_PIN < 0) return;
    if (g_blinkLeft <= 0) return;
    if (millis() - last < 150) return;
    last = millis();
    pinMode(CHAT_LED_PIN, OUTPUT);
    ledOn = !ledOn;
    digitalWrite(CHAT_LED_PIN, ledOn ? HIGH : LOW);
    g_blinkLeft = g_blinkLeft - 1;
    if (g_blinkLeft <= 0) {
        digitalWrite(CHAT_LED_PIN, LOW);
        ledOn = false;
    }
}

static void chatTask(void *) {
    WiFiClient plain;
    WiFiClientSecure secure;
    secure.setInsecure(); // encrypted, but no certificate check (simple hobby setup)
    PubSubClient mqtt;
    mqtt.setBufferSize(768);
    mqtt.setKeepAlive(30);
    mqtt.setSocketTimeout(10);
    mqtt.setCallback(onMqttMessage);

    String host, topic;  // must outlive setServer()/subscribe()
    uint32_t retryAt = 0;
    uint32_t backoff = 2000;

    for (;;) {
        serviceLed();

        if (g_reconnect) {
            g_reconnect = false;
            if (mqtt.connected()) mqtt.disconnect();
            retryAt = 0;
            backoff = 2000;
        }

        ChatCfg c = cfgCopy();
        if (!c.on) {
            if (mqtt.connected()) mqtt.disconnect();
            g_state = ST_OFF;
            vTaskDelay(pdMS_TO_TICKS(300));
            continue;
        }
        if (c.room.length() == 0) {
            g_state = ST_NO_ROOM;
            vTaskDelay(pdMS_TO_TICKS(300));
            continue;
        }
        if (WiFi.status() != WL_CONNECTED) {
            if (mqtt.connected()) mqtt.disconnect();
            g_state = ST_NO_WIFI;
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }

        if (!mqtt.connected()) {
            if (g_state == ST_ONLINE) g_state = ST_CONNECTING; // dropped
            if (retryAt && (int32_t)(millis() - retryAt) < 0) {
                vTaskDelay(pdMS_TO_TICKS(50));
                continue;
            }
            g_state = ST_CONNECTING;
            host = c.host;
            topic = topicFor(c.room);
            bool tls = (c.port != 1883); // 1883 = plain, everything else = TLS
            if (tls) mqtt.setClient(secure);
            else mqtt.setClient(plain);
            mqtt.setServer(host.c_str(), c.port);

            bool ok;
            if (c.user.length()) ok = mqtt.connect(g_myId.c_str(), c.user.c_str(), c.pass.c_str());
            else ok = mqtt.connect(g_myId.c_str());

            if (ok && mqtt.subscribe(topic.c_str(), 1)) {
                g_state = ST_ONLINE;
                g_lastRc = 0;
                backoff = 2000;
                retryAt = 0;
                Serial.println("[Chat] online, topic " + topic);
            } else {
                g_lastRc = mqtt.state();
                g_state = ST_ERROR;
                if (mqtt.connected()) mqtt.disconnect();
                Serial.println("[Chat] connect failed, rc=" + String(g_lastRc));
                retryAt = millis() + backoff;
                backoff = backoff * 2;
                if (backoff > 60000) backoff = 60000;
            }
            continue;
        }

        mqtt.loop();

        String out = "";
        chatLock();
        if (!g_outbox.empty()) {
            out = g_outbox.front();
            g_outbox.erase(g_outbox.begin());
        }
        chatUnlock();
        if (out.length()) {
            bool sent = mqtt.publish(topic.c_str(), out.c_str());
            Serial.println(String("[Chat] publish ") + (sent ? "ok" : "FAILED"));
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void chatBackgroundBegin() {
    if (g_task) return;
    if (!g_lock) g_lock = xSemaphoreCreateMutex();
    uint64_t mac = ESP.getEfuseMac();
    char id[24];
    snprintf(id, sizeof(id), "pager-%04X%08X", (unsigned)((mac >> 32) & 0xFFFF), (unsigned)(mac & 0xFFFFFFFF));
    g_myId = id;
    loadCfg();
    // 12 KB stack: enough for the TLS handshake
    xTaskCreatePinnedToCore(chatTask, "mqttChat", 12288, nullptr, 1, &g_task, 0);
}

// Returns false (and does not queue) when we are not connected.
static bool queueSend(const String &text) {
    if (g_state != ST_ONLINE) return false;
    ChatCfg c = cfgCopy();
    JsonDocument doc;
    doc["id"] = g_myId;
    doc["from"] = c.name.length() ? c.name : String("ESP32");
    doc["text"] = text;
    String payload;
    serializeJson(doc, payload);
    chatLock();
    g_outbox.push_back(payload);
    chatUnlock();
    addMsg("me", text, true);
    return true;
}

static String stateText() {
    switch (g_state) {
        case ST_OFF: return "chat off";
        case ST_NO_ROOM: return "no room";
        case ST_NO_WIFI: return "no wifi";
        case ST_CONNECTING: return "connecting";
        case ST_ONLINE: return "online";
        case ST_ERROR:
            if (g_lastRc == 4) return "bad user/pass";
            if (g_lastRc == 5) return "not allowed";
            if (g_lastRc == -2) return "can't reach";
            return "error " + String(g_lastRc);
    }
    return "";
}

// ============================================================================
// Look: old green pager / Nokia LCD
// ============================================================================
static uint16_t C_LCD, C_INK, C_DIM, C_MINE;

static void initColors() {
    C_LCD = tft.color565(167, 199, 128);  // green LCD
    C_INK = tft.color565(28, 40, 24);     // dark pixels
    C_DIM = tft.color565(88, 110, 70);    // faded pixels
    C_MINE = tft.color565(146, 176, 110); // your own messages (darker band)
}

static const int HEADER_H = 22;
static const int FOOTER_H = 14;
static const int LINE_H = 11;

static void drawSignal(int x, int y) {
    int bars = 0;
    if (g_state == ST_ONLINE) bars = 4;
    else if (g_state == ST_CONNECTING) bars = 2;
    else if (g_state == ST_ERROR) bars = 1;
    for (int i = 0; i < 4; i++) {
        int h = 3 + i * 3;
        int bx = x + i * 5;
        if (i < bars) tft.fillRect(bx, y + 12 - h, 3, h, C_LCD);
        else tft.drawRect(bx, y + 12 - h, 3, h, C_DIM);
    }
}

static void drawHeader() {
    tft.fillRect(0, 0, tftWidth, HEADER_H, C_INK);
    drawSignal(6, 4);
    tft.setTextSize(2);
    tft.setTextDatum(ML_DATUM);
    tft.setTextColor(C_LCD, C_INK);
    tft.drawString("PAGER", 32, HEADER_H / 2 + 1, 1);
    tft.setTextSize(1);
    tft.setTextDatum(MR_DATUM);
    tft.drawString(stateText(), tftWidth - 6, HEADER_H / 2, 1);
}

static void drawFooter(const String &hint) {
    tft.fillRect(0, tftHeight - FOOTER_H, tftWidth, FOOTER_H, C_INK);
    tft.setTextSize(1);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(C_LCD, C_INK);
    tft.drawString(hint, tftWidth / 2, tftHeight - FOOTER_H / 2, 1);
}

static void toast(const String &msg) {
    int w = tftWidth - 40, h = 40, x = 20, y = tftHeight / 2 - 20;
    tft.fillRect(x, y, w, h, C_INK);
    tft.drawRect(x + 2, y + 2, w - 4, h - 4, C_LCD);
    tft.setTextSize(1);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(C_LCD, C_INK);
    tft.drawString(msg, tftWidth / 2, y + h / 2, 1);
    delay(1200);
}

// ---- text helpers -----------------------------------------------------------
static std::vector<String> wrapLines(const String &text, int maxChars) {
    std::vector<String> lines;
    String line = "", word = "";
    auto flushWord = [&]() {
        while ((int)word.length() > maxChars) {
            if (line.length()) {
                lines.push_back(line);
                line = "";
            }
            lines.push_back(word.substring(0, maxChars));
            word = word.substring(maxChars);
        }
        if (!word.length()) return;
        if (!line.length()) line = word;
        else if ((int)(line.length() + 1 + word.length()) <= maxChars) line += " " + word;
        else {
            lines.push_back(line);
            line = word;
        }
        word = "";
    };
    for (size_t i = 0; i < text.length(); i++) {
        char ch = text[i];
        if (ch == ' ') flushWord();
        else word += ch;
    }
    flushWord();
    if (line.length()) lines.push_back(line);
    return lines;
}

static String fit(const String &s, int maxChars) {
    if ((int)s.length() <= maxChars) return s;
    return s.substring(0, maxChars - 2) + "..";
}

// ---- inbox ------------------------------------------------------------------
struct InboxLine {
    String text;
    uint8_t kind; // 0 = header of incoming, 1 = header of mine, 2 = text in, 3 = text mine, 4 = gap
};

static std::vector<InboxLine> buildInbox(const std::vector<ChatMsg> &msgs) {
    std::vector<InboxLine> out;
    const int chars = (tftWidth - 20) / 6;
    for (auto &m : msgs) {
        String head = (m.mine ? String("> me") : String("< ") + fit(phoneScreenText(m.from), 20));
        out.push_back({head + "  " + phoneAgo(m.atMs), (uint8_t)(m.mine ? 1 : 0)});
        for (auto &l : wrapLines(phoneScreenText(m.text), chars)) out.push_back({l, (uint8_t)(m.mine ? 3 : 2)});
        out.push_back({"", 4});
    }
    return out;
}

static int visibleLines() { return (tftHeight - HEADER_H - FOOTER_H - 8) / LINE_H; }

static void drawInbox(const std::vector<InboxLine> &lines, int scroll) {
    tft.fillRect(0, HEADER_H, tftWidth, tftHeight - HEADER_H - FOOTER_H, C_LCD);
    const int top = HEADER_H + 4;
    const int vis = visibleLines();
    tft.setTextSize(1);
    tft.setTextDatum(TL_DATUM);

    if (lines.empty()) {
        ChatCfg c = cfgCopy();
        tft.setTextDatum(MC_DATUM);
        tft.setTextColor(C_INK, C_LCD);
        int cy = tftHeight / 2 - 30;
        tft.drawString("No messages yet", tftWidth / 2, cy, 1);
        tft.setTextColor(C_DIM, C_LCD);
        tft.drawString("Room: " + (c.room.length() ? c.room : String("(not set)")), tftWidth / 2, cy + 16, 1);
        tft.drawString("Name: " + (c.name.length() ? c.name : String("(not set)")), tftWidth / 2, cy + 28, 1);
        tft.drawString("OK = type a message", tftWidth / 2, cy + 48, 1);
        tft.drawString("RIGHT = quick messages", tftWidth / 2, cy + 60, 1);
        tft.drawString("LEFT = settings", tftWidth / 2, cy + 72, 1);
        return;
    }

    for (int i = 0; i < vis && scroll + i < (int)lines.size(); i++) {
        const InboxLine &l = lines[scroll + i];
        int y = top + i * LINE_H;
        if (l.kind == 4) continue;
        bool mine = (l.kind == 1 || l.kind == 3);
        if (mine) tft.fillRect(4, y - 1, tftWidth - 12, LINE_H, C_MINE);
        if (l.kind == 0 || l.kind == 1) {
            tft.setTextColor(l.kind == 0 ? C_INK : C_DIM);
            tft.drawString(l.text, 8, y, 1);
        } else {
            tft.setTextColor(C_INK);
            tft.drawString(l.text, 14, y, 1);
        }
    }

    int total = lines.size();
    if (total > vis) {
        int trackTop = HEADER_H + 4, trackH = tftHeight - HEADER_H - FOOTER_H - 8;
        int thumbH = max(10, trackH * vis / total);
        int thumbY = trackTop + (trackH - thumbH) * scroll / max(1, total - vis);
        tft.fillRect(tftWidth - 5, trackTop, 3, trackH, C_MINE);
        tft.fillRect(tftWidth - 5, thumbY, 3, thumbH, C_INK);
    }
}

// ---- new message screen (pager style) ---------------------------------------
static void pagerBeep() {
    for (int i = 0; i < 3; i++) {
        tone(CHAT_BUZZER_PIN, 2400, 70);
        delay(110);
    }
    noTone(CHAT_BUZZER_PIN);
}

static void drawEnvelope(int cx, int cy, int w, int h, uint16_t ink, uint16_t bg) {
    int x = cx - w / 2, y = cy - h / 2;
    tft.fillRect(x, y, w, h, ink);
    tft.fillRect(x + 3, y + 3, w - 6, h - 6, bg);
    tft.drawLine(x + 3, y + 3, cx, cy + 2, ink);
    tft.drawLine(x + w - 4, y + 3, cx, cy + 2, ink);
    tft.drawLine(x + 3, y + 4, cx, cy + 3, ink);
    tft.drawLine(x + w - 4, y + 4, cx, cy + 3, ink);
}

static void showNewMessage(const ChatMsg &m) {
    tft.fillScreen(C_LCD);
    drawHeader();
    drawEnvelope(tftWidth / 2, HEADER_H + 30, 52, 34, C_INK, C_LCD);
    tft.setTextDatum(MC_DATUM);
    tft.setTextSize(2);
    tft.setTextColor(C_INK, C_LCD);
    tft.drawString("NEW MESSAGE", tftWidth / 2, HEADER_H + 64, 1);
    tft.setTextSize(1);
    tft.setTextColor(C_DIM, C_LCD);
    tft.drawString("from " + fit(phoneScreenText(m.from), 28), tftWidth / 2, HEADER_H + 82, 1);
    tft.drawFastHLine(16, HEADER_H + 92, tftWidth - 32, C_DIM);

    // the message itself, big
    std::vector<String> lines = wrapLines(phoneScreenText(m.text), 18);
    tft.setTextSize(2);
    tft.setTextColor(C_INK, C_LCD);
    int y = HEADER_H + 106;
    for (size_t i = 0; i < lines.size() && y < tftHeight - FOOTER_H - 10; i++, y += 18)
        tft.drawString(lines[i], tftWidth / 2, y, 1);
    drawFooter("any button: OK");

    pagerBeep();
    uint32_t t0 = millis();
    // flash the header a few times like a pager, until a button is pressed
    bool inv = false;
    while (!check(AnyKeyPress)) {
        if (millis() - t0 > 400) {
            t0 = millis();
            inv = !inv;
            tft.fillRect(0, HEADER_H + 54, tftWidth, 20, inv ? C_INK : C_LCD);
            tft.setTextSize(2);
            tft.setTextColor(inv ? C_LCD : C_INK, inv ? C_INK : C_LCD);
            tft.drawString("NEW MESSAGE", tftWidth / 2, HEADER_H + 64, 1);
        }
        delay(20);
    }
    // the button that closed this screen should not do anything else
    delay(150);
    check(SelPress);
    check(EscPress);
    check(NextPress);
    check(PrevPress);
    check(UpPress);
    check(DownPress);
}

// ---- keyboard helper ----------------------------------------------------------
// Returns "\x1B" when cancelled.
static String ask(const String &current, int maxLen, const String &title) {
    tft.setTextSize(FM);
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    String s = keyboard(current, maxLen, title);
    if (s != "\x1B") s.trim();
    return s;
}

// Only letters, digits, - and _ in the room code (it becomes part of the topic).
static String cleanRoom(const String &in) {
    String out;
    for (size_t i = 0; i < in.length(); i++) {
        char ch = in[i];
        if (isalnum((unsigned char)ch) || ch == '-' || ch == '_') out += (char)tolower(ch);
    }
    return out;
}

// First time: ask for a name and a room code.
static bool firstSetup() {
    ChatCfg c = cfgCopy();
    if (c.name.length() == 0) {
        String n = ask("", 16, "Your name (friend sees it):");
        if (n == "\x1B" || n.length() == 0) return false;
        c.name = n;
    }
    if (c.room.length() == 0) {
        String r = ask("", 24, "Room code (same on both):");
        if (r == "\x1B") return false;
        r = cleanRoom(r);
        if (r.length() < 4) {
            displayError("Room code: 4+ letters/numbers", true);
            return false;
        }
        c.room = r;
    }
    saveCfg(c);
    return true;
}

// ---- quick messages -----------------------------------------------------------
static void quickMenu() {
    std::vector<Option> opts;
    int chosen = -1;
    for (int i = 0; i < QUICK_COUNT; i++) opts.push_back(Option(QUICK_MSGS[i], [&chosen, i]() { chosen = i; }));
    loopOptions(opts, MENU_TYPE_SUBMENU, "Quick message");
    if (chosen < 0) return;
    if (!queueSend(QUICK_MSGS[chosen])) toast("Not connected: " + stateText());
    else toast("Sent: " + String(QUICK_MSGS[chosen]));
}

static void typeAndSend() {
    String t = ask("", 120, "Message:");
    if (t == "\x1B" || t.length() == 0) return;
    if (!queueSend(t)) toast("Not connected: " + stateText());
}

// ---- settings -----------------------------------------------------------------
static void settingsMenu() {
    while (true) {
        ChatCfg c = cfgCopy();
        String lName = "Name: " + (c.name.length() ? c.name : String("-"));
        String lRoom = "Room: " + (c.room.length() ? c.room : String("-"));
        String lBroker = "Broker: " + c.host + ":" + String(c.port);
        String lUser = "User: " + (c.user.length() ? c.user : String("(none)"));
        String lPass = String("Password: ") + (c.pass.length() ? "****" : "(none)");
        String lOn = String("Chat: ") + (c.on ? "ON" : "OFF");
        int action = -1;
        std::vector<Option> opts;
        opts.push_back(Option(lName.c_str(), [&]() { action = 0; }));
        opts.push_back(Option(lRoom.c_str(), [&]() { action = 1; }));
        opts.push_back(Option(lBroker.c_str(), [&]() { action = 2; }));
        opts.push_back(Option(lUser.c_str(), [&]() { action = 3; }));
        opts.push_back(Option(lPass.c_str(), [&]() { action = 4; }));
        opts.push_back(Option(lOn.c_str(), [&]() { action = 5; }));
        opts.push_back(Option("Use free broker (reset)", [&]() { action = 6; }));
        opts.push_back(Option("Clear messages", [&]() { action = 7; }));
        opts.push_back(Option("Back", [&]() { action = 99; }));
        loopOptions(opts, MENU_TYPE_SUBMENU, "Chat settings");
        if (action < 0 || action == 99) return;

        String s;
        switch (action) {
            case 0:
                s = ask(c.name, 16, "Your name:");
                if (s != "\x1B" && s.length()) c.name = s;
                break;
            case 1:
                s = ask(c.room, 24, "Room code (same on both):");
                if (s != "\x1B") {
                    s = cleanRoom(s);
                    if (s.length() >= 4) c.room = s;
                    else displayError("Room code: 4+ letters/numbers", true);
                }
                break;
            case 2:
                s = ask(c.host, 80, "Broker address:");
                if (s != "\x1B" && s.length()) {
                    c.host = s;
                    String p = ask(String(c.port), 5, "Port (8883=TLS, 1883=plain):");
                    if (p != "\x1B" && p.toInt() > 0 && p.toInt() < 65536) c.port = p.toInt();
                }
                break;
            case 3:
                s = ask(c.user, 64, "Username (empty = none):");
                if (s != "\x1B") c.user = s;
                break;
            case 4:
                s = ask("", 64, "Password (empty = none):");
                if (s != "\x1B") c.pass = s;
                break;
            case 5: c.on = !c.on; break;
            case 6:
                c.host = DEFAULT_HOST;
                c.port = DEFAULT_PORT;
                c.user = "";
                c.pass = "";
                break;
            case 7:
                chatLock();
                g_msgs.clear();
                chatUnlock();
                continue;
        }
        saveCfg(c);
    }
}

// ============================================================================
// The app
// ============================================================================
void ChatMenu::optionsMenu() {
    chatBackgroundBegin();
    initColors();
    delay(200);
    check(SelPress); // ignore the OK that opened this app

    if (cfgCopy().room.length() == 0 || cfgCopy().name.length() == 0) {
        if (!firstSetup()) {
            tft.setTextSize(FM);
            tft.setTextDatum(TL_DATUM);
            return;
        }
    }

    g_chatOpen = true;
    g_newIncoming = false;

    std::vector<InboxLine> lines;
    int scroll = 0;
    size_t shownCount = (size_t)-1;
    ChatState shownState = (ChatState)255;
    uint32_t lastAgo = 0;
    bool full = true;

    auto rebuild = [&]() {
        lines = buildInbox(msgsCopy());
        scroll = max(0, (int)lines.size() - visibleLines()); // newest at the bottom
    };

    while (true) {
        if (g_newIncoming) {
            g_newIncoming = false;
            std::vector<ChatMsg> m = msgsCopy();
            for (int i = (int)m.size() - 1; i >= 0; i--) {
                if (!m[i].mine) {
                    showNewMessage(m[i]);
                    break;
                }
            }
            full = true;
        }

        std::vector<ChatMsg> now = msgsCopy();
        if (now.size() != shownCount || millis() - lastAgo > 30000) {
            shownCount = now.size();
            lastAgo = millis();
            rebuild();
            full = true;
        }
        if (g_state != shownState) {
            shownState = g_state;
            drawHeader();
        }
        if (full) {
            full = false;
            tft.fillScreen(C_LCD);
            drawHeader();
            drawInbox(lines, scroll);
            drawFooter("OK:type  >:quick  <:setup  BACK:exit");
        }

        if (check(EscPress)) break;
        if (check(SelPress)) {
            typeAndSend(); // OK = keyboard (the main way to write)
            shownCount = (size_t)-1;
            continue;
        }
        if (check(NextPress)) {
            quickMenu(); // RIGHT = ready-made messages
            shownCount = (size_t)-1;
            continue;
        }
        if (check(PrevPress)) {
            settingsMenu();
            shownCount = (size_t)-1;
            continue;
        }
        int maxScroll = max(0, (int)lines.size() - visibleLines());
        int old = scroll;
        if (check(DownPress)) scroll = min(maxScroll, scroll + 1);
        if (check(UpPress)) scroll = max(0, scroll - 1);
        if (scroll != old) drawInbox(lines, scroll);

        delay(10);
    }

    g_chatOpen = false;
    tft.setTextSize(FM);
    tft.setTextDatum(TL_DATUM);
}

// Pager icon: a small rectangle with a screen and a speech dot.
void ChatMenu::drawIcon(float scale) {
    chatBackgroundBegin(); // the home screen draws this at boot -> chat starts listening
    clearIconArea();
    int w = max(14, (int)(scale * 50));
    int h = max(10, (int)(scale * 34));
    int x = iconCenterX - w / 2, y = iconCenterY - h / 2;
    int r = max(2, w / 8);
    tft.fillRoundRect(x, y, w, h, r, bruceConfig.priColor);
    int pad = max(2, w / 10);
    tft.fillRect(x + pad, y + pad, w - 2 * pad, h / 2, bruceConfig.bgColor);
    // two "text" lines on the small screen
    int lh = max(1, h / 14);
    tft.fillRect(x + 2 * pad, y + pad + h / 8, w / 2, lh, bruceConfig.priColor);
    tft.fillRect(x + 2 * pad, y + pad + h / 4 + lh, w / 3, lh, bruceConfig.priColor);
    // buttons
    int by = y + pad + h / 2 + (h - pad - h / 2 - pad) / 2;
    int br = max(1, h / 12);
    tft.fillCircle(x + w / 3, by, br, bruceConfig.bgColor);
    tft.fillCircle(x + 2 * w / 3, by, br, bruceConfig.bgColor);
}
