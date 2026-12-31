// How the app looks: every color that is on screen. Main thread only.
#ifndef THEME_H
#define THEME_H

#include <stdint.h>

// All are 0xAARRGGBB and solid, except for the shade. What each is for is in theme.c.
typedef struct {
    uint32_t background, text, accent;
    uint32_t text_normal, text_dim, text_faint, text_selected;
    uint32_t accent_hover, accent_text;
    uint32_t card, card_hover, card_active, card_selected;
    uint32_t sidebar, sidebar_hover, sidebar_selected;
    uint32_t panel, panel_border, panel_selected;
    uint32_t reader_background, shade, scroll_bar;
    uint32_t warning, error;
} Theme;

extern Theme theme;

#endif
