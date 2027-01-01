// Gets manga and their chapters from websites, on background threads. These
// functions are for the main thread and never wait.
//
// Pages go to a hidden folder next to the chapters, which is renamed once all of
// them are there. Whatever stops a download, the next one goes on from there.
#ifndef DOWNLOAD_H
#define DOWNLOAD_H

#include <stdbool.h>
#include <stdint.h>

#include "extractor.h"

// What has come to an end. Chapters that failed also stay in the list below, until they
// are cancelled or started again. If the site could not be reached they are not here: then
// they are worth another attempt the next time the program runs.
typedef struct {
    const Extractor *site;
    const char *error; // what went wrong, or NULL
    char *manga;
    char *chapter;     // NULL: this was a look-up
    int64_t offer;
    int pages;
    bool added;        // the manga is new in the library
    bool asked_for_new; // whether `manga` was NULL. It still is before download_add
    bool refresh;      // as given to download_look_up
    FoundManga found;
} DownloadResult;

void download_start(const char *library_path);
// Soon, even if downloads are running. What is complete can still be taken.
void download_stop(void);

// For when something else needs the connection more. Loads no further pages until that is over,
// but still looks up manga.
void download_pause(bool paused);

// Asks a site what it has of a manga: with `manga`, the name of its folder, for one
// in the library; with NULL for another one, which then waits for download_add.
// `refresh`: it is known to have this link already. Returns false if there is no extractor.
bool download_look_up(const char *link, const char *manga, const char *language, bool refresh);

// Goes on with another manga: makes this folder in the library, unless it is there, and gets
// a cover, unless it has one. What was found is ours from then on, and comes once more.
void download_add(DownloadResult *found, const char *folder);
bool download_is_adding(void); // whether any is still at that, or waits for download_take

bool download_is_asking(const char *link); // whether it is still at either of these

// One after the other. `chapter` is the name of the folder it will get.
bool download_chapter(const char *manga, const char *chapter, const char *site, const char *url,
                      int64_t offer);
void download_cancel(const char *manga, const char *chapter); // NULL: all of this manga
// Those of this manga that come from one of these offers, which are sorted.
void download_cancel_offers(const char *manga, const int64_t *offers, int count);
void download_forget(const char *manga); // the same, and also stops asking sites about it
// Whether files may still appear in the folder of this manga, or with a name, of this
// chapter. After cancelling, that is over soon. Callable from any thread.
bool download_is_inside(const char *manga, const char *chapter);

typedef enum { DOWNLOAD_NONE, DOWNLOAD_WAITING, DOWNLOAD_RUNNING, DOWNLOAD_FAILED } DownloadState;

typedef struct {
    DownloadState state;
    int done, total;   // pages; total is 0 until known
    const char *error; // if it failed
} DownloadInfo;

DownloadInfo download_info(const char *manga, const char *chapter);
bool download_busy(const char *manga); // is any chapter of it waiting or running?

bool download_take(DownloadResult *result); // free it with download_free
void download_free(DownloadResult *result);

#endif
