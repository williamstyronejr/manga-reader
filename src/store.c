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

    // Websites. NULL in `language` or `source` of a manga: whatever is usual. An
    // offer is a chapter as one site has it; those a site no longer lists are kept,
    // because chapters may refer to them. Tags belong to sources, because every
    // site has its own.
    "CREATE TABLE source("
    "  id INTEGER PRIMARY KEY,"
    "  manga INTEGER NOT NULL REFERENCES manga ON DELETE CASCADE,"
    "  site TEXT NOT NULL,"
    "  url TEXT NOT NULL,"
    "  synced INTEGER NOT NULL,"
    "  UNIQUE(manga, url));"
    "CREATE TABLE offer("
    "  id INTEGER PRIMARY KEY,"
    "  source INTEGER NOT NULL REFERENCES source ON DELETE CASCADE,"
    "  url TEXT NOT NULL,"
    "  language TEXT NOT NULL,"
    "  number REAL," // NULL: it has none
    "  title TEXT NOT NULL,"
    "  team TEXT NOT NULL,"
    "  listed INTEGER NOT NULL,"
    "  UNIQUE(source, url));"
    "CREATE TABLE tag("
    "  id INTEGER PRIMARY KEY,"
    "  name TEXT NOT NULL UNIQUE COLLATE NOCASE);"
    "CREATE TABLE source_tag("
    "  source INTEGER NOT NULL REFERENCES source ON DELETE CASCADE,"
    "  tag INTEGER NOT NULL REFERENCES tag ON DELETE CASCADE,"
    "  PRIMARY KEY(source, tag)) WITHOUT ROWID;"
    "ALTER TABLE manga ADD COLUMN language TEXT;"
    "ALTER TABLE manga ADD COLUMN source INTEGER REFERENCES source ON DELETE SET NULL;"
    // The offer that the user wants, and the one that the pages on disk are from.
    "ALTER TABLE chapter ADD COLUMN choice INTEGER REFERENCES offer ON DELETE SET NULL;"
    "ALTER TABLE chapter ADD COLUMN origin INTEGER REFERENCES offer ON DELETE SET NULL;",
};
enum { VERSION = sizeof steps / sizeof *steps };

typedef enum {
    LOAD,
    SAVE,
    MARK,
    SET_LANGUAGE,
    SET_SOURCE,
    CHOOSE,
    DOWNLOADED,
    SYNC,
} JobKind;

