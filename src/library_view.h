// The library screen: a scrolling grid of covers.
#ifndef LIBRARY_VIEW_H
#define LIBRARY_VIEW_H

#include "platform.h"

void library_view_reset(void); // another library was opened
void library_view_draw(DrawList *list, float dt);
void library_view_event(const Event *event);

#endif
