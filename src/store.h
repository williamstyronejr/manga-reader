// What is known about the manga beyond their pictures: how far the user is, the
// websites they come from, and the user's choices. Kept in a database. A
// background thread does the work, in the order it was asked for; these functions
// are for the main thread and never wait for the disk.
#ifndef STORE_H
#define STORE_H

#include <stdbool.h>
#include <stdint.h>

#include "offer.h"
#include "pool.h"

// Where the user is in a chapter.
typedef struct {
    int page;    // to go on from; back to 0 once the end was reached
    float place; // how far down that page the window starts, 0 to 1
    bool read;   // to the end, at least once
    int64_t last_read; // ms since 1970, 0: never
} Progress;

typedef struct {
    const char *name; // of its folder or file, or "" for pages without one
    Progress progress;
    int pages;      // how many it had when it was last read, or 0
    int64_t choice; // the offer that the user wants for it, 0: the best one
    int64_t origin; // the offer that the pages on disk were taken from, 0: unknown
} StoredChapter;

typedef struct {
    const char *code;
    int chapters; // how many the sources have, each counted once
} StoredLanguage;

typedef struct {
    const char *name, *language;
} SiteTitle;

// How far a manga is where it comes from. That says nothing about the translations. The
// numbers are in the database.
typedef enum {
    PUBLICATION_UNKNOWN = 0,
    PUBLICATION_ONGOING = 1,
    PUBLICATION_COMPLETED = 2,
    PUBLICATION_ON_HIATUS = 3,
    PUBLICATION_CANCELLED = 4,
} PublicationState;

typedef struct {
    PublicationState state;
    // The one that it ends with; only good once it is completed. -1: not known.
    double last_chapter;
    double last_volume; // -1, unless every volume starts with chapter 1 again
} Publication;

typedef struct {
    // Sorted with strcmp. Only chapters that were opened, downloaded or changed.
    StoredChapter *chapters;
    int chapter_count;

    char language[16]; // that the user wants for this manga, "": the usual one
    int64_t source;    // that the user prefers, 0: the first
    Source *sources;   // in the order they were added
    int source_count;
    Offer *offers; // sorted by id
    int offer_count;
    StoredLanguage *languages; // most chapters first
    int language_count;
    const char **tags; // of all sources together, sorted
    int tag_count;
    SiteTitle *titles; // of all sources together, each once
    int title_count;

    Pool *texts; // holds the strings
} StoredManga;

// The file is only opened once something is asked for.
void store_start(const char *library_path);
void store_stop(void); // finishes what is still to be saved
void store_pretend(void); // before anything else: from now on nothing is saved for good

// Asks for what is known about a manga. The answer goes to store_take, after a
// call to plat_wake; there always is one, even if the database cannot be used.
// Only the latest question counts.
void store_load(const char *manga);
bool store_take(StoredManga *manga); // free it with store_free
void store_free(StoredManga *manga);
const StoredChapter *store_find_chapter(const StoredManga *manga, const char *chapter); // or NULL
// Finds a chapter, or adds it. NULL if out of memory. Changes nothing on disk.
StoredChapter *store_chapter(StoredManga *manga, const char *chapter);
const Offer *store_offer(const StoredManga *manga, int64_t id); // or NULL

// `pages` is how many the chapter has. `session` tells one visit to a chapter from the next:
// the time it began.
void store_save(const char *manga, const char *chapter, Progress progress, int pages,
                int64_t session);
void store_mark(const char *manga, const char *chapter, bool read); // starts over

// The user's choices. "" or 0 takes them back.
void store_set_language(const char *manga, const char *language);
void store_set_source(const char *manga, int64_t source);
void store_choose(const char *manga, const char *chapter, int64_t offer);
void store_set_title(const char *manga, const char *title); // to show for it

// For extractors: everything that one site has of a manga, in all languages.
typedef struct {
    const char *url; // of the chapter; tells it from the others
    const char *title, *team, *language;
    double number; // -1: none
    double volume; // -1, unless every volume starts with chapter 1 again
} SiteChapter;

typedef struct {
    const char *site, *url; // of the manga; adds a source if it is new
    const char *const *tags;
    int tag_count;
    const SiteChapter *chapters; // the best first, if there are several of one
    int chapter_count;
    const SiteTitle *titles; // all that it is known by, the main one first
    int title_count;
    const char *mark; // another text whenever there are more chapters; NULL: not known
    Publication publication;
} SiteManga;

// Replaces what was known from this source. Do not call it after a failed or
// incomplete download: chapters that are missing count as gone. With `only_known` it never
// adds a source: the user may have removed it since the site was asked.
void store_sync(const char *manga, const SiteManga *found, bool only_known);
// The same with `only_known`, for when nobody is looking: chapters that no source had before,
// and that the user neither has on disk nor has read, become news. Only those in the language
// of the manga; `language` is for manga that have none of their own.
void store_sync_news(const char *manga, const SiteManga *found, const char *language);
// Just this about the source with that address, if there is one.
void store_set_publication(const char *manga, const char *url, Publication publication);
// Forgets a source with all that came from it, also the title to show if no other source
// has that. Progress and what is on disk stay.
void store_remove_source(const char *manga, int64_t source);
// The pages of the chapter now come from this offer.
void store_downloaded(const char *manga, const char *chapter, int64_t offer);

