// One line of text that can be edited. Main thread only.
#ifndef TEXTBOX_H
#define TEXTBOX_H

#include <stdbool.h>

#include "platform.h"
#include "text.h"

typedef struct {
    char text[256]; // UTF-8
    int cursor;     // in bytes
    bool all;       // everything is selected, so that typing replaces it
    bool idle;      // something else has the keyboard for now
    int first;      // the leftmost letter that is visible, in bytes
} TextBox;

void textbox_set(TextBox *box, const char *text); // and selects all of it
// Returns whether the event was meant for the box: typing, pasting, and the keys
// that move the cursor or delete.
bool textbox_event(TextBox *box, const Event *event);
// In physical pixels. The icon goes before the text. The hint shows while the box is empty.
void textbox_draw(DrawList *list, TextBox *box, Icon icon, const char *hint, float x, float y,
                  float w, float h);

#endif
