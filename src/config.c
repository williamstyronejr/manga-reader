#include "config.h"
#include "platform.h"
#include "settings.h"
#include "theme.h"
#include "thread.h"
#include "ui.h"

#include <ctype.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_FILE = 1 << 16, MAX_ERRORS = 20, WATCH_MS = 500 };

typedef enum { COLOR, COLOR_WITH_OPACITY, NUMBER, CHOICE } Kind;

typedef struct {
    const char *name;
    Kind kind;
    size_t at; // in Theme
    // Colors follow two others until they are set: they are so many thousandths of the way
    // from one to the other. As long as those are the usual ones, so is this.
    size_t from, to;
    int part;
    float low, high;            // of numbers
    const char *const *choices; // the position is the value; ends with NULL
    const char *about;
} Option;

static const char *const sidebar_sizes[] = {"auto", "wide", "narrow", "hidden", NULL};
static const char *const sidebar_sides[] = {"left", "right", NULL};
static const char *const panel_styles[] = {"solid", "glass", "apple-glass", NULL}; // PanelStyle
static const char *const apple_glass_styles[] = {"regular", "clear", NULL};

#define AT(field) offsetof(Theme, field)
#define BASE(field) .kind = COLOR, .at = AT(field)
#define FOLLOWS(field, a, b, thousandths)                                                 \
    .kind = COLOR, .at = AT(field), .from = AT(a), .to = AT(b), .part = thousandths

// Those that others follow come first.
static const Option options[] = {
    {"background", BASE(background),
     .about = "Behind everything"},
    {"text", BASE(text),
     .about = "Titles, and whatever is under the pointer"},
    {"accent", BASE(accent),
     .about = "The main button, what is selected, progress, and switches that are on"},
    {"text-normal", FOLLOWS(text_normal, text, background, 190),
     .about = "Most text"},
    {"text-dim", FOLLOWS(text_dim, text, background, 460),
     .about = "Details, such as the number of pages"},
    {"text-faint", FOLLOWS(text_faint, text, background, 750),
     .about = "Switches that are off, and the letters on missing covers"},
    {"text-selected", FOLLOWS(text_selected, background, accent, 450),
     .about = "Behind selected text in a text box"},
    {"accent-hover", FOLLOWS(accent_hover, accent, text, 260),
     .about = "The main button under the pointer"},
    {"accent-text", BASE(accent_text), // see finish
     .about = "Text on top of the accent. Unless it is set, this is the background or the text, "
               "whichever is easier to read"},
    {"surface", FOLLOWS(surface, background, text, 32),
     .about = "Behind settings that belong together"},
    {"card", FOLLOWS(card, background, text, 65),
     .about = "Buttons, text boxes, tags, and covers that are missing"},
    {"card-hover", FOLLOWS(card_hover, card, text, 115),
     .about = "The same under the pointer"},
    {"card-active", FOLLOWS(card_active, card, text, 195),
     .about = "A small button in a row under the pointer"},
    {"card-selected", FOLLOWS(card_selected, card, text, 80),
     .about = "Rows that are selected or under the pointer"},
    {"sidebar", FOLLOWS(sidebar, background, text, -25),
     .about = "The bar with Library, Search, Tags and Settings"},
    {"sidebar-hover", FOLLOWS(sidebar_hover, sidebar, text, 60),
     .about = "An item of it under the pointer"},
    {"sidebar-selected", FOLLOWS(sidebar_selected, sidebar, text, 120),
     .about = "The item of it that is showing"},
    {"panel", FOLLOWS(panel, background, text, 100),
     .about = "Menus, questions and messages"},
    {"panel-border", FOLLOWS(panel_border, panel, text, 140),
     .about = "The line around them, and keys in the list of shortcuts"},
    {"panel-selected", FOLLOWS(panel_selected, panel, text, 105),
     .about = "What is selected in them"},
    {"reader-background", FOLLOWS(reader_background, background, text, -50),
     .about = "Around the pages while reading"},
    {"shade", .kind = COLOR_WITH_OPACITY, .at = AT(shade),
     .about = "Over everything else while there is a question. The last two digits are the "
               "opacity"},
    {"scroll-bar", FOLLOWS(scroll_bar, text, background, 450),
     .about = "The bar that shows while something scrolls"},
    {"warning", BASE(warning), // see finish
     .about = "Text that warns"},
    {"error", BASE(error),
     .about = "Text that says that something has failed"},
    {"corner-radius", .kind = NUMBER, .at = AT(corner_radius), .high = 20,
     .about = "How round corners are: 0 is square. This is the size on buttons, and the "
               "rest goes along"},
    {"cover-size", .kind = NUMBER, .at = AT(cover_size), .low = 80, .high = 400,
     .about = "The least width of a cover in the library. As many as fit go in a row"},
    {"cover-gap", .kind = NUMBER, .at = AT(cover_gap), .high = 80,
     .about = "The space between covers"},
    {"sidebar-size", .kind = CHOICE, .at = AT(sidebar_size), .choices = sidebar_sizes,
     .about = "With auto it is wide in wide windows. When it is hidden, the keys F, S and T in\n"
               "# the library lead to the search, the settings and the tags"},
    {"sidebar-side", .kind = CHOICE, .at = AT(sidebar_right), .choices = sidebar_sides,
     .about = "The edge that it is at"},
    {"panel-style", .kind = CHOICE, .at = AT(glass), .choices = panel_styles,
     .about = "What menus, questions, messages, the sidebar and the bar while reading are made of.\n"
               "# Glass shows what is behind it, blurred, and is drawn by the app. With apple-glass,\n"
               "# macOS 26 and later draw their own instead; other systems then use glass"},
    {"glass-tint", .kind = NUMBER, .at = AT(glass_tint), .high = 100,
     .about = "How much of what is behind glass its color hides, in percent. Text is hard to read\n"
               "# on glass with little of it. For glass that the app draws"},
    {"apple-glass-style", .kind = CHOICE, .at = AT(apple_glass_clear),
     .choices = apple_glass_styles,
     .about = "Of the two kinds of glass that Apple has, clear shows more of what is behind it"},
    {"apple-glass-tint", .kind = NUMBER, .at = AT(apple_glass_tint), .high = 100,
     .about = "The same as glass-tint, for the glass of Apple"},
};
enum { OPTIONS = sizeof options / sizeof *options };

