// Chapters on disk: folders with pictures, or ZIP files with pictures inside, which are
// often called CBZ. Slow, apart from the first and the last; safe to call from any thread.
#ifndef CHAPTER_H
#define CHAPTER_H

#include <stdbool.h>

#include "fs.h"
#include "picture.h"

bool chapter_is_here(const FsEntry *entry); // in the folder of a manga
// Leaves only the chapters in the list of that folder, in the order to read them in.
void chapter_keep(FsList *list);
// Leaves only the pictures in the list of a folder.
void chapter_keep_pages(FsList *list);

// `archive` tells that the path is a file. The name of a page counts from there.
bool chapter_list_pages(const char *path, bool archive, FsList *pages);
// Like picture_load.
bool chapter_load_page(const char *path, bool archive, const char *page, PictureWish wish,
                       Picture *picture);

// The name to show, without the ".cbz". malloc'ed.
char *chapter_plain_name(const char *name, bool archive);

#endif
