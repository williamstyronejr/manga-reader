// Which screen is showing: the library, one manga, a chapter being read, and so on.
#ifndef APP_H
#define APP_H

#include "platform.h"

void app_draw(DrawList *list);
void app_event(const Event *event);
void app_work(void); // what goes on even if nothing can be drawn, see AppDesc
void app_pictures_lost(void); // see AppDesc
void app_start(const char *library_path);
void app_stop(void); // saves everything
// Before app_start: only to look at. Nothing is saved, and downloads do not go on.
void app_pretend(void);

// For the screens. Take effect at once, also in the middle of drawing.
void app_show_library(void);
void app_show_manga(const char *title); // NULL: the one that is already open
void app_show_chapter(int chapter);
// Opens the manga, and right away the chapter that is next in it.
void app_read_on(const char *title);
// Looks for these words, or with NULL shows the last search. What is chosen there is
// added to the library, or to the open manga as another source.
void app_show_search(const char *words, bool for_open_manga);
void app_show_settings(void);
void app_show_tags(void);                // all of them
void app_show_tag(const char *tag);      // the manga in the library that have it
// Goes on with the library in the folder with this name, as the user has typed it, and
// remembers it; "" is the usual one. Makes the folder if there is none. Returns NULL, or
// why it cannot be done, and then nothing has changed.
const char *app_use_library(const char *folder);
void app_leave_manga(void);          // to where it was opened from
const char *app_manga_is_from(void); // the name of that

// Adds the manga whose link is in the clipboard to the library, or links it to the
// one that is open as another source.
void app_paste(bool to_open_manga);
void app_add(const char *link, bool to_open_manga); // the same with a link
bool app_is_adding(const char *link);
void app_stay(void);    // do not open the manga once it has been added
// Moves a chapter, or with NULL the whole manga, to the trash. If that manga is open, its
// screen closes. For a chapter without a folder of its own it is the manga that goes.
void app_remove(const char *manga, const char *chapter);
// For the chapter that is being read online, because its copy on disk is damaged: moves that
// to the trash and downloads another one. Reading goes on meanwhile.
void app_download_again(void);
bool app_can_download_again(void);
// For the open manga: what to call it from now on, "" is the name of its folder; and forgets
// one of its sources, given by the position in the list, and stops downloading from there.
void app_set_title(const char *title);
void app_remove_source(int source);
void app_refresh(void); // asks the sources of the open manga for news
void app_check(void);   // asks those of all manga in the library

#endif
