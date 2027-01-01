// What the screens have in common: animation, the pointer, scrolling.
// Main thread only.
#ifndef UI_H
#define UI_H

#include <stdbool.h>

#include "platform.h"
#include "text.h"
#include "theme.h"

#define LINE 18.0f // of small text, in logical units

typedef struct {
    bool has_pointer;
    float pointer_x, pointer_y; // physical pixels
    bool clicked;               // since the last frame
    bool tapped;                // by a finger, so the pointer was not there before
    bool ignore_tap;            // that was to stop what was moving
    bool on_light;              // buttons lie on something else than the background, and let it through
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
// For things that go away by themselves: a time to be gone by, and how visible they
// are until then if fading takes this many seconds. No frames are drawn before that.
uint64_t ui_seconds_from_now(float seconds);
float ui_fade_out(uint64_t gone, float seconds);

void ui_centered(DrawList *list, const char *text, float y, float size, uint32_t color);
// Small text in as many lines as it needs, but no more than `most`; y is the first
// baseline. Returns how many. Without a list it only counts them.
int ui_lines(DrawList *list, const char *text, float s, float x, float y, float width,
             uint32_t color, int most);
// The baseline that puts text in the middle of a box.
float ui_baseline(float y, float h, float size);

// What every screen starts with, so that nothing jumps when going from one to another.
// Logical units.
#define MARGIN 32.0f
#define TITLE_SIZE 30.0f
#define TITLE_LINE 54.0f // its baseline

// The way back to another screen, in the place of the title or above it. `x` is the left end
// of its text. Returns whether it was clicked.
bool ui_back(DrawList *list, const char *text, float x, float y, float room);
#define BACK_TOP 24.0f // where it usually is
#define BACK_HEIGHT 32.0f

// What shows that something can be clicked, in the color of a card, or whatever is behind it
// if that is not just the background.
uint32_t ui_card(bool hover);

// A thin line between things, also on top of pictures.
void ui_line(DrawList *list, float x, float y, float w);
// What is drawn after this seems to float above the rest, by about so many logical units.
void ui_shadow(DrawList *list, Quad box, float height, float opacity);

// Around a cover that is selected. Goes below it.
void ui_ring(DrawList *list, Quad box);
// A cover, or the card behind it while it is missing or fading in. With a title,
// a missing cover shows its first letter.
void ui_cover(DrawList *list, Quad card, Image *cover, float fade, const char *title);

// Something that lies on top of the rest, such as a menu: with a line around it, or made of
// glass, as the theme wants it.
void ui_panel(DrawList *list, float x, float y, float w, float h, float radius, float opacity);
// The same, but closer to what is below it or further away, in logical units.
void ui_panel_above(DrawList *list, float x, float y, float w, float h, float radius, float height,
                    float opacity);
// The same for something that is only solid if it is not made of glass.
void ui_make_glass(Quad *quad, float opacity);
uint32_t ui_panel_selected(void); // the color behind what is selected in one

// The height of the buttons that open a menu, in logical units.
#define MENU_BUTTON 32.0f
// A button with a label and what is chosen. Returns whether it was clicked. All
// positions are in physical pixels.
bool ui_menu_button(DrawList *list, const char *label, const char *value, float x, float y);
float ui_menu_button_width(const char *label, const char *value, float scale);
// One of the same height that just does something.
bool ui_button(DrawList *list, Icon icon, const char *text, float x, float y);
float ui_button_width(Icon icon, const char *text, float scale);
// The one that matters most, in the color for that. It can have any size.
bool ui_main_button(DrawList *list, Icon icon, const char *text, Quad box);

typedef struct {
    const char *text;
    const char *note; // on the right, or NULL
    bool checked;
} MenuItem;

// A list to choose from, below or above the box at x, y. There is only one at a
// time. While it is open nothing else is under the pointer and it gets the keys.
void ui_menu_open(float x, float y, float w, float h);
void ui_menu_close(void);
bool ui_menu_is_open(void);
bool ui_menu_event(const Event *event); // true: nobody else should see the event
// Draw it after everything else. Returns what was chosen, which closes it, or -1.
int ui_menu(DrawList *list, const MenuItem *items, int count);
// The same, to ask whether this may go to the trash. Returns whether it may.
bool ui_delete_menu(DrawList *list, const char *what);

// A question in the middle of the window, on top of whichever screen. While it is there,
// nothing else gets the pointer or the keys. The last answer is also what Escape means.
void ui_ask(const char *question, const char *about, const char *const *answers, int count);
bool ui_is_asking(void);
void ui_question_event(const Event *event);
int ui_draw_question(DrawList *list); // returns the answer, which closes it, or -1
void ui_stop_asking(void);

// A line at the bottom of the window. It goes away after a while, or if `stays` is
// set, with the next one. "" is none.
void ui_say(const char *text, bool stays);
void ui_draw_message(DrawList *list, float bottom); // on top of everything, this far up

typedef struct {
    float position, target; // logical units
    float bar;              // visibility of the scroll bar, 0 to 1
    bool gliding;           // after a flick, to glide_to unless the target changes
    float glide_to;
} Scroll;

#define GLIDE 4.0f // how fast that slows down, for ui_approach

void ui_scroll_event(Scroll *scroll, const Event *event); // ignores what is not about it
void ui_scroll(Scroll *scroll, float limit, float dt); // limit: furthest position
void ui_scroll_bar(DrawList *list, const Scroll *scroll, float limit);

#endif
