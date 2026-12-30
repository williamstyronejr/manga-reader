// The screen that shows the pages of a chapter, one at a time.
#ifndef READER_VIEW_H
#define READER_VIEW_H

#include "platform.h"

void reader_view_open(int chapter); // of the open manga
void reader_view_draw(DrawList *list, float dt);
void reader_view_event(const Event *event);

#endif
