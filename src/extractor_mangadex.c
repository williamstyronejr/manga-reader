// MangaDex, through its public API: https://api.mangadex.org/docs/
// Its rules: name MangaDex and the translating teams, ask no more than 5 times per
// second, and tell how loading from its volunteers' servers went.
#include "extractor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NAME "MangaDex"
#define API "https://api.mangadex.org"

enum { ID = 36, PAGE = 500, FOUND = 20, MAX_OFFSET = 10000, MAX_TITLES = 100 };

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

// Out of texts in several languages: the one the user wants, or English, or "".
static const char *pick_readable(const Json *texts, const char *language)
{
    for (const Json *t = texts ? texts->first : NULL; t; t = t->next)
        if (t->name && strcmp(translate_language(t->name), language) == 0)
            return json_text(t);
    return json_text(json_get(texts, "en"));
}

// The same, but rather in any language than none.
static const char *pick(const Json *texts, const char *language)
{
    const char *text = pick_readable(texts, language);
    return text[0] ? text : json_text(texts ? texts->first : NULL);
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

// There are two sizes besides the original: 256 and 512 pixels wide.
static const char *cover_url(Pool **texts, const Json *manga, const char *id, int size)
{
    const char *name = json_text(
        json_get(json_get(related(manga, "cover_art", NULL), "attributes"), "fileName"));
    if (!name[0] || strpbrk(name, "/\\?#%"))
        return NULL;
    return pool_print(texts, "https://uploads.mangadex.org/covers/%s/%s.%d.jpg", id, name, size);
}

// Adds one title, unless it is there already.
static bool add_title(Pool **texts, SiteTitle **titles, int *count, const Json *title)
{
    const char *name = json_text(title);
    if (!title || !title->name || !name[0] || *count == MAX_TITLES)
        return true;
    for (int i = 0; i < *count; i++)
        if (strcmp((*titles)[i].name, name) == 0)
            return true;
    SiteTitle added = {pool_text(texts, name), pool_text(texts, translate_language(title->name))};
    if (!added.name || !added.language || !array_grow(titles, *count, sizeof **titles))
        return false;
    (*titles)[(*count)++] = added;
    return true;
}

// Everything that this manga is called, starting with `main`.
static bool read_titles(Pool **texts, SiteTitle **titles, int *count, const Json *attributes,
                        const char *main)
{
    const Json *own = json_get(attributes, "title"), *all = json_get(attributes, "altTitles");
    bool ok = true;
    for (int others = 0; others < 2; others++)
        for (const Json *t = own ? own->first : NULL; ok && t; t = t->next)
            ok = (strcmp(json_text(t), main) != 0) != others ||
                 add_title(texts, titles, count, t);
    for (const Json *item = all ? all->first : NULL; ok && item; item = item->next)
        for (const Json *t = item->first; ok && t; t = t->next)
            ok = add_title(texts, titles, count, t);
    return ok;
}

// With line breaks in between, or NULL.
static const char *join_titles(Pool **texts, const SiteTitle *titles, int count)
{
    size_t size = 1, used = 0;
    for (int i = 0; i < count; i++)
        size += strlen(titles[i].name) + 1;
    char *all = malloc(size);
    if (!all)
        return NULL;
    all[0] = 0;
    for (int i = 0; i < count; i++)
        used += (size_t)snprintf(all + used, size - used, i ? "\n%s" : "%s", titles[i].name);
    const char *joined = pool_text(texts, all);
    free(all);
    return joined;
}

// When chapters are counted for every volume, the last one needs both numbers.
static Publication read_publication(const Json *attributes)
{
    static const struct {
        const char *name;
        PublicationState state;
    } states[] = {{"ongoing", PUBLICATION_ONGOING},
                  {"completed", PUBLICATION_COMPLETED},
                  {"hiatus", PUBLICATION_ON_HIATUS},
                  {"cancelled", PUBLICATION_CANCELLED}};
    Publication found = {PUBLICATION_UNKNOWN, read_number(json_get(attributes, "lastChapter")), -1};
    for (size_t i = 0; i < sizeof states / sizeof *states; i++)
        if (strcmp(json_text(json_get(attributes, "status")), states[i].name) == 0)
            found.state = states[i].state;
    if (json_true(json_get(attributes, "chapterNumbersResetOnNewVolume"))) {
        found.last_volume = read_number(json_get(attributes, "lastVolume"));
        if (found.last_volume < 0)
            found.last_chapter = -1;
    }
    return found;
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
    if (!read_titles(texts, (SiteTitle **)&found->manga.titles, &found->manga.title_count, a,
                     title))
        return out_of_memory;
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
    found->cover = cover_url(texts, data, id, 512);
    found->manga.publication = read_publication(a);
    found->manga.mark = pool_text(texts, json_text(json_get(a, "latestUploadedChapter")));
    return found->title && found->manga.url && found->manga.mark ? NULL : out_of_memory;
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

// One request for all of them. The last chapter is in any language, so many that differ turn
// out to have nothing new for the user.
static const char *find_marks(Session *session, const char *const *links, int count,
                              SiteMark *marks, Pool **texts)
{
    enum { ROOM = 200 + MAX_MARKS * (ID + 16) };
    char ids[MAX_MARKS][ID + 1], url[ROOM];
    // Without the ratings, the site leaves some out.
    int used = snprintf(url, sizeof url,
                        API "/manga?limit=%d&contentRating%%5B%%5D=safe"
                            "&contentRating%%5B%%5D=suggestive&contentRating%%5B%%5D=erotica"
                            "&contentRating%%5B%%5D=pornographic", MAX_MARKS);
    bool any = false;
    for (int i = 0; i < count && i < MAX_MARKS; i++) {
        if (!read_link(links[i], manga_links, ids[i])) {
            ids[i][0] = 0;
            continue;
        }
        used += snprintf(url + used, sizeof url - (size_t)used, "&ids%%5B%%5D=%s", ids[i]);
        any = true;
    }
    if (!any)
        return NULL; // without ids it would be about all manga there are
    JsonAnswer answer;
    const char *error = session_json(session, &api_pace, url, &answer);
    if (error)
        return error;
    const Json *data = json_get(answer.doc.root, "data");
    if (!data)
        error = "The site gave an answer that makes no sense";
    for (const Json *item = data ? data->first : NULL; !error && item; item = item->next) {
        char id[ID + 1];
        if (!read_id(json_text(json_get(item, "id")), id))
            continue;
        const Json *a = json_get(item, "attributes");
        SiteMark mark = {pool_text(texts, json_text(json_get(a, "latestUploadedChapter"))),
                         read_publication(a)};
        if (!mark.mark)
            error = out_of_memory;
        for (int i = 0; i < count && i < MAX_MARKS; i++)
            if (strcmp(ids[i], id) == 0)
                marks[i] = mark;
    }
    json_answer_free(&answer);
    return error;
}

// A title to show next to the main one, where that is not what the user has typed or
// not in their language.
static const char *other_title(const Json *attributes, const char *title, const char *words,
                               const char *language)
{
    bool typed = contains_words(title, words), readable = false;
    const Json *titles = json_get(attributes, "title"), *all = json_get(attributes, "altTitles");
    for (const Json *t = titles ? titles->first : NULL; t; t = t->next)
        readable = readable || (t->name && strcmp(translate_language(t->name), language) == 0);
    const char *best = "";
    for (const Json *item = all ? all->first : NULL; item; item = item->next) {
        const Json *t = item->first;
        const char *other = json_text(t);
        if (!t || !t->name || !other[0] || strcmp(other, title) == 0)
            continue;
        if (!typed && contains_words(other, words))
            return other;
        if (!readable && !best[0] && strcmp(translate_language(t->name), language) == 0)
            best = other;
    }
    return best;
}

static bool add_entry(FoundList *found, const Json *item, const char *words, const char *language)
{
    const Json *a = json_get(item, "attributes");
    const char *title = pick(json_get(a, "title"), language);
    char id[ID + 1];
    if (!title[0] || !read_id(json_text(json_get(item, "id")), id))
        return true;
    Pool **texts = &found->texts;
    const char *authors = "";
    for (const Json *r = NULL; authors && (r = related(item, "author", r));) {
        const char *name = json_text(json_get(json_get(r, "attributes"), "name"));
        // Many have the name in Japanese after it, in brackets.
        const char *bracket = strstr(name, " (");
        int length = bracket && (unsigned char)bracket[2] >= 0xE0 ? (int)(bracket - name)
                                                                  : (int)strlen(name);
        if (length)
            authors = pool_print(texts, "%s%s%.*s", authors, authors[0] ? ", " : "", length, name);
    }
    char *about = NULL;
    const char *text = pick_readable(json_get(a, "description"), language);
    if (text[0] && (about = malloc(strlen(text) + 4))) {
        strcpy(about, text);
        make_paragraph(about, 1200);
    }
    SiteTitle *titles = NULL;
    int title_count = 0;
    bool complete = read_titles(texts, &titles, &title_count, a, title);
    FoundEntry entry = {
        .title = pool_text(texts, title),
        .titles = complete ? join_titles(texts, titles, title_count) : NULL,
        .other_title = pool_text(texts, other_title(a, title, words, language)),
        .url = pool_print(texts, "https://mangadex.org/title/%s", id),
        .cover = cover_url(texts, item, id, 256),
        .authors = authors,
        .status = publication_name(read_publication(a).state),
        .about = pool_text(texts, about ? about : ""),
        .year = (int)json_number(json_get(a, "year")),
    };
    free(about);
    free(titles);
    const Json *languages = json_get(a, "availableTranslatedLanguages");
    for (const Json *l = languages ? languages->first : NULL; l; l = l->next)
        entry.in_language = entry.in_language ||
                            strcmp(translate_language(json_text(l)), language) == 0;
    if (!entry.title || !entry.titles || !entry.other_title || !entry.url || !authors ||
        !entry.about ||
        !array_grow(&found->entries, found->count, sizeof *found->entries))
        return false;
    found->entries[found->count++] = entry;
    return true;
}

static const char *search(Session *session, const SearchQuery *query, FoundList *found)
{
    // There also is "pornographic", but the site has no lists of chapters for that.
    const char *encoded = encode_words(&found->texts, query->words);
    int skip = query->skip;
    const char *url = !encoded ? NULL
                               : pool_print(&found->texts,
                                            API "/manga?limit=%d&offset=%d&title=%s"
                                                "&includes%%5B%%5D=cover_art"
                                                "&includes%%5B%%5D=author"
                                                "&order%%5Brelevance%%5D=desc"
                                                "&contentRating%%5B%%5D=safe"
                                                "&contentRating%%5B%%5D=suggestive%s",
                                            FOUND, skip, encoded,
                                            query->erotica ? "&contentRating%5B%5D=erotica" : "");
    if (!url)
        return out_of_memory;
    JsonAnswer answer;
    const char *error = session_json(session, &api_pace, url, &answer);
    if (error)
        return error;
    const Json *data = json_get(answer.doc.root, "data");
    double total = json_number(json_get(answer.doc.root, "total"));
    found->more = skip + FOUND < total && skip + 2 * FOUND <= MAX_OFFSET;
    if (!data)
        error = "The site gave an answer that makes no sense";
    for (const Json *item = data ? data->first : NULL; !error && item; item = item->next)
        if (!add_entry(found, item, query->words, query->language))
            error = out_of_memory;
    json_answer_free(&answer);
    return error;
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
    .search = search,
    .find_marks = find_marks,
    .report = report,
};
