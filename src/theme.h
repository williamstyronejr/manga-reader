// How the app looks: every color that is on screen, and some of the layout. What it is comes
// from files that the user can change, see config.h. Main thread only.
#ifndef THEME_H
#define THEME_H

#include <stdbool.h>
#include <stdint.h>

typedef enum { PANEL_SOLID, PANEL_GLASS, PANEL_APPLE_GLASS } PanelStyle;
typedef enum { SIDEBAR_AUTO, SIDEBAR_WIDE, SIDEBAR_NARROW, SIDEBAR_HIDDEN } SidebarSize;

// Colors are 0xAARRGGBB and solid, except for the shade. What each is for, and the names that
// they have in files, are in config.c.
typedef struct {
    uint32_t background, text, accent;
    uint32_t text_normal, text_dim, text_faint, text_selected;
    uint32_t accent_hover, accent_text;
    uint32_t surface, card, card_hover, card_active, card_selected;
    uint32_t sidebar, sidebar_hover, sidebar_selected;
    uint32_t panel, panel_border, panel_selected;
    uint32_t reader_background, shade, scroll_bar;
    uint32_t warning, error;
    float corner_radius, cover_size, cover_gap; // logical units
    int sidebar_size;                           // a SidebarSize
    int sidebar_right;                          // 1: it is at the right edge
    int glass;                                  // a PanelStyle: of what lies on top of the rest
    float glass_tint;                           // how much its color hides, in percent
    int apple_glass_clear;                      // 1: of the two kinds, the one that hides less
    float apple_glass_tint;                     // like glass_tint
} Theme;

extern Theme theme;
extern const Theme theme_usual;

typedef struct {
    const char *name;
    const char *text; // the same as in a file
} BuiltInTheme;
extern const BuiltInTheme built_in_themes[];
extern const int built_in_theme_count;

// Rounds the corners of something as the theme wants it. `usual` is with the usual radius.
float theme_radius(float usual);

bool theme_is_light(void); // dark text on something bright

// Goes from one color to the other, by so many thousandths. Below 0 it goes away from it.
uint32_t theme_mix(uint32_t from, uint32_t to, int part);
// How well one can be read on top of the other: 1 is not at all, 21 is black on white.
float theme_contrast(uint32_t a, uint32_t b);

#endif