typedef struct {
    char *path; // or NULL
    bool there;
    uint64_t size, modified;
} Watched;

static struct {
    char theme[64];
    bool picks_theme;
    char errors[MAX_ERRORS][256];
    int error_count;
    bool started;
    Thread thread;
} c;

// The files, for the thread. It holds the lock while it asks the system about them.
static struct {
    Mutex lock;
    Condition condition;
    bool stop;
    Watched files[2]; // the config file, and the theme
} watch = {.lock = MUTEX_INIT, .condition = CONDITION_INIT};

// What it has found out. Has a lock of its own, so that no frame has to wait for the system.
static struct {
    Mutex lock;
    bool changed;
} news = {.lock = MUTEX_INIT};

static bool exchange_news(bool changed)
{
    mutex_lock(&news.lock);
    bool before = news.changed;
    news.changed = changed;
    mutex_unlock(&news.lock);
    return before;
}

static void add_error(const char *file, int line, const char *problem, const char *what)
{
    if (c.error_count == MAX_ERRORS)
        return;
    char where[24] = "";
    if (line)
        snprintf(where, sizeof where, ", line %d", line);
    snprintf(c.errors[c.error_count++], sizeof c.errors[0], "%.60s%s: %.40s%s", file, where, what,
             problem);
}

// ---------------------------------------------------------------- Reading

static uint32_t *color_of(Theme *t, size_t at) { return (uint32_t *)(void *)((char *)t + at); }

static uint32_t usual_color(size_t at)
{
    Theme usual = theme_usual;
    return *color_of(&usual, at);
}

// #rgb, #rrggbb or #rrggbbaa, also without the first sign.
static bool parse_color(const char *text, bool with_opacity, uint32_t *color)
{
    text += text[0] == '#';
    size_t length = strlen(text);
    if (strspn(text, "0123456789abcdefABCDEF") != length ||
        (length != 3 && length != 6 && !(length == 8 && with_opacity)))
        return false;
    uint32_t value = (uint32_t)strtoul(text, NULL, 16);
    if (length == 3)
        value = (value >> 8 & 15) * 0x110000 + (value >> 4 & 15) * 0x1100 + (value & 15) * 0x11;
    *color = length == 8 ? value << 24 | value >> 8 : 0xFF000000 | value;
    return true;
}

