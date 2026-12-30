#include "trash.h"

#if defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <objbase.h>
#include <shellapi.h>
#include <stdlib.h>

const char trash_name[] = "the Recycle Bin";

// Whole, because the bin takes no other, and with one more 0 at its end: it is a list.
static wchar_t *full_path(const char *path)
{
    int size = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    wchar_t *wide = size > 0 ? malloc((size_t)size * sizeof *wide) : NULL;
    if (!wide)
        return NULL;
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, size);
    DWORD length = GetFullPathNameW(wide, 0, NULL, NULL);
    wchar_t *full = length ? calloc((size_t)length + 1, sizeof *full) : NULL;
    if (full && GetFullPathNameW(wide, length, full, NULL) >= length) {
        free(full);
        full = NULL;
    }
    free(wide);
    return full;
}

bool trash_put(const char *path)
{
    wchar_t *from = full_path(path);
    if (!from)
        return false;
    bool com = SUCCEEDED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED));
    // Windows does not move a folder while a file in it is open, such as a page that is
    // just being read. That never takes long.
    bool done = false, refused = false;
    for (int i = 0; i < 20 && !done && !refused; i++) {
        if (i)
            Sleep(100);
        // Where there is no bin, as on a network drive, Windows asks before it deletes.
        SHFILEOPSTRUCTW what = {.wFunc = FO_DELETE, .pFrom = from,
                                .fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT |
                                          FOF_NOERRORUI | FOF_WANTNUKEWARNING};
        done = SHFileOperationW(&what) == 0 && !what.fAnyOperationsAborted;
        refused = what.fAnyOperationsAborted;
    }
    if (com)
        CoUninitialize();
    free(from);
    return done;
}

#elif defined(__APPLE__)

#include <objc/message.h>
#include <objc/runtime.h>
#include <stddef.h>

const char trash_name[] = "the Trash";

// See present_macos.c.
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))objc_msgSend)

extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *pool);

bool trash_put(const char *path)
{
    void *pool = objc_autoreleasePoolPush();
    id text = SEND(id, const char *)((id)objc_getClass("NSString"),
                                     sel_registerName("stringWithUTF8String:"), path);
    id url = !text ? NULL : SEND(id, id)((id)objc_getClass("NSURL"),
                                         sel_registerName("fileURLWithPath:"), text);
    id manager = SEND(id)((id)objc_getClass("NSFileManager"),
                          sel_registerName("defaultManager"));
    bool done = url && SEND(BOOL, id, id *, id *)(
                           manager, sel_registerName("trashItemAtURL:resultingItemURL:error:"),
                           url, NULL, NULL);
    objc_autoreleasePoolPop(pool);
    return done;
}

#else

// As described at https://specifications.freedesktop.org/trash-spec, so that the file
// manager shows what is there and can put it back.
#include "fs.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

const char trash_name[] = "the trash";

enum { MAX_NAME = 200, MAX_SAME = 10000 };

// The note that says where it was and since when it is gone.
static bool write_note(int file, const char *was)
{
    FILE *out = fdopen(file, "w");
    if (!out) {
        close(file);
        return false;
    }
    fputs("[Trash Info]\nPath=", out);
    for (const unsigned char *c = (const unsigned char *)was; *c; c++) {
        bool plain = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') ||
                     (*c >= '0' && *c <= '9') || strchr("/-_.~", *c);
        fprintf(out, plain ? "%c" : "%%%02X", *c);
    }
    time_t now = time(NULL);
    struct tm local;
    char date[32] = "";
    if (localtime_r(&now, &local))
        strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", &local);
    fprintf(out, "\nDeletionDate=%s\n", date);
    bool ok = !ferror(out);
    return fclose(out) == 0 && ok;
}

