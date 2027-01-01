#include "fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

static char *copy(const char *s)
{
    size_t n = strlen(s) + 1;
    char *out = malloc(n);
    return out ? memcpy(out, s, n) : NULL;
}

char *fs_join(const char *folder, const char *name)
{
    size_t a = strlen(folder), b = strlen(name);
    bool slash = a > 0 && folder[a - 1] != '/';
    char *out = malloc(a + b + 2);
    if (!out)
        return NULL;
    memcpy(out, folder, a);
    if (slash)
        out[a] = '/';
    memcpy(out + a + slash, name, b + 1);
    return out;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static bool digit(int c) { return c >= '0' && c <= '9'; }

int fs_natural_compare(const char *sa, const char *sb)
{
    const unsigned char *a = (const unsigned char *)sa, *b = (const unsigned char *)sb;
    while (*a && *b) {
        if (digit(*a) && digit(*b)) {
            while (*a == '0')
                a++;
            while (*b == '0')
                b++;
            size_t na = 0, nb = 0;
            while (digit(a[na]))
                na++;
            while (digit(b[nb]))
                nb++;
            if (na != nb)
                return na < nb ? -1 : 1;
            int order = memcmp(a, b, na);
            if (order)
                return order;
            a += na;
            b += nb;
        } else {
            int order = lower(*a) - lower(*b);
            if (order)
                return order;
            a++;
            b++;
        }
    }
    if (*a || *b)
        return *a ? 1 : -1;
    return strcmp(sa, sb); // "a" and "A" still need a fixed order
}

static int compare_entries(const void *a, const void *b)
{
    return fs_natural_compare(((const FsEntry *)a)->name, ((const FsEntry *)b)->name);
}

bool fs_list_add(FsList *list, int *capacity, const char *name, bool is_dir)
{
    if (list->count == *capacity) {
        int next = *capacity ? *capacity * 2 : 64;
        FsEntry *entries = realloc(list->entries, (size_t)next * sizeof *entries);
        if (!entries)
            return false;
        list->entries = entries;
        *capacity = next;
    }
    char *name_copy = copy(name);
    if (!name_copy)
        return false;
    list->entries[list->count++] = (FsEntry){name_copy, is_dir};
    return true;
}

void fs_list_sort(FsList *list)
{
    if (list->count)
        qsort(list->entries, (size_t)list->count, sizeof *list->entries, compare_entries);
}

void fs_list_free(FsList *list)
{
    for (int i = 0; i < list->count; i++)
        free(list->entries[i].name);
    free(list->entries);
    *list = (FsList){0};
}

#ifdef _WIN32

static wchar_t *widen(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *out = n > 0 ? malloc((size_t)n * sizeof *out) : NULL;
    if (out)
        MultiByteToWideChar(CP_UTF8, 0, s, -1, out, n);
    // Paths from fs_absolute start like this. In those Windows knows no other separator.
    for (wchar_t *c = out; c && wcsncmp(out, L"\\\\?\\", 4) == 0 && *c; c++)
        if (*c == L'/')
            *c = L'\\';
    return out;
}

static char *narrow(const wchar_t *s)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    char *out = n > 0 ? malloc((size_t)n) : NULL;
    if (out)
        WideCharToMultiByte(CP_UTF8, 0, s, -1, out, n, NULL, NULL);
    return out;
}

