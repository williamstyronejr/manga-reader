#include "chapter.h"
#include "picture.h"
#include "zip.h"

#include <stdlib.h>
#include <string.h>

// The end of the name if it is one of an archive, or NULL. Those called .cbr should be RAR
// files, which cannot be read, but many are ZIP files all the same.
static const char *archive_end(const char *name)
{
    static const char *const ends[] = {".cbz", ".zip", ".cbr"};
    const char *dot = strrchr(name, '.');
    for (size_t i = 0; dot && dot != name && i < sizeof ends / sizeof *ends; i++) {
        int k = 1;
        while (k < 4 && (dot[k] | 32) == ends[i][k])
            k++;
        if (k == 4 && !dot[4])
            return dot;
    }
    return NULL;
}

bool chapter_is_here(const FsEntry *entry)
{
    return entry->is_dir || archive_end(entry->name);
}

static void keep(FsList *list, bool chapters)
{
    int kept = 0;
    for (int i = 0; i < list->count; i++) {
        FsEntry *e = &list->entries[i];
        if (chapters ? chapter_is_here(e) : !e->is_dir && picture_is_supported(e->name))
            list->entries[kept++] = *e;
        else
            free(e->name);
    }
    list->count = kept;
}

void chapter_keep(FsList *list)
{
    keep(list, true);
    // Without their ends, because "1.cbz" comes before "1.5.cbz" but after "1.5".
    for (int i = 0; i < list->count; i++)
        if (!list->entries[i].is_dir)
            *strrchr(list->entries[i].name, '.') = 0;
    fs_list_sort(list);
    for (int i = 0; i < list->count; i++)
        if (!list->entries[i].is_dir)
            list->entries[i].name[strlen(list->entries[i].name)] = '.';
}

void chapter_keep_pages(FsList *list)
{
    keep(list, false);
}

bool chapter_list_pages(const char *path, bool archive, FsList *pages)
{
    if (!(archive ? zip_list(path, pages) : fs_list(path, pages)))
        return false;
    keep(pages, false);
    return true;
}

unsigned char *chapter_load_page(const char *path, bool archive, const char *page, int *width,
                                 int *height)
{
    if (archive)
        return picture_load_zipped(path, page, width, height);
    char *file = fs_join(path, page);
    unsigned char *pixels = file ? picture_load(file, width, height) : NULL;
    free(file);
    return pixels;
}

char *chapter_plain_name(const char *name, bool archive)
{
    const char *end = archive ? archive_end(name) : NULL;
    size_t length = end ? (size_t)(end - name) : strlen(name);
    char *plain = malloc(length + 1);
    if (plain) {
        memcpy(plain, name, length);
        plain[length] = 0;
    }
    return plain;
}