typedef struct Job {
    struct Job *next;
    JobKind kind;
    int question; // see below
    Progress progress;
    int64_t session;
    int64_t id;       // of a source or an offer
    SiteManga *found; // for SYNC
    struct TextBlock *texts; // its strings
    char *chapter;    // or the language
    char manga[];     // the chapter follows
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

// ---------------------------------------------------------------- Memory

// Strings that are all freed together.
struct TextBlock {
    struct TextBlock *next;
    size_t used, size;
    char text[];
};

static const char *keep(struct TextBlock **blocks, const char *text)
{
    size_t size = strlen(text) + 1;
    struct TextBlock *block = *blocks;
    if (!block || block->size - block->used < size) {
        size_t room = size > 4000 ? size : 4000;
        block = malloc(sizeof *block + room);
        if (!block)
            return NULL;
        *block = (struct TextBlock){.next = *blocks, .size = room};
        *blocks = block;
    }
    char *copy = memcpy(block->text + block->used, text, size);
    block->used += size;
    return copy;
}

static void free_texts(struct TextBlock *block)
{
    while (block) {
        struct TextBlock *next = block->next;
        free(block);
        block = next;
    }
}

// Makes room for one more. Arrays grow whenever their count is a power of two.
static bool grow(void *array, int count, size_t size)
{
    if (count & (count - 1))
        return true;
    void *old;
    memcpy(&old, array, sizeof old);
    void *grown = realloc(old, (count ? (size_t)count * 2 : 1) * size);
    if (grown)
        memcpy(array, &grown, sizeof grown);
    return grown != NULL;
}

static void free_job(Job *job)
{
    if (job->found) {
        free((void *)job->found->tags);
        free((void *)job->found->chapters);
        free(job->found);
    }
    free_texts(job->texts);
    free(job);
}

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
// ?4 the page, ?5 the place, ?6 whether it was read, ?7 the time, ?8 the session,
// ?9 the source or offer.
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
    sqlite3_bind_int64(s, 9, job->id);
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

// For statements that run many times: ?1 and on are the texts, then comes the number.
static bool repeat(sqlite3_stmt *s, int texts, const char *const *text, int64_t number)
{
    for (int i = 0; i < texts; i++)
        sqlite3_bind_text(s, i + 1, text[i], -1, SQLITE_STATIC);
    sqlite3_bind_int64(s, texts + 1, number);
    bool ok = sqlite3_step(s) == SQLITE_DONE;
    sqlite3_reset(s);
    return ok;
}

static bool write_tags(sqlite3 *db, const SiteManga *found, int64_t source)
{
    sqlite3_stmt *add = NULL, *link = NULL;
    bool ok = sqlite3_prepare_v2(db, "INSERT INTO tag(name) VALUES(?1) ON CONFLICT DO NOTHING",
                                 -1, &add, NULL) == SQLITE_OK &&
              sqlite3_prepare_v2(db, "INSERT INTO source_tag(source, tag)"
                                     " SELECT ?2, id FROM tag WHERE name = ?1"
                                     " ON CONFLICT DO NOTHING",
                                 -1, &link, NULL) == SQLITE_OK;
    for (int i = 0; ok && i < found->tag_count; i++)
        ok = repeat(add, 1, &found->tags[i], 0) && repeat(link, 1, &found->tags[i], source);
    sqlite3_finalize(add);
    sqlite3_finalize(link);
    return ok;
}

static bool write_offers(sqlite3 *db, const SiteManga *found, int64_t source)
{
    sqlite3_stmt *add;
    bool ok = sqlite3_prepare_v2(
                  db, "INSERT INTO offer(source, url, title, team, language, number, listed)"
                      " VALUES(?5, ?1, ?2, ?3, ?4, ?6, 1) ON CONFLICT(source, url)"
                      " DO UPDATE SET title = excluded.title, team = excluded.team,"
                      " language = excluded.language, number = excluded.number, listed = 1",
                  -1, &add, NULL) == SQLITE_OK;
    for (int i = 0; ok && i < found->chapter_count; i++) {
        const SiteChapter *c = &found->chapters[i];
        if (c->number >= 0)
            sqlite3_bind_double(add, 6, c->number);
        else
            sqlite3_bind_null(add, 6);
        ok = repeat(add, 4, (const char *const[]){c->url, c->title, c->team, c->language}, source);
    }
    sqlite3_finalize(add);
    return ok;
}

static bool write_source(sqlite3 *db, const char *library, const Job *job)
{
    const SiteManga *found = job->found;
    const char *const texts[] = {library, job->manga, found->site, found->url};
    sqlite3_stmt *add;
    if (sqlite3_prepare_v2(db, "INSERT INTO source(manga, site, url, synced)"
                               " VALUES(" MANGA ", ?3, ?4, ?5) ON CONFLICT(manga, url)"
                               " DO UPDATE SET site = excluded.site, synced = excluded.synced"
                               " RETURNING id",
                           -1, &add, NULL) != SQLITE_OK)
        return false;
    for (int i = 0; i < 4; i++)
        sqlite3_bind_text(add, i + 1, texts[i], -1, SQLITE_STATIC);
    sqlite3_bind_int64(add, 5, store_now());
    int64_t source = sqlite3_step(add) == SQLITE_ROW ? sqlite3_column_int64(add, 0) : 0;
    sqlite3_finalize(add);

    // What is not found again stays that way.
    char forget[160];
    snprintf(forget, sizeof forget, "UPDATE offer SET listed = 0 WHERE source = %lld;"
                                    "DELETE FROM source_tag WHERE source = %lld",
             (long long)source, (long long)source);
    return source && run(db, forget) && write_tags(db, found, source) &&
           write_offers(db, found, source);
}

static void write_job(sqlite3 *db, const char *library, const Job *job)
{
    if (!run(db, "BEGIN IMMEDIATE")) {
        complain(db, "cannot save");
        return;
    }
    execute(db, "INSERT INTO library(path) VALUES(?1) ON CONFLICT DO NOTHING", library, job);
    execute(db, "INSERT INTO manga(library, name)"
                " SELECT id, ?2 FROM library WHERE path = ?1 ON CONFLICT DO NOTHING",
            library, job);
    bool ok = true;
    switch (job->kind) {
    case LOAD:
        break;
    case MARK:
        // Keeps the time: marking is not reading.
        execute(db, "INSERT INTO chapter(manga, name, read) VALUES(" MANGA ", ?3, ?6)"
                    " ON CONFLICT(manga, name)"
                    " DO UPDATE SET read = excluded.read, page = 0, place = 0",
                library, job);
        break;
    case SAVE:
        execute(db, "INSERT INTO chapter(manga, name, page, place, read, last_read)"
                    " VALUES(" MANGA ", ?3, ?4, ?5, ?6, ?7) ON CONFLICT(manga, name)"
                    " DO UPDATE SET page = excluded.page, place = excluded.place,"
                    " read = excluded.read, last_read = excluded.last_read",
                library, job);
        execute(db, "INSERT INTO history(chapter, started, ended)"
                    " SELECT id, ?8, ?7 FROM chapter WHERE manga = " MANGA " AND name = ?3"
                    " ON CONFLICT(chapter, started) DO UPDATE SET ended = excluded.ended",
                library, job);
        break;
    case SET_LANGUAGE:
        execute(db, "UPDATE manga SET language = nullif(?3, '') WHERE id = " MANGA, library, job);
        break;
    case SET_SOURCE:
        execute(db, "UPDATE manga SET source = nullif(?9, 0) WHERE id = " MANGA, library, job);
        break;
    case CHOOSE:
        execute(db, "INSERT INTO chapter(manga, name, choice) VALUES(" MANGA ", ?3, nullif(?9, 0))"
                    " ON CONFLICT(manga, name) DO UPDATE SET choice = excluded.choice",
                library, job);
        break;
    case DOWNLOADED:
        execute(db, "INSERT INTO chapter(manga, name, origin) VALUES(" MANGA ", ?3, nullif(?9, 0))"
                    " ON CONFLICT(manga, name) DO UPDATE SET origin = excluded.origin",
                library, job);
        break;
    case SYNC:
        ok = write_source(db, library, job); // all of it or nothing
        break;
    }
    if (!ok || !run(db, "COMMIT")) {
        complain(db, "cannot save");
        run(db, "ROLLBACK");
    }
}

static const char *column(StoredManga *manga, sqlite3_stmt *s, int index)
{
    const char *text = (const char *)sqlite3_column_text(s, index);
    return keep(&manga->texts, text ? text : "");
}

static bool read_choices(StoredManga *manga, sqlite3_stmt *s)
{
    const char *language = (const char *)sqlite3_column_text(s, 0);
    snprintf(manga->language, sizeof manga->language, "%s", language ? language : "");
    manga->source = sqlite3_column_int64(s, 1);
    return true;
}

static bool read_chapter(StoredManga *manga, sqlite3_stmt *s)
{
    if (!grow(&manga->chapters, manga->chapter_count, sizeof *manga->chapters))
        return false;
    StoredChapter *chapter = &manga->chapters[manga->chapter_count];
    *chapter = (StoredChapter){
        .name = column(manga, s, 0),
        .progress = {.page = sqlite3_column_int(s, 1),
                     .place = (float)sqlite3_column_double(s, 2),
                     .read = sqlite3_column_int(s, 3) != 0,
                     .last_read = sqlite3_column_int64(s, 4)},
        .choice = sqlite3_column_int64(s, 5), .origin = sqlite3_column_int64(s, 6)};
    manga->chapter_count += chapter->name != NULL;
    return chapter->name != NULL;
}

static bool read_source(StoredManga *manga, sqlite3_stmt *s)
{
    if (!grow(&manga->sources, manga->source_count, sizeof *manga->sources))
        return false;
    Source *source = &manga->sources[manga->source_count];
    *source = (Source){sqlite3_column_int64(s, 0), column(manga, s, 1), column(manga, s, 2)};
    manga->source_count += source->site && source->url;
    return source->site && source->url;
}

static bool read_offer(StoredManga *manga, sqlite3_stmt *s)
{
    if (!grow(&manga->offers, manga->offer_count, sizeof *manga->offers))
        return false;
    int64_t source = sqlite3_column_int64(s, 1);
    Offer *offer = &manga->offers[manga->offer_count];
    *offer = (Offer){.id = sqlite3_column_int64(s, 0), .title = column(manga, s, 2),
                     .team = column(manga, s, 3), .language = column(manga, s, 4),
                     .number = sqlite3_column_double(s, 5),
                     .listed = sqlite3_column_int(s, 6) != 0};
    while (offer->source < manga->source_count && manga->sources[offer->source].id != source)
        offer->source++;
    bool ok = offer->title && offer->team && offer->language &&
              offer->source < manga->source_count;
    manga->offer_count += ok;
    return ok;
}

static bool read_language(StoredManga *manga, sqlite3_stmt *s)
{
    if (!grow(&manga->languages, manga->language_count, sizeof *manga->languages))
        return false;
    StoredLanguage *language = &manga->languages[manga->language_count];
    *language = (StoredLanguage){column(manga, s, 0), sqlite3_column_int(s, 1)};
    manga->language_count += language->code != NULL;
    return language->code != NULL;
}

static bool read_tag(StoredManga *manga, sqlite3_stmt *s)
{
    if (!grow(&manga->tags, manga->tag_count, sizeof *manga->tags))
        return false;
    const char *tag = manga->tags[manga->tag_count] = column(manga, s, 0);
    manga->tag_count += tag != NULL;
    return tag != NULL;
}

static StoredManga read_manga(sqlite3 *db, const char *library, const Job *job)
{
    static const struct {
        bool (*row)(StoredManga *manga, sqlite3_stmt *s);
        const char *sql;
    } parts[] = {
        {read_choices, "SELECT language, source FROM manga WHERE id = " MANGA},
        // Sorted by bytes, like strcmp does it.
        {read_chapter, "SELECT name, page, place, read, last_read, choice, origin FROM chapter"
                       " WHERE manga = " MANGA " ORDER BY name"},
        {read_source, "SELECT id, site, url FROM source WHERE manga = " MANGA " ORDER BY id"},
        {read_offer, "SELECT id, source, title, team, language, coalesce(number, -1), listed"
                     " FROM offer WHERE source IN (SELECT id FROM source WHERE manga = " MANGA ")"
                     " ORDER BY id"},
        {read_language, "SELECT language, count(DISTINCT coalesce(number, title)) AS chapters"
                        " FROM offer WHERE listed"
                        " AND source IN (SELECT id FROM source WHERE manga = " MANGA ")"
                        " GROUP BY language ORDER BY chapters DESC, language"},
        {read_tag, "SELECT name FROM tag WHERE id IN (SELECT tag FROM source_tag"
                   " JOIN source ON source.id = source_tag.source WHERE manga = " MANGA ")"
                   " ORDER BY name"},
    };
    StoredManga manga = {0};
    run(db, "BEGIN"); // so that all of it is from the same moment
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++) {
        sqlite3_stmt *s = execute(db, parts[i].sql, library, job);
        while (s && parts[i].row(&manga, s) && sqlite3_step(s) == SQLITE_ROW) {
        }
        sqlite3_finalize(s);
    }
    run(db, "COMMIT");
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
            manga = read_manga(db, library, job);
        else if (db)
            write_job(db, library, job);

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
        free_job(job);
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
        free_job(st.first);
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
    free(manga->chapters);
    free(manga->sources);
    free(manga->offers);
    free(manga->languages);
    free((void *)manga->tags);
    free_texts(manga->texts);
    *manga = (StoredManga){0};
}

