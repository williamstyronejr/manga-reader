// Choices of the user that outlive the program. Main thread only.
#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdbool.h>

typedef enum {
    VIEW_SINGLE, // one page at a time
    VIEW_DUAL,   // two pages side by side
    VIEW_STRIP,  // all pages of a chapter below each other
} ReaderView;

typedef struct {
    ReaderView view;
    bool right_to_left;
} Settings;

const Settings *settings_get(void); // reads the file on first use
void settings_set(Settings settings); // and writes it

#endif
