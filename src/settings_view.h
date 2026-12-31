// The settings screen: where the library is, how to read, and the theme.
#ifndef SETTINGS_VIEW_H
#define SETTINGS_VIEW_H

#include "platform.h"

void settings_view_open(void); // before it is shown
void settings_view_draw(DrawList *list, float dt);
void settings_view_event(const Event *event);

// The menu to choose the language to read in, once ui_menu_open has opened it.
void settings_language_menu(DrawList *list);

#endif
