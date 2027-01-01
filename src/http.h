// Fetches things from the web, with whatever the OS has for that. These functions
// wait, so they are for background threads.
#ifndef HTTP_H
#define HTTP_H

#include <stdbool.h>
#include <stddef.h>

typedef struct Http Http; // connections, which are kept open; for one thread

// Why there was no answer, as far as the OS says.
typedef enum {
    HTTP_FAILED,         // for some other reason, or it was stopped
    HTTP_NO_ADDRESS,     // the name of the server was not found
    HTTP_NO_CONNECTION,  // the server cannot be connected to, or takes too long
    HTTP_WRONG_DATE,     // its certificate is not valid now, or the clock is wrong
    HTTP_NOT_TRUSTED,    // its certificate comes from somebody the OS does not know
    HTTP_NOT_SECURE,     // no secure connection for another reason
} HttpProblem;

typedef struct {
    int status;          // 0: there was no answer
    HttpProblem problem; // only if there was no answer
    unsigned char *data; // malloc'ed, with a 0 after the end; NULL if status is 0
    size_t size;
    bool cached;         // the server had it at hand
    int wait;            // seconds after which the server wants to be asked again, or 0
} HttpAnswer;

Http *http_open(void); // NULL if the OS has nothing for this
void http_close(Http *http);

// Only takes https addresses. Sends `json` if there is any. Gives up when the
// answer is larger than limit, takes too long, or soon after stop returns true.
HttpAnswer http_fetch(Http *http, const char *url, const char *json, size_t limit,
                      bool (*stop)(void *context), void *context);

#endif
