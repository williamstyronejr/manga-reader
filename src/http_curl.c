// Linux and macOS: libcurl, which comes with the OS. Loaded when it is first
// needed, because it brings many other libraries that would slow down startup.
#include "http.h"
#include "thread.h"

#include <curl/curl.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define FUNCTIONS(X)                                                                      \
    X(curl_global_init)                                                                   \
    X(curl_easy_init)                                                                     \
    X(curl_easy_cleanup)                                                                  \
    X(curl_easy_reset)                                                                    \
    X(curl_easy_perform)                                                                  \
    X(curl_slist_append)                                                                  \
    X(curl_slist_free_all)
// curl.h turns these two into macros.
static CURLcode (*set)(CURL *, CURLoption, ...);
static CURLcode (*get)(CURL *, CURLINFO, ...);
#define DECLARE(name) static __typeof__(&name) p_##name;
FUNCTIONS(DECLARE)

struct Http {
    CURL *curl;
};

typedef struct {
    HttpAnswer answer;
    size_t capacity, limit;
    bool (*stop)(void *context);
    void *context;
} Request;

static bool load(void)
{
    static Mutex lock = MUTEX_INIT;
    static bool tried, loaded;
    mutex_lock(&lock);
    if (!tried) {
        tried = true;
#ifdef __APPLE__
        void *lib = dlopen("/usr/lib/libcurl.4.dylib", RTLD_LAZY | RTLD_LOCAL);
#else
        void *lib = dlopen("libcurl.so.4", RTLD_LAZY | RTLD_LOCAL);
        if (!lib) // Debian also has this one
            lib = dlopen("libcurl-gnutls.so.4", RTLD_LAZY | RTLD_LOCAL);
#endif
        loaded = lib != NULL;
#define LOAD(name)                                                                        \
    *(void **)&p_##name = lib ? dlsym(lib, #name) : NULL;                                 \
    loaded = loaded && p_##name;
        FUNCTIONS(LOAD)
        *(void **)&set = lib ? dlsym(lib, "curl_easy_setopt") : NULL;
        *(void **)&get = lib ? dlsym(lib, "curl_easy_getinfo") : NULL;
        loaded = loaded && set && get && p_curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
        if (!loaded)
            fprintf(stderr, "manga-reader: cannot use libcurl, so nothing can be downloaded\n");
    }
    mutex_unlock(&lock);
    return loaded;
}

Http *http_open(void)
{
    Http *http = load() ? calloc(1, sizeof *http) : NULL;
    if (http && !(http->curl = p_curl_easy_init())) {
        free(http);
        http = NULL;
    }
    return http;
}

void http_close(Http *http)
{
    if (!http)
        return;
    p_curl_easy_cleanup(http->curl);
    free(http);
}

static size_t on_data(char *data, size_t one, size_t count, void *context)
{
    Request *r = context;
    size_t size = one * count, needed = r->answer.size + size + 1;
    if (size > r->limit - r->answer.size)
        return 0; // too large; this ends the transfer
    if (needed > r->capacity) {
        size_t capacity = needed > 2 * r->capacity ? needed : 2 * r->capacity;
        unsigned char *grown = realloc(r->answer.data, capacity);
        if (!grown)
            return 0;
        r->answer.data = grown;
        r->capacity = capacity;
    }
    memcpy(r->answer.data + r->answer.size, data, size);
    r->answer.size += size;
    return size;
}

static size_t on_header(char *data, size_t one, size_t count, void *context)
{
    Request *r = context;
    char line[200];
    size_t size = one * count, length = size < sizeof line ? size : sizeof line - 1;
    memcpy(line, data, length);
    line[length] = 0;
    char *value = strchr(line, ':');
    if (!value)
        return size;
    *value++ = 0;
    while (*value == ' ')
        value++;
    if (strcasecmp(line, "x-cache") == 0)
        r->answer.cached = strncasecmp(value, "HIT", 3) == 0;
    else if (strcasecmp(line, "retry-after") == 0)
        r->answer.wait = atoi(value); // may also be a date, which gives 0 or nonsense
    else if (strcasecmp(line, "x-ratelimit-retry-after") == 0 && !r->answer.wait)
        r->answer.wait = (int)(strtoll(value, NULL, 10) - (long long)time(NULL));
    return size;
}

