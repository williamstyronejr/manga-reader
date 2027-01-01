// What the user has chosen in GNOME that programs on Wayland have to find out by themselves.
// Another program reads it, because that takes longer than our first frame may.
#ifndef GNOME_SETTINGS_H
#define GNOME_SETTINGS_H

#include <stdbool.h>

typedef struct {
    char buttons[128]; // of the title bar, such as "appmenu:minimize,maximize,close"
    char cursor_theme[128];
    int cursor_size; // logical units; 0 if unknown
} GnomeSettings;

// Returns what to poll() for reading, or -1 if there is nothing to wait for.
int gnome_settings_start(void);
// Call this whenever there is something to read. Returns whether that was all of it: then
// `settings` has what was found, and the above must not be polled any more.
bool gnome_settings_read(GnomeSettings *settings);
void gnome_settings_stop(void); // does nothing if there is nothing going on

#endif
