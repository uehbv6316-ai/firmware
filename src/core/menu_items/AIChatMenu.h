#ifndef __AI_CHAT_MENU_H__
#define __AI_CHAT_MENU_H__

#include <MenuItemInterface.h>

class AIChatMenu : public MenuItemInterface {
public:
    AIChatMenu() : MenuItemInterface("AI Chat") {}

    void optionsMenu(void);
    void drawIcon(float scale);
    bool hasTheme() { return false; }
    const String& themePath() override {
        static String empty = "";
        return empty;
    }

private:
    void typeScreen();
    void replyScreen(const String &reply);
};

#endif
