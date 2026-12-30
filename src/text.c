#include "text.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include <stb_truetype.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

extern const unsigned char font_data[];

enum { ATLAS_SIZE = 1024, TABLE_SIZE = 4096 }; // table: power of two

typedef struct {
    uint32_t codepoint;
    uint16_t size; // 0: free entry
    int16_t u, v, w, h;
    int16_t left, top; // from pen position to top left corner
    float advance;
} Glyph;

static struct {
    bool ready, broken;
    stbtt_fontinfo font;
    GlyphAtlas atlas;
    int x, y, row_height; // where the next glyph goes
    bool full;
    Glyph table[TABLE_SIZE];
    int count;
} t;

static bool setup(void)
{
    if (t.ready || t.broken)
        return t.ready;
    t.atlas = (GlyphAtlas){.pixels = calloc(ATLAS_SIZE, ATLAS_SIZE), .size = ATLAS_SIZE};
    t.ready = t.atlas.pixels && stbtt_InitFont(&t.font, font_data, 0);
    t.broken = !t.ready;
    return t.ready;
}

static uint32_t next_codepoint(const char **text)
{
    const unsigned char *s = (const unsigned char *)*text;
    int extra = s[0] < 0x80 ? 0 : s[0] >> 5 == 6 ? 1 : s[0] >> 4 == 14 ? 2 : s[0] >> 3 == 30 ? 3 : -1;
    uint32_t c = extra <= 0 ? s[0] : s[0] & (0x3Fu >> extra);
    for (int i = 1; i <= extra; i++) {
        if (s[i] >> 6 != 2) {
            extra = -1;
            break;
        }
        c = c << 6 | (s[i] & 0x3F);
    }
    *text += extra < 0 ? 1 : extra + 1;
    return extra < 0 ? 0xFFFD : c;
}

// Which picture of the font shows this letter; 0 is the one for unknown letters.
// Titles often have Japanese punctuation, for which something similar will do.
static int find_letter(uint32_t c)
{
    static const uint32_t similar[][2] = {
        {0x3000, ' '}, {0x3001, ','}, {0x3002, '.'}, {0x300C, '"'}, {0x300D, '"'}, {0x300E, '"'},
        {0x300F, '"'}, {0x3010, '['}, {0x3011, ']'}, {0x301C, '~'}, {0x30FB, 0xB7}};
    int index = stbtt_FindGlyphIndex(&t.font, (int)c);
    if (index)
        return index;
    if (c >= 0xFF01 && c <= 0xFF5E) // the same as ASCII, but wider
        return stbtt_FindGlyphIndex(&t.font, (int)(c - 0xFF01 + '!'));
    for (size_t i = 0; i < sizeof similar / sizeof *similar; i++)
        if (similar[i][0] == c)
            return stbtt_FindGlyphIndex(&t.font, (int)similar[i][1]);
    return 0;
}

// Finds a glyph, drawing it into the atlas the first time.
static const Glyph *glyph(uint32_t codepoint, int size)
{
    uint32_t slot = (codepoint * 2654435761u ^ (uint32_t)size * 40503u) & (TABLE_SIZE - 1);
    while (t.table[slot].size) {
        if (t.table[slot].codepoint == codepoint && t.table[slot].size == size)
            return &t.table[slot];
        slot = (slot + 1) & (TABLE_SIZE - 1);
    }

    float scale = stbtt_ScaleForMappingEmToPixels(&t.font, (float)size);
    int index = find_letter(codepoint);
    int advance, bearing, x0, y0, x1, y1;
    stbtt_GetGlyphHMetrics(&t.font, index, &advance, &bearing);
    stbtt_GetGlyphBitmapBox(&t.font, index, scale, scale, &x0, &y0, &x1, &y1);
    int w = x1 - x0, h = y1 - y0;

    if (t.x + w + 1 > ATLAS_SIZE) {
        t.x = 0;
        t.y += t.row_height + 1;
        t.row_height = 0;
    }
    if (t.y + h + 1 > ATLAS_SIZE || w + 1 > ATLAS_SIZE || t.count > TABLE_SIZE * 3 / 4) {
        t.full = true; // start over with the next frame
        return NULL;
    }
    if (w > 0 && h > 0) {
        stbtt_MakeGlyphBitmap(&t.font, t.atlas.pixels + t.y * ATLAS_SIZE + t.x, w, h, ATLAS_SIZE,
                              scale, scale, index);
        if (t.atlas.dirty_top == t.atlas.dirty_bottom)
            t.atlas.dirty_top = t.y;
        if (t.y < t.atlas.dirty_top)
            t.atlas.dirty_top = t.y;
        if (t.y + h > t.atlas.dirty_bottom)
            t.atlas.dirty_bottom = t.y + h;
    }
    t.table[slot] = (Glyph){codepoint, (uint16_t)size, (int16_t)t.x, (int16_t)t.y, (int16_t)w,
                            (int16_t)h, (int16_t)x0, (int16_t)y0, (float)advance * scale};
    t.count++;
    t.x += w + 1;
    if (h > t.row_height)
        t.row_height = h;
    return &t.table[slot];
}

