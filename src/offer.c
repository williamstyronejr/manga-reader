#include "offer.h"
#include "fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool is_digit(char c) { return c >= '0' && c <= '9'; }

static bool is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// Is one of the words, separated by spaces, the one that ends right before `end`?
// Signs between it and `end` do not matter.
static bool follows(const char *start, const char *end, const char *words)
{
    while (end > start && strchr(" ._-#([", end[-1]))
        end--;
    char word[16] = " ";
    size_t length = 0;
    while (end - length > start && is_letter(end[-1 - (long)length]))
        length++;
    if (length == 0 || length > sizeof word - 3)
        return false;
    for (size_t i = 0; i < length; i++)
        word[i + 1] = (char)(end[(long)i - (long)length] | 0x20);
    word[length + 1] = ' ';
    word[length + 2] = 0;
    return strstr(words, word) != NULL;
}

// The first number after one of the words, or else, with `any`, the first one that
// is not after a word for a volume. What is in brackets, such as the year or who made
// it, only counts with a word.
static double find_number(const char *name, const char *words, bool any)
{
    double best = -1;
    int depth = 0; // of brackets
    for (const char *s = name; *s;) {
        if (!is_digit(*s)) {
            depth += (*s == '(' || *s == '[') - (depth && (*s == ')' || *s == ']'));
            s++;
            continue;
        }
        const char *start = s;
        char digits[32];
        size_t length = 0;
        bool point = false;
        for (; is_digit(*s) || (*s == '.' && !point && is_digit(s[1])); s++) {
            point = point || *s == '.';
            if (length < sizeof digits - 1)
                digits[length++] = *s;
        }
        digits[length] = 0;
        if (follows(name, start, words))
            return strtod(digits, NULL);
        if (any && best < 0 && !depth && !follows(name, start, " v vol volume s season part "))
            best = strtod(digits, NULL);
    }
    return best;
}

double chapter_number(const char *name)
{
    return find_number(name, " c ch chap chapter ep episode ", true);
}

double chapter_volume(const char *name)
{
    return find_number(name, " v vol volume ", false);
}

// "Vol. 2 Chapter 5", what is between, and the title.
static char *print(const Offer *offer, const char *between, const char *title)
{
    char text[80] = "";
    if (offer->number >= 0 && offer->volume >= 0)
        snprintf(text, sizeof text, "Vol. %.10g Chapter %.10g", offer->volume, offer->number);
    else if (offer->number >= 0)
        snprintf(text, sizeof text, "Chapter %.10g", offer->number);
    size_t size = strlen(text) + strlen(between) + strlen(title) + 1;
    char *result = malloc(size);
    if (result)
        snprintf(result, size, "%s%s%s", text, between, title);
    return result;
}

char *offer_folder(const Offer *offer)
{
    // The title is left out where possible: it differs between sites.
    char *name = print(offer, "", offer->number >= 0 ? "" : offer->title);
    if (!name || fs_make_safe(name))
        return name;
    free(name);
    return print(offer, "", "Oneshot");
}

char *offer_title(const Offer *offer)
{
    if (offer->number < 0)
        return print(offer, "", offer->title[0] ? offer->title : "Oneshot");
    return print(offer, offer->title[0] ? ": " : "", offer->title);
}

bool offer_is_called(const Offer *offer, const char *name)
{
    if (offer->number >= 0)
        return chapter_number(name) == offer->number &&
               (offer->volume < 0 || chapter_volume(name) == offer->volume);
    char *folder = offer_folder(offer);
    bool same = folder && fs_natural_compare(name, folder) == 0;
    free(folder);
    return same;
}

static int compare_chapters(const Offer *a, const Offer *b)
{
    if (a->number >= 0 && b->number >= 0 && a->volume != b->volume)
        return a->volume < b->volume ? -1 : 1;
    if (a->number >= 0 || b->number >= 0)
        return (a->number > b->number) - (a->number < b->number);
    return strcmp(a->title, b->title);
}

bool offer_same_chapter(const Offer *a, const Offer *b)
{
    return compare_chapters(a, b) == 0;
}

static int preferred; // qsort has no other way to tell; main thread only

static int compare(const void *left, const void *right)
{
    const Offer *a = *(const Offer *const *)left, *b = *(const Offer *const *)right;
    int order = compare_chapters(a, b);
    if (order)
        return order;
    int rank_a = a->source == preferred ? -1 : a->source;
    int rank_b = b->source == preferred ? -1 : b->source;
    if (rank_a != rank_b)
        return rank_a - rank_b;
    return (a->id > b->id) - (a->id < b->id);
}

int offer_sort(const Offer *offers, int count, const char *language, int preferred_source,
               const Offer **sorted)
{
    int kept = 0;
    for (int i = 0; i < count; i++)
        if (offers[i].listed && strcmp(offers[i].language, language) == 0)
            sorted[kept++] = &offers[i];
    preferred = preferred_source;
    if (kept)
        qsort(sorted, (size_t)kept, sizeof *sorted, compare);
    return kept;
}
