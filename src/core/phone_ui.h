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
struct PhoneNotif {
    String app;   // e.g. "WhatsApp"
    String title; // usually the sender
    String text;  // the message
    uint32_t atMs;
    bool read;
};
// Adds a notification (newest first, keeps the last 20).
void phoneNotify(const String &app, const String &title, const String &text);
int phoneUnreadCount();
std::vector<PhoneNotif> &phoneNotifs();
void phoneMarkAllRead();
// True once after a new notification arrived (so the screen can show a banner).
bool phoneTakeNewFlag();
// Draws an iPhone-style banner card at the top of the screen. The caller
// redraws its own screen afterwards.
void phoneDrawBanner(const PhoneNotif &n);
