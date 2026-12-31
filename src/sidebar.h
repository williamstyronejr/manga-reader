// The bar at one edge, to get from one screen to another. The reader has none, and the theme
// can do without it.
#ifndef SIDEBAR_H
#define SIDEBAR_H

#include "draw.h"

typedef enum { SIDE_LIBRARY, SIDE_SEARCH, SIDE_TAGS, SIDE_SETTINGS, SIDE_COUNT } SidebarItem;

// In whole physical pixels. Narrower if there is little room.
float sidebar_width(const DrawList *list);
// Draws it at the left edge. Returns the item that was clicked, or -1.
int sidebar_draw(DrawList *list, SidebarItem current);

#endif
