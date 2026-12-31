// The format: https://pkware.cachefly.net/webdocs/casestudies/APPNOTE.TXT
//
// A ZIP file ends with a directory, which tells where each file inside begins.
#include "zip.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Only for unpacking.
#define STBI_NO_STDIO
#define STBI_ONLY_ZLIB
#define STBI_SUPPORT_ZLIB
#define STB_IMAGE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include <stb_image.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

enum { END = 22, MAX_COMMENT = 65535, END_64 = 56, LOCATOR_64 = 20, ENTRY = 46, LOCAL = 30 };
enum { MAX_DIRECTORY = 16 << 20 }; // more than 100000 files

typedef struct {
    FILE *file;
    uint64_t size;
    unsigned char *directory;
    size_t length;
} Zip;

typedef struct {
    const char *name; // without a 0 at the end
    size_t name_length;
    int flags, method;
    uint64_t packed, size; // in bytes
    uint64_t offset;
} Entry;

static uint32_t u16(const unsigned char *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t u32(const unsigned char *p) { return u16(p) | u16(p + 2) << 16; }
static uint64_t u64(const unsigned char *p) { return u32(p) | (uint64_t)u32(p + 4) << 32; }

// Where the directory is, according to what is at the very end, before a comment.
static bool find_directory(const Zip *zip, uint64_t *offset, uint64_t *length)
{
    if (zip->size < END)
        return false;
    size_t size = zip->size < END + MAX_COMMENT ? (size_t)zip->size : END + MAX_COMMENT;
    unsigned char *tail = malloc(size);
    if (!tail || !fs_read_at(zip->file, zip->size - size, tail, size)) {
        free(tail);
        return false;
    }
    bool found = false;
    size_t at = size - END + 1;
    while (at > 0 && !found) {
        at--;
        found = u32(tail + at) == 0x06054b50 && u16(tail + at + 20) <= size - at - END;
    }
    if (found) {
        const unsigned char *end = tail + at;
        *length = u32(end + 12);
        *offset = u32(end + 16);
        // Files above 4 GB have another end, with more room for numbers, before this one.
        unsigned char more[END_64];
        if (at >= LOCATOR_64 && u32(end - LOCATOR_64) == 0x07064b50 &&
            fs_read_at(zip->file, u64(end - LOCATOR_64 + 8), more, sizeof more) &&
            u32(more) == 0x06064b50) {
            *length = u64(more + 40);
            *offset = u64(more + 48);
        }
    }
    free(tail);
    return found;
}

static void close_zip(Zip *zip)
{
    if (zip->file)
        fclose(zip->file);
    free(zip->directory);
    *zip = (Zip){0};
}

static bool open_zip(Zip *zip, const char *path)
{
    *zip = (Zip){0};
    zip->file = fs_open(path, &zip->size);
    uint64_t offset, length;
    if (zip->file && find_directory(zip, &offset, &length) && length <= MAX_DIRECTORY) {
        zip->length = (size_t)length;
        zip->directory = malloc(zip->length + 1);
        if (zip->directory && fs_read_at(zip->file, offset, zip->directory, zip->length))
            return true;
    }
    close_zip(zip);
    return false;
}

// Takes in the next file of the directory. `at` starts at 0. Returns false after the last.
static bool next_entry(const Zip *zip, size_t *at, Entry *entry)
{
    const unsigned char *p = zip->directory + *at;
    size_t left = zip->length - *at;
    if (left < ENTRY || u32(p) != 0x02014b50)
        return false;
    size_t name = u16(p + 28), extra = u16(p + 30), comment = u16(p + 32);
    if (left - ENTRY < name + extra + comment)
        return false;
    *entry = (Entry){.name = (const char *)p + ENTRY, .name_length = name,
                     .flags = (int)u16(p + 8), .method = (int)u16(p + 10),
                     .packed = u32(p + 20), .size = u32(p + 24), .offset = u32(p + 42)};
    // Numbers that did not fit are in an extra field, in this order.
    uint64_t *numbers[] = {&entry->size, &entry->packed, &entry->offset};
    const unsigned char *field = p + ENTRY + name, *end = field + extra;
    for (size_t length; end - field >= 4; field += 4 + length) {
        length = u16(field + 2);
        if (length > (size_t)(end - field) - 4)
            break;
        if (u16(field) != 1)
            continue;
        const unsigned char *value = field + 4;
        for (int i = 0; i < 3 && field + 4 + length - value >= 8; i++)
            if (*numbers[i] == UINT32_MAX) {
                *numbers[i] = u64(value);
                value += 8;
            }
        break;
    }
    *at += ENTRY + name + extra + comment;
    return true;
}

// Is it, or a folder that it is in, something that systems put there for themselves?
static bool is_hidden(const char *name)
{
    if (strncmp(name, "__MACOSX/", 9) == 0)
        return true;
    for (const char *c = name; *c; c++)
        if (*c == '.' && (c == name || c[-1] == '/' || c[-1] == '\\') && c[1] != '/' &&
            c[1] != '.')
            return true;
    return false;
}

bool zip_list(const char *path, FsList *list)
{
    *list = (FsList){0};
    Zip zip;
    if (!open_zip(&zip, path))
        return false;
    Entry entry;
    int capacity = 0;
    for (size_t at = 0; next_entry(&zip, &at, &entry);) {
        if (!entry.name_length || memchr(entry.name, 0, entry.name_length))
            continue;
        char last = entry.name[entry.name_length - 1];
        char *name = last != '/' && last != '\\' ? malloc(entry.name_length + 1) : NULL;
        if (!name)
            continue; // it is a folder
        memcpy(name, entry.name, entry.name_length);
        name[entry.name_length] = 0;
        bool ok = is_hidden(name) || fs_list_add(list, &capacity, name, false);
        free(name);
        if (!ok)
            break;
    }
    close_zip(&zip);
    fs_list_sort(list);
    return true;
}

static unsigned char *read_entry(const Zip *zip, const Entry *entry, size_t limit)
{
    bool packed = entry->method == 8;
    if ((!packed && entry->method != 0) || entry->flags & 1 || // it needs a password
        entry->size == 0 || entry->size > limit || entry->packed == 0 || entry->packed > limit ||
        (!packed && entry->packed != entry->size) || entry->size > INT32_MAX ||
        entry->packed > INT32_MAX)
        return NULL;
    // What is right before the file is like its entry in the directory, but its extra
    // fields can have another length.
    unsigned char local[LOCAL];
    if (!fs_read_at(zip->file, entry->offset, local, sizeof local) || u32(local) != 0x04034b50)
        return NULL;
    uint64_t start = entry->offset + LOCAL + u16(local + 26) + u16(local + 28);
    if (start > zip->size || entry->packed > zip->size - start)
        return NULL;
    unsigned char *data = malloc((size_t)entry->packed);
    if (!data || !fs_read_at(zip->file, start, data, (size_t)entry->packed)) {
        free(data);
        return NULL;
    }
    if (!packed)
        return data;
    unsigned char *out = malloc((size_t)entry->size);
    if (out && stbi_zlib_decode_noheader_buffer((char *)out, (int)entry->size,
                                                (const char *)data, (int)entry->packed) !=
                   (int)entry->size) {
        free(out);
        out = NULL;
    }
    free(data);
    return out;
}

unsigned char *zip_read(const char *path, const char *name, size_t limit, size_t *size)
{
    Zip zip;
    if (!open_zip(&zip, path))
        return NULL;
    unsigned char *data = NULL;
    size_t length = strlen(name);
    Entry entry;
    for (size_t at = 0; next_entry(&zip, &at, &entry);)
        if (entry.name_length == length && memcmp(entry.name, name, length) == 0) {
            data = read_entry(&zip, &entry, limit);
            *size = (size_t)entry.size;
            break;
        }
    close_zip(&zip);
    return data;
}