// Returns NULL, or what is wrong with the value.
static const char *set_option(Theme *t, const Option *option, const char *value)
{
    static char problem[120];
    void *at = (char *)t + option->at;
    if (option->kind == COLOR || option->kind == COLOR_WITH_OPACITY) {
        bool opacity = option->kind == COLOR_WITH_OPACITY;
        return parse_color(value, opacity, at) ? NULL
               : opacity ? " must be a color such as #00000099"
                         : " must be a color such as #7c9cff";
    }
    if (option->kind == NUMBER) {
        // Not strtof, which would want a comma in some countries.
        float number = 0, place = 1;
        const char *p = value;
        for (; isdigit((unsigned char)*p) && number < 1e6f; p++)
            number = number * 10 + (float)(*p - '0');
        for (p += *p == '.'; p > value && isdigit((unsigned char)*p); p++)
            number += (float)(*p - '0') * (place /= 10);
        if (*p || !isdigit((unsigned char)value[0]) || number < option->low ||
            number > option->high) {
            snprintf(problem, sizeof problem, " must be a number from %g to %g",
                     (double)option->low, (double)option->high);
            return problem;
        }
        *(float *)at = number;
        return NULL;
    }
    size_t used = (size_t)snprintf(problem, sizeof problem, " must be one of:");
    for (int i = 0; option->choices[i]; i++) {
        if (strcmp(value, option->choices[i]) == 0) {
            *(int *)at = i;
            return NULL;
        }
        used += (size_t)snprintf(problem + used, sizeof problem - used, "%s %s", i ? "," : "",
                                 option->choices[i]);
    }
    return problem;
}

static char *trim(char *text)
{
    text += strspn(text, " \t\r");
    size_t length = strlen(text);
    while (length && strchr(" \t\r", text[length - 1]))
        length--;
    text[length] = 0;
    return text;
}

// The value without a comment after it, which starts with a # between spaces: colors start
// with that sign too.
static char *clean_value(char *value)
{
    for (char *p = value; (p = strchr(p, '#')); p++)
        if (p > value && strchr(" \t", p[-1]) && (!p[1] || strchr(" \t\r", p[1]))) {
            *p = 0;
            break;
        }
    value = trim(value);
    size_t length = strlen(value);
    if (length > 1 && value[0] == '"' && value[length - 1] == '"') {
        value[length - 1] = 0;
        value++;
    }
    return value;
}

// Goes through the text. With `chosen`, it may choose a theme.
static void parse(char *text, const char *file, Theme *t, bool *set, char *chosen, size_t size)
{
    if (strncmp(text, "\xEF\xBB\xBF", 3) == 0) // some editors on Windows put this there
        text += 3;
    int number = 1;
    for (char *line = text, *next; line; line = next, number++) {
        next = strchr(line, '\n');
        if (next)
            *next++ = 0;
        line = trim(line);
        if (!line[0] || line[0] == '#')
            continue;
        char *equals = strchr(line, '=');
        if (!equals) {
            add_error(file, number, " has no =, as in: accent = #7c9cff", line);
            continue;
        }
        *equals = 0;
        const char *name = trim(line), *value = clean_value(equals + 1);
        if (strcmp(name, "theme") == 0) {
            if (chosen)
                snprintf(chosen, size, "%s", value);
            else
                add_error(file, number, " can only be in the config file", name);
            continue;
        }
        int i = 0;
        while (i < OPTIONS && strcmp(options[i].name, name) != 0)
            i++;
        const char *problem = i == OPTIONS ? " is not an option"
                                           : set_option(t, &options[i], value);
        if (problem)
            add_error(file, number, problem, name);
        else
            set[i] = true;
    }
}

// ---------------------------------------------------------------- Themes

static const BuiltInTheme *built_in(const char *name)
{
    for (int i = 0; i < built_in_theme_count; i++)
        if (strcmp(built_in_themes[i].name, name) == 0)
            return &built_in_themes[i];
    return NULL;
}

static char *config_path(const char *name)
{
    char *folder = fs_config_dir(), *path = folder ? fs_join(folder, name) : NULL;
    free(folder);
    return path;
}

// Malloc'ed; NULL if there is no such file or nothing is in it.
static char *read_text(const Watched *file, const char *name)
{
    if (!file->there || !file->size)
        return NULL;
    size_t size = 0;
    char *data = (char *)fs_read(file->path, MAX_FILE, &size);
    char *text = data ? malloc(size + 1) : NULL;
    if (text) {
        memcpy(text, data, size);
        text[size] = 0;
    } else {
        add_error(name, 0, "cannot be read", "");
    }
    free(data);
    return text;
}

