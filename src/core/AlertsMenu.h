#ifndef __ALERTS_MENU_H__
#define __ALERTS_MENU_H__

#include <MenuItemInterface.h>

// Shows the notifications received from the phone (see phone_ui.h).
class AlertsMenu : public MenuItemInterface {
public:
    AlertsMenu() : MenuItemInterface("Alerts") {}

    void optionsMenu(void);
    void drawIcon(float scale);
    bool hasTheme() { return false; }
    const String &themePath() override {
        static String empty = "";
        return empty;
    }
};

#endif
