// Reads files inside of ZIP files, without unpacking them to the disk. They can come
// from anywhere, so nothing in them is trusted. Slow; safe to call from any thread.
#ifndef ZIP_H
#define ZIP_H

#include <stdbool.h>
#include <stddef.h>

#include "fs.h"

// The files in all of its folders, such as "Chapter 1/001.jpg", sorted like fs_list. Leaves
// out hidden ones. Returns false if this is not a ZIP file.
bool zip_list(const char *path, FsList *list);
// One of them as a malloc'ed buffer, or NULL (also if larger than limit).
unsigned char *zip_read(const char *path, const char *name, size_t limit, size_t *size);

#endif
