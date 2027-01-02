#include "store.h"
#include "chapter.h"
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

    // Only where every volume starts with chapter 1 again; otherwise NULL.
    "ALTER TABLE offer ADD COLUMN volume REAL;",

    // Chapters that are still to be downloaded, in the order of their ids. The chapter is
    // the name of the folder it will get.
    "CREATE TABLE download("
    "  id INTEGER PRIMARY KEY,"
    "  manga INTEGER NOT NULL REFERENCES manga ON DELETE CASCADE,"
    "  chapter TEXT NOT NULL,"
    "  offer INTEGER NOT NULL REFERENCES offer ON DELETE CASCADE,"
    "  UNIQUE(manga, chapter));",

    // Whether the user has deleted it in the app. The rest is kept in case it comes back.
    "ALTER TABLE manga ADD COLUMN deleted INTEGER NOT NULL DEFAULT 0;",

    // All the titles that a site has for a manga, the main one first. In other languages, or
    // translated in another way.
    "CREATE TABLE title("
    "  source INTEGER NOT NULL REFERENCES source ON DELETE CASCADE,"
    "  position INTEGER NOT NULL,"
    "  name TEXT NOT NULL,"
    "  language TEXT NOT NULL,"
    "  PRIMARY KEY(source, position)) WITHOUT ROWID;",

    // The title that the user wants to see. NULL: the name of the folder. The indexes are for
    // removing a source: every offer of it is looked for in these.
    "ALTER TABLE manga ADD COLUMN title TEXT;"
    "CREATE INDEX chapter_choice ON chapter(choice) WHERE choice IS NOT NULL;"
    "CREATE INDEX chapter_origin ON chapter(origin) WHERE origin IS NOT NULL;"
    "CREATE INDEX download_offer ON download(offer);",

    // What the site gave to tell whether it has more chapters now. And chapters that have come
    // out since the user last looked at the manga: whether the user has been told, and has
    // asked to download them.
    "ALTER TABLE source ADD COLUMN mark TEXT;"
    "CREATE TABLE news("
    "  offer INTEGER PRIMARY KEY REFERENCES offer ON DELETE CASCADE,"
    "  told INTEGER NOT NULL DEFAULT 0,"
    "  asked INTEGER NOT NULL DEFAULT 0);",

    // How many pages it had when it was last read. 0: not known.
    "ALTER TABLE chapter ADD COLUMN pages INTEGER NOT NULL DEFAULT 0;",

    // See Publication. NULL: not known.
    "ALTER TABLE source ADD COLUMN state INTEGER NOT NULL DEFAULT 0;"
    "ALTER TABLE source ADD COLUMN last_chapter REAL;"
    "ALTER TABLE source ADD COLUMN last_volume REAL;",
};
enum { VERSION = sizeof steps / sizeof *steps };

typedef enum {
    LOAD,
    SAVE,
    MARK,
    SET_LANGUAGE,
    SET_SOURCE,
    SET_TITLE,
    SET_PUBLICATION,
    REMOVE_SOURCE,
    CHOOSE,
    DOWNLOADED,
    SYNC,
    ADD_DOWNLOAD,
    REMOVE_DOWNLOAD,
    REMOVED,
    LOAD_DOWNLOADS,
    LOAD_NAMES,
    LOAD_NEWS,
    LOAD_RECENT,
    LOAD_PUBLICATIONS,
    TOLD_NEWS,
    FORGET_NEWS,
} JobKind;

typedef struct Job {
    struct Job *next;
    JobKind kind;
    int question; // see below; for all kinds of LOAD except LOAD_DOWNLOADS
    Progress progress;
    int pages;    // for SAVE
    bool (*knows)(const char *site); // for LOAD_RECENT
    int64_t session;
    int64_t id;       // of a source or an offer
    NameKind names;   // for LOAD_NAMES
    bool only_known;  // for SYNC
    bool news;        // for SYNC: take note of them; `chapter` is the usual language
    SiteManga *found; // for SYNC
    Pool *texts; // its strings
    Publication publication; // for SET_PUBLICATION
    char *chapter;    // or the language, the title, or the address of a source
    char manga[];     // the chapter follows
} Job;

static struct {
    char *library; // fixed while the thread runs
    bool pretend; // set before the thread starts
    Thread thread;
    bool running; // main thread only

    Mutex lock; // guards everything below
    Condition work;
    bool quit;
    Job *first, *last;
    int question; // goes up with every store_load; older answers are thrown away
    bool answered;
    StoredManga answer;
    StoredDownloads downloads;
    struct { // the same for store_load_names
        int question;
        bool answered;
        StoredNames names;
    } names[NAME_KINDS];
    struct { // and for store_load_news
        int question;
        bool answered;
        StoredNews news;
    } news;
    struct { // and for store_load_recent
        int question;
        bool loading;
        bool answered;
        StoredRecents recent;
    } recent;
    struct { // and for store_load_publications
        int question;
        bool answered;
        StoredPublications publications;
    } publications;
} st = {.lock = MUTEX_INIT, .work = CONDITION_INIT};

// ---------------------------------------------------------------- Memory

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

