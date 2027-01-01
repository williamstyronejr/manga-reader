#include "text.h"
#include "platform.h"
#include "system_font.h"
#include "thread.h"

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

extern const unsigned char font_data[], heading_font_data[], icon_font_data[];

enum {
    FIRST_SIZE = 1024, MAX_SIZE = 4096, // of the atlas
    MAX_FONTS = 8,    // the built-in one, and those of the system
    MAX_WANTED = 64,  // letters to look for at once
    MAX_MISSING = 512
};

// On top of a codepoint: which font it is from. Letters that the one for headings lacks come
// from the others.
#define HEADING 0x80000000u
#define ICON 0x40000000u

typedef struct {
    uint32_t codepoint; // with one of the above
    uint16_t size; // 0: free entry
    int16_t u, v, w, h;
    int16_t left, top; // from pen position to top left corner
    float advance;
} Glyph;

static struct {
    bool ready, broken;
    stbtt_fontinfo fonts[MAX_FONTS]; // the built-in one is the first
    int font_count;
    stbtt_fontinfo heading, icons;
    GlyphAtlas atlas;
    int x, y, row_height; // where the next glyph goes
    bool full;
    Glyph *table;
    uint32_t table_size; // a power of two
    int count;
    unsigned frame, emptied; // the latter is when the atlas was last emptied

    uint32_t wanted[MAX_WANTED]; // that no font has so far
    int wanted_count;
    uint32_t missing[MAX_MISSING]; // that the system has no font for either
    int missing_count;
} t;

// Looks for fonts with the letters that are wanted, in the background. While
// `running` all of this belongs to the thread, but `done` always to the lock.
static struct {
    Thread thread;
    bool running;
    uint32_t letters[MAX_WANTED];
    bool found[MAX_WANTED];
    int count;
    stbtt_fontinfo fonts[MAX_FONTS];
    int font_count, room;
    Mutex lock;
    bool done;
} finder = {.lock = MUTEX_INIT};

// Room for letters; a larger one replaces the old. Everything has to be drawn again.
static bool make_atlas(int size)
{
    uint32_t table_size = (uint32_t)size * (uint32_t)size / 256;
    uint8_t *pixels = calloc((size_t)size, (size_t)size);
    Glyph *table = calloc(table_size, sizeof *table);
    if (!pixels || !table) {
        free(pixels);
        free(table);
        return false;
    }
    free(t.atlas.pixels);
    free(t.table);
    t.atlas = (GlyphAtlas){.pixels = pixels, .size = size, .dirty_bottom = size};
    t.table = table;
    t.table_size = table_size;
    return true;
}

static bool setup(void)
{
    if (t.ready || t.broken)
        return t.ready;
    t.ready = make_atlas(FIRST_SIZE) && stbtt_InitFont(&t.fonts[0], font_data, 0) &&
              stbtt_InitFont(&t.heading, heading_font_data, 0) &&
              stbtt_InitFont(&t.icons, icon_font_data, 0);
    t.font_count = 1;
    t.broken = !t.ready;
    return t.ready;
}

// ---------------------------------------------------------------- Other fonts

static bool any_font_has(const stbtt_fontinfo *fonts, int count, uint32_t letter)
{
    for (int i = 0; i < count; i++)
        if (stbtt_FindGlyphIndex(&fonts[i], (int)letter))
            return true;
    return false;
}

THREAD_FUNCTION(find_fonts)
{
    (void)arg;
    for (int i = 0; i < finder.count; i++) {
        uint32_t letter = finder.letters[i];
        finder.found[i] = any_font_has(finder.fonts, finder.font_count, letter);
        SystemFont file;
        for (int k = 0; !finder.found[i] && finder.font_count < finder.room &&
                        system_font(letter, k, &file); k++) {
            stbtt_fontinfo *font = &finder.fonts[finder.font_count];
            int start = stbtt_GetFontOffsetForIndex(file.data, file.index);
            if (start < 0 || !stbtt_InitFont(font, file.data, start) ||
                !stbtt_FindGlyphIndex(font, (int)letter))
                continue;
            finder.font_count++;
            finder.found[i] = true;
        }
    }
    mutex_lock(&finder.lock);
    finder.done = true;
    mutex_unlock(&finder.lock);
    plat_wake();
    return 0;
}

static void add_missing(uint32_t letter)
{
    if (t.missing_count < MAX_MISSING)
        t.missing[t.missing_count++] = letter;
}

static void start_finder(void)
{
    memcpy(finder.letters, t.wanted, sizeof t.wanted);
    finder.count = t.wanted_count;
    finder.font_count = 0;
    finder.room = MAX_FONTS - t.font_count;
    finder.done = false;
    finder.running = thread_start(&finder.thread, find_fonts, NULL);
    for (int i = 0; !finder.running && i < t.wanted_count; i++)
        add_missing(t.wanted[i]);
}