static Watched look_at(char *path)
{
    Watched file = {.path = path};
    file.there = path && fs_stat(path, &file.size, &file.modified);
    return file;
}

// Makes a color stand out from what is behind it, if it does not.
static uint32_t readable(uint32_t color, const Theme *t)
{
    for (int i = 0; i < 10 && theme_contrast(color, t->background) < 3; i++)
        color = theme_mix(color, t->text, 150);
    return color;
}

// Works out the colors that nobody has set.
static void finish(Theme *t, const bool *set)
{
    // What lies on top of the rest is lighter than that, whichever way the text goes.
    bool light = theme_contrast(t->background, 0) > theme_contrast(t->text, 0);
    for (int i = 0; i < OPTIONS; i++) {
        const Option *option = &options[i];
        if (option->kind != COLOR || set[i])
            continue;
        uint32_t *color = color_of(t, option->at);
        if (option->part) {
            uint32_t from = *color_of(t, option->from), to = *color_of(t, option->to);
            if (from != usual_color(option->from) || to != usual_color(option->to))
                *color = theme_mix(from, to, option->at == AT(panel) && light ? -40 : option->part);
        } else if (option->at == AT(accent_text)) {
            *color = theme_contrast(t->background, t->accent) >= theme_contrast(t->text, t->accent)
                         ? t->background : t->text;
        } else if (option->at == AT(warning) || option->at == AT(error)) {
            *color = readable(*color, t);
        }
    }
}

// Takes what this theme says. Returns its file, which is not there if it is built in.
static Watched read_theme(const char *theme_name, Theme *t, bool *set)
{
    Watched file = {0};
    char name[80];
    snprintf(name, sizeof name, "themes/%s", theme_name);
    if (theme_name[0] != '.' && !strpbrk(theme_name, "/\\:"))
        file = look_at(config_path(name));
    const BuiltInTheme *own = built_in(theme_name);
    if (file.there) {
        char *text = read_text(&file, name);
        if (text)
            parse(text, name, t, set, NULL, 0);
        free(text);
    } else if (own) {
        char copy[600];
        snprintf(copy, sizeof copy, "%s", own->text);
        parse(copy, own->name, t, set, NULL, 0);
    } else {
        add_error(name, 0, "there is no such theme", "");
    }
    return file;
}

Theme config_preview(const char *name)
{
    int errors = c.error_count; // those are not about what is used
    Theme result = theme_usual;
    bool set[OPTIONS] = {false};
    char ignored[sizeof c.theme];
    Watched file = read_theme(name, &result, set), config = look_at(config_path("config"));
    char *text = read_text(&config, "config");
    if (text)
        parse(text, "config", &result, set, ignored, sizeof ignored);
    finish(&result, set);
    free(text);
    free(file.path);
    free(config.path);
    c.error_count = errors;
    return result;
}

static void load(void)
{
    // A change while this goes on is one that the thread will find.
    Watched config = look_at(config_path("config"));
    Theme from_config = theme_usual, result = theme_usual;
    bool set[OPTIONS] = {false};
    char chosen[sizeof c.theme] = "";
    c.error_count = 0;

    // First only for the theme; the rest goes on top of that.
    char *text = read_text(&config, "config");
    char *again = text ? malloc(strlen(text) + 1) : NULL;
    if (again) {
        strcpy(again, text);
        parse(text, "config", &from_config, set, chosen, sizeof chosen);
        memset(set, 0, sizeof set);
    }
    c.picks_theme = chosen[0] != 0;
    snprintf(c.theme, sizeof c.theme, "%s",
             c.picks_theme ? chosen : settings_get()->theme[0] ? settings_get()->theme : "Dark");

    Watched file = read_theme(c.theme, &result, set);
    if (again) { // its errors are known already
        int before = c.error_count;
        parse(again, "config", &result, set, chosen, sizeof chosen);
        c.error_count = before;
    }
    finish(&result, set);
    theme = result;
    free(text);
    free(again);

    mutex_lock(&watch.lock);
    free(watch.files[0].path);
    free(watch.files[1].path);
    watch.files[0] = config;
    watch.files[1] = file;
    exchange_news(false);
    mutex_unlock(&watch.lock);
}

const char *config_theme(void) { return c.theme; }
bool config_picks_theme(void) { return c.picks_theme; }

