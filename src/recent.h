// The manga that the user is in the middle of, to go on reading with one click: a row of cards
// at the top of the library. Main thread only.
#ifndef RECENT_H
#define RECENT_H

#include <stdbool.h>

#include "draw.h"
#include "library.h"

void recent_load(void); // asks the database, whenever it may have others
void recent_stop(void);

// Takes in the answer. Returns how many cards there are in a row this wide, in logical units;
// 0: no row. Call it before the rest in every frame. All of them go with the library as it was
// then: after another library_update, the manga may be somewhere else.
int recent_update(const Library *library, float width);
// Whether nobody knows yet if there is going to be a row, because the app or the library was just
// opened. What is below should wait for that, or it would move. It does not take long: if the
// database does, this gives up on it.
bool recent_is_unknown(void);
#define RECENT_HEIGHT 204.0f // of it all, with the headings for the row and what is below

// Draws the row. `selected` is the card with the ring, or -1. Returns which one was clicked,
// or -1.
int recent_draw(DrawList *list, Library *library, float x, float y, int selected, float dt);
// For library_want_also. Returns how many.
int recent_places(const int **places);
const char *recent_manga(int card);

#endif
