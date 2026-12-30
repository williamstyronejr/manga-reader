// MangaDex, through its public API: https://api.mangadex.org/docs/
// Its rules: name MangaDex and the translating teams, ask no more than 5 times per
// second, and tell how loading from its volunteers' servers went.
#include "extractor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NAME "MangaDex"
#define API "https://api.mangadex.org"

enum { ID = 36, PAGE = 500, MAX_OFFSET = 10000 };

static Pace api_pace = PACE(250);
static Pace server_pace = PACE(1600); // /at-home/server allows 40 per minute

// Copies the id that the text starts with. It becomes part of addresses, so nothing
// else will do.
static bool read_id(const char *text, char id[ID + 1])
{
    for (int i = 0; i < ID; i++) {
        char c = text[i];
        bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (dash ? c != '-' : !hex)
            return false;
        id[i] = c >= 'A' && c <= 'F' ? (char)(c + 32) : c;
    }
    id[ID] = 0;
    char next = text[ID];
    return next == 0 || next == '/' || next == '?' || next == '#';
}

static bool read_link(const char *link, const char *const *kinds, char id[ID + 1])
{
    static const char *const starts[] = {"https://", "http://", "www.", "mangadex.org/"};
    for (int i = 0; i < 4; i++) {
        size_t length = strlen(starts[i]);
        if (strncmp(link, starts[i], length) == 0)
            link += length;
        else if (i == 3)
            return false;
    }
    for (; *kinds; kinds++)
        if (strncmp(link, *kinds, strlen(*kinds)) == 0)
            return read_id(link + strlen(*kinds), id);
    return false;
}

static const char *const manga_links[] = {"title/", "manga/", NULL};
static const char *const chapter_links[] = {"chapter/", NULL};

static bool matches(const char *link)
{
    char id[ID + 1];
    return read_link(link, manga_links, id);
}

static const char *translate_language(const char *code)
{
    static const char *const codes[][2] = {
        {"es-la", "es-419"}, {"zh-hk", "zh-hant"}, {"tl", "fil"}};
    for (size_t i = 0; i < sizeof codes / sizeof *codes; i++)
        if (strcmp(code, codes[i][0]) == 0)
            return codes[i][1];
    return code;
}

// Out of texts in several languages: the one the user wants, English, or any.
static const char *pick(const Json *texts, const char *language)
{
    const char *english = json_text(json_get(texts, "en"));
    for (const Json *t = texts ? texts->first : NULL; t; t = t->next)
        if (t->name && strcmp(translate_language(t->name), language) == 0)
            return json_text(t);
    return english[0] ? english : json_text(texts ? texts->first : NULL);
}

static const Json *related(const Json *item, const char *type, const Json *after)
{
    const Json *r = after ? after->next : NULL;
    if (!after) {
        const Json *all = json_get(item, "relationships");
        r = all ? all->first : NULL;
    }
    while (r && strcmp(json_text(json_get(r, "type")), type) != 0)
        r = r->next;
    return r;
}

// "12.5" becomes 12.5, everything that is not just a number -1.
static double read_number(const Json *json)
{
    const char *text = json_text(json);
    char *end;
    if (text[0] < '0' || text[0] > '9')
        return -1;
    double number = strtod(text, &end);
    return *end ? -1 : number;
}

static bool add_chapter(FoundManga *found, const Json *item, bool restarts)
{
    const Json *a = json_get(item, "attributes");
    char id[ID + 1];
    // Some chapters are only links to other sites, or have been taken down.
    if (json_text(json_get(a, "externalUrl"))[0] || json_number(json_get(a, "pages")) < 1 ||
        json_true(json_get(a, "isUnavailable")) || !read_id(json_text(json_get(item, "id")), id))
        return true;
    Pool **texts = &found->texts;
    const char *team = "";
    for (const Json *g = NULL; team && (g = related(item, "scanlation_group", g));) {
        const char *name = json_text(json_get(json_get(g, "attributes"), "name"));
        team = team[0] ? pool_print(texts, "%s & %s", team, name) : pool_text(texts, name);
    }
    const char *title = json_text(json_get(a, "title"));
    const char *chapter = json_text(json_get(a, "chapter"));
    double number = read_number(json_get(a, "chapter"));
    SiteChapter c = {
        .url = pool_print(texts, "https://mangadex.org/chapter/%s", id),
        .title = number < 0 && chapter[0] // such as "10a"
                     ? pool_print(texts, title[0] ? "Chapter %s: %s" : "Chapter %s%s", chapter, title)
                     : pool_text(texts, title),
        .team = team,
        .language = pool_text(texts, translate_language(
                                         json_text(json_get(a, "translatedLanguage")))),
        .number = number,
        .volume = restarts ? read_number(json_get(a, "volume")) : -1,
    };
    SiteManga *manga = &found->manga;
    if (!c.url || !c.title || !c.team || !c.language ||
        !array_grow(&manga->chapters, manga->chapter_count, sizeof *manga->chapters))
        return false;
    ((SiteChapter *)manga->chapters)[manga->chapter_count++] = c;
    return true;
}

