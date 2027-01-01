// The screen about one manga: cover, title and chapters.
#ifndef DETAIL_VIEW_H
#define DETAIL_VIEW_H

#include "platform.h"

void detail_view_reset(void); // another manga was opened
void detail_view_pictures_lost(void); // see AppDesc
void detail_view_select(int chapter);
void detail_view_draw(DrawList *list, float dt);
void detail_view_event(const Event *event);

#endif
