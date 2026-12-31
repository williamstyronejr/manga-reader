#include "names.h"
#include "extractor.h"
#include "fs.h"
#include "library.h"
#include "pool.h"
#include "store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { KEY = 256 };

typedef struct {
    const char *title;
    const char *key; // see make_key; "" if nothing is left of it
    int manga;       // position in the library
    bool shown;      // it is what the library calls it
} Name;

static struct {
    bool wanted, waiting; // for the database
    bool outdated;
    StoredNames stored;
    const Library *library;
    int serial; // of the library that the rest is about

    Name *names;   // the manga in the order of the library
    Name **sorted; // the same by key
    int count;
    Pool *keys;

    // The last search.
    char *words;
    NameMatch *matches;
    int match_count;
} n;

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

// What is left of a title without capitals, spaces and signs, which sites write in
// different ways. Letters beyond A to Z stay as they are.
static void make_key(char key[KEY], const char *title)
{
    size_t length = 0;
    for (const char *c = title; *c && *c != '\n' && length < KEY - 1; c++) {
        const unsigned char *u = (const unsigned char *)c;
        // Signs such as curly quotes, dashes and the wide space.
        if ((u[0] == 0xE2 && (u[1] == 0x80 || u[1] == 0x81) && u[2]) ||
            (u[0] == 0xE3 && u[1] == 0x80 && u[2] >= 0x80 && u[2] <= 0x82)) {
            c += 2;
            continue;
        }
        char small = lower(*c);
        if (u[0] >= 0x80 || (small >= 'a' && small <= 'z') || (small >= '0' && small <= '9'))
            key[length++] = small;
    }
    key[length] = 0;
}

static int compare_names(const void *left, const void *right)
{
    const Name *a = *(Name *const *)left, *b = *(Name *const *)right;
    int order = strcmp(a->key, b->key);
    return order ? order : (a > b) - (a < b);
}

static void forget_search(void)
{
    free(n.words);
    free(n.matches);
    n.words = NULL;
    n.matches = NULL;
    n.match_count = 0;
}

static void forget_names(void)
{
    forget_search();
    free(n.names);
    free(n.sorted);
    pool_free(n.keys);
    n.names = NULL;
    n.sorted = NULL;
    n.keys = NULL;
    n.count = 0;
}

static void add_name(const char *title, int manga, bool shown)
{
    char key[KEY];
    make_key(key, title);
    const char *kept = pool_text(&n.keys, key);
    if (kept)
        n.names[n.count++] = (Name){title, kept, manga, shown};
}

static int compare_titles(const void *left, const void *right)
{
    const StoredTitle *a = *(const StoredTitle *const *)left;
    const StoredTitle *b = *(const StoredTitle *const *)right;
    int order = strcmp(a->manga, b->manga);
    return order ? order : (a > b) - (a < b);
}

static void collect(const Library *library)
{
    forget_names();
    const StoredNames *stored = &n.stored;
    size_t room = 2 * (size_t)library->count + (size_t)stored->title_count + 1;
    n.names = malloc(room * sizeof *n.names);
    n.sorted = malloc(room * sizeof *n.sorted);
    const StoredTitle **titles = malloc(room * sizeof *titles);
    for (int i = 0; titles && i < stored->title_count; i++)
        titles[i] = &stored->titles[i];
    if (titles && stored->title_count)
        qsort(titles, (size_t)stored->title_count, sizeof *titles, compare_titles);
    for (int i = 0; n.names && n.sorted && titles && i < library->count; i++) {
        const char *folder = library->manga[i].title;
        add_name(manga_name(&library->manga[i]), i, true);
        if (library->manga[i].chosen)
            add_name(folder, i, false);
        int low = 0, high = stored->title_count;
        while (low < high) {
            int middle = (low + high) / 2;
            if (strcmp(titles[middle]->manga, folder) < 0)
                low = middle + 1;
            else
                high = middle;
        }
        for (; low < stored->title_count && strcmp(titles[low]->manga, folder) == 0; low++)
            add_name(titles[low]->title, i, false);
    }
    free(titles);
    for (int i = 0; i < n.count; i++)
        n.sorted[i] = &n.names[i];
    if (n.count)
        qsort(n.sorted, (size_t)n.count, sizeof *n.sorted, compare_names);
}

