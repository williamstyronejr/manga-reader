#include "store.h"
#include "fs.h"
#include "platform.h"
#include "thread.h"

#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// The layout of the database. To change it, add a step at the end; steps that
// have been released must stay as they are, because they are what turned
// existing files into their present form.
static const char *const steps[] = {
    // Names are those of the folders. Paths are only in `library`, so that a
    // library can be moved.
    "CREATE TABLE library("
    "  id INTEGER PRIMARY KEY,"
    "  path TEXT NOT NULL UNIQUE);"
    "CREATE TABLE manga("
    "  id INTEGER PRIMARY KEY,"
    "  library INTEGER NOT NULL REFERENCES library ON DELETE CASCADE,"
    "  name TEXT NOT NULL,"
    "  UNIQUE(library, name));"
    "CREATE TABLE chapter("
    "  id INTEGER PRIMARY KEY,"
    "  manga INTEGER NOT NULL REFERENCES manga ON DELETE CASCADE,"
    "  name TEXT NOT NULL,"
    "  page INTEGER NOT NULL DEFAULT 0,"
    "  place REAL NOT NULL DEFAULT 0,"
    "  read INTEGER NOT NULL DEFAULT 0,"
    "  last_read INTEGER NOT NULL DEFAULT 0,"
    "  UNIQUE(manga, name));"
    // One row for every time a chapter was opened.
    "CREATE TABLE history("
    "  chapter INTEGER NOT NULL REFERENCES chapter ON DELETE CASCADE,"
    "  started INTEGER NOT NULL,"
    "  ended INTEGER NOT NULL,"
    "  PRIMARY KEY(chapter, started)) WITHOUT ROWID;",
};
enum { VERSION = sizeof steps / sizeof *steps };

typedef enum { LOAD, SAVE, MARK } JobKind;

typedef struct Job {
    struct Job *next;
    JobKind kind;
    int question; // see below
    Progress progress;
    int64_t session;
    char *chapter;
    char manga[]; // the chapter follows
} Job;

static struct {
    char *library; // fixed while the thread runs
    Thread thread;
    bool running; // main thread only

    Mutex lock; // guards everything below
    Condition work;
    bool quit;
    Job *first, *last;
    int question; // goes up with every store_load; older answers are thrown away
    bool answered;
    StoredManga answer;
} st = {.lock = MUTEX_INIT, .work = CONDITION_INIT};

// ---------------------------------------------------------------- Database thread

static bool complain(sqlite3 *db, const char *what)
{
    fprintf(stderr, "manga-reader: %s: %s\n", what, sqlite3_errmsg(db));
    return false;
}

static bool run(sqlite3 *db, const char *sql)
{
    return sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK;
}

static int version(sqlite3 *db) // -1: not readable
{
    sqlite3_stmt *query;
    int found = -1;
    if (sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &query, NULL) == SQLITE_OK &&
        sqlite3_step(query) == SQLITE_ROW)
        found = sqlite3_column_int(query, 0);
    sqlite3_finalize(query);
    return found;
}

// Brings an older or empty file up to date.
static bool upgrade(sqlite3 *db)
{
    int from = version(db);
    if (from == VERSION)
        return true;
    if (from < 0 || !run(db, "BEGIN IMMEDIATE"))
        return complain(db, "cannot read the database");
    // Another window may have been faster.
    from = version(db);
    if (from > VERSION) {
        fprintf(stderr, "manga-reader: the database is from a newer version of this program\n");
        run(db, "ROLLBACK");
        return false;
    }
    char set[48];
    snprintf(set, sizeof set, "PRAGMA user_version = %d", (int)VERSION);
    bool ok = from >= 0;
    for (int i = from; ok && i < VERSION; i++)
        ok = run(db, steps[i]);
    if (ok && run(db, set) && run(db, "COMMIT"))
        return true;
    complain(db, "cannot upgrade the database");
    run(db, "ROLLBACK");
    return false;
}

// Returns NULL if it cannot be used. The file is then left as it is: it may be
// possible to rescue what is in it.
static sqlite3 *open_database(void)
{
    char *folder = fs_data_dir(), *path = folder ? fs_join(folder, "library.db") : NULL;
    sqlite3 *db = NULL;
    if (path) {
        fs_make_dirs(folder);
        bool ok = sqlite3_open(path, &db) == SQLITE_OK || complain(db, path);
        if (ok) {
            sqlite3_busy_timeout(db, 3000); // for another window that is writing
            // Saving does not wait for the disk itself. A power cut may lose the
            // last few pages turned, but it does not damage the file.
            run(db, "PRAGMA journal_mode = WAL");
            run(db, "PRAGMA synchronous = NORMAL");
            run(db, "PRAGMA foreign_keys = ON");
            ok = upgrade(db);
        }
        if (!ok) {
            fprintf(stderr, "manga-reader: reading progress is not saved\n");
            sqlite3_close(db);
            db = NULL;
        }
    }
    free(path);
    free(folder);
    return db;
}