StoredChapter *store_chapter(StoredManga *manga, const char *name)
{
    int low = 0, high = manga->chapter_count;
    while (low < high) {
        int middle = (low + high) / 2, order = strcmp(name, manga->chapters[middle].name);
        if (order == 0)
            return &manga->chapters[middle];
        if (order < 0)
            high = middle;
        else
            low = middle + 1;
    }
    const char *copy = keep(&manga->texts, name);
    if (!copy || !grow(&manga->chapters, manga->chapter_count, sizeof *manga->chapters))
        return NULL;
    StoredChapter *chapter = &manga->chapters[low];
    memmove(chapter + 1, chapter, (size_t)(manga->chapter_count++ - low) * sizeof *chapter);
    *chapter = (StoredChapter){.name = copy};
    return chapter;
}

const Offer *store_offer(const StoredManga *manga, int64_t id)
{
    int low = 0, high = manga->offer_count;
    while (low < high) {
        int middle = (low + high) / 2;
        if (manga->offers[middle].id == id)
            return &manga->offers[middle];
        if (id < manga->offers[middle].id)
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

static void add_choice(JobKind kind, const char *manga, const char *text, int64_t id)
{
    Job *job = new_job(kind, manga, text);
    if (job)
        job->id = id;
    add_job(job);
}

void store_set_language(const char *manga, const char *language)
{
    add_choice(SET_LANGUAGE, manga, language, 0);
}

void store_set_source(const char *manga, int64_t source)
{
    add_choice(SET_SOURCE, manga, "", source);
}

void store_choose(const char *manga, const char *chapter, int64_t offer)
{
    add_choice(CHOOSE, manga, chapter, offer);
}

void store_downloaded(const char *manga, const char *chapter, int64_t offer)
{
    add_choice(DOWNLOADED, manga, chapter, offer);
}

// Copies all of it, because the thread gets to it later.
static bool copy_site(Job *job, const SiteManga *from)
{
    SiteManga *to = job->found = calloc(1, sizeof *to);
    if (!to)
        return false;
    const char **tags = calloc((size_t)from->tag_count + 1, sizeof *tags);
    SiteChapter *chapters = calloc((size_t)from->chapter_count + 1, sizeof *chapters);
    *to = (SiteManga){keep(&job->texts, from->site), keep(&job->texts, from->url), tags,
                      from->tag_count, chapters, from->chapter_count};
    bool ok = to->site && to->url && tags && chapters;
    for (int i = 0; ok && i < from->tag_count; i++)
        ok = (tags[i] = keep(&job->texts, from->tags[i])) != NULL;
    for (int i = 0; ok && i < from->chapter_count; i++) {
        const SiteChapter *c = &from->chapters[i];
        chapters[i] = (SiteChapter){keep(&job->texts, c->url), keep(&job->texts, c->title),
                                    keep(&job->texts, c->team), keep(&job->texts, c->language),
                                    c->number};
        ok = chapters[i].url && chapters[i].title && chapters[i].team && chapters[i].language;
    }
    return ok;
}

void store_sync(const char *manga, const SiteManga *found)
{
    Job *job = new_job(SYNC, manga, "");
    if (job && !copy_site(job, found)) {
        free_job(job);
        job = NULL;
    }
    add_job(job);
}

int64_t store_now(void)
{
    struct timespec now;
    timespec_get(&now, TIME_UTC);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
