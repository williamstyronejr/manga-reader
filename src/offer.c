#include "offer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool is_digit(char c) { return c >= '0' && c <= '9'; }

static bool is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// Is one of the words, separated by spaces, the one that ends right before `end`?
// Signs between it and `end` do not matter.
static bool follows(const char *start, const char *end, const char *words)
{
    while (end > start && (end[-1] == ' ' || end[-1] == '.' || end[-1] == '_' || end[-1] == '-'))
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

double chapter_number(const char *name)
{
    double best = -1;
    for (const char *s = name; *s;) {
        if (!is_digit(*s)) {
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
        if (follows(name, start, " c ch chap chapter ep episode "))
            return strtod(digits, NULL);
        if (best < 0 && !follows(name, start, " v vol volume s season part "))
            best = strtod(digits, NULL);
    }
    return best;
}

static char *print(const char *start, double number, const char *between, const char *title)
{
    char text[48] = "";
    if (number >= 0)
        snprintf(text, sizeof text, "%s%.10g", start, number);
    size_t size = strlen(text) + strlen(between) + strlen(title) + 1;
    char *result = malloc(size);
    if (result)
        snprintf(result, size, "%s%s%s", text, between, title);
    return result;
}

char *offer_folder(const Offer *offer)
{
    // The title is left out where possible: it differs between sites.
    if (offer->number >= 0)
        return print("Chapter ", offer->number, "", "");
    char *name = print("", -1, "", offer->title);
    if (!name)
        return NULL;
    // Not every system allows every name.
    size_t length = strlen(name);
    if (length > 120) {
        length = 120;
        while (length > 0 && ((unsigned char)name[length] >> 6) == 2)
            length--; // not in the middle of a letter
    }
    for (size_t i = 0; i < length; i++)
        if ((unsigned char)name[i] < ' ' || strchr("/\\:*?\"<>|", name[i]))
            name[i] = '_';
    while (length > 0 && (name[length - 1] == '.' || name[length - 1] == ' '))
        length--;
    name[length] = 0;
    if (name[0] == '.')
        name[0] = '_'; // would be hidden, or another folder
    if (length > 0)
        return name;
    free(name);
    return print("", -1, "", "Oneshot");
}

char *offer_title(const Offer *offer)
{
    if (offer->number < 0)
        return print("", -1, "", offer->title[0] ? offer->title : "Oneshot");
    return print("Chapter ", offer->number, offer->title[0] ? ": " : "", offer->title);
}

static int compare_chapters(const Offer *a, const Offer *b)
{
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
