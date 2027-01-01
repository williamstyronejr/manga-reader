// Files and folders. Paths are UTF-8 with '/' separators on every system.
#ifndef FS_H
#define FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct {
    char *name;
    bool is_dir;
} FsEntry;

typedef struct {
    FsEntry *entries; // sorted the way people count: "2" before "10"
    int count;
} FsList;

// Leaves out hidden entries. Returns false if the folder cannot be read.
bool fs_list(const char *path, FsList *list);
void fs_list_free(FsList *list);
// For making one. `capacity` starts at 0. Returns false if out of memory.
bool fs_list_add(FsList *list, int *capacity, const char *name, bool is_dir);
void fs_list_sort(FsList *list);

bool fs_stat(const char *path, uint64_t *size, uint64_t *modified);
// Whole file as a malloc'ed buffer, or NULL (also if larger than limit).
unsigned char *fs_read(const char *path, size_t limit, size_t *size);
// For reading only parts of a file: opens it, or returns NULL if it is empty or cannot be
// read. Close it with fclose.
FILE *fs_open(const char *path, uint64_t *size);
// Returns false if not all of it is there.
bool fs_read_at(FILE *file, uint64_t offset, void *data, size_t size);
// Makes a file readable as memory, without loading all of it. That stays for good.
// Returns NULL if it cannot be done.
const unsigned char *fs_map(const char *path, size_t *size);
// Readers see either the old file or the complete new one.
bool fs_write(const char *path, const void *data, size_t size);
void fs_make_dirs(const char *path);
// Fails if there already is something else with the new name.
bool fs_rename(const char *from, const char *to);
// For good, with the files in it. For what the program has made itself; the rest goes to the
// trash, see trash.h. Leaves it alone if there is another folder inside.
void fs_remove_folder(const char *path);
// Keeps other windows of this program from locking the same number in this file, until
// fs_unlock or the end of the program. Returns false if one of them has it.
bool fs_lock(const char *path, uint32_t number, intptr_t *lock);
void fs_unlock(intptr_t lock);
// Changes a title into something that every system takes as the name of a folder.
// Returns false if nothing is left of it.
bool fs_make_safe(char *name);

char *fs_join(const char *folder, const char *name); // malloc'ed
// Makes the path of a folder that somebody has typed or copied into one that works from
// anywhere: without quotes, and with the home folder in place of ~. NULL if it is not a
// whole path. malloc'ed.
char *fs_typed_folder(const char *typed);
char *fs_default_library(void);                      // malloc'ed; may not exist
char *fs_cache_dir(void);                            // malloc'ed, or NULL
char *fs_config_dir(void);                           // malloc'ed, or NULL
char *fs_data_dir(void);                             // malloc'ed, or NULL
// The full path without links, malloc'ed; NULL if there is nothing there.
char *fs_absolute(const char *path);

int fs_natural_compare(const char *a, const char *b);

#endif