static const char *find_chapters(Session *session, const char *id, bool restarts,
                                 FoundManga *found)
{
    int total = 1;
    for (int offset = 0; offset < total && offset < MAX_OFFSET; offset += PAGE) {
        char url[400];
        snprintf(url, sizeof url,
                 API "/manga/%s/feed?limit=%d&offset=%d&includes%%5B%%5D=scanlation_group"
                     "&order%%5Bvolume%%5D=asc&order%%5Bchapter%%5D=asc&order%%5BcreatedAt%%5D=asc",
                 id, PAGE, offset);
        JsonAnswer answer;
        const char *error = session_json(session, &api_pace, url, &answer);
        if (error)
            return error;
        const Json *data = json_get(answer.doc.root, "data");
        total = (int)json_number(json_get(answer.doc.root, "total"));
        bool ok = true;
        for (const Json *item = data ? data->first : NULL; ok && item; item = item->next)
            ok = add_chapter(found, item, restarts);
        json_answer_free(&answer);
        if (!data)
            return "The site gave an answer that makes no sense";
        if (!ok)
            return out_of_memory;
    }
    return NULL;
}

static const char *read_manga(const Json *data, const char *id, const char *language,
                              FoundManga *found)
{
    const Json *a = json_get(data, "attributes");
    const char *title = pick(json_get(a, "title"), language);
    if (!title[0])
        return "The site gave an answer that makes no sense";
    Pool **texts = &found->texts;
    found->title = pool_text(texts, title);
    found->manga.site = NAME;
    found->manga.url = pool_print(texts, "https://mangadex.org/title/%s", id);
    const Json *tags = json_get(a, "tags");
    for (const Json *t = tags ? tags->first : NULL; t; t = t->next) {
        const char *name = pick(json_get(json_get(t, "attributes"), "name"), "en");
        if (!name[0])
            continue;
        SiteManga *manga = &found->manga;
        name = pool_text(texts, name);
        if (!name || !array_grow(&manga->tags, manga->tag_count, sizeof *manga->tags))
            return out_of_memory;
        ((const char **)manga->tags)[manga->tag_count++] = name;
    }
    const char *cover = json_text(
        json_get(json_get(related(data, "cover_art", NULL), "attributes"), "fileName"));
    if (cover[0] && !strpbrk(cover, "/\\?#%"))
        found->cover = pool_print(texts, "https://uploads.mangadex.org/covers/%s/%s.512.jpg", id,
                                  cover);
    return found->title && found->manga.url ? NULL : out_of_memory;
}

static const char *find_manga(Session *session, const char *link, const char *language,
                              FoundManga *found)
{
    char id[ID + 1], url[200];
    if (!read_link(link, manga_links, id))
        return "This is not a link to a manga";
    snprintf(url, sizeof url, API "/manga/%s?includes%%5B%%5D=cover_art", id);
    JsonAnswer answer;
    const char *error = session_json(session, &api_pace, url, &answer);
    if (error)
        return error;
    const Json *data = json_get(answer.doc.root, "data");
    error = read_manga(data, id, language, found);
    // In some manga every volume starts with chapter 1 again.
    bool restarts = json_true(
        json_get(json_get(data, "attributes"), "chapterNumbersResetOnNewVolume"));
    json_answer_free(&answer);
    return error ? error : find_chapters(session, id, restarts, found);
}

static const char *find_pages(Session *session, const char *chapter, FoundPages *found)
{
    char id[ID + 1], url[100];
    if (!read_link(chapter, chapter_links, id))
        return "This is not a link to a chapter";
    snprintf(url, sizeof url, API "/at-home/server/%s", id);
    session_pace(session, &server_pace);
    JsonAnswer answer;
    const char *error = session_json(session, &api_pace, url, &answer);
    if (error)
        return error;
    const char *base = json_text(json_get(answer.doc.root, "baseUrl"));
    const Json *c = json_get(answer.doc.root, "chapter"), *files = json_get(c, "data");
    const char *hash = json_text(json_get(c, "hash"));
    for (const Json *f = files ? files->first : NULL; f && !error; f = f->next) {
        if (!array_grow(&found->urls, found->count, sizeof *found->urls) ||
            !(found->urls[found->count] = pool_print(&found->texts, "%s/data/%s/%s", base, hash,
                                                     json_text(f))))
            error = out_of_memory;
        else
            found->count++;
    }
    if (!error && (!base[0] || !hash[0] || !found->count))
        error = "The site has no pages for this chapter";
    json_answer_free(&answer);
    return error;
}

// Volunteers lend their servers; this is how MangaDex notices those that fail.
static bool report(Session *session, const PageReport *page)
{
    char text[1200];
    if (strstr(page->url, "mangadex.org") || strpbrk(page->url, "\"\\"))
        return true; // not a volunteer
    int length = snprintf(text, sizeof text,
                          "{\"url\":\"%s\",\"success\":%s,\"cached\":%s,\"bytes\":%zu,"
                          "\"duration\":%d}",
                          page->url, page->ok ? "true" : "false",
                          page->cached ? "true" : "false", page->size, page->milliseconds);
    if (length < 0 || length >= (int)sizeof text)
        return true;
    HttpAnswer thanks = http_fetch(session->http, "https://api.mangadex.network/report", text,
                                   64 * 1024, session->stop, session->context);
    free(thanks.data);
    return thanks.status >= 200 && thanks.status < 300;
}

const Extractor mangadex = {
    .name = NAME,
    .host = "mangadex.org",
    .matches = matches,
    .find_manga = find_manga,
    .find_pages = find_pages,
    .report = report,
};
