#ifndef __CHAT_MENU_H__
#define __CHAT_MENU_H__

#include <MenuItemInterface.h>

// "Chat" app: a little pager / Nokia-style messenger over MQTT.
// Two devices (or a phone MQTT app) that use the same "room code" can
// send each other short messages. It keeps listening in the background,
// so new messages also pop up as a banner on the home screen.
class ChatMenu : public MenuItemInterface {
public:
    ChatMenu() : MenuItemInterface("Chat") {}

    void optionsMenu(void);
    void drawIcon(float scale);
    bool hasTheme() { return false; }
    const String &themePath() override {
        static String empty = "";
        return empty;
    }
};

// Starts the background MQTT task (safe to call many times).
void chatBackgroundBegin();

#endif
