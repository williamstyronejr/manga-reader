// The search screen: a box to type in, and below it what is in the library and on a
// website.
#ifndef SEARCH_VIEW_H
#define SEARCH_VIEW_H

#include "platform.h"

// With `words` it looks for them right away; with NULL it is as it was. What is
// chosen gets added to the library, or becomes a source of the open manga.
void search_view_open(const char *words, bool for_open_manga);
bool search_view_is_for_open_manga(void);
void search_view_draw(DrawList *list, float dt);
void search_view_event(const Event *event);

#endif