const char *config_error(int index)
{
    return index < c.error_count ? c.errors[index] : NULL;
}

bool config_themes(FsList *list)
{
    *list = (FsList){0};
    int capacity = 0;
#ifdef __APPLE__ // elsewhere they work too, but look like others
    const bool mac = true;
#else
    const bool mac = false;
#endif
    for (int i = 0; i < built_in_theme_count; i++)
        if ((mac || !strstr(built_in_themes[i].text, "apple-glass")) &&
            !fs_list_add(list, &capacity, built_in_themes[i].name, false))
            return false;
    char *path = config_path("themes");
    FsList files;
    if (path && fs_list(path, &files)) {
        for (int i = 0; i < files.count; i++)
            if (!files.entries[i].is_dir && !built_in(files.entries[i].name) &&
                strlen(files.entries[i].name) < sizeof c.theme)
                fs_list_add(list, &capacity, files.entries[i].name, false);
        fs_list_free(&files);
    }
    free(path);
    return true;
}

// ---------------------------------------------------------------- Watching

static bool has_changed(const Watched *before)
{
    uint64_t size = 0, modified = 0;
    bool there = before->path && fs_stat(before->path, &size, &modified);
    return there != before->there ||
           (there && (size != before->size || modified != before->modified));
}

// Two small questions to the system, twice a second, are nothing. Being told by it instead
// works differently on every system, and not at all on network drives.
THREAD_FUNCTION(watch_files)
{
    (void)arg;
    thread_lower_priority();
    mutex_lock(&watch.lock);
    while (!watch.stop) {
        if ((has_changed(&watch.files[0]) || has_changed(&watch.files[1])) &&
            !exchange_news(true))
            plat_wake();
        condition_wait_for(&watch.condition, &watch.lock, WATCH_MS);
    }
    mutex_unlock(&watch.lock);
    return 0;
}

static void say_error(void)
{
    if (c.error_count)
        ui_say(c.errors[0], false);
}

// ---------------------------------------------------------------- Explaining

typedef struct {
    char *text;
    size_t size, capacity;
} Writer;

static void write_text(Writer *w, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(w->text + w->size, w->capacity - w->size, format, arguments);
    va_end(arguments);
    if (length > 0)
        w->size += (size_t)length;
    if (w->size >= w->capacity) // cannot be, see config_template
        w->size = w->capacity - 1;
}

static const char *name_of(size_t at)
{
    for (int i = 0; i < OPTIONS; i++)
        if (options[i].at == at)
            return options[i].name;
    return "";
}

static void write_option(Writer *w, const Option *option)
{
    const void *at = (const char *)&theme_usual + option->at;
    write_text(w, "\n# %s.\n", option->about);
    if (option->part)
        write_text(w, "# Unless it is set, it follows %s and %s.\n", name_of(option->from),
                   name_of(option->to));
    if (option->kind == NUMBER)
        write_text(w, "# From %g to %g.\n", (double)option->low, (double)option->high);
    if (option->kind == CHOICE) {
        write_text(w, "# One of:");
        for (int i = 0; option->choices[i]; i++)
            write_text(w, "%s %s", i ? "," : "", option->choices[i]);
        write_text(w, "\n# %s = %s\n", option->name, option->choices[*(const int *)at]);
        return;
    }
    if (option->kind == NUMBER) {
        write_text(w, "# %s = %g\n", option->name, (double)*(const float *)at);
        return;
    }
    uint32_t color = *(const uint32_t *)at;
    if (option->kind == COLOR)
        write_text(w, "# %s = #%06x\n", option->name, (unsigned)(color & 0xFFFFFF));
    else
        write_text(w, "# %s = #%06x%02x\n", option->name, (unsigned)(color & 0xFFFFFF),
                   (unsigned)(color >> 24));
}