// Moves it into this trash can. `was` is what the note says. Returns 0 or an errno.
static int put_into(const char *can, const char *path, const char *was)
{
    const char *name = strrchr(path, '/') + 1;
    int length = (int)strlen(name);
    if (length > MAX_NAME) {
        length = MAX_NAME;
        while (length > 0 && ((unsigned char)name[length] >> 6) == 2)
            length--; // not in the middle of a letter
    }
    size_t size = strlen(can) + MAX_NAME + 40;
    char *note = malloc(size), *to = malloc(size);
    int error = note && to ? EEXIST : ENOMEM;
    if (error == EEXIST) { // so far just a way to begin
        snprintf(note, size, "%s/info", can);
        snprintf(to, size, "%s/files", can);
        mkdir(note, 0700);
        mkdir(to, 0700);
    }
    for (int i = 1; error == EEXIST && i < MAX_SAME; i++) {
        char number[16] = "";
        if (i > 1)
            snprintf(number, sizeof number, ".%d", i);
        snprintf(note, size, "%s/info/%.*s%s.trashinfo", can, length, name, number);
        snprintf(to, size, "%s/files/%.*s%s", can, length, name, number);
        // Whoever makes the note has the name.
        int file = open(note, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (file < 0) {
            error = errno;
            continue;
        }
        struct stat info;
        if (!write_note(file, was))
            error = EIO;
        else if (lstat(to, &info) == 0)
            error = EEXIST; // without a note, but still not ours to replace
        else
            error = rename(path, to) == 0 ? 0 : errno;
        if (error)
            unlink(note);
    }
    free(note);
    free(to);
    return error;
}

// The one of the user, for everything on the same disk as the home folder.
static char *home_can(void)
{
    const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    char *folder = data && *data ? fs_join(data, "Trash")
                   : home && *home ? fs_join(home, ".local/share/Trash") : NULL;
    char *can = NULL;
    if (folder) {
        char *end = strrchr(folder, '/');
        *end = 0;
        fs_make_dirs(folder);
        *end = '/';
        mkdir(folder, 0700);
        can = fs_absolute(folder);
    }
    free(folder);
    return can;
}

// The top folder of the disk that this one is on.
static char *top_folder(const char *folder)
{
    char *top = fs_join(folder, "");
    struct stat here, above;
    if (!top || stat(folder, &here) != 0) {
        free(top);
        return NULL;
    }
    for (size_t length = strlen(top); length > 1;) {
        top[length - 1] = 0; // the slash at the end
        size_t up = length - 1;
        while (up > 0 && top[up - 1] != '/')
            up--;
        char first = top[up];
        top[up] = 0;
        if (stat(top, &above) != 0 || above.st_dev != here.st_dev) {
            top[up] = first;
            break;
        }
        length = up;
    }
    return top;
}

// The one of the user on another disk, made if there is none.
static char *disk_can(const char *top)
{
    char name[48];
    struct stat info;
    long user = (long)getuid();
    // One that the administrator has made for everybody. It must be safe to use.
    char *shared = fs_join(top, ".Trash"), *can = NULL;
    if (shared && lstat(shared, &info) == 0 && S_ISDIR(info.st_mode) && info.st_mode & S_ISVTX) {
        snprintf(name, sizeof name, ".Trash/%ld", user);
        can = fs_join(top, name);
    }
    free(shared);
    for (int i = 0; i < 2; i++) {
        if (can) {
            mkdir(can, 0700);
            if (lstat(can, &info) == 0 && S_ISDIR(info.st_mode) && info.st_uid == getuid())
                return can;
        }
        free(can);
        snprintf(name, sizeof name, ".Trash-%ld", user);
        can = i == 0 ? fs_join(top, name) : NULL;
    }
    return NULL;
}

bool trash_put(const char *path)
{
    // Without links on the way there, but if it is one itself, only that goes.
    const char *slash = strrchr(path, '/');
    char *folder = slash ? fs_join(path, "") : NULL;
    if (folder)
        folder[slash - path + (slash == path)] = 0;
    char *parent = folder ? fs_absolute(folder) : NULL;
    char *full = parent && slash[1] ? fs_join(parent, slash + 1) : NULL;
    char *can = full ? home_can() : NULL;
    int error = can ? put_into(can, full, full) : EXDEV;
    free(can);
    if (full && error == EXDEV) {
        char *top = top_folder(parent);
        can = top ? disk_can(top) : NULL;
        if (can) {
            const char *was = full + strlen(top);
            error = put_into(can, full, was + (*was == '/'));
        }
        free(can);
        free(top);
    }
    free(full);
    free(parent);
    free(folder);
    return error == 0;
}

#endif
