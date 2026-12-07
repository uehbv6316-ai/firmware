#include "AlertsMenu.h"
#include "core/display.h"
#include "core/phone_ui.h"
#include <globals.h>
#include <interface.h>

// One notification per card. UP/DOWN scroll, OK clears all, BACK exits.
static const int CARD_H = 46;
static const int TOP = 46;

static String fitTo(const String &s, int maxChars) {
    if ((int)s.length() <= maxChars) return s;
    return s.substring(0, maxChars - 2) + "..";
}

static void drawAlerts(const std::vector<PhoneNotif> &list, int scroll) {
    phoneDrawWallpaper(0, 0, tftWidth, tftHeight);
    phoneShadowText("Notifications", 10, 12, 2, TFT_WHITE, ML_DATUM);

    // where the phone has to send them (shown so MacroDroid can be set up)
    String url = phoneNotifyUrl();
    phoneShadowText(url.length() ? url : "WiFi off - connect from WiFi menu", 10, 32, 1, 0xDEFB, ML_DATUM);

    if (list.empty()) {
        phoneShadowText("No notifications yet", tftWidth / 2, tftHeight / 2 + 10, 1, TFT_WHITE, MC_DATUM);
    }
    int visible = (tftHeight - TOP - 14) / CARD_H;
    for (int i = 0; i < visible && scroll + i < (int)list.size(); i++) {
        const PhoneNotif &n = list[scroll + i];
        int y = TOP + i * CARD_H;
        tft.fillRoundRect(6, y, tftWidth - 12, CARD_H - 4, 10, 0xF7BE); // light card
        phoneDrawAppBadge(12, y + 7, 26, n.app);
        tft.setTextSize(1);
        tft.setTextDatum(TL_DATUM);
        tft.setTextColor(0x2104);
        tft.drawString(fitTo(phoneScreenText(n.title.length() ? n.title : n.app), 24), 44, y + 6, 1);
        tft.setTextColor(0x632C);
        tft.drawString(fitTo(phoneScreenText(n.text), 30), 44, y + 18, 1);
        tft.setTextColor(0x8C51);
        tft.drawString(fitTo(phoneScreenText(n.app), 20), 44, y + 29, 1);
        tft.setTextDatum(TR_DATUM);
        tft.drawString(phoneAgo(n.atMs), tftWidth - 14, y + 6, 1);
    }
    phoneShadowText(list.empty() ? "BACK: exit" : "OK: clear all   BACK: exit", tftWidth / 2, tftHeight - 7, 1, 0xDEFB, MC_DATUM);
}

void AlertsMenu::optionsMenu() {
    delay(200);
    check(SelPress); // ignore the OK that opened this screen

    std::vector<PhoneNotif> list = phoneNotifsSnapshot();
    phoneMarkAllRead();
    int scroll = 0;
    drawAlerts(list, scroll);
    uint32_t lastUrlCheck = millis();
    String shownUrl = phoneNotifyUrl();

    while (true) {
        if (check(EscPress)) break;
        int visible = (tftHeight - TOP - 14) / CARD_H;
        int maxScroll = max(0, (int)list.size() - visible);
        bool redraw = false;
        if (check(DownPress) || check(NextPress)) {
            if (scroll < maxScroll) scroll++, redraw = true;
        }
        if (check(UpPress) || check(PrevPress)) {
            if (scroll > 0) scroll--, redraw = true;
        }
        if (check(SelPress) && !list.empty()) {
            phoneClearAll();
            list.clear();
            scroll = 0;
            redraw = true;
        }
        // new notification arrived while this screen is open
        if (phoneUnreadCount() > 0) {
            list = phoneNotifsSnapshot();
            phoneMarkAllRead();
            scroll = 0;
            redraw = true;
        }
        if (millis() - lastUrlCheck > 3000) {
            lastUrlCheck = millis();
            if (phoneNotifyUrl() != shownUrl) shownUrl = phoneNotifyUrl(), redraw = true;
        }
        if (redraw) drawAlerts(list, scroll);
        phoneService(); // starts the listener if WiFi just came up
        delay(10);
    }
    tft.setTextSize(FM);
    tft.setTextDatum(TL_DATUM);
}

// Bell icon
void AlertsMenu::drawIcon(float scale) {
    clearIconArea();
    int r = max(5, (int)(scale * 16));
    int cx = iconCenterX, cy = iconCenterY;
    tft.fillCircle(cx, cy - r / 4, r, bruceConfig.priColor);           // dome
    tft.fillRect(cx - r, cy - r / 4, 2 * r + 1, r, bruceConfig.priColor); // body
    tft.fillRoundRect(cx - r - r / 3, cy + r / 2, 2 * r + 2 * (r / 3) + 1, max(2, r / 3), 2, bruceConfig.priColor);
    tft.fillCircle(cx, cy + r / 2 + r / 3 + 2, max(2, r / 4), bruceConfig.priColor); // clapper
    tft.fillCircle(cx, cy - r - r / 4 - 1, max(1, r / 5), bruceConfig.priColor);     // top knob
}
