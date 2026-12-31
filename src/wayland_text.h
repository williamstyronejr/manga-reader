// What the keys type, in the keyboard layout of the user. Wayland leaves this to
// the programs. The library for it takes a moment to load, so that happens with the
// first key that types something.
#ifndef WAYLAND_TEXT_H
#define WAYLAND_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// What the compositor says about the keyboard. Takes over the file.
void wayland_text_keymap(int fd, uint32_t size);
void wayland_text_modifiers(uint32_t depressed, uint32_t latched, uint32_t locked,
                            uint32_t group);
void wayland_text_close(void);

// Whether this key types something. If so, `text` is what (UTF-8), or "" if that
// needs more keys, like an accent that waits for its letter.
bool wayland_text_type(uint32_t code, char *text, size_t size);

// Whether it types a question mark, with the keys like Shift that are held down.
bool wayland_text_is_question_mark(uint32_t code);

// The Latin letter on this key, in lower case, or 0 if there is none.
char wayland_text_letter(uint32_t code);

#endif
