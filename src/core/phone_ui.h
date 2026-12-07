// Phone-style look for the whole device: colourful wallpaper, app icons,
// status bar -- plus a small notification store that the home screen shows
// (badge + banner). Phone notifications will be fed in via phoneNotify().
#pragma once
#include <Arduino.h>
#include <vector>

#define PHONE_UI 1

// ---- wallpaper ------------------------------------------------------------
uint16_t phoneWallpaperAt(int x, int y);
// Repaints part of the screen with the wallpaper.
void phoneDrawWallpaper(int x, int y, int w, int h);

// ---- status bar (top 20 px): time, WiFi, notification badge -----------------
static const int PHONE_STATUS_H = 20;
void phoneDrawStatusBar();
// Text drawn on the wallpaper with a soft shadow so it is readable anywhere.
void phoneShadowText(const String &s, int x, int y, uint8_t size, uint16_t color, uint8_t datum);

// ---- app colours ------------------------------------------------------------
// Colour of the rounded "app icon" behind each menu, picked by its name.
uint16_t phoneAppColor(const String &name, int index);
// Draws a rounded app tile at x,y with size s.
void phoneDrawAppTile(int x, int y, int s, uint16_t color);

// ---- notifications ----------------------------------------------------------
// The device listens on http://<device IP>:8080/notify for notifications sent
// by the phone (MacroDroid). Parameters: app, title, text (GET or POST form).
static const int PHONE_NOTIFY_PORT = 8080;

struct PhoneNotif {
    String app;   // e.g. "WhatsApp"
    String title; // usually the sender
    String text;  // the message
    uint32_t atMs;
    bool read;
};
// Adds a notification (newest first, keeps the last 20). Safe from any task.
void phoneNotify(const String &app, const String &title, const String &text);
int phoneUnreadCount();
std::vector<PhoneNotif> phoneNotifsSnapshot();
void phoneMarkAllRead();
void phoneClearAll();
// Device address to type into MacroDroid ("" when WiFi is off).
String phoneNotifyUrl();
// "2m", "1h"... since the notification arrived.
String phoneAgo(uint32_t atMs);
// Turns text into something the screen font can show (plain ASCII).
String phoneScreenText(const String &in);

// Call often from screens that want live notifications. Starts the
// listener once WiFi is up; when a new notification arrived it plays a chime
// and shows a banner for a few seconds. Returns true if it drew over the
// screen (the caller must redraw everything).
bool phoneService();
// Rounded square with the app's first letter, coloured per app.
void phoneDrawAppBadge(int x, int y, int s, const String &app);
// Draws the banner card at the top of the screen.
void phoneDrawBanner(const PhoneNotif &n);

// The home screen uses this to know it must repaint fully.
void phoneRequestHomeRedraw();
bool phoneTakeHomeRedraw();
