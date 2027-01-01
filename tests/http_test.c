// Tries out http.h with a real address. Not part of ctest, because it needs the web:
//     http_test https://github.com/robots.txt
#include "../src/http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #condition);       \
            exit(EXIT_FAILURE);                                                           \
        }                                                                                 \
    } while (0)

static bool always(void *context) { return (void)context, true; }

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    const char *url = argv[1];
    Http *http = http_open();
    CHECK(http);
    for (int i = 0; i < 2; i++) { // the second time over the same connection
        HttpAnswer answer = http_fetch(http, url, NULL, 1 << 20, NULL, NULL);
        CHECK(answer.status == 200 && answer.size > 0);
        CHECK(strlen((const char *)answer.data) == answer.size);
        printf("%d, %zu bytes\n", answer.status, answer.size);
        free(answer.data);
    }
    char missing[500];
    snprintf(missing, sizeof missing, "%.400s-does-not-exist", url);
    HttpAnswer answer = http_fetch(http, missing, NULL, 1 << 20, NULL, NULL);
    // GitHub says 406 for some missing files, not 404.
    CHECK(answer.status >= 400 && answer.status < 500 && answer.data);
    free(answer.data);

    // These give no answer: too large, stopped, not safe, and nobody there.
    CHECK(http_fetch(http, url, NULL, 10, NULL, NULL).status == 0);
    CHECK(http_fetch(http, url, NULL, 1 << 20, always, NULL).status == 0);
    CHECK(http_fetch(http, "http://github.com/robots.txt", NULL, 1 << 20, NULL, NULL).status == 0);
    HttpAnswer nobody = http_fetch(http, "https://nobody.invalid/", NULL, 1 << 20, NULL, NULL);
    CHECK(nobody.status == 0 && nobody.problem == HTTP_NO_ADDRESS);
    http_close(http);
    puts("ok");
    return EXIT_SUCCESS;
}