// Runs one statement. In it, ?1 is the library, ?2 the manga, ?3 the chapter,
// ?4 the page, ?5 the place, ?6 whether it was read, ?7 the time, ?8 the session.
// Returns the statement if there is a row to look at.
static sqlite3_stmt *execute(sqlite3 *db, const char *sql, const char *library, const Job *job)
{
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db, sql, -1, &s, NULL) != SQLITE_OK) {
        complain(db, "database error");
        return NULL;
    }
    // Those a statement does not use are refused, which is fine.
    sqlite3_bind_text(s, 1, library, -1, SQLITE_STATIC);
    sqlite3_bind_text(s, 2, job->manga, -1, SQLITE_STATIC);
    sqlite3_bind_text(s, 3, job->chapter, -1, SQLITE_STATIC);
    sqlite3_bind_int(s, 4, job->progress.page);
    sqlite3_bind_double(s, 5, job->progress.place);
    sqlite3_bind_int(s, 6, job->progress.read);
    sqlite3_bind_int64(s, 7, job->progress.last_read);
    sqlite3_bind_int64(s, 8, job->session);
    int result = sqlite3_step(s);
    if (result == SQLITE_ROW)
        return s;
    if (result != SQLITE_DONE)
        complain(db, "database error");
    sqlite3_finalize(s);
    return NULL;
}

#define MANGA "(SELECT manga.id FROM manga JOIN library ON library.id = manga.library" \
              " WHERE library.path = ?1 AND manga.name = ?2)"

static void write_progress(sqlite3 *db, const char *library, const Job *job)
{
    if (!run(db, "BEGIN IMMEDIATE")) {
        complain(db, "cannot save");
        return;
    }
    execute(db, "INSERT INTO library(path) VALUES(?1) ON CONFLICT DO NOTHING", library, job);
    execute(db, "INSERT INTO manga(library, name)"
                " SELECT id, ?2 FROM library WHERE path = ?1 ON CONFLICT DO NOTHING",
            library, job);
    if (job->kind == MARK) {
        // Keeps the time: marking is not reading.
        execute(db, "INSERT INTO chapter(manga, name, read) VALUES(" MANGA ", ?3, ?6)"
                    " ON CONFLICT(manga, name)"
                    " DO UPDATE SET read = excluded.read, page = 0, place = 0",
                library, job);
    } else {
        execute(db, "INSERT INTO chapter(manga, name, page, place, read, last_read)"
                    " VALUES(" MANGA ", ?3, ?4, ?5, ?6, ?7) ON CONFLICT(manga, name)"
                    " DO UPDATE SET page = excluded.page, place = excluded.place,"
                    " read = excluded.read, last_read = excluded.last_read",
                library, job);
        execute(db, "INSERT INTO history(chapter, started, ended)"
                    " SELECT id, ?8, ?7 FROM chapter WHERE manga = " MANGA " AND name = ?3"
                    " ON CONFLICT(chapter, started) DO UPDATE SET ended = excluded.ended",
                library, job);
    }
    if (!run(db, "COMMIT")) {
        complain(db, "cannot save");
        run(db, "ROLLBACK");
    }
}

static StoredManga read_progress(sqlite3 *db, const char *library, const Job *job)
{
    StoredManga manga = {0};
    int capacity = 0, result = SQLITE_ROW;
    // Sorted by bytes, like strcmp does it.
    sqlite3_stmt *s = execute(db, "SELECT name, page, place, read, last_read FROM chapter"
                                  " WHERE manga = " MANGA " ORDER BY name",
                              library, job);
    while (s && result == SQLITE_ROW) {
        if (manga.count == capacity) {
            capacity = capacity ? capacity * 2 : 64;
            StoredChapter *grown = realloc(manga.chapters, (size_t)capacity * sizeof *grown);
            if (!grown)
                break;
            manga.chapters = grown;
        }
        const char *name = (const char *)sqlite3_column_text(s, 0);
        size_t size = name ? strlen(name) + 1 : 0;
        char *copy = name ? malloc(size) : NULL;
        if (!copy)
            break;
        memcpy(copy, name, size);
        manga.chapters[manga.count++] = (StoredChapter){
            copy,
            {.page = sqlite3_column_int(s, 1), .place = (float)sqlite3_column_double(s, 2),
             .read = sqlite3_column_int(s, 3) != 0, .last_read = sqlite3_column_int64(s, 4)}};
        result = sqlite3_step(s);
    }
    sqlite3_finalize(s);
    return manga;
}