// The user has deleted it. All that is known is kept, in case it comes back.
void store_removed(const char *manga);

// Chapters that are still to be downloaded, for the next time the program runs. One that
// is there already moves to the end. store_downloaded takes it away.
void store_add_download(const char *manga, const char *chapter, int64_t offer);
void store_remove_download(const char *manga, const char *chapter); // NULL: all of this manga

typedef struct {
    const char *manga, *chapter, *site, *url;
    int64_t offer;
} StoredDownload;

typedef struct {
    StoredDownload *items; // in the order they were added
    int count;
    Pool *texts;
} StoredDownloads;

// Asks for those of last time. If there are any, they go to store_take_downloads, after a
// call to plat_wake. Only one window gets them, because two must not load the same.
void store_load_downloads(void);
bool store_take_downloads(StoredDownloads *downloads); // free it with store_free_downloads
void store_free_downloads(StoredDownloads *downloads);

// A chapter that has come out, until the user looks at the manga.
typedef struct {
    const char *manga;
    const char *chapter; // the name of the folder it will get
    const char *title;   // to show
    const char *site, *url;
    int64_t offer;
    bool told;  // the user has been told
    bool asked; // to download it
} StoredChapterNews;

typedef struct {
    StoredChapterNews *items; // sorted by manga with strcmp, then in the order to read them in
    int count;
    Pool *texts;
} StoredNews;

// As with store_load, there always is an answer, and only the latest question counts.
void store_load_news(void);
bool store_take_news(StoredNews *news); // free it with store_free_news
void store_free_news(StoredNews *news);
// About all news of this manga up to this offer: the user has been told, or has looked.
void store_told_news(const char *manga, int64_t offer);
void store_forget_news(const char *manga, int64_t offer);

// A manga that the user is in the middle of, and the chapter that was read last.
typedef struct {
    const char *manga;
    const char *title; // of the chapter, to show; "" if it has no name
    int page, pages;   // where the user is, and how many there are; 0: not known
    bool over;         // that chapter was read to the end, but there are others to read
} StoredRecent;

enum { MAX_RECENT = 30 };
typedef struct {
    StoredRecent items[MAX_RECENT]; // the last one read comes first
    int count;
    Pool *texts;
} StoredRecents;

// As with store_load, there always is an answer, and only the latest question counts. Leaves
// out manga of which everything has been read, on disk and online. `language` is for manga that
// have none of their own. `knows` tells whether chapters can be read from a site; it is called
// on another thread.
void store_load_recent(const char *language, bool (*knows)(const char *site));
bool store_take_recent(StoredRecents *recent); // free it with store_free_recent
bool store_is_loading_recent(void); // the answer has yet to come
void store_free_recent(StoredRecents *recent);

typedef struct {
    const char *manga, *title;
} StoredTitle;

typedef struct {
    const char *manga, *site, *url;
    const char *mark; // see SiteManga; NULL if there was none the last time
    Publication publication;
} StoredLink;

typedef enum {
    // What the websites call the manga of this library, and where they have them.
    ALL_NAMES,
    // Just the titles that the user wants to see instead of the names of the folders, sorted
    // by those with strcmp. Also of manga that are gone.
    CHOSEN_NAMES,
    // Not names but tags, in the place of the titles: every manga with each of its tags,
    // sorted by manga with strcmp. Also of manga that are gone.
    ALL_TAGS,
    // Only the links.
    ALL_LINKS,
    NAME_KINDS
} NameKind;

typedef struct {
    StoredTitle *titles;
    int title_count;
    StoredLink *links; // also of manga that are gone, which come last
    int link_count;
    Pool *texts;
} StoredNames;

// As with store_load, there always is an answer, and only the latest question of each kind
// counts.
void store_load_names(NameKind kind);
bool store_take_names(NameKind kind, StoredNames *names); // free it with store_free_names
void store_free_names(StoredNames *names);

typedef struct {
    const char *manga;
    PublicationState state; // never unknown
    // It is completed, and the user has it from beginning to end on disk, with all that the
    // sources list in the language of the manga.
    bool all_here;
} StoredPublication;

typedef struct {
    StoredPublication *items; // sorted by manga with strcmp
    int count;
    Pool *texts;
} StoredPublications;

// As with store_load, there always is an answer, and only the latest question counts. It looks
// at the disk, so everything else that is asked for in the meantime goes first. `language` is
// for manga that have none of their own.
void store_load_publications(const char *language);
bool store_take_publications(StoredPublications *publications); // free it with the next one
void store_free_publications(StoredPublications *publications);

int64_t store_now(void); // ms since 1970

#endif
