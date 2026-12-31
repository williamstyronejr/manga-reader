#include "tags.h"
#include "library.h"
#include "store.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *tag;
    int manga;
} Pair;

static struct {
    bool wanted, waiting; // for the database
    bool outdated;
    StoredNames stored;
    int serial; // of the library that the rest is about

    Tag *tags;
    int count;
    int *manga; // what the tags point into
} t;

static int lower(char c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : (unsigned char)c;
}

static int compare_text(const char *a, const char *b)
{
    while (*a && lower(*a) == lower(*b))
        a++, b++;
    return lower(*a) - lower(*b);
}

static int compare_pairs(const void *left, const void *right)
{
    const Pair *a = left, *b = right;
    int order = compare_text(a->tag, b->tag);
    return order ? order : a->manga - b->manga;
}

static void forget(void)
{
    free(t.tags);
    free(t.manga);
    t.tags = NULL;
    t.manga = NULL;
    t.count = 0;
}

static void collect(const Library *library)
{
    forget();
    size_t room = (size_t)t.stored.title_count + 1;
    Pair *pairs = malloc(room * sizeof *pairs);
    t.tags = malloc(room * sizeof *t.tags);
    t.manga = malloc(room * sizeof *t.manga);
    int count = 0;
    const StoredTitle *rows = t.stored.titles; // sorted by manga
    for (int i = 0; pairs && t.tags && t.manga && i < library->count; i++) {
        const char *folder = library->manga[i].title;
        int low = 0, high = t.stored.title_count;
        while (low < high) {
            int middle = (low + high) / 2;
            if (strcmp(rows[middle].manga, folder) < 0)
                low = middle + 1;
            else
                high = middle;
        }
        for (; low < t.stored.title_count && strcmp(rows[low].manga, folder) == 0; low++)
            pairs[count++] = (Pair){rows[low].title, i};
    }
    if (count)
        qsort(pairs, (size_t)count, sizeof *pairs, compare_pairs);
    for (int i = 0; i < count; i++) {
        if (i == 0 || compare_text(pairs[i].tag, pairs[i - 1].tag) != 0)
            t.tags[t.count++] = (Tag){.name = pairs[i].tag, .manga = t.manga + i};
        t.manga[i] = pairs[i].manga;
        t.tags[t.count - 1].count++;
    }
    free(pairs);
}

static void ask(void)
{
    t.waiting = true;
    store_load_names(ALL_TAGS);
}

void tags_want(void)
{
    if (!t.wanted)
        ask();
    t.wanted = true;
}

void tags_changed(void)
{
    if (t.wanted)
        ask();
}

void tags_stop(void)
{
    forget();
    store_free_names(&t.stored);
    t.wanted = t.waiting = false;
    t.outdated = true;
}

void tags_update(void)
{
    const Library *library = library_update();
    StoredNames stored;
    if (t.waiting && store_take_names(ALL_TAGS, &stored)) {
        forget(); // these point into what is about to go
        store_free_names(&t.stored);
        t.stored = stored;
        t.waiting = false;
        t.outdated = true;
    }
    if (t.outdated || t.serial != library->serial)
        collect(library);
    t.outdated = false;
    t.serial = library->serial;
}

bool tags_ready(void)
{
    return t.wanted && !t.waiting;
}

const Tag *tags_list(int *count)
{
    *count = t.count;
    return t.tags;
}

const Tag *tags_find(const char *name)
{
    int low = 0, high = t.count;
    while (low < high) {
        int middle = (low + high) / 2;
        if (compare_text(t.tags[middle].name, name) < 0)
            low = middle + 1;
        else
            high = middle;
    }
    return low < t.count && compare_text(t.tags[low].name, name) == 0 ? &t.tags[low] : NULL;
}
