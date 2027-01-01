// What the keys mean, by their codes from linux/input-event-codes.h. Wayland sends these, and
// X11 the same plus 8.
#ifndef LINUX_KEYS_H
#define LINUX_KEYS_H

#include <stdint.h>

#include "platform.h"

enum { KEY_CODE_A = 30, KEY_CODE_D = 32, KEY_CODE_F = 33, KEY_CODE_V = 47 };

// These keys mean the same in every keyboard layout, so the layout does not have to be loaded
// before something is typed.
Key linux_key(uint32_t code);
// With Ctrl, the letter on the key counts and not the place. letter: in lower case, or 0 if
// there is no Latin one. Returns the code of the key that is meant, or 0.
uint32_t linux_key_by_letter(uint32_t code, char letter);

#endif
