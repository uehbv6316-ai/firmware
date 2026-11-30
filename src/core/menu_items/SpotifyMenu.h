#ifndef __SPOTIFY_MENU_H__
#define __SPOTIFY_MENU_H__

#include <MenuItemInterface.h>

class SpotifyMenu : public MenuItemInterface {
public:
    SpotifyMenu() : MenuItemInterface("Spotify") {}

    void optionsMenu(void);
    void drawIcon(float scale);
    bool hasTheme() { return false; }
    const String& themePath() override {
        static String empty = "";
        return empty;
    }

private:
    void nowPlayingScreen();
};

#endif