static void free_job(Job *job)
{
    if (job->found) {
        free((void *)job->found->tags);
        free((void *)job->found->chapters);
        free((void *)job->found->titles);
        free(job->found);
    }
    pool_free(job->texts);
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

// A copy that is gone when it is closed. If there is no file yet, it is empty.
static bool open_copy(const char *path, sqlite3 **db)
{
    if (sqlite3_open(":memory:", db) != SQLITE_OK)
        return complain(*db, "cannot make a copy");
    sqlite3 *file = NULL;
    if (sqlite3_open_v2(path, &file, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK) {
        sqlite3_backup *copy = sqlite3_backup_init(*db, "main", file, "main");
        if (copy) {
            sqlite3_backup_step(copy, -1);
            sqlite3_backup_finish(copy);
        }
    }
    sqlite3_close(file);
    return true;
}

// Returns NULL if it cannot be used. The file is then left as it is: it may be
// possible to rescue what is in it.
static sqlite3 *open_database(void)
{
    char *folder = fs_data_dir(), *path = folder ? fs_join(folder, "library.db") : NULL;
    sqlite3 *db = NULL;
    if (path) {
        if (!st.pretend)
            fs_make_dirs(folder);
        bool ok = st.pretend ? open_copy(path, &db)
                             : sqlite3_open(path, &db) == SQLITE_OK || complain(db, path);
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
// ?9 the source or offer, ?10 the number of pages.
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
    sqlite3_bind_int(s, 10, job->pages);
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
// The one with the number ?9, or NULL if it has been removed since, or is 0.
#define SOURCE "(SELECT id FROM source WHERE id = ?9)"
#define OFFER "(SELECT id FROM offer WHERE id = ?9)"
// Those of the manga.
#define OFFERS "(SELECT offer.id FROM offer JOIN source ON source.id = offer.source" \
               " WHERE source.manga = " MANGA ")"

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

static bool write_titles(sqlite3 *db, const SiteManga *found, int64_t source)
{
    sqlite3_stmt *add;
    bool ok = sqlite3_prepare_v2(db, "INSERT INTO title(source, position, name, language)"
                                     " VALUES(?3, ?4, ?1, ?2)",
                                 -1, &add, NULL) == SQLITE_OK;
    for (int i = 0; ok && i < found->title_count; i++) {
        sqlite3_bind_int(add, 4, i);
        ok = repeat(add, 2, (const char *const[]){found->titles[i].name, found->titles[i].language},
                    source);
    }
    sqlite3_finalize(add);
    return ok;
}

static bool write_offers(sqlite3 *db, const SiteManga *found, int64_t source)
{
    sqlite3_stmt *add;
    bool ok = sqlite3_prepare_v2(
                  db, "INSERT INTO offer(source, url, title, team, language, number, volume, listed)"
                      " VALUES(?5, ?1, ?2, ?3, ?4, ?6, ?7, 1) ON CONFLICT(source, url)"
                      " DO UPDATE SET title = excluded.title, team = excluded.team,"
                      " language = excluded.language, number = excluded.number,"
                      " volume = excluded.volume, listed = 1",
                  -1, &add, NULL) == SQLITE_OK;
    for (int i = 0; ok && i < found->chapter_count; i++) {
        const SiteChapter *c = &found->chapters[i];
        if (c->number >= 0)
            sqlite3_bind_double(add, 6, c->number);
        else
            sqlite3_bind_null(add, 6);
        if (c->volume >= 0)
            sqlite3_bind_double(add, 7, c->volume);
        else
            sqlite3_bind_null(add, 7);
        ok = repeat(add, 4, (const char *const[]){c->url, c->title, c->team, c->language}, source);
    }
    sqlite3_finalize(add);
    return ok;
}

// The names of what the user has of a manga: chapters on disk, and those that were read.
static FsList names_of_chapters(sqlite3 *db, const char *library, const Job *job)
{
    FsList names = {0}, folder;
    int capacity = 0;
    char *path = fs_join(st.library, job->manga);
    if (path && fs_list(path, &folder)) {
        for (int i = 0; i < folder.count; i++) {
            const FsEntry *e = &folder.entries[i];
            char *name = chapter_is_here(e) ? chapter_plain_name(e->name, !e->is_dir) : NULL;
            if (name)
                fs_list_add(&names, &capacity, name, true);
            free(name);
        }
        fs_list_free(&folder);
    }
    free(path);
    sqlite3_stmt *s = execute(db, "SELECT name FROM chapter WHERE read AND manga = " MANGA,
                              library, job);
    for (bool more = s != NULL; more; more = sqlite3_step(s) == SQLITE_ROW)
        fs_list_add(&names, &capacity, (const char *)sqlite3_column_text(s, 0), true);
    sqlite3_finalize(s);
    return names;
}

// Takes note of the chapters that are new to this source and to all others. `before` is the
// last offer that was there before.
static bool write_news(sqlite3 *db, const char *library, const Job *job, int64_t source,
                       int64_t before)
{
    sqlite3_stmt *find, *add = NULL;
    // Of several offers for the same chapter, only the first.
    bool ok = sqlite3_prepare_v2(
                  db, "SELECT new.id, coalesce(new.number, -1), coalesce(new.volume, -1), new.title"
                      " FROM offer AS new JOIN source ON source.id = new.source"
                      " JOIN manga ON manga.id = source.manga"
                      " WHERE new.source = ?1 AND new.id > ?2"
                      " AND new.language = coalesce(manga.language, ?3)"
                      " AND NOT EXISTS (SELECT 1 FROM offer AS old"
                      " WHERE old.source IN (SELECT id FROM source WHERE manga = manga.id)"
                      " AND old.id < new.id AND old.language = new.language"
                      " AND old.number IS new.number"
                      " AND CASE WHEN new.number IS NULL THEN old.title = new.title"
                      " ELSE old.volume IS new.volume END)",
                  -1, &find, NULL) == SQLITE_OK &&
              sqlite3_prepare_v2(db, "INSERT INTO news(offer) VALUES(?1) ON CONFLICT DO NOTHING",
                                 -1, &add, NULL) == SQLITE_OK;
    if (ok) {
        sqlite3_bind_int64(find, 1, source);
        sqlite3_bind_int64(find, 2, before);
        sqlite3_bind_text(find, 3, job->chapter, -1, SQLITE_STATIC);
    }
    FsList names = {0};
    bool listed = false; // not before it is needed
    while (ok && sqlite3_step(find) == SQLITE_ROW) {
        Offer offer = {.number = sqlite3_column_double(find, 1),
                       .volume = sqlite3_column_double(find, 2),
                       .title = (const char *)sqlite3_column_text(find, 3)};
        if (!listed)
            names = names_of_chapters(db, library, job);
        listed = true;
        bool has = !offer.title;
        for (int i = 0; i < names.count && !has; i++)
            has = offer_is_called(&offer, names.entries[i].name);
        ok = has || repeat(add, 0, NULL, sqlite3_column_int64(find, 0));
    }
    fs_list_free(&names);
    sqlite3_finalize(find);
    sqlite3_finalize(add);
    return ok;
}

static int64_t last_offer(sqlite3 *db)
{
    sqlite3_stmt *s;
    int64_t last = 0;
    if (sqlite3_prepare_v2(db, "SELECT max(id) FROM offer", -1, &s, NULL) == SQLITE_OK &&
        sqlite3_step(s) == SQLITE_ROW)
        last = sqlite3_column_int64(s, 0);
    sqlite3_finalize(s);
    return last;
}

// The state, the last chapter and the last volume, in this order.
static void bind_publication(sqlite3_stmt *s, int first, Publication publication)
{
    const double numbers[] = {publication.last_chapter, publication.last_volume};
    sqlite3_bind_int(s, first, publication.state);
    for (int i = 0; i < 2; i++)
        if (numbers[i] >= 0)
            sqlite3_bind_double(s, first + 1 + i, numbers[i]);
        else
            sqlite3_bind_null(s, first + 1 + i);
}

// The other way around. Here -1 stands for what is not known.
static Publication column_publication(sqlite3_stmt *s, int first)
{
    return (Publication){(PublicationState)sqlite3_column_int(s, first),
                         sqlite3_column_double(s, first + 1), sqlite3_column_double(s, first + 2)};
}

static bool write_publication(sqlite3 *db, const char *library, const Job *job)
{
    sqlite3_stmt *set;
    if (sqlite3_prepare_v2(db, "UPDATE source SET state = ?4, last_chapter = ?5, last_volume = ?6"
                               " WHERE manga = " MANGA " AND url = ?3",
                           -1, &set, NULL) != SQLITE_OK)
        return false;
    const char *const texts[] = {library, job->manga, job->chapter};
    for (int i = 0; i < 3; i++)
        sqlite3_bind_text(set, i + 1, texts[i], -1, SQLITE_STATIC);
    bind_publication(set, 4, job->publication);
    bool ok = sqlite3_step(set) == SQLITE_DONE;
    sqlite3_finalize(set);
    return ok;
}

static bool write_source(sqlite3 *db, const char *library, const Job *job)
{
    const SiteManga *found = job->found;
    const char *const texts[] = {library, job->manga, found->site, found->url};
    const char *sql = job->only_known
                          ? "UPDATE source SET site = ?3, synced = ?5, mark = ?6,"
                            " state = ?7, last_chapter = ?8, last_volume = ?9"
                            " WHERE manga = " MANGA " AND url = ?4 RETURNING id"
                          : "INSERT INTO source(manga, site, url, synced, mark,"
                            " state, last_chapter, last_volume)"
                            " VALUES(" MANGA ", ?3, ?4, ?5, ?6, ?7, ?8, ?9) ON CONFLICT(manga, url)"
                            " DO UPDATE SET site = excluded.site, synced = excluded.synced,"
                            " mark = excluded.mark, state = excluded.state,"
                            " last_chapter = excluded.last_chapter,"
                            " last_volume = excluded.last_volume RETURNING id";
    sqlite3_stmt *add;
    if (sqlite3_prepare_v2(db, sql, -1, &add, NULL) != SQLITE_OK)
        return false;
    for (int i = 0; i < 4; i++)
        sqlite3_bind_text(add, i + 1, texts[i], -1, SQLITE_STATIC);
    sqlite3_bind_int64(add, 5, store_now());
    sqlite3_bind_text(add, 6, found->mark, -1, SQLITE_STATIC); // or NULL
    bind_publication(add, 7, found->publication);
    int result = sqlite3_step(add);
    int64_t source = result == SQLITE_ROW ? sqlite3_column_int64(add, 0) : 0;
    sqlite3_finalize(add);
    if (job->only_known && result == SQLITE_DONE)
        return true;

    // What is not found again stays that way.
    char forget[240];
    snprintf(forget, sizeof forget, "UPDATE offer SET listed = 0 WHERE source = %lld;"
                                    "DELETE FROM source_tag WHERE source = %lld;"
                                    "DELETE FROM title WHERE source = %lld",
             (long long)source, (long long)source, (long long)source);
    int64_t before = job->news ? last_offer(db) : 0;
    return source && run(db, forget) && write_tags(db, found, source) &&
           write_titles(db, found, source) && write_offers(db, found, source) &&
           (!job->news || write_news(db, library, job, source, before));
}

static void write_job(sqlite3 *db, const char *library, const Job *job)
{
    if (!run(db, "BEGIN IMMEDIATE")) {
        complain(db, "cannot save");
        return;
    }
    execute(db, "INSERT INTO library(path) VALUES(?1) ON CONFLICT DO NOTHING", library, job);
    execute(db, "INSERT INTO manga(library, name)"
                " SELECT id, ?2 FROM library WHERE path = ?1"
                " ON CONFLICT(library, name) DO UPDATE SET deleted = 0 WHERE deleted",
            library, job);
    bool ok = true;
    switch (job->kind) {
    case LOAD:
    case LOAD_DOWNLOADS:
    case LOAD_NAMES:
    case LOAD_NEWS:
    case LOAD_RECENT:
    case LOAD_PUBLICATIONS:
        break;
    case MARK:
        // Keeps the time: marking is not reading.
        execute(db, "INSERT INTO chapter(manga, name, read) VALUES(" MANGA ", ?3, ?6)"
                    " ON CONFLICT(manga, name)"
                    " DO UPDATE SET read = excluded.read, page = 0, place = 0",
                library, job);
        break;
    case SAVE:
        execute(db, "INSERT INTO chapter(manga, name, page, place, read, last_read, pages)"
                    " VALUES(" MANGA ", ?3, ?4, ?5, ?6, ?7, ?10) ON CONFLICT(manga, name)"
                    " DO UPDATE SET page = excluded.page, place = excluded.place,"
                    " read = excluded.read, last_read = excluded.last_read,"
                    " pages = excluded.pages",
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
        execute(db, "UPDATE manga SET source = " SOURCE " WHERE id = " MANGA, library, job);
        break;
    case SET_TITLE:
        execute(db, "UPDATE manga SET title = nullif(?3, '') WHERE id = " MANGA, library, job);
        break;
    case SET_PUBLICATION:
        ok = write_publication(db, library, job);
        break;
    case REMOVE_SOURCE: // what refers to it goes with it, or is set to NULL
        execute(db, "DELETE FROM source WHERE id = ?9 AND manga = " MANGA, library, job);
        execute(db, "UPDATE manga SET title = NULL WHERE id = " MANGA
                    " AND title NOT IN (SELECT title.name FROM title"
                    " JOIN source ON source.id = title.source WHERE source.manga = " MANGA ")",
                library, job);
        break;
    case CHOOSE:
        execute(db, "INSERT INTO chapter(manga, name, choice) VALUES(" MANGA ", ?3, " OFFER ")"
                    " ON CONFLICT(manga, name) DO UPDATE SET choice = excluded.choice",
                library, job);
        break;
    case DOWNLOADED:
        execute(db, "INSERT INTO chapter(manga, name, origin) VALUES(" MANGA ", ?3, " OFFER ")"
                    " ON CONFLICT(manga, name) DO UPDATE SET origin = excluded.origin",
                library, job);
        execute(db, "DELETE FROM download WHERE manga = " MANGA " AND chapter = ?3", library, job);
        break;
    case ADD_DOWNLOAD:
        execute(db, "INSERT OR REPLACE INTO download(manga, chapter, offer)"
                    " SELECT " MANGA ", ?3, id FROM offer WHERE id = ?9",
                library, job);
        execute(db, "UPDATE news SET asked = 1 WHERE offer = ?9", library, job);
        break;
    case REMOVE_DOWNLOAD:
        execute(db, "DELETE FROM download WHERE manga = " MANGA " AND (?3 = '' OR chapter = ?3)",
                library, job);
        break;
    case REMOVED:
        execute(db, "UPDATE manga SET deleted = 1 WHERE id = " MANGA, library, job);
        execute(db, "DELETE FROM news WHERE offer IN " OFFERS, library, job);
        break;
    case TOLD_NEWS:
        execute(db, "UPDATE news SET told = 1 WHERE offer <= ?9 AND offer IN " OFFERS, library,
                job);
        break;
    case FORGET_NEWS:
        execute(db, "DELETE FROM news WHERE offer <= ?9 AND offer IN " OFFERS, library, job);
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
    return pool_text(&manga->texts, text ? text : "");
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
    if (!array_grow(&manga->chapters, manga->chapter_count, sizeof *manga->chapters))
        return false;
    StoredChapter *chapter = &manga->chapters[manga->chapter_count];
    *chapter = (StoredChapter){
        .name = column(manga, s, 0),
        .progress = {.page = sqlite3_column_int(s, 1),
                     .place = (float)sqlite3_column_double(s, 2),
                     .read = sqlite3_column_int(s, 3) != 0,
                     .last_read = sqlite3_column_int64(s, 4)},
        .choice = sqlite3_column_int64(s, 5), .origin = sqlite3_column_int64(s, 6),
        .pages = sqlite3_column_int(s, 7)};
    manga->chapter_count += chapter->name != NULL;
    return chapter->name != NULL;
}

static bool read_source(StoredManga *manga, sqlite3_stmt *s)
{
    if (!array_grow(&manga->sources, manga->source_count, sizeof *manga->sources))
        return false;
    Source *source = &manga->sources[manga->source_count];
    *source = (Source){sqlite3_column_int64(s, 0), column(manga, s, 1), column(manga, s, 2),
                       column(manga, s, 3)};
    bool ok = source->site && source->url && source->title;
    manga->source_count += ok;
    return ok;
}

static bool read_offer(StoredManga *manga, sqlite3_stmt *s)
{
    if (!array_grow(&manga->offers, manga->offer_count, sizeof *manga->offers))
        return false;
    int64_t source = sqlite3_column_int64(s, 1);
    Offer *offer = &manga->offers[manga->offer_count];
    *offer = (Offer){.id = sqlite3_column_int64(s, 0), .title = column(manga, s, 2),
                     .team = column(manga, s, 3), .language = column(manga, s, 4),
                     .number = sqlite3_column_double(s, 5),
                     .listed = sqlite3_column_int(s, 6) != 0, .url = column(manga, s, 7),
                     .volume = sqlite3_column_double(s, 8)};
    while (offer->source < manga->source_count && manga->sources[offer->source].id != source)
        offer->source++;
    bool ok = offer->title && offer->team && offer->language && offer->url &&
              offer->source < manga->source_count;
    manga->offer_count += ok;
    return ok;
}

static bool read_language(StoredManga *manga, sqlite3_stmt *s)
{
    if (!array_grow(&manga->languages, manga->language_count, sizeof *manga->languages))
        return false;
    StoredLanguage *language = &manga->languages[manga->language_count];
    *language = (StoredLanguage){column(manga, s, 0), sqlite3_column_int(s, 1)};
    manga->language_count += language->code != NULL;
    return language->code != NULL;
}

static bool read_tag(StoredManga *manga, sqlite3_stmt *s)
{
    if (!array_grow(&manga->tags, manga->tag_count, sizeof *manga->tags))
        return false;
    const char *tag = manga->tags[manga->tag_count] = column(manga, s, 0);
    manga->tag_count += tag != NULL;
    return tag != NULL;
}

static bool read_title(StoredManga *manga, sqlite3_stmt *s)
{
    const char *name = (const char *)sqlite3_column_text(s, 0);
    for (int i = 0; name && i < manga->title_count; i++)
        if (strcmp(manga->titles[i].name, name) == 0)
            return true;
    if (!array_grow(&manga->titles, manga->title_count, sizeof *manga->titles))
        return false;
    SiteTitle *title = &manga->titles[manga->title_count];
    *title = (SiteTitle){column(manga, s, 0), column(manga, s, 1)};
    manga->title_count += title->name && title->language;
    return title->name && title->language;
}

static StoredManga read_manga(sqlite3 *db, const char *library, const Job *job)
{
    static const struct {
        bool (*row)(StoredManga *manga, sqlite3_stmt *s);
        const char *sql;
    } parts[] = {
        {read_choices, "SELECT language, source FROM manga WHERE id = " MANGA},
        // Sorted by bytes, like strcmp does it.
        {read_chapter, "SELECT name, page, place, read, last_read, choice, origin, pages FROM chapter"
                       " WHERE manga = " MANGA " ORDER BY name"},
        {read_source, "SELECT id, site, url, (SELECT name FROM title"
                      " WHERE title.source = source.id ORDER BY position LIMIT 1)"
                      " FROM source WHERE manga = " MANGA " ORDER BY id"},
        {read_offer, "SELECT id, source, title, team, language, coalesce(number, -1), listed,"
                     " url, coalesce(volume, -1)"
                     " FROM offer WHERE source IN (SELECT id FROM source WHERE manga = " MANGA ")"
                     " ORDER BY id"},
        {read_language, "SELECT language, "
                        "count(DISTINCT ifnull(volume, '') || '/' || ifnull(number, title))"
                        " AS chapters"
                        " FROM offer WHERE listed"
                        " AND source IN (SELECT id FROM source WHERE manga = " MANGA ")"
                        " GROUP BY language ORDER BY chapters DESC, language"},
        {read_tag, "SELECT name FROM tag WHERE id IN (SELECT tag FROM source_tag"
                   " JOIN source ON source.id = source_tag.source WHERE manga = " MANGA ")"
                   " ORDER BY name"},
        {read_title, "SELECT title.name, title.language FROM title"
                     " JOIN source ON source.id = title.source WHERE source.manga = " MANGA
                     " ORDER BY source.id, title.position"},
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

// Goes by the path that the program was given: on Windows the absolute one, by which the
// database knows the library, does not work with a / after it.
static bool folder_exists(const char *manga, const char *chapter)
{
    uint64_t size, modified;
    char *folder = fs_join(st.library, manga);
    char *path = folder && chapter ? fs_join(folder, chapter) : folder;
    bool found = path && fs_stat(path, &size, &modified);
    if (path != folder)
        free(path);
    free(folder);
    return found;
}

// If this library is new, but has most of the manga of one whose folder is gone, it is
// that one: the user has moved it. Those that the user has deleted do not count.
static void follow_library(sqlite3 *db, const char *library)
{
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db, "SELECT library.id, library.path, manga.name FROM library"
                               " JOIN manga ON manga.library = library.id"
                               " WHERE NOT manga.deleted AND NOT EXISTS (SELECT 1 FROM library WHERE path = ?1)"
                               " ORDER BY library.id",
                           -1, &s, NULL) != SQLITE_OK)
        return;
    sqlite3_bind_text(s, 1, library, -1, SQLITE_STATIC);
    int64_t best = 0;
    int most = 0;
    for (bool more = sqlite3_step(s) == SQLITE_ROW; more;) {
        int64_t id = sqlite3_column_int64(s, 0);
        const char *path = (const char *)sqlite3_column_text(s, 1);
        uint64_t size, modified;
        bool gone = path && !fs_stat(path, &size, &modified);
        int all = 0, here = 0;
        do {
            const char *name = (const char *)sqlite3_column_text(s, 2);
            all++;
            here += gone && name && folder_exists(name, NULL);
            more = sqlite3_step(s) == SQLITE_ROW;
        } while (more && sqlite3_column_int64(s, 0) == id);
        if (here * 2 > all && here > most) {
            best = id;
            most = here;
        }
    }
    sqlite3_finalize(s);
    Job *job = best ? new_job(LOAD, "", "") : NULL;
    if (job) {
        job->id = best;
        execute(db, "UPDATE library SET path = ?1 WHERE id = ?9", library, job);
        free_job(job);
    }
}

static StoredDownloads read_downloads(sqlite3 *db, const char *library)
{
    StoredDownloads all = {0};
    Job *none = new_job(LOAD_DOWNLOADS, "", "");
    sqlite3_stmt *s = !none ? NULL : execute(db,
        "SELECT manga.name, download.chapter, source.site, offer.url, offer.id FROM download"
        " JOIN manga ON manga.id = download.manga JOIN library ON library.id = manga.library"
        " JOIN offer ON offer.id = download.offer JOIN source ON source.id = offer.source"
        " WHERE library.path = ?1 ORDER BY download.id", library, none);
    bool more = s != NULL;
    while (more && array_grow(&all.items, all.count, sizeof *all.items)) {
        const char *texts[4];
        bool ok = true;
        for (int i = 0; i < 4; i++) {
            const char *text = (const char *)sqlite3_column_text(s, i);
            ok = (texts[i] = pool_text(&all.texts, text ? text : "")) != NULL && ok;
        }
        if (!ok)
            break;
        all.items[all.count++] = (StoredDownload){texts[0], texts[1], texts[2], texts[3],
                                                  sqlite3_column_int64(s, 4)};
        more = sqlite3_step(s) == SQLITE_ROW;
    }
    sqlite3_finalize(s);
    free(none);

    int kept = 0;
    for (int i = 0; i < all.count; i++) {
        const StoredDownload *d = &all.items[i];
        // The user has deleted this manga, or the disk is not there. It must not come back.
        if (!folder_exists(d->manga, NULL))
            continue;
        // Folders of chapters only appear once they are complete, so the program must have
        // ended before it could take note of this one.
        if (folder_exists(d->manga, d->chapter)) {
            Job *job = new_job(DOWNLOADED, d->manga, d->chapter);
            if (job) {
                job->id = d->offer;
                write_job(db, library, job);
            }
            free(job);
            continue;
        }
        all.items[kept++] = *d;
    }
    all.count = kept;
    if (!kept)
        store_free_downloads(&all);
    return all;
}

static StoredNames read_names(sqlite3 *db, const char *library, const Job *job)
{
    StoredNames names = {0};
    run(db, "BEGIN"); // so that all of it is from the same moment
    sqlite3_stmt *s = job->names == ALL_LINKS ? NULL : execute(db, job->names == ALL_TAGS ?
        "SELECT DISTINCT manga.name, tag.name FROM source_tag"
        " JOIN tag ON tag.id = source_tag.tag JOIN source ON source.id = source_tag.source"
        " JOIN manga ON manga.id = source.manga JOIN library ON library.id = manga.library"
        " WHERE library.path = ?1 ORDER BY manga.name" : job->names == CHOSEN_NAMES ?
        "SELECT manga.name, manga.title FROM manga JOIN library ON library.id = manga.library"
        " WHERE library.path = ?1 AND manga.title IS NOT NULL ORDER BY manga.name" :
        "SELECT manga.name, title.name FROM title JOIN source ON source.id = title.source"
        " JOIN manga ON manga.id = source.manga JOIN library ON library.id = manga.library"
        " WHERE library.path = ?1 AND NOT manga.deleted"
        " ORDER BY manga.id, source.id, title.position", library, job);
    for (bool more = s != NULL;
         more && array_grow(&names.titles, names.title_count, sizeof *names.titles);
         more = sqlite3_step(s) == SQLITE_ROW) {
        StoredTitle title = {pool_text(&names.texts, (const char *)sqlite3_column_text(s, 0)),
                             pool_text(&names.texts, (const char *)sqlite3_column_text(s, 1))};
        if (!title.manga || !title.title)
            break;
        names.titles[names.title_count++] = title;
    }
    sqlite3_finalize(s);
    s = job->names != ALL_NAMES && job->names != ALL_LINKS ? NULL : execute(db,
        "SELECT manga.name, source.site, source.url, source.mark, source.state,"
        " coalesce(source.last_chapter, -1), coalesce(source.last_volume, -1) FROM source"
        " JOIN manga ON manga.id = source.manga JOIN library ON library.id = manga.library"
        " WHERE library.path = ?1 ORDER BY manga.deleted, source.id", library, job);
    for (bool more = s != NULL;
         more && array_grow(&names.links, names.link_count, sizeof *names.links);
         more = sqlite3_step(s) == SQLITE_ROW) {
        StoredLink link = {pool_text(&names.texts, (const char *)sqlite3_column_text(s, 0)),
                           pool_text(&names.texts, (const char *)sqlite3_column_text(s, 1)),
                           pool_text(&names.texts, (const char *)sqlite3_column_text(s, 2)), NULL,
                           column_publication(s, 4)};
        const char *mark = (const char *)sqlite3_column_text(s, 3);
        if (!link.manga || !link.site || !link.url ||
            (mark && !(link.mark = pool_text(&names.texts, mark))))
            break;
        names.links[names.link_count++] = link;
    }
    sqlite3_finalize(s);
    run(db, "COMMIT");
    return names;
}

static StoredNews read_news(sqlite3 *db, const char *library, const Job *job)
{
    StoredNews news = {0};
    // Without a number they come last, as in the list of chapters.
    sqlite3_stmt *s = execute(db,
        "SELECT manga.name, source.site, offer.url, offer.title, coalesce(offer.number, -1),"
        " coalesce(offer.volume, -1), offer.id, news.told, news.asked FROM news"
        " JOIN offer ON offer.id = news.offer JOIN source ON source.id = offer.source"
        " JOIN manga ON manga.id = source.manga JOIN library ON library.id = manga.library"
        " WHERE library.path = ?1 AND NOT manga.deleted AND offer.listed"
        " ORDER BY manga.name, offer.number IS NULL, offer.volume, offer.number, offer.id",
        library, job);
    for (bool more = s != NULL; more && array_grow(&news.items, news.count, sizeof *news.items);
         more = sqlite3_step(s) == SQLITE_ROW) {
        const char *texts[4];
        bool ok = true;
        for (int i = 0; i < 4; i++) {
            const char *text = (const char *)sqlite3_column_text(s, i);
            ok = (texts[i] = pool_text(&news.texts, text ? text : "")) != NULL && ok;
        }
        if (!ok)
            break;
        Offer offer = {.title = texts[3], .number = sqlite3_column_double(s, 4),
                       .volume = sqlite3_column_double(s, 5)};
        char *folder = offer_folder(&offer), *title = offer_title(&offer);
        StoredChapterNews item = {
            .manga = texts[0], .site = texts[1], .url = texts[2],
            .chapter = folder ? pool_text(&news.texts, folder) : NULL,
            .title = title ? pool_text(&news.texts, title) : NULL,
            .offer = sqlite3_column_int64(s, 6), .told = sqlite3_column_int(s, 7) != 0,
            .asked = sqlite3_column_int(s, 8) != 0};
        free(folder);
        free(title);
        if (!item.chapter || !item.title)
            break;
        news.items[news.count++] = item;
    }
    sqlite3_finalize(s);
    return news;
}

// Is there a chapter on disk that has yet to be read? `is_read` looks one up.
static bool has_unread(sqlite3_stmt *is_read, const char *manga, int64_t id)
{
    char *path = fs_join(st.library, manga);
    FsList folder = {0};
    bool found = false;
    if (path && fs_list(path, &folder)) {
        chapter_keep(&folder);
        for (int i = folder.count - 1; i >= 0 && !found; i--) { // most often it is the last
            sqlite3_bind_int64(is_read, 1, id);
            sqlite3_bind_text(is_read, 2, folder.entries[i].name, -1, SQLITE_STATIC);
            found = sqlite3_step(is_read) != SQLITE_ROW;
            sqlite3_reset(is_read);
        }
        fs_list_free(&folder);
    }
    free(path);
    return found;
}

// The same for chapters that can be read online.
static bool has_unread_online(sqlite3 *db, int64_t id, const Job *job)
{
    FsList names = {0}; // of those that were read
    int capacity = 0;
    sqlite3_stmt *s, *offers;
    if (sqlite3_prepare_v2(db, "SELECT name FROM chapter WHERE read AND manga = ?1", -1, &s, NULL) !=
        SQLITE_OK)
        return false;
    sqlite3_bind_int64(s, 1, id);
    while (sqlite3_step(s) == SQLITE_ROW)
        fs_list_add(&names, &capacity, (const char *)sqlite3_column_text(s, 0), true);
    sqlite3_finalize(s);
    bool found = false;
    if (sqlite3_prepare_v2(db, "SELECT coalesce(offer.number, -1), coalesce(offer.volume, -1),"
                               " offer.title, source.site FROM offer JOIN source ON source.id = offer.source"
                               " JOIN manga ON manga.id = source.manga"
                               " WHERE manga.id = ?1 AND offer.listed"
                               " AND offer.language = coalesce(manga.language, ?2)"
                               " ORDER BY offer.number DESC", // most often it is the last
                           -1, &offers, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(offers, 1, id);
        sqlite3_bind_text(offers, 2, job->chapter, -1, SQLITE_STATIC);
        while (!found && sqlite3_step(offers) == SQLITE_ROW) {
            Offer offer = {.number = sqlite3_column_double(offers, 0),
                           .volume = sqlite3_column_double(offers, 1),
                           .title = (const char *)sqlite3_column_text(offers, 2)};
            const char *site = (const char *)sqlite3_column_text(offers, 3);
            bool read = !offer.title || !site || !job->knows(site);
            for (int i = 0; i < names.count && !read; i++)
                read = offer_is_called(&offer, names.entries[i].name);
            found = !read;
        }
    }
    sqlite3_finalize(offers);
    fs_list_free(&names);
    return found;
}

// The title of the chapter in this row, as the list of chapters would show it.
static const char *title_of_recent(sqlite3_stmt *s, Pool **texts)
{
    const char *name = (const char *)sqlite3_column_text(s, 2);
    const char *title = (const char *)sqlite3_column_text(s, 6); // what the site calls it
    Offer offer = {.title = title, .number = sqlite3_column_double(s, 7),
                   .volume = sqlite3_column_double(s, 8)};
    char *text = title ? offer_title(&offer) : chapter_plain_name(name ? name : "", true);
    const char *kept = text ? pool_text(texts, text) : NULL;
    free(text);
    return kept;
}

static StoredRecents read_recent(sqlite3 *db, const char *library, const Job *job)
{
    StoredRecents recent = {0};
    sqlite3_stmt *is_read;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM chapter WHERE manga = ?1 AND name = ?2 AND read",
                           -1, &is_read, NULL) != SQLITE_OK) {
        complain(db, "database error");
        return recent;
    }
    // With max(), SQLite takes the other columns from the row that has it.
    sqlite3_stmt *s = execute(db,
        "SELECT manga.id, manga.name, chapter.name, chapter.page, chapter.pages,"
        " chapter.read AND chapter.page = 0 AND chapter.place = 0, offer.title,"
        " coalesce(offer.number, -1), coalesce(offer.volume, -1), max(chapter.last_read) AS last"
        " FROM chapter JOIN manga ON manga.id = chapter.manga"
        " JOIN library ON library.id = manga.library LEFT JOIN offer ON offer.id = chapter.origin"
        " WHERE library.path = ?1 AND NOT manga.deleted AND chapter.last_read > 0"
        " GROUP BY manga.id ORDER BY last DESC LIMIT 30", // as many as there is room for
        library, job);
    for (bool more = s != NULL; more; more = sqlite3_step(s) == SQLITE_ROW) {
        const char *manga = (const char *)sqlite3_column_text(s, 1);
        StoredRecent item = {.page = sqlite3_column_int(s, 3), .pages = sqlite3_column_int(s, 4),
                             .over = sqlite3_column_int(s, 5) != 0};
        int64_t id = sqlite3_column_int64(s, 0);
        if (!manga || (item.over && !has_unread(is_read, manga, id) &&
                       !has_unread_online(db, id, job)))
            continue;
        item.manga = pool_text(&recent.texts, manga);
        item.title = title_of_recent(s, &recent.texts);
        if (item.manga && item.title && recent.count < MAX_RECENT)
            recent.items[recent.count++] = item;
    }
    sqlite3_finalize(s);
    sqlite3_finalize(is_read);
    return recent;
}

// Whether there is something more urgent than what the thread is at.
static bool should_hurry(void)
{
    mutex_lock(&st.lock);
    bool hurry = st.quit || st.first;
    mutex_unlock(&st.lock);
    return hurry;
}

// Is every volume or, if chapters are counted across them, every chapter there, from 1 to the
// last? Parts such as 4.1 and 4.2 will do for 4.
static bool has_no_gaps(const FsList *names, const Publication *publication)
{
    bool volumes = publication->last_volume >= 0;
    double last = volumes ? publication->last_volume : publication->last_chapter;
    for (double number = 1; number <= last; number++) {
        bool found = false;
        for (int i = 0; i < names->count && !found; i++) {
            const char *name = names->entries[i].name;
            double here = volumes ? chapter_volume(name) : chapter_number(name);
            found = here >= number && here < number + 1;
        }
        if (!found)
            return false;
    }
    return true;
}

// See StoredPublication.
static bool is_all_here(sqlite3_stmt *offers, const char *manga, int64_t id, const char *language,
                        const Publication *publication)
{
    if (publication->state != PUBLICATION_COMPLETED || publication->last_chapter < 0)
        return false;
    FsList names = {0};
    char *path = fs_join(st.library, manga);
    if (path && fs_list(path, &names))
        chapter_keep(&names);
    free(path);
    for (int i = 0; i < names.count; i++) {
        FsEntry *e = &names.entries[i];
        if (!e->is_dir) // without the end, which every archive has
            *strrchr(e->name, '.') = 0;
    }
    Offer last = {.title = "", .number = publication->last_chapter,
                  .volume = publication->last_volume};
    bool here = false;
    for (int i = names.count - 1; i >= 0 && !here; i--)
        here = offer_is_called(&last, names.entries[i].name);
    here = here && has_no_gaps(&names, publication);
    sqlite3_bind_int64(offers, 1, id);
    sqlite3_bind_text(offers, 2, language, -1, SQLITE_STATIC);
    for (int at = 0; here && sqlite3_step(offers) == SQLITE_ROW;) {
        Offer offer = {.number = sqlite3_column_double(offers, 0),
                       .volume = sqlite3_column_double(offers, 1),
                       .title = (const char *)sqlite3_column_text(offers, 2)};
        here = false;
        // Both are in the same order, so most often it is the next one.
        for (int i = 0; offer.title && i < names.count && !here; i++) {
            here = offer_is_called(&offer, names.entries[at].name);
            at = (at + 1) % names.count;
        }
    }
    sqlite3_reset(offers);
    fs_list_free(&names);
    return here;
}

// Returns false if it had to stop, because there is something else to do first.
static bool read_publications(sqlite3 *db, const char *library, const Job *job,
                              StoredPublications *all)
{
    sqlite3_stmt *offers;
    if (sqlite3_prepare_v2(db, "SELECT DISTINCT coalesce(offer.number, -1),"
                               " coalesce(offer.volume, -1),"
                               " CASE WHEN offer.number IS NULL THEN offer.title ELSE '' END"
                               " FROM offer JOIN source ON source.id = offer.source"
                               " JOIN manga ON manga.id = source.manga"
                               " WHERE manga.id = ?1 AND offer.listed"
                               " AND offer.language = coalesce(manga.language, ?2)"
                               " ORDER BY offer.number IS NULL, offer.volume, offer.number",
                           -1, &offers, NULL) != SQLITE_OK) {
        complain(db, "database error");
        return true;
    }
    // If the sources do not agree, the one that the user prefers is right, or else the first.
    sqlite3_stmt *s = execute(db,
        "SELECT manga.id, manga.name, source.state, coalesce(source.last_chapter, -1),"
        " coalesce(source.last_volume, -1) FROM source JOIN manga ON manga.id = source.manga"
        " JOIN library ON library.id = manga.library"
        " WHERE library.path = ?1 AND NOT manga.deleted AND source.state > 0"
        " ORDER BY manga.name, source.id IS NOT manga.source, source.id", library, job);
    bool hurry = false;
    for (bool more = s != NULL; more && array_grow(&all->items, all->count, sizeof *all->items);
         more = sqlite3_step(s) == SQLITE_ROW) {
        const char *name = (const char *)sqlite3_column_text(s, 1);
        if (!name || (all->count && strcmp(all->items[all->count - 1].manga, name) == 0))
            continue;
        hurry = should_hurry();
        if (hurry)
            break;
        Publication publication = column_publication(s, 2);
        const char *manga = pool_text(&all->texts, name);
        if (!manga)
            break;
        all->items[all->count++] = (StoredPublication){
            manga, publication.state,
            is_all_here(offers, manga, sqlite3_column_int64(s, 0), job->chapter, &publication)};
    }
    sqlite3_finalize(s);
    sqlite3_finalize(offers);
    return !hurry;
}

// Returns false if another window looks after the downloads of this library.
static bool lock_downloads(const char *library, intptr_t *lock)
{
    char *folder = fs_data_dir(), *path = folder ? fs_join(folder, "downloads.lock") : NULL;
    uint32_t number = 2166136261u; // different libraries do not get in each other's way
    for (const char *c = library; *c; c++)
        number = (number ^ (unsigned char)*c) * 16777619u;
    bool ok = !path || fs_lock(path, number >> 2, lock);
    free(path);
    free(folder);
    return ok;
}

static void append(Job *job) // with the lock held
{
    job->next = NULL;
    if (st.last)
        st.last->next = job;
    else
        st.first = job;
    st.last = job;
}

THREAD_FUNCTION(database)
{
    (void)arg;
    // The same library may be given in different ways, for example from another folder.
    char *full = fs_absolute(st.library);
    const char *library = full ? full : st.library;
    sqlite3 *db = open_database();
    if (db)
        follow_library(db, library);
    // A window that was just closed may need a moment to end.
    enum { PAUSE = 20, TRIES = 3000 / PAUSE };
    int tries = 0; // that are left to get at the downloads
    intptr_t lock = -1;

    mutex_lock(&st.lock);
    for (;;) {
        Job *job = st.first;
        if (!job) {
            if (st.quit)
                break;
            if (tries > 0) {
                tries--;
                mutex_unlock(&st.lock);
                StoredDownloads downloads = {0};
                if (lock_downloads(library, &lock)) {
                    tries = 0;
                    downloads = read_downloads(db, library);
                } else {
                    thread_sleep(PAUSE);
                }
                bool any = downloads.count > 0;
                mutex_lock(&st.lock);
                store_free_downloads(&st.downloads);
                st.downloads = downloads;
                mutex_unlock(&st.lock);
                if (any)
                    plat_wake();
                mutex_lock(&st.lock);
                continue;
            }
            condition_wait(&st.work, &st.lock);
            continue;
        }
        st.first = job->next;
        st.last = st.first ? st.last : NULL;
        mutex_unlock(&st.lock);

        StoredManga manga = {0};
        StoredNames names = {0};
        StoredNews news = {0};
        StoredRecents recent = {0};
        StoredPublications publications = {0};
        bool later = false;
        if (db && job->kind == LOAD)
            manga = read_manga(db, library, job);
        else if (db && job->kind == LOAD_NAMES)
            names = read_names(db, library, job);
        else if (db && job->kind == LOAD_NEWS)
            news = read_news(db, library, job);
        else if (db && job->kind == LOAD_RECENT)
            recent = read_recent(db, library, job);
        else if (db && job->kind == LOAD_PUBLICATIONS)
            later = !read_publications(db, library, job, &publications);
        else if (db && job->kind == LOAD_DOWNLOADS)
            tries = TRIES; // once there is nothing else to do
        else if (db)
            write_job(db, library, job);

        mutex_lock(&st.lock);
        if (job->kind == LOAD && job->question == st.question) {
            st.answer = manga;
            st.answered = true;
            mutex_unlock(&st.lock);
            plat_wake();
            mutex_lock(&st.lock);
        } else if (job->kind == LOAD_NAMES &&
                   job->question == st.names[job->names].question) {
            st.names[job->names].names = names;
            st.names[job->names].answered = true;
            mutex_unlock(&st.lock);
            plat_wake();
            mutex_lock(&st.lock);
        } else if (job->kind == LOAD_NEWS && job->question == st.news.question) {
            st.news.news = news;
            st.news.answered = true;
            mutex_unlock(&st.lock);
            plat_wake();
            mutex_lock(&st.lock);
        } else if (job->kind == LOAD_RECENT && job->question == st.recent.question) {
            st.recent.recent = recent;
            st.recent.loading = false;
            st.recent.answered = true;
            mutex_unlock(&st.lock);
            plat_wake();
            mutex_lock(&st.lock);
        } else if (job->kind == LOAD_PUBLICATIONS && !later &&
                   job->question == st.publications.question) {
            st.publications.publications = publications;
            st.publications.answered = true;
            mutex_unlock(&st.lock);
            plat_wake();
            mutex_lock(&st.lock);
        } else {
            store_free(&manga);
            store_free_names(&names);
            store_free_news(&news);
            store_free_recent(&recent);
            store_free_publications(&publications);
        }
        if (later && !st.quit && job->question == st.publications.question) {
            append(job); // starts over, once the rest is done
            continue;
        }
        free_job(job);
    }
    mutex_unlock(&st.lock);
    sqlite3_close(db);
    fs_unlock(lock);
    free(full);
    return 0;
}

// ---------------------------------------------------------------- Main thread

void store_pretend(void)
{
    st.pretend = true;
}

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

static void discard_names(NameKind kind) // with the lock held
{
    store_free_names(&st.names[kind].names);
    st.names[kind].answered = false;
}

static void discard_news(void) // with the lock held
{
    store_free_news(&st.news.news);
    st.news.answered = false;
}

static void discard_recent(void) // with the lock held
{
    store_free_recent(&st.recent.recent);
    st.recent.loading = st.recent.answered = false;
}

static void discard_publications(void) // with the lock held
{
    store_free_publications(&st.publications.publications);
    st.publications.answered = false;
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
    for (int i = 0; i < NAME_KINDS; i++)
        discard_names((NameKind)i);
    discard_news();
    discard_recent();
    discard_publications();
    store_free_downloads(&st.downloads);
    free(st.library);
    st.library = NULL;
}

static void add_job(Job *job)
{
    if (!job)
        return;
    mutex_lock(&st.lock);
    append(job);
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
    free(manga->titles);
    pool_free(manga->texts);
    *manga = (StoredManga){0};
}

// Where this chapter is or, if it is not there, would have to be.
static int chapter_place(const StoredManga *manga, const char *name, bool *found)
{
    int low = 0, high = manga->chapter_count;
    while (low < high) {
        int middle = (low + high) / 2;
        if (strcmp(name, manga->chapters[middle].name) <= 0)
            high = middle;
        else
            low = middle + 1;
    }
    *found = low < manga->chapter_count && strcmp(name, manga->chapters[low].name) == 0;
    return low;
}

const StoredChapter *store_find_chapter(const StoredManga *manga, const char *name)
{
    bool found;
    int place = chapter_place(manga, name, &found);
    return found ? &manga->chapters[place] : NULL;
}

StoredChapter *store_chapter(StoredManga *manga, const char *name)
{
    bool found;
    int place = chapter_place(manga, name, &found);
    if (found)
        return &manga->chapters[place];
    const char *copy = pool_text(&manga->texts, name);
    if (!copy || !array_grow(&manga->chapters, manga->chapter_count, sizeof *manga->chapters))
        return NULL;
    StoredChapter *chapter = &manga->chapters[place];
    memmove(chapter + 1, chapter, (size_t)(manga->chapter_count++ - place) * sizeof *chapter);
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

void store_save(const char *manga, const char *chapter, Progress progress, int pages,
                int64_t session)
{
    Job *job = new_job(SAVE, manga, chapter);
    if (!job)
        return;
    job->progress = progress;
    job->pages = pages;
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

void store_set_title(const char *manga, const char *title)
{
    add_choice(SET_TITLE, manga, title, 0);
}

void store_set_publication(const char *manga, const char *url, Publication publication)
{
    Job *job = new_job(SET_PUBLICATION, manga, url);
    if (job)
        job->publication = publication;
    add_job(job);
}

void store_remove_source(const char *manga, int64_t source)
{
    add_choice(REMOVE_SOURCE, manga, "", source);
}

void store_choose(const char *manga, const char *chapter, int64_t offer)
{
    add_choice(CHOOSE, manga, chapter, offer);
}

void store_downloaded(const char *manga, const char *chapter, int64_t offer)
{
    add_choice(DOWNLOADED, manga, chapter, offer);
}

void store_removed(const char *manga)
{
    add_choice(REMOVED, manga, "", 0);
}

void store_add_download(const char *manga, const char *chapter, int64_t offer)
{
    add_choice(ADD_DOWNLOAD, manga, chapter, offer);
}

void store_remove_download(const char *manga, const char *chapter)
{
    add_choice(REMOVE_DOWNLOAD, manga, chapter ? chapter : "", 0);
}

void store_load_downloads(void)
{
    add_choice(LOAD_DOWNLOADS, "", "", 0);
}

bool store_take_downloads(StoredDownloads *downloads)
{
    mutex_lock(&st.lock);
    *downloads = st.downloads;
    st.downloads = (StoredDownloads){0};
    mutex_unlock(&st.lock);
    return downloads->count > 0;
}

void store_free_downloads(StoredDownloads *downloads)
{
    free(downloads->items);
    pool_free(downloads->texts);
    *downloads = (StoredDownloads){0};
}

void store_load_names(NameKind kind)
{
    Job *job = new_job(LOAD_NAMES, "", "");
    mutex_lock(&st.lock);
    discard_names(kind);
    st.names[kind].question++;
    if (job) {
        job->names = kind;
        job->question = st.names[kind].question;
    }
    mutex_unlock(&st.lock);
    add_job(job);
    if (!job || !st.running) { // nobody else will answer
        mutex_lock(&st.lock);
        st.names[kind].answered = true;
        mutex_unlock(&st.lock);
    }
}

bool store_take_names(NameKind kind, StoredNames *names)
{
    mutex_lock(&st.lock);
    bool answered = st.names[kind].answered;
    if (answered) {
        *names = st.names[kind].names;
        st.names[kind].names = (StoredNames){0};
        st.names[kind].answered = false;
    }
    mutex_unlock(&st.lock);
    return answered;
}

void store_free_names(StoredNames *names)
{
    free(names->titles);
    free(names->links);
    pool_free(names->texts);
    *names = (StoredNames){0};
}

void store_load_news(void)
{
    Job *job = new_job(LOAD_NEWS, "", "");
    mutex_lock(&st.lock);
    discard_news();
    st.news.question++;
    if (job)
        job->question = st.news.question;
    mutex_unlock(&st.lock);
    add_job(job);
    if (!job || !st.running) { // nobody else will answer
        mutex_lock(&st.lock);
        st.news.answered = true;
        mutex_unlock(&st.lock);
    }
}

bool store_take_news(StoredNews *news)
{
    mutex_lock(&st.lock);
    bool answered = st.news.answered;
    if (answered) {
        *news = st.news.news;
        st.news.news = (StoredNews){0};
        st.news.answered = false;
    }
    mutex_unlock(&st.lock);
    return answered;
}

void store_free_news(StoredNews *news)
{
    free(news->items);
    pool_free(news->texts);
    *news = (StoredNews){0};
}

void store_told_news(const char *manga, int64_t offer)
{
    add_choice(TOLD_NEWS, manga, "", offer);
}

void store_forget_news(const char *manga, int64_t offer)
{
    add_choice(FORGET_NEWS, manga, "", offer);
}

void store_load_recent(const char *language, bool (*knows)(const char *site))
{
    Job *job = new_job(LOAD_RECENT, "", language);
    if (job)
        job->knows = knows;
    mutex_lock(&st.lock);
    discard_recent();
    st.recent.question++;
    st.recent.loading = true;
    if (job)
        job->question = st.recent.question;
    mutex_unlock(&st.lock);
    add_job(job);
    if (!job || !st.running) { // nobody else will answer
        mutex_lock(&st.lock);
        st.recent.loading = false;
        st.recent.answered = true;
        mutex_unlock(&st.lock);
    }
}

bool store_is_loading_recent(void)
{
    mutex_lock(&st.lock);
    bool loading = st.recent.loading;
    mutex_unlock(&st.lock);
    return loading;
}

bool store_take_recent(StoredRecents *recent)
{
    mutex_lock(&st.lock);
    bool answered = st.recent.answered;
    if (answered) {
        *recent = st.recent.recent;
        st.recent.recent = (StoredRecents){0};
        st.recent.answered = false;
    }
    mutex_unlock(&st.lock);
    return answered;
}

void store_free_recent(StoredRecents *recent)
{
    pool_free(recent->texts);
    *recent = (StoredRecents){0};
}

void store_load_publications(const char *language)
{
    Job *job = new_job(LOAD_PUBLICATIONS, "", language);
    mutex_lock(&st.lock);
    discard_publications();
    st.publications.question++;
    if (job)
        job->question = st.publications.question;
    mutex_unlock(&st.lock);
    add_job(job);
    if (!job || !st.running) { // nobody else will answer
        mutex_lock(&st.lock);
        st.publications.answered = true;
        mutex_unlock(&st.lock);
    }
}

bool store_take_publications(StoredPublications *publications)
{
    mutex_lock(&st.lock);
    bool answered = st.publications.answered;
    if (answered) {
        *publications = st.publications.publications;
        st.publications.publications = (StoredPublications){0};
        st.publications.answered = false;
    }
    mutex_unlock(&st.lock);
    return answered;
}

void store_free_publications(StoredPublications *publications)
{
    free(publications->items);
    pool_free(publications->texts);
    *publications = (StoredPublications){0};
}

// Copies all of it, because the thread gets to it later.
static bool copy_site(Job *job, const SiteManga *from)
{
    SiteManga *to = job->found = calloc(1, sizeof *to);
    if (!to)
        return false;
    const char **tags = calloc((size_t)from->tag_count + 1, sizeof *tags);
    SiteChapter *chapters = calloc((size_t)from->chapter_count + 1, sizeof *chapters);
    SiteTitle *titles = calloc((size_t)from->title_count + 1, sizeof *titles);
    *to = (SiteManga){pool_text(&job->texts, from->site), pool_text(&job->texts, from->url), tags,
                      from->tag_count, chapters, from->chapter_count, titles, from->title_count,
                      from->mark ? pool_text(&job->texts, from->mark) : NULL,
                      from->publication};
    bool ok = to->site && to->url && tags && chapters && titles && (to->mark || !from->mark);
    for (int i = 0; ok && i < from->title_count; i++) {
        titles[i] = (SiteTitle){pool_text(&job->texts, from->titles[i].name),
                                pool_text(&job->texts, from->titles[i].language)};
        ok = titles[i].name && titles[i].language;
    }
    for (int i = 0; ok && i < from->tag_count; i++)
        ok = (tags[i] = pool_text(&job->texts, from->tags[i])) != NULL;
    for (int i = 0; ok && i < from->chapter_count; i++) {
        const SiteChapter *c = &from->chapters[i];
        chapters[i] = (SiteChapter){pool_text(&job->texts, c->url), pool_text(&job->texts, c->title),
                                    pool_text(&job->texts, c->team), pool_text(&job->texts, c->language),
                                    c->number, c->volume};
        ok = chapters[i].url && chapters[i].title && chapters[i].team && chapters[i].language;
    }
    return ok;
}

static void add_sync(const char *manga, const SiteManga *found, bool only_known, bool news,
                     const char *language)
{
    Job *job = new_job(SYNC, manga, language);
    if (job) {
        job->only_known = only_known;
        job->news = news;
    }
    if (job && !copy_site(job, found)) {
        free_job(job);
        job = NULL;
    }
    add_job(job);
}

void store_sync(const char *manga, const SiteManga *found, bool only_known)
{
    add_sync(manga, found, only_known, false, "");
}

void store_sync_news(const char *manga, const SiteManga *found, const char *language)
{
    add_sync(manga, found, true, true, language);
}

int64_t store_now(void)
{
    struct timespec now;
    timespec_get(&now, TIME_UTC);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
