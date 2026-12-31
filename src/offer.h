// What websites have of a manga, and which of it to use. Nothing in here waits
// for anything or remembers anything.
#ifndef OFFER_H
#define OFFER_H

#include <stdbool.h>
#include <stdint.h>

// A manga on a website. One manga in the library can have several.
typedef struct {
    int64_t id;       // in the database
    const char *site; // its name, for people
    const char *url;
    const char *title; // what the site calls the manga; may be ""
} Source;

// A chapter on a website, in one language, by one team. Sites have many offers for
// the same chapter.
typedef struct {
    int64_t id;
    int source; // position in the list of sources
    const char *title;    // without the number; may be ""
    const char *team;     // who translated it; may be ""
    const char *language; // see language.h
    const char *url;
    double number;        // below 0: it has none
    double volume;        // below 0: chapters are counted across volumes
    bool listed;          // the site still had it when we last looked
} Offer;

// The number in the name of a chapter ("Vol. 2 Ch. 12.5 - Title"), or -1.
double chapter_number(const char *name);
double chapter_volume(const char *name); // the same for the volume

// Both malloc'ed.
char *offer_folder(const Offer *offer); // what to call the folder of that chapter
char *offer_title(const Offer *offer);  // what to show

// Whether a folder or file with this name, without ".cbz", is that chapter.
bool offer_is_called(const Offer *offer, const char *name);

bool offer_same_chapter(const Offer *a, const Offer *b);

// Collects the offers in one language, the same chapters next to each other. Of
// those, the ones of the preferred source come first, then those of the source
// that was added first. Returns how many there are; `sorted` needs room for all.
int offer_sort(const Offer *offers, int count, const char *language, int preferred_source,
               const Offer **sorted);

#endif