static int pixel_size(float size)
{
    int s = (int)lroundf(size);
    return s < 4 ? 4 : s > 400 ? 400 : s;
}

float text_width(const char *utf8, float size)
{
    if (!setup())
        return 0;
    float width = 0;
    while (*utf8) {
        const Glyph *g = glyph(next_codepoint(&utf8), pixel_size(size));
        width += g ? g->advance : 0;
    }
    return width;
}

bool text_is_known(const char *utf8)
{
    while (setup() && *utf8)
        if (!find_letter(next_codepoint(&utf8)))
            return false;
    return true;
}

size_t text_fit(const char *utf8, float size, float width, bool words)
{
    if (!setup())
        return strlen(utf8);
    float used = 0;
    const char *s = utf8, *word = NULL; // where the last whole word ends
    while (*s && !(words && *s == '\n')) {
        const char *next = s;
        uint32_t c = next_codepoint(&next);
        const Glyph *g = glyph(c, pixel_size(size));
        if (words && c == ' ' && s > utf8 && s[-1] != ' ')
            word = s;
        used += g ? g->advance : 0;
        if (used > width && !(words && c == ' '))
            return (size_t)((word ? word : s) - utf8);
        s = next;
    }
    return (size_t)(s - utf8);
}

void text_draw(DrawList *list, const char *utf8, float x, float y, float size, uint32_t color,
               float max_width)
{
    if (!setup())
        return;
    if (t.full && list->glyphs == NULL) {
        // Nothing in this frame uses the atlas yet, so it is safe to empty it.
        memset(t.atlas.pixels, 0, ATLAS_SIZE * ATLAS_SIZE);
        memset(t.table, 0, sizeof t.table);
        t.x = t.y = t.row_height = t.count = 0;
        t.full = false;
        t.atlas.dirty_top = 0;
        t.atlas.dirty_bottom = ATLAS_SIZE;
    }
    list->glyphs = &t.atlas;

    int pixels = pixel_size(size);
    const char *rest = utf8, *tail = NULL;
    float end = 0;
    if (max_width > 0 && text_width(utf8, size) > max_width) {
        // Keep as many letters as fit in front of the dots.
        const Glyph *dot = glyph('.', pixels);
        float room = max_width - (dot ? dot->advance * 3 : 0);
        for (const char *s = utf8; *s;) {
            const Glyph *g = glyph(next_codepoint(&s), pixels);
            end += g ? g->advance : 0;
            if (end > room)
                break;
            rest = s;
        }
        while (rest > utf8 && rest[-1] == ' ')
            rest--;
        tail = "...";
    } else {
        rest = utf8 + strlen(utf8);
    }

    float baseline = roundf(y);
    for (const char *s = utf8; s < rest || tail;) {
        if (s >= rest) {
            s = tail;
            rest = tail + 3;
            tail = NULL;
        }
        const Glyph *g = glyph(next_codepoint(&s), pixels);
        if (!g)
            continue;
        // Whole pixels only, so letters stay sharp.
        draw_quad(list, (Quad){.x = roundf(x) + g->left, .y = baseline + g->top, .w = g->w,
                               .h = g->h, .color = color, .kind = QUAD_GLYPH, .u = g->u,
                               .v = g->v});
        x += g->advance;
    }
}