static void ask(void)
{
    n.waiting = true;
    store_load_names(ALL_NAMES);
}

void names_want(void)
{
    if (!n.wanted)
        ask();
    n.wanted = true;
}

void names_changed(void)
{
    if (n.wanted)
        ask();
}

void names_stop(void)
{
    forget_names();
    store_free_names(&n.stored);
    n.wanted = n.waiting = false;
    n.outdated = true;
}

void names_update(void)
{
    const Library *library = library_update();
    StoredNames stored;
    if (n.waiting && store_take_names(ALL_NAMES, &stored)) {
        forget_names(); // these point into what is about to go
        store_free_names(&n.stored);
        n.stored = stored;
        n.waiting = false;
        n.outdated = true;
    }
    if (n.outdated || n.serial != library->serial)
        collect(library);
    n.outdated = false;
    n.library = library;
    n.serial = library->serial;
}

bool names_ready(void)
{
    return n.wanted && !n.waiting;
}

static void search(const char *words)
{
    forget_search();
    size_t size = strlen(words) + 1;
    n.words = malloc(size);
    if (!n.words)
        return;
    memcpy(n.words, words, size);
    for (int i = 0; i < n.count; i++) {
        const Name *name = &n.names[i];
        bool found = n.match_count && n.matches[n.match_count - 1].manga == name->manga;
        if (found || !contains_words(name->title, words))
            continue;
        if (!array_grow(&n.matches, n.match_count, sizeof *n.matches))
            return;
        n.matches[n.match_count++] = (NameMatch){name->manga, name->shown ? NULL : name->title};
    }
}

int names_search(const char *words, NameMatch *matches, int room)
{
    if (!words[strspn(words, " ")])
        return 0;
    if (!n.words || strcmp(n.words, words) != 0)
        search(words);
    for (int i = 0; i < n.match_count && i < room; i++)
        matches[i] = n.matches[i];
    return n.match_count;
}

const char *names_with_link(const char *url)
{
    const char *former = NULL;
    for (int i = 0; i < n.stored.link_count; i++) {
        const StoredLink *link = &n.stored.links[i];
        if (strcmp(link->url, url) != 0)
            continue;
        if (library_find(link->manga))
            return link->manga;
        former = former ? former : link->manga;
    }
    return former;
}

static bool is_on_site(const char *folder, const char *site)
{
    for (int i = 0; i < n.stored.link_count; i++)
        if (strcmp(n.stored.links[i].site, site) == 0 &&
            strcmp(n.stored.links[i].manga, folder) == 0)
            return true;
    return false;
}

void names_add_similar(Similar *similar, const char *title, const char *site)
{
    char key[KEY];
    make_key(key, title);
    int low = 0, high = key[0] ? n.count : 0;
    while (low < high) {
        int middle = (low + high) / 2;
        if (strcmp(n.sorted[middle]->key, key) < 0)
            low = middle + 1;
        else
            high = middle;
    }
    for (; key[0] && low < n.count && strcmp(n.sorted[low]->key, key) == 0; low++) {
        const char *folder = n.library->manga[n.sorted[low]->manga].title;
        bool known = similar->count == MAX_SIMILAR;
        for (int i = 0; i < similar->count && !known; i++)
            known = strcmp(similar->folders[i], folder) == 0;
        if (!known && !is_on_site(folder, site))
            similar->folders[similar->count++] = folder;
    }
}

// Some systems do not tell capitals apart.
static bool same_folder(const char *a, const char *b)
{
    while (*a && lower(*a) == lower(*b))
        a++, b++;
    return *a == *b;
}

static bool is_taken(const char *folder, const char *site)
{
    for (int i = 0; i < n.library->count; i++)
        if (same_folder(n.library->manga[i].title, folder))
            return true;
    // Something else had this name, and may come back with all that is known about it.
    return is_on_site(folder, site);
}

char *names_new_folder(const char *title, const char *site)
{
    size_t size = strlen(title) + 16;
    char *name = malloc(size), *safe = malloc(size);
    if (safe)
        strcpy(safe, title);
    if (!name || !safe || !fs_make_safe(safe)) {
        free(name);
        free(safe);
        return NULL;
    }
    strcpy(name, safe);
    for (int i = 2; is_taken(name, site) && i < 1000; i++)
        snprintf(name, size, "%s (%d)", safe, i);
    free(safe);
    return name;
}
