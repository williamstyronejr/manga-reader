// Which screen is showing: the library, one manga, or a chapter being read.
#ifndef APP_H
#define APP_H

#include "platform.h"

void app_draw(DrawList *list);
void app_event(const Event *event);
void app_start(const char *library_path);
void app_stop(void); // saves everything

// For the screens. Take effect at once, also in the middle of drawing.
void app_show_library(void);
void app_show_manga(const char *title); // NULL: the one that is already open
void app_show_chapter(int chapter);

// Adds the manga whose link is in the clipboard to the library, or links it to the
// one that is open as another source.
void app_paste(bool to_open_manga);
void app_refresh(void); // asks the sources of the open manga for news

#endif
