#include "settings.h"
#include "fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_FILE = 4096 };

static const char *const views[] = {"single", "dual", "strip"}; // by ReaderView
static Settings current;
static bool loaded;

static void set_language(const char *code)
{
    snprintf(current.language, sizeof current.language, "%.15s", code[0] ? code : "en");
}

// One "name value" per line. Lines that make no sense are ignored.
static void parse(char *text)
{
    for (char *line = strtok(text, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        char name[32], value[32];
        if (strncmp(line, "library ", 8) == 0) { // may have spaces in it
            if (strlen(line + 8) < sizeof current.library)
                strcpy(current.library, line + 8);
            continue;
        }
        if (strncmp(line, "theme ", 6) == 0) { // and so may this
            if (strlen(line + 6) < sizeof current.theme)
                strcpy(current.theme, line + 6);
            continue;
        }
        if (sscanf(line, "%31s %31s", name, value) != 2)
            continue;
        if (strcmp(name, "direction") == 0)
            current.right_to_left = strcmp(value, "right-to-left") == 0;
        if (strcmp(name, "erotica") == 0)
            current.erotica = strcmp(value, "show") == 0;
        if (strcmp(name, "scrolling") == 0)
            current.smooth_scrolling = strcmp(value, "smooth") == 0;
        if (strcmp(name, "chapters") == 0)
            current.last_first = strcmp(value, "last-first") == 0;
        if (strcmp(name, "pages") == 0)
            current.whole_chapter = strcmp(value, "all") == 0;
        if (strcmp(name, "updates") == 0)
            current.no_updates = strcmp(value, "off") == 0;
        if (strcmp(name, "new-chapters") == 0)
            current.fetch_new = strcmp(value, "download") == 0;
        if (strcmp(name, "language") == 0)
            set_language(value);
        for (int i = 0; strcmp(name, "view") == 0 && i < 3; i++)
            if (strcmp(value, views[i]) == 0)
                current.view = (ReaderView)i;
    }
}

const Settings *settings_get(void)
{
    if (loaded)
        return &current;
    loaded = true;
    set_language("");
    char *folder = fs_config_dir(), *path = folder ? fs_join(folder, "settings.txt") : NULL;
    size_t size = 0;
    char *file = path ? (char *)fs_read(path, MAX_FILE, &size) : NULL;
    char *text = file ? malloc(size + 1) : NULL;
    if (text) {
        memcpy(text, file, size);
        text[size] = 0;
        parse(text);
    }
    free(text);
    free(file);
    free(path);
    free(folder);
    return &current;
}

void settings_set(Settings settings)
{
    current = settings;
    set_language(settings.language);
    loaded = true;
    char *folder = fs_config_dir(), *path = folder ? fs_join(folder, "settings.txt") : NULL;
    char text[640];
    int size = snprintf(text, sizeof text,
                        "view %s\ndirection %s\nscrolling %s\nchapters %s\npages %s\n"
                        "updates %s\nnew-chapters %s\n"
                        "language %s\nerotica %s\n%s%s%s%s%s%s",
                        views[current.view],
                        current.right_to_left ? "right-to-left" : "left-to-right",
                        current.smooth_scrolling ? "smooth" : "steps",
                        current.last_first ? "last-first" : "first-first",
                        current.whole_chapter ? "all" : "limited",
                        current.no_updates ? "off" : "on",
                        current.fetch_new ? "download" : "tell", current.language,
                        current.erotica ? "show" : "hide", current.library[0] ? "library " : "",
                        current.library, current.library[0] ? "\n" : "",
                        current.theme[0] ? "theme " : "", current.theme,
                        current.theme[0] ? "\n" : "");
    if (path) {
        fs_make_dirs(folder);
        if (!fs_write(path, text, (size_t)size))
            fprintf(stderr, "manga-reader: could not save %s\n", path);
    }
    free(path);
    free(folder);
}
