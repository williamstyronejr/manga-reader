// The library screen: a scrolling grid of covers. And the same with only the manga that
// have a tag.
#ifndef LIBRARY_VIEW_H
#define LIBRARY_VIEW_H

#include "platform.h"

void library_view_reset(void); // another library was opened
void library_view_draw(DrawList *list, float dt);
void library_view_event(const Event *event);

void library_view_set_tag(const char *tag); // starts at the top
const char *library_view_tag(void);
void library_view_draw_tag(DrawList *list, float dt);
void library_view_tag_event(const Event *event);

#endif
