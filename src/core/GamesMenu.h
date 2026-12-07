#ifndef __GAMES_MENU_H__
#define __GAMES_MENU_H__

#include <MenuItemInterface.h>

// "Games" app: five small original arcade games that run straight from flash.
// They only use ~8 KB of RAM while a game is open (freed again on exit).
class GamesMenu : public MenuItemInterface {
public:
    GamesMenu() : MenuItemInterface("Games") {}

    void optionsMenu(void);
    void drawIcon(float scale);
    bool hasTheme() { return false; }
    const String &themePath() override {
        static String empty = "";
        return empty;
    }
};

#endif
