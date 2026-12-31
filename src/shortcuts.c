#include "shortcuts.h"
#include "text.h"
#include "ui.h"

#include <math.h>
#include <string.h>

// Logical units.
#define WIDTH 580.0f
#define TITLE 62.0f // height
#define ROW 32.0f
#define PAD 26.0f
#define KEYS 236.0f // width of the column with the keys
#define EDGE 12.0f  // around it, in the window

#define ARROW_LEFT "\xE2\x86\x90"
#define ARROW_UP "\xE2\x86\x91"
#define ARROW_RIGHT "\xE2\x86\x92"
#define ARROW_DOWN "\xE2\x86\x93"
#define MINUS "\xE2\x88\x92"

static const struct {
    const char *keys[3];
    const char *what;
} rows[] = {
    {{ARROW_LEFT, ARROW_RIGHT}, "Turn the page"},
    {{ARROW_UP, ARROW_DOWN}, "Scroll, then turn the page"},
    {{"Page Up", "Page Down", "Space"}, "Scroll by a screen"},
    {{"Home", "End"}, "First and last page"},
    {{"1", "2", "3"}, "Single page, dual pages, strip"},
    {{"D"}, "Left to right, or right to left"},
    {{"S"}, "Dual pages: move on by one"},
    {{"+", MINUS, "0"}, "Zoom in, out, and back to normal"},
    {{"Ctrl + wheel"}, "Zoom at the pointer"},
    {{"Drag"}, "Move the page around"},
    {{"Esc", "Backspace"}, "Back to the chapters"},
    {{"?", "F1"}, "Show or hide this list"},
};
enum { ROWS = sizeof rows / sizeof *rows };

void shortcuts_draw(DrawList *list)
{
    // In a small window everything gets smaller, because there is no scrolling.
    float width = (float)list->width, height = (float)list->height;
    float high = TITLE + ROW * ROWS + PAD * 0.7f;
    float s = fminf(list->scale, fminf(width / (WIDTH + 2 * EDGE), height / (high + 2 * EDGE)));
    float w = roundf(WIDTH * s), h = roundf(high * s);
    float x = roundf((width - w) / 2), y = roundf((height - h) / 2);
    draw_quad(list, (Quad){.w = width, .h = height, .color = theme.shade});
    draw_quad(list, (Quad){.x = x - s, .y = y - s, .w = w + 2 * s, .h = h + 2 * s,
                           .radius = theme_radius(13 * s), .color = theme.panel_border});
    draw_quad(list, (Quad){.x = x, .y = y, .w = w, .h = h, .radius = theme_radius(12 * s),
                           .color = theme.panel});
    text_draw(list, "Shortcuts", x + PAD * s, y + 38 * s, 18 * s, theme.text, 0);

    for (int i = 0; i < ROWS; i++) {
        float top = y + (TITLE + ROW * (float)i) * s, left = x + PAD * s;
        float key_h = roundf(24 * s), key_y = roundf(top + (ROW * s - key_h) / 2);
        for (int k = 0; k < 3 && rows[i].keys[k]; k++) {
            float text_w = text_width(rows[i].keys[k], 13 * s);
            float key_w = roundf(fmaxf(text_w + 16 * s, 26 * s));
            draw_quad(list, (Quad){.x = roundf(left), .y = key_y, .w = key_w, .h = key_h,
                                   .radius = theme_radius(5 * s), .color = theme.panel_border});
            text_draw(list, rows[i].keys[k], roundf(left) + (key_w - text_w) / 2,
                      ui_baseline(key_y, key_h, 13 * s), 13 * s, theme.text, 0);
            left += key_w + 6 * s;
        }
        text_draw(list, rows[i].what, x + (PAD + KEYS) * s, ui_baseline(top, ROW * s, 14 * s),
                  14 * s, theme.text_normal, (WIDTH - 2 * PAD - KEYS) * s);
    }
}