// Returns whether there is news.
static bool finish_finder(void)
{
    mutex_lock(&finder.lock);
    bool done = finder.done;
    mutex_unlock(&finder.lock);
    if (!finder.running || !done)
        return false;
    thread_join(finder.thread);
    finder.running = false;
    for (int i = 0; i < finder.font_count; i++)
        t.fonts[t.font_count++] = finder.fonts[i];
    for (int i = 0; i < finder.count; i++)
        if (!finder.found[i])
            add_missing(finder.letters[i]);
    t.wanted_count = 0; // those that came later are asked for again when drawn
    return true;
}

static bool contains(const uint32_t *letters, int count, uint32_t letter)
{
    for (int i = 0; i < count; i++)
        if (letters[i] == letter)
            return true;
    return false;
}

typedef struct {
    const stbtt_fontinfo *font;
    int index;   // 0 is the picture for unknown letters
    bool wanted; // a font for it is being looked for
} Letter;

static Letter find_letter(uint32_t c)
{
    const stbtt_fontinfo *special = c & HEADING ? &t.heading : c & ICON ? &t.icons : NULL;
    c &= ~(HEADING | ICON);
    int place = special ? stbtt_FindGlyphIndex(special, (int)c) : 0;
    if (place)
        return (Letter){special, place, false};
    for (int i = 0; i < t.font_count; i++) {
        int index = stbtt_FindGlyphIndex(&t.fonts[i], (int)c);
        if (index)
            return (Letter){&t.fonts[i], index, false};
    }
    bool wanted = !contains(t.missing, t.missing_count, c) && t.missing_count < MAX_MISSING;
    if (wanted && t.wanted_count < MAX_WANTED && !contains(t.wanted, t.wanted_count, c)) {
        t.wanted[t.wanted_count++] = c;
        plat_request_redraw(); // so that text_begin_frame can start looking
    }
    // Titles often have Japanese punctuation. Something similar will do for it.
    static const uint32_t similar[][2] = {
        {0x3000, ' '}, {0x3001, ','}, {0x3002, '.'}, {0x300C, '"'}, {0x300D, '"'}, {0x300E, '"'},
        {0x300F, '"'}, {0x3010, '['}, {0x3011, ']'}, {0x301C, '~'}, {0x30FB, 0xB7}};
    if (c >= 0xFF01 && c <= 0xFF5E) // the same as ASCII, but wider
        c = c - 0xFF01 + '!';
    for (size_t i = 0; i < sizeof similar / sizeof *similar; i++)
        if (similar[i][0] == c)
            c = similar[i][1];
    return (Letter){&t.fonts[0], stbtt_FindGlyphIndex(&t.fonts[0], (int)c), wanted};
}

void text_begin_frame(void)
{
    if (!setup())
        return;
    t.frame++;
    bool news = finish_finder();
    if (news || t.full) {
        // If it was only just emptied, a single frame needs more than there is.
        bool larger = t.full && t.frame - t.emptied <= 2 && t.atlas.size < MAX_SIZE;
        if (!larger || !make_atlas(t.atlas.size * 2)) {
            memset(t.atlas.pixels, 0, (size_t)t.atlas.size * (size_t)t.atlas.size);
            memset(t.table, 0, t.table_size * sizeof *t.table);
            t.atlas.dirty_top = 0;
            t.atlas.dirty_bottom = t.atlas.size;
        }
        t.x = t.y = t.row_height = t.count = 0;
        t.full = false;
        t.emptied = t.frame;
    }
    if (t.wanted_count && !finder.running)
        start_finder();
}

void text_stop(void)
{
    if (finder.running)
        thread_join(finder.thread);
    finder.running = false;
    t.wanted_count = 0;
}

// ---------------------------------------------------------------- Letters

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