char *config_template(void)
{
    Writer w = {.capacity = 16000};
    w.text = malloc(w.capacity);
    if (!w.text)
        return NULL;
    char *path = config_path("config"), *themes = config_path("themes");
    write_text(&w,
               "# How Manga Reader looks. All options are here, with their usual values. To change\n"
               "# one, remove the # in front of it. This belongs in the file\n"
               "#   %s\n"
               "# The app reads it again as soon as it is saved, and never changes it.\n"
               "#\n"
               "# For people and programs that edit this:\n"
               "#   manga-reader --check-config           says what is wrong with it\n"
               "#   manga-reader --screenshot shot.png    draws the library without a window;\n"
               "#       --screen NAME for another screen: %s\n"
               "#       --size 1280x800 for another size\n"
               "\n"
               "# The colors to start from. What is set below goes on top of them. A theme of your\n"
               "# own is a file like this one, without this line, in the folder\n"
               "#   %s\n"
               "# Built in:", path ? path : "", config_screens, themes ? themes : "");
    for (int i = 0; i < built_in_theme_count; i++)
        write_text(&w, "%s %s", i ? "," : "", built_in_themes[i].name);
    write_text(&w, "\n# theme = Dark\n\n# ---- Colors, as #rrggbb\n"
                   "# background, text and accent are enough for a theme: most others follow them.\n");
    for (int i = 0; i < OPTIONS; i++) {
        if (options[i].kind >= NUMBER && options[i - 1].kind < NUMBER)
            write_text(&w, "\n# ---- Sizes and places\n");
        write_option(&w, &options[i]);
    }
    free(path);
    free(themes);
    return w.text;
}

bool config_check(FILE *out)
{
    static const struct {
        size_t text, behind;
        float enough;
    } pairs[] = {
        {AT(text), AT(background), 4.5f},        {AT(text_normal), AT(background), 4.5f},
        {AT(text_dim), AT(background), 3},       {AT(accent), AT(background), 3},
        {AT(warning), AT(background), 3},        {AT(error), AT(background), 3},
        {AT(text), AT(card), 4.5f},              {AT(text_normal), AT(card), 4.5f},
        {AT(text), AT(card_hover), 4.5f},        {AT(text), AT(sidebar), 4.5f},
        {AT(text), AT(sidebar_selected), 4.5f},  {AT(text), AT(panel), 4.5f},
        {AT(text), AT(panel_selected), 4.5f},    {AT(text_normal), AT(panel), 4.5f},
        {AT(accent_text), AT(accent), 4.5f},     {AT(accent_text), AT(accent_hover), 4.5f},
        {AT(text_normal), AT(reader_background), 3},
    };
    load();
    char *path = config_path("config");
    uint64_t size, modified;
    bool there = path && fs_stat(path, &size, &modified);
    fprintf(out, "File: %s%s\nTheme: %s\n", path ? path : "", there ? "" : " (does not exist)",
            c.theme);
    free(path);
    for (int i = 0; i < c.error_count; i++)
        fprintf(out, "Error: %s\n", c.errors[i]);
    for (size_t i = 0; i < sizeof pairs / sizeof *pairs; i++) {
        float contrast = theme_contrast(*color_of(&theme, pairs[i].text),
                                        *color_of(&theme, pairs[i].behind));
        if (contrast < pairs[i].enough)
            fprintf(out, "Hard to read: %s on %s has a contrast of %.1f, and needs %.1f\n",
                    name_of(pairs[i].text), name_of(pairs[i].behind), (double)contrast,
                    (double)pairs[i].enough);
    }
    // The worst that can be behind glass is a page that is as bright as the text, or as dark.
    uint32_t page = theme_contrast(theme.text, 0) > theme_contrast(theme.text, 0xFFFFFF) ? 0xFFFFFF : 0;
    float contrast = theme_contrast(
        theme.text, theme_mix(page, theme.panel, (int)(theme.glass_tint * 10)));
    if (theme.glass && contrast < 4.5f)
        fprintf(out, "Hard to read: text on glass can have a contrast of %.1f, and needs 4.5; "
                "a higher glass-tint helps\n", (double)contrast);
    if (!c.error_count)
        fprintf(out, "No errors\n");
    return c.error_count == 0;
}

// ---------------------------------------------------------------- Starting and stopping

const char config_screens[] = "library, search, tags, settings, manga, reader, menu";

void config_reload(void)
{
    load();
    plat_request_redraw();
}

void config_update(void)
{
    if (!exchange_news(false))
        return;
    load();
    say_error();
}

void config_start(void)
{
    load();
    say_error();
    watch.stop = false;
    c.started = thread_start(&c.thread, watch_files, NULL);
}

void config_stop(void)
{
    mutex_lock(&watch.lock);
    watch.stop = true;
    condition_wake_all(&watch.condition);
    mutex_unlock(&watch.lock);
    if (c.started)
        thread_join(c.thread);
    c.started = false;
    for (int i = 0; i < 2; i++) {
        free(watch.files[i].path);
        watch.files[i] = (Watched){0};
    }
}
