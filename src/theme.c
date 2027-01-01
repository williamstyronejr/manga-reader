#include "theme.h"

#include <math.h>

#define USUAL                                                                             \
    {                                                                                     \
        .background = 0xFF101013, .text = 0xFFF2F2F5, .accent = 0xFF7C9CFF,               \
        .text_normal = 0xFFC9C9D1, .text_dim = 0xFF8C8C97, .text_faint = 0xFF4A4A54,      \
        .text_selected = 0xFF3A4A78, .accent_hover = 0xFF9AB3FF,                          \
        .accent_text = 0xFF101013, .surface = 0xFF17171B, .card = 0xFF212126,             \
        .card_hover = 0xFF2E2E35, .card_active = 0xFF3C3C45, .card_selected = 0xFF2A2A30, \
        .sidebar = 0xFF0C0C0F, .sidebar_hover = 0xFF18181C, .sidebar_selected = 0xFF222228, \
        .panel = 0xFF1F1F24, .panel_border = 0xFF36363E, .panel_selected = 0xFF303037,    \
        .reader_background = 0xFF08080A, .shade = 0x99000000, .scroll_bar = 0xFF8A8A98,   \
        .warning = 0xFFE8B98C, .error = 0xFFE88C8C, .corner_radius = 8,                   \
        .cover_size = 160, .cover_gap = 24, .glass_tint = 72,                             \
        .apple_glass_tint = 30,                                                           \
    }

const Theme theme_usual = USUAL;
Theme theme = USUAL;

#define LIGHT                                                                             \
    "background = #f7f7f9\ntext = #17171c\naccent = #3f62d8\nsurface = #ffffff\n"         \
    "card = #e9e9ee\ntext-normal = #3b3b45\ntext-dim = #696975\npanel = #ffffff\n"        \
    "panel-border = #dadae1\npanel-selected = #ececf1\nreader-background = #dedee4\n"

// Three colors are enough, because the others follow them.
const BuiltInTheme built_in_themes[] = {
    {"Dark", ""},
    {"Light", LIGHT},
    {"Glass", "panel-style = glass\ncorner-radius = 11\n"},
    {"Light Glass", LIGHT "panel-style = glass\ncorner-radius = 11\n"},
    // Apple's glass does more by itself to keep text readable, so it needs less color.
    {"Apple Glass", "panel-style = apple-glass\ncorner-radius = 12\n"},
    {"Light Apple Glass", LIGHT "panel-style = apple-glass\ncorner-radius = 12\n"},
    {"Black", "background = #000000\ntext = #f2f2f2\naccent = #7c9cff\n"
              "reader-background = #000000\nsidebar = #000000\n"},
    {"Sepia", "background = #f3e9d6\ntext = #3a2c1c\naccent = #9c4f24\n"
              "text-dim = #7d6a52\nsurface = #faf3e5\nreader-background = #e6d8bf\n"},
    {"Forest", "background = #131a16\ntext = #e6efe8\naccent = #7fc695\n"},
    {"Rose", "background = #1d151a\ntext = #f5e8ee\naccent = #f08fb0\n"},
};
const int built_in_theme_count = sizeof built_in_themes / sizeof *built_in_themes;

float theme_radius(float usual)
{
    return usual * theme.corner_radius / 8;
}

uint32_t theme_mix(uint32_t from, uint32_t to, int part)
{
    uint32_t mixed = 0xFF;
    for (int shift = 16; shift >= 0; shift -= 8) {
        int a = (int)(from >> shift & 255), b = (int)(to >> shift & 255);
        int c = a + ((b - a) * part) / 1000;
        mixed = mixed << 8 | (uint32_t)(c < 0 ? 0 : c > 255 ? 255 : c);
    }
    return mixed;
}

static float brightness(uint32_t color) // as WCAG 2 defines it
{
    static const float parts[] = {0.2126f, 0.7152f, 0.0722f};
    float sum = 0;
    for (int i = 0; i < 3; i++) {
        float c = (float)(color >> (16 - 8 * i) & 255) / 255;
        sum += parts[i] * (c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f));
    }
    return sum;
}

bool theme_is_light(void)
{
    return brightness(theme.background) > brightness(theme.text);
}

float theme_contrast(uint32_t a, uint32_t b)
{
    float x = brightness(a) + 0.05f, y = brightness(b) + 0.05f;
    return x > y ? x / y : y / x;
}