static int on_progress(void *context, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d)
{
    (void)a, (void)b, (void)c, (void)d;
    Request *r = context;
    return r->stop && r->stop(r->context);
}

static HttpProblem problem_of(CURLcode code)
{
    switch (code) {
    case CURLE_COULDNT_RESOLVE_HOST:
        return HTTP_NO_ADDRESS;
    case CURLE_COULDNT_CONNECT:
    case CURLE_OPERATION_TIMEDOUT:
        return HTTP_NO_CONNECTION;
    case CURLE_PEER_FAILED_VERIFICATION: // it does not say why
    case CURLE_SSL_CONNECT_ERROR:
        return HTTP_NOT_SECURE;
    default:
        return HTTP_FAILED;
    }
}

HttpAnswer http_fetch(Http *http, const char *url, const char *json, size_t limit,
                      bool (*stop)(void *context), void *context)
{
    if (!http || strncmp(url, "https://", 8) != 0)
        return (HttpAnswer){0};
    Request r = {.limit = limit, .stop = stop, .context = context};
    CURL *c = http->curl;
    p_curl_easy_reset(c); // keeps the connections
    set(c, CURLOPT_URL, url);
    set(c, CURLOPT_USERAGENT, "manga-reader/" APP_VERSION);
#if LIBCURL_VERSION_NUM >= 0x075500
    set(c, CURLOPT_PROTOCOLS_STR, "https");
    set(c, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
    set(c, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
    set(c, CURLOPT_REDIR_PROTOCOLS, (long)CURLPROTO_HTTPS);
#endif
    set(c, CURLOPT_FOLLOWLOCATION, 1L);
    set(c, CURLOPT_MAXREDIRS, 5L);
    set(c, CURLOPT_ACCEPT_ENCODING, "");
    set(c, CURLOPT_NOSIGNAL, 1L);
    set(c, CURLOPT_CONNECTTIMEOUT, 15L);
    set(c, CURLOPT_LOW_SPEED_LIMIT, 100L); // bytes per second...
    set(c, CURLOPT_LOW_SPEED_TIME, 20L);   // ...for this long
    set(c, CURLOPT_WRITEFUNCTION, on_data);
    set(c, CURLOPT_WRITEDATA, &r);
    set(c, CURLOPT_HEADERFUNCTION, on_header);
    set(c, CURLOPT_HEADERDATA, &r);
    set(c, CURLOPT_NOPROGRESS, 0L);
    set(c, CURLOPT_XFERINFOFUNCTION, on_progress);
    set(c, CURLOPT_XFERINFODATA, &r);
    struct curl_slist *headers = NULL;
    if (json) {
        headers = p_curl_slist_append(NULL, "Content-Type: application/json");
        set(c, CURLOPT_HTTPHEADER, headers);
        set(c, CURLOPT_POSTFIELDS, json);
    }

    long status = 0;
    CURLcode code = p_curl_easy_perform(c);
    bool ok = code == CURLE_OK && get(c, CURLINFO_RESPONSE_CODE, &status) == CURLE_OK;
    p_curl_slist_free_all(headers);
    if (ok && !r.answer.data)
        ok = (r.answer.data = malloc(1)) != NULL; // an empty answer
    if (!ok) {
        free(r.answer.data);
        return (HttpAnswer){.problem = problem_of(code)};
    }
    r.answer.data[r.answer.size] = 0;
    r.answer.status = (int)status;
    r.answer.wait = r.answer.wait > 0 ? r.answer.wait : 0;
    return r.answer;
}