bool fs_list(const char *path, FsList *list)
{
    *list = (FsList){0};
    int capacity = 0;
    char *pattern = fs_join(path, "*");
    wchar_t *wide = pattern ? widen(pattern) : NULL;
    free(pattern);
    if (!wide)
        return false;
    WIN32_FIND_DATAW data;
    HANDLE find = FindFirstFileExW(wide, FindExInfoBasic, &data, FindExSearchNameMatch, NULL,
                                   FIND_FIRST_EX_LARGE_FETCH);
    free(wide);
    if (find == INVALID_HANDLE_VALUE)
        return false;
    do {
        if (data.cFileName[0] == L'.' || data.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)
            continue;
        char *name = narrow(data.cFileName);
        if (name)
            fs_list_add(list, &capacity, name, data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
        free(name);
    } while (FindNextFileW(find, &data));
    FindClose(find);
    fs_list_sort(list);
    return true;
}

bool fs_stat(const char *path, uint64_t *size, uint64_t *modified)
{
    wchar_t *wide = widen(path);
    WIN32_FILE_ATTRIBUTE_DATA data;
    bool ok = wide && GetFileAttributesExW(wide, GetFileExInfoStandard, &data);
    free(wide);
    if (!ok)
        return false;
    *size = (uint64_t)data.nFileSizeHigh << 32 | data.nFileSizeLow;
    *modified = (uint64_t)data.ftLastWriteTime.dwHighDateTime << 32 |
                data.ftLastWriteTime.dwLowDateTime;
    return true;
}

static FILE *open_file(const char *path, const wchar_t *mode)
{
    wchar_t *wide = widen(path);
    FILE *file = wide ? _wfopen(wide, mode) : NULL;
    free(wide);
    return file;
}
#define OPEN(path, mode) open_file(path, L##mode)

static void make_dir(const char *path)
{
    wchar_t *wide = widen(path);
    if (wide)
        CreateDirectoryW(wide, NULL);
    free(wide);
}

static bool replace_file(const char *from, const char *to)
{
    wchar_t *a = widen(from), *b = widen(to);
    bool ok = a && b && MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING);
    if (!ok && a)
        DeleteFileW(a);
    free(a);
    free(b);
    return ok;
}

static bool move(const char *from, const char *to)
{
    wchar_t *a = widen(from), *b = widen(to);
    bool ok = a && b && MoveFileExW(a, b, 0);
    free(a);
    free(b);
    return ok;
}

static void remove_one(const char *path, bool is_dir)
{
    wchar_t *wide = widen(path);
    if (wide && is_dir)
        RemoveDirectoryW(wide);
    else if (wide)
        DeleteFileW(wide);
    free(wide);
}

static unsigned long unique_id(void) { return GetCurrentThreadId(); }

