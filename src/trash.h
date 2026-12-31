// Puts files and folders where the user can get them back from.
#ifndef TRASH_H
#define TRASH_H

#include <stdbool.h>

// Takes a file, or a folder with all that is in it. Returns false if it cannot be done; then
// everything is still in its place. Slow; safe to call from any thread.
bool trash_put(const char *path);

extern const char trash_name[]; // what this system calls it, for the middle of a sentence

#endif
