// The screen with all tags of the manga in the library.
#ifndef TAGS_VIEW_H
#define TAGS_VIEW_H

#include "platform.h"

void tags_view_reset(void); // back to the top
void tags_view_draw(DrawList *list, float dt);
void tags_view_event(const Event *event);

#endif