char *fs_absolute(const char *path)
{
    wchar_t *wide = widen(path);
    DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    HANDLE file = INVALID_HANDLE_VALUE;
    if (wide)
        file = CreateFileW(wide, 0, share, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(wide);
    if (file == INVALID_HANDLE_VALUE)
        return NULL;
    DWORD size = GetFinalPathNameByHandleW(file, NULL, 0, 0);
    wchar_t *full = size ? malloc((size_t)size * sizeof *full) : NULL;
    bool ok = full && GetFinalPathNameByHandleW(file, full, size, 0) < size;
    CloseHandle(file);
    char *out = ok ? narrow(full) : NULL;
    free(full);
    return out;
}

static char *env_path(const wchar_t *variable)
{
    const wchar_t *value = _wgetenv(variable);
    char *path = value && *value ? narrow(value) : NULL;
    for (char *p = path; p && *p; p++)
        if (*p == '\\')
            *p = '/';
    return path;
}
#define ENV_PATH(name) env_path(L##name)

#else

bool fs_list(const char *path, FsList *list)
{
    *list = (FsList){0};
    int capacity = 0;
    DIR *dir = opendir(path);
    if (!dir)
        return false;
    for (struct dirent *e; (e = readdir(dir));) {
        if (e->d_name[0] == '.')
            continue;
        bool is_dir = e->d_type == DT_DIR;
        if (e->d_type == DT_LNK || e->d_type == DT_UNKNOWN) {
            struct stat info;
            is_dir = fstatat(dirfd(dir), e->d_name, &info, 0) == 0 && S_ISDIR(info.st_mode);
        }
        if (!fs_list_add(list, &capacity, e->d_name, is_dir))
            break;
    }
    closedir(dir);
    fs_list_sort(list);
    return true;
}

bool fs_stat(const char *path, uint64_t *size, uint64_t *modified)
{
    struct stat info;
    if (stat(path, &info) != 0)
        return false;
    *size = (uint64_t)info.st_size;
#ifdef __APPLE__
    struct timespec t = info.st_mtimespec;
#else
    struct timespec t = info.st_mtim;
#endif
    *modified = (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
    return true;
}

#define OPEN(path, mode) fopen(path, mode)

static void make_dir(const char *path) { mkdir(path, 0755); }

static bool replace_file(const char *from, const char *to)
{
    if (rename(from, to) == 0)
        return true;
    unlink(from);
    return false;
}

static bool move(const char *from, const char *to) { return rename(from, to) == 0; }

static void remove_one(const char *path, bool is_dir)
{
    if (is_dir)
        rmdir(path);
    else
        unlink(path);
}

// Unique among running threads, as every thread has its own stack.
static unsigned long unique_id(void)
{
    char here;
    return (unsigned long)getpid() ^ (unsigned long)(uintptr_t)&here;
}

char *fs_absolute(const char *path)
{
    return realpath(path, NULL);
}

static char *env_path(const char *variable)
{
    const char *value = getenv(variable);
    return value && *value ? copy(value) : NULL;
}
#define ENV_PATH(name) env_path(name)

#endif

FILE *fs_open(const char *path, uint64_t *size)
{
    uint64_t modified;
    return fs_stat(path, size, &modified) && *size ? OPEN(path, "rb") : NULL;
}

bool fs_read_at(FILE *file, uint64_t offset, void *data, size_t size)
{
#ifdef _WIN32
    bool found = offset <= INT64_MAX && _fseeki64(file, (int64_t)offset, SEEK_SET) == 0;
#else
    bool found = offset <= INT64_MAX && fseeko(file, (off_t)offset, SEEK_SET) == 0;
#endif
    return found && fread(data, 1, size, file) == size;
}

unsigned char *fs_read(const char *path, size_t limit, size_t *size)
{
    uint64_t length, modified;
    if (!fs_stat(path, &length, &modified) || length == 0 || length > limit)
        return NULL;
    FILE *file = OPEN(path, "rb");
    if (!file)
        return NULL;
    unsigned char *data = malloc((size_t)length);
    if (data && fread(data, 1, (size_t)length, file) != length) {
        free(data);
        data = NULL;
    }
    fclose(file);
    *size = (size_t)length;
    return data;
}

const unsigned char *fs_map(const char *path, size_t *size)
{
#ifdef _WIN32
    wchar_t *wide = widen(path);
    HANDLE file = !wide ? INVALID_HANDLE_VALUE
                        : CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wide);
    if (file == INVALID_HANDLE_VALUE)
        return NULL;
    LARGE_INTEGER length;
    HANDLE mapping = GetFileSizeEx(file, &length)
                         ? CreateFileMappingW(file, NULL, PAGE_READONLY, 0, 0, NULL) : NULL;
    CloseHandle(file);
    if (!mapping)
        return NULL;
    void *data = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(mapping); // the memory holds on to it
    *size = (size_t)length.QuadPart;
    return data;
#else
    int file = open(path, O_RDONLY | O_CLOEXEC);
    if (file < 0)
        return NULL;
    struct stat info;
    void *data = MAP_FAILED;
    if (fstat(file, &info) == 0 && info.st_size > 0)
        data = mmap(NULL, (size_t)info.st_size, PROT_READ, MAP_PRIVATE, file, 0);
    close(file);
    if (data == MAP_FAILED)
        return NULL;
    *size = (size_t)info.st_size;
    return data;
#endif
}

bool fs_write(const char *path, const void *data, size_t size)
{
    size_t length = strlen(path) + 32;
    char *temporary = malloc(length);
    if (!temporary)
        return false;
    snprintf(temporary, length, "%s.%lx.tmp", path, unique_id());
    FILE *file = OPEN(temporary, "wb");
    bool ok = false;
    if (file) {
        ok = fwrite(data, 1, size, file) == size;
        ok = fclose(file) == 0 && ok;
        ok = replace_file(temporary, path) && ok;
    }
    free(temporary);
    return ok;
}

void fs_make_dirs(const char *path)
{
    char *partial = copy(path);
    if (!partial)
        return;
    for (char *p = partial + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            make_dir(partial);
            *p = '/';
        }
    make_dir(partial);
    free(partial);
}

bool fs_rename(const char *from, const char *to)
{
    uint64_t size, modified;
    return !fs_stat(to, &size, &modified) && move(from, to);
}

void fs_remove_folder(const char *path)
{
    FsList list;
    if (!fs_list(path, &list))
        return;
    for (int i = 0; i < list.count; i++) {
        char *file = list.entries[i].is_dir ? NULL : fs_join(path, list.entries[i].name);
        if (file)
            remove_one(file, false);
        free(file);
    }
    fs_list_free(&list);
    remove_one(path, true);
}

// Where files cannot be locked at all, nobody has it.
bool fs_lock(const char *path, uint32_t number, intptr_t *lock)
{
    *lock = -1;
#ifdef _WIN32
    wchar_t *wide = widen(path);
    HANDLE file = !wide ? INVALID_HANDLE_VALUE
                        : CreateFileW(wide, GENERIC_READ | GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                                      OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wide);
    if (file == INVALID_HANDLE_VALUE)
        return true;
    OVERLAPPED where = {0};
    where.Offset = number;
    if (LockFileEx(file, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &where)) {
        *lock = (intptr_t)file;
        return true;
    }
    DWORD error = GetLastError();
    CloseHandle(file);
    return error != ERROR_LOCK_VIOLATION && error != ERROR_IO_PENDING;
#else
    int file = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (file < 0)
        return true;
    struct flock range = {.l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = (off_t)number,
                          .l_len = 1};
    if (fcntl(file, F_SETLK, &range) == 0) {
        *lock = file;
        return true;
    }
    bool taken = errno == EACCES || errno == EAGAIN;
    close(file);
    return !taken;
#endif
}

void fs_unlock(intptr_t lock)
{
    if (lock == -1)
        return;
#ifdef _WIN32
    CloseHandle((HANDLE)lock);
#else
    close((int)lock);
#endif
}

bool fs_make_safe(char *name)
{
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
    return length > 0;
}

static char *join_and_free(char *folder, const char *name)
{
    char *out = folder ? fs_join(folder, name) : NULL;
    free(folder);
    return out;
}

static char *home_folder(void)
{
#ifdef _WIN32
    return ENV_PATH("USERPROFILE");
#else
    return ENV_PATH("HOME");
#endif
}

char *fs_typed_folder(const char *typed)
{
    char *path = copy(typed + strspn(typed, " "));
    if (!path)
        return NULL;
    size_t length = strlen(path);
    while (length > 0 && path[length - 1] == ' ')
        length--;
    if (length > 1 && strchr("\"'", path[0]) && path[length - 1] == path[0]) {
        length -= 2;
        memmove(path, path + 1, length);
    }
    path[length] = 0;
    if (path[0] == '~' && (!path[1] || path[1] == '/' || path[1] == '\\')) {
        char *full = join_and_free(home_folder(), path + 1 + (path[1] != 0));
        free(path);
        if (!full)
            return NULL;
        path = full;
        length = strlen(path);
    }
    size_t root = 1; // the part that is not a folder inside another one
#ifdef _WIN32
    for (char *p = path; *p; p++)
        if (*p == '\\')
            *p = '/';
    bool drive = lower(path[0]) >= 'a' && lower(path[0]) <= 'z' && path[1] == ':' && path[2] == '/';
    bool whole = drive || (path[0] == '/' && path[1] == '/' && path[2]);
    root = drive ? 3 : 2;
#else
    bool whole = path[0] == '/';
#endif
    if (!whole) {
        free(path);
        return NULL;
    }
    while (length > root && path[length - 1] == '/')
        path[--length] = 0;
    return path;
}

char *fs_default_library(void)
{
    return join_and_free(home_folder(), "Manga");
}

char *fs_cache_dir(void)
{
#if defined(_WIN32)
    return join_and_free(ENV_PATH("LOCALAPPDATA"), "manga-reader/cache");
#elif defined(__APPLE__)
    return join_and_free(ENV_PATH("HOME"), "Library/Caches/manga-reader");
#else
    char *base = ENV_PATH("XDG_CACHE_HOME");
    return base ? join_and_free(base, "manga-reader")
                : join_and_free(ENV_PATH("HOME"), ".cache/manga-reader");
#endif
}

char *fs_config_dir(void)
{
#if defined(_WIN32)
    return join_and_free(ENV_PATH("APPDATA"), "manga-reader");
#elif defined(__APPLE__)
    return join_and_free(ENV_PATH("HOME"), "Library/Application Support/manga-reader");
#else
    char *base = ENV_PATH("XDG_CONFIG_HOME");
    return base ? join_and_free(base, "manga-reader")
                : join_and_free(ENV_PATH("HOME"), ".config/manga-reader");
#endif
}

char *fs_data_dir(void)
{
#if defined(_WIN32)
    return join_and_free(ENV_PATH("LOCALAPPDATA"), "manga-reader");
#elif defined(__APPLE__)
    return join_and_free(ENV_PATH("HOME"), "Library/Application Support/manga-reader");
#else
    char *base = ENV_PATH("XDG_DATA_HOME");
    return base ? join_and_free(base, "manga-reader")
                : join_and_free(ENV_PATH("HOME"), ".local/share/manga-reader");
#endif
}
