// What the screens have in common: colors, animation, the pointer, scrolling.
// Main thread only.
#ifndef UI_H
#define UI_H

#include <stdbool.h>

#include "platform.h"

#define BACKGROUND 0x16161C
#define CARD 0xFF24242C
#define ACCENT 0xFF7C9CFF
#define TEXT_BRIGHT 0xFFECECF2
#define TEXT_NORMAL 0xFFC4C4D0
#define TEXT_DIM 0xFF80808E
#define TEXT_FAINT 0xFF4C4C5A

typedef struct {
    bool has_pointer;
    float pointer_x, pointer_y; // physical pixels
    bool clicked;               // since the last frame
    bool moving;                // something is animated, so another frame must follow
} Ui;
extern Ui ui;

void ui_event(const Event *event); // keeps the above up to date
float ui_begin(void);              // seconds since the last frame, for animation
void ui_end(void);

bool ui_hover(float x, float y, float w, float h);
bool ui_clicked(float x, float y, float w, float h);

// Moves value towards target, quickly at first.
float ui_approach(float value, float target, float speed, float dt, float close_enough);
uint32_t ui_opacity(uint32_t color, float opacity);

void ui_centered(DrawList *list, const char *text, float y, float size, uint32_t color);
// The baseline that puts text in the middle of a box.
float ui_baseline(float y, float h, float size);

// A cover, or the card behind it while it is missing or fading in. With a title,
// a missing cover shows its first letter.
void ui_cover(DrawList *list, Quad card, Image *cover, float fade, const char *title);

typedef struct {
    float position, target; // logical units
    float bar;              // visibility of the scroll bar, 0 to 1
} Scroll;

void ui_scroll_event(Scroll *scroll, const Event *event);
void ui_scroll(Scroll *scroll, float limit, float dt); // limit: furthest position
void ui_scroll_bar(DrawList *list, const Scroll *scroll, float limit);

#endif