THREAD_FUNCTION(database)
{
    (void)arg;
    // The same library may be given in different ways, for example from another folder.
    char *full = fs_absolute(st.library);
    const char *library = full ? full : st.library;
    sqlite3 *db = open_database();

    mutex_lock(&st.lock);
    for (;;) {
        Job *job = st.first;
        if (!job) {
            if (st.quit)
                break;
            condition_wait(&st.work, &st.lock);
            continue;
        }
        st.first = job->next;
        st.last = st.first ? st.last : NULL;
        mutex_unlock(&st.lock);

        StoredManga manga = {0};
        if (db && job->kind == LOAD)
            manga = read_progress(db, library, job);
        else if (db)
            write_progress(db, library, job);

        mutex_lock(&st.lock);
        if (job->kind == LOAD && job->question == st.question) {
            st.answer = manga;
            st.answered = true;
            mutex_unlock(&st.lock);
            plat_wake();
            mutex_lock(&st.lock);
        } else {
            store_free(&manga);
        }
        free(job);
    }
    mutex_unlock(&st.lock);
    sqlite3_close(db);
    free(full);
    return 0;
}

// ---------------------------------------------------------------- Main thread

void store_start(const char *library_path)
{
    size_t size = strlen(library_path) + 1;
    st.library = malloc(size);
    if (st.library)
        memcpy(st.library, library_path, size);
}

static void discard_answer(void) // with the lock held
{
    store_free(&st.answer);
    st.answered = false;
}

void store_stop(void)
{
    if (st.running) {
        mutex_lock(&st.lock);
        st.quit = true;
        mutex_unlock(&st.lock);
        condition_wake_all(&st.work);
        thread_join(st.thread);
        st.running = st.quit = false;
    }
    while (st.first) { // only if there was no thread
        Job *next = st.first->next;
        free(st.first);
        st.first = next;
    }
    st.last = NULL;
    discard_answer();
    free(st.library);
    st.library = NULL;
}

static Job *new_job(JobKind kind, const char *manga, const char *chapter)
{
    size_t a = strlen(manga) + 1, b = strlen(chapter) + 1;
    Job *job = calloc(1, sizeof *job + a + b);
    if (!job)
        return NULL;
    job->kind = kind;
    memcpy(job->manga, manga, a);
    job->chapter = job->manga + a;
    memcpy(job->chapter, chapter, b);
    return job;
}

static void add_job(Job *job)
{
    if (!job)
        return;
    mutex_lock(&st.lock);
    if (st.last)
        st.last->next = job;
    else
        st.first = job;
    st.last = job;
    mutex_unlock(&st.lock);
    condition_wake_all(&st.work);
    if (!st.running && st.library)
        st.running = thread_start(&st.thread, database, NULL);
}

void store_load(const char *manga)
{
    Job *job = new_job(LOAD, manga, "");
    mutex_lock(&st.lock);
    discard_answer();
    st.question++;
    if (job)
        job->question = st.question;
    mutex_unlock(&st.lock);
    add_job(job);
    if (!job || !st.running) { // nobody else will answer
        mutex_lock(&st.lock);
        st.answered = true;
        mutex_unlock(&st.lock);
    }
}

bool store_take(StoredManga *manga)
{
    mutex_lock(&st.lock);
    bool answered = st.answered;
    if (answered) {
        *manga = st.answer;
        st.answer = (StoredManga){0};
        st.answered = false;
    }
    mutex_unlock(&st.lock);
    return answered;
}

void store_free(StoredManga *manga)
{
    for (int i = 0; i < manga->count; i++)
        free(manga->chapters[i].chapter);
    free(manga->chapters);
    *manga = (StoredManga){0};
}

const Progress *store_find(const StoredManga *manga, const char *chapter)
{
    int low = 0, high = manga->count;
    while (low < high) {
        int middle = (low + high) / 2, order = strcmp(chapter, manga->chapters[middle].chapter);
        if (order == 0)
            return &manga->chapters[middle].progress;
        if (order < 0)
            high = middle;
        else
            low = middle + 1;
    }
    return NULL;
}

void store_save(const char *manga, const char *chapter, Progress progress, int64_t session)
{
    Job *job = new_job(SAVE, manga, chapter);
    if (!job)
        return;
    job->progress = progress;
    job->session = session;
    add_job(job);
}

void store_mark(const char *manga, const char *chapter, bool read)
{
    Job *job = new_job(MARK, manga, chapter);
    if (!job)
        return;
    job->progress.read = read;
    add_job(job);
}

int64_t store_now(void)
{
    struct timespec now;
    timespec_get(&now, TIME_UTC);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
