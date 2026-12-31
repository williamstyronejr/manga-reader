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
    bool smooth_scrolling; // in the reader, with the keys and the wheel
    bool last_first;    // the list of chapters starts with the highest number
    bool whole_chapter; // keep all of its pages in memory, without a limit
    char language[16]; // to read in, see language.h; "" becomes English
    bool no_updates;  // do not look for new chapters by itself
    bool fetch_new;   // and download them
    bool erotica; // whether searches show manga that their site calls that
    char library[256]; // the folder with the manga; "": the usual one
    char theme[64]; // see config.h, where the config file can choose another; "": the usual one
} Settings;

const Settings *settings_get(void); // reads the file on first use
void settings_set(Settings settings); // and writes it

#endif