// Finds a glyph, drawing it into the atlas the first time.
static const Glyph *glyph(uint32_t codepoint, int size)
{
    uint32_t slot = (codepoint * 2654435761u ^ (uint32_t)size * 40503u) & (t.table_size - 1);
    while (t.table[slot].size) {
        if (t.table[slot].codepoint == codepoint && t.table[slot].size == size)
            return &t.table[slot];
        slot = (slot + 1) & (t.table_size - 1);
    }

    Letter letter = find_letter(codepoint);
    const stbtt_fontinfo *font = letter.font;
    int index = letter.index, atlas_size = t.atlas.size;
    float scale = stbtt_ScaleForMappingEmToPixels(font, (float)size);
    int advance, bearing, x0, y0, x1, y1;
    stbtt_GetGlyphHMetrics(font, index, &advance, &bearing);
    float width = (float)advance * scale;
    stbtt_GetGlyphBitmapBox(font, index, scale, scale, &x0, &y0, &x1, &y1);
    if (letter.wanted && !index) { // leave a gap for now
        x0 = y0 = x1 = y1 = 0;
        width = (float)size;
    }
    int w = x1 - x0, h = y1 - y0;

    if (t.x + w + 1 > atlas_size) {
        t.x = 0;
        t.y += t.row_height + 1;
        t.row_height = 0;
    }
    if (t.y + h + 1 > atlas_size || w + 1 > atlas_size ||
        (uint32_t)t.count > t.table_size * 3 / 4) {
        // Start over with the next frame, unless that will not help.
        if (!t.full && (atlas_size < MAX_SIZE || t.emptied != t.frame))
            plat_request_redraw();
        t.full = true;
        return NULL;
    }
    if (w > 0 && h > 0) {
        stbtt_MakeGlyphBitmap(font, t.atlas.pixels + t.y * atlas_size + t.x, w, h, atlas_size,
                              scale, scale, index);
        if (t.atlas.dirty_top == t.atlas.dirty_bottom)
            t.atlas.dirty_top = t.y;
        if (t.y < t.atlas.dirty_top)
            t.atlas.dirty_top = t.y;
        if (t.y + h > t.atlas.dirty_bottom)
            t.atlas.dirty_bottom = t.y + h;
    }
    t.table[slot] = (Glyph){codepoint, (uint16_t)size, (int16_t)t.x, (int16_t)t.y, (int16_t)w,
                            (int16_t)h, (int16_t)x0, (int16_t)y0, width};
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

static float width_in(uint32_t font, const char *utf8, float size)
{
    if (!setup())
        return 0;
    float width = 0;
    while (*utf8) {
        const Glyph *g = glyph(next_codepoint(&utf8) | font, pixel_size(size));
        width += g ? g->advance : 0;
    }
    return width;
}

float text_width(const char *utf8, float size)
{
    return width_in(0, utf8, size);
}

float heading_width(const char *utf8, float size)
{
    return width_in(HEADING, utf8, size);
}

bool text_is_known(const char *utf8)
{
    while (setup() && *utf8) {
        Letter letter = find_letter(next_codepoint(&utf8));
        if (!letter.index && !letter.wanted)
            return false;
    }
    return true;
}

// Japanese and Chinese have no spaces: a line can end before any letter, except those
// that belong to the one before.
static bool can_start_line(uint32_t c)
{
    static const uint32_t cannot[] = {0x3001, 0x3002, 0x300D, 0x300F, 0x3011, 0x3063, 0x30C3,
                                      0x30FC, 0xFF01, 0xFF09, 0xFF0C, 0xFF0E, 0xFF1F};
    bool letter = (c >= 0x3000 && c < 0xA000) || (c >= 0xF900 && c < 0xFB00) ||
                  (c >= 0xFF00 && c < 0xFFF0) || (c >= 0x20000 && c < 0x32000);
    return letter && !contains(cannot, sizeof cannot / sizeof *cannot, c);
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
        if (words && s > utf8 && ((c == ' ' && s[-1] != ' ') || can_start_line(c)))
            word = s;
        used += g ? g->advance : 0;
        if (used > width && !(words && c == ' '))
            return (size_t)((word ? word : s) - utf8);
        s = next;
    }
    return (size_t)(s - utf8);
}

static void draw_in(uint32_t font, DrawList *list, const char *utf8, float x, float y, float size,
                    uint32_t color, float max_width)
{
    if (!setup())
        return;
    list->glyphs = &t.atlas;

    int pixels = pixel_size(size);
    const char *rest = utf8, *tail = NULL;
    float end = 0;
    if (max_width > 0 && width_in(font, utf8, size) > max_width) {
        // Keep as many letters as fit in front of the dots.
        const Glyph *dot = glyph('.' | font, pixels);
        float room = max_width - (dot ? dot->advance * 3 : 0);
        for (const char *s = utf8; *s;) {
            const Glyph *g = glyph(next_codepoint(&s) | font, pixels);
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
        const Glyph *g = glyph(next_codepoint(&s) | font, pixels);
        if (!g)
            continue;
        // Whole pixels only, so letters stay sharp.
        draw_quad(list, (Quad){.x = roundf(x) + g->left, .y = baseline + g->top, .w = g->w,
                               .h = g->h, .color = color, .kind = QUAD_GLYPH, .u = g->u,
                               .v = g->v});
        x += g->advance;
    }
}

void text_draw(DrawList *list, const char *utf8, float x, float y, float size, uint32_t color,
               float max_width)
{
    draw_in(0, list, utf8, x, y, size, color, max_width);
}

void heading_draw(DrawList *list, const char *utf8, float x, float y, float size, uint32_t color,
                  float max_width)
{
    draw_in(HEADING, list, utf8, x, y, size, color, max_width);
}

void icon_draw(DrawList *list, Icon icon, float x, float y, float size, uint32_t color)
{
    if (icon == ICON_NONE || !setup())
        return;
    list->glyphs = &t.atlas;
    int pixels = pixel_size(size);
    const Glyph *g = glyph((uint32_t)icon | ICON, pixels);
    if (g)
        draw_quad(list, (Quad){.x = roundf(x) + g->left, .y = roundf(y) + (float)pixels + g->top,
                               .w = g->w, .h = g->h, .color = color, .kind = QUAD_GLYPH,
                               .u = g->u, .v = g->v});
}
