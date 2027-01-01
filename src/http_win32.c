// Windows: WinHTTP. Loaded when it is first needed (see /DELAYLOAD in CMakeLists.txt).
#include "http.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WIDEN2(text) L##text
#define WIDEN(text) WIDEN2(text)

struct Http {
    HINTERNET session, server; // the latter for the last host, as is often the next
    wchar_t host[256];
    INTERNET_PORT port;
};

// Windows tells this way what is wrong with a certificate; context is a DWORD for it.
static void CALLBACK on_status(HINTERNET handle, DWORD_PTR context, DWORD status, void *information,
                               DWORD size)
{
    (void)handle;
    if (status == WINHTTP_CALLBACK_STATUS_SECURE_FAILURE && context && size >= sizeof(DWORD))
        *(DWORD *)context |= *(const DWORD *)information;
}

static HttpProblem problem_of(DWORD error, DWORD certificate)
{
    switch (error) {
    case ERROR_WINHTTP_NAME_NOT_RESOLVED:
        return HTTP_NO_ADDRESS;
    case ERROR_WINHTTP_CANNOT_CONNECT:
    case ERROR_WINHTTP_CONNECTION_ERROR:
    case ERROR_WINHTTP_TIMEOUT:
        return HTTP_NO_CONNECTION;
    case ERROR_WINHTTP_SECURE_FAILURE:
        return certificate & WINHTTP_CALLBACK_STATUS_FLAG_CERT_DATE_INVALID ? HTTP_WRONG_DATE
               : certificate & WINHTTP_CALLBACK_STATUS_FLAG_INVALID_CA      ? HTTP_NOT_TRUSTED
                                                                            : HTTP_NOT_SECURE;
    default:
        return HTTP_FAILED;
    }
}

Http *http_open(void)
{
    Http *http = calloc(1, sizeof *http);
    if (!http)
        return NULL;
    http->session = WinHttpOpen(L"manga-reader/" WIDEN(APP_VERSION),
                                WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                WINHTTP_NO_PROXY_BYPASS, 0);
    if (!http->session) {
        free(http);
        return NULL;
    }
    // Each step of a request, in ms.
    WinHttpSetTimeouts(http->session, 15000, 15000, 15000, 20000);
    DWORD unpack = WINHTTP_DECOMPRESSION_FLAG_ALL;
    WinHttpSetOption(http->session, WINHTTP_OPTION_DECOMPRESSION, &unpack, sizeof unpack);
    // MangaDex takes nothing older than TLS 1.3. Windows 11 has it, but not for programs that do
    // not ask for it if DefaultSecureProtocols in the registry says so. Windows 10 does not.
    DWORD modern = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    if (!WinHttpSetOption(http->session, WINHTTP_OPTION_SECURE_PROTOCOLS, &modern, sizeof modern)) {
        modern = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(http->session, WINHTTP_OPTION_SECURE_PROTOCOLS, &modern, sizeof modern);
    }
    WinHttpSetStatusCallback(http->session, on_status, WINHTTP_CALLBACK_FLAG_SECURE_FAILURE, 0);
    return http;
}

void http_close(Http *http)
{
    if (!http)
        return;
    if (http->server)
        WinHttpCloseHandle(http->server);
    WinHttpCloseHandle(http->session);
    free(http);
}

static bool header(HINTERNET request, const wchar_t *name, char *value, int size)
{
    wchar_t wide[100];
    DWORD bytes = sizeof wide;
    return WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, name, wide, &bytes,
                               WINHTTP_NO_HEADER_INDEX) &&
           WideCharToMultiByte(CP_UTF8, 0, wide, -1, value, size, NULL, NULL) > 0;
}

static bool read_answer(HINTERNET request, HttpAnswer *answer, size_t limit,
                        bool (*stop)(void *context), void *context)
{
    size_t capacity = 64 * 1024;
    answer->data = malloc(capacity);
    while (answer->data) {
        DWORD got = 0;
        if (capacity - answer->size < 32 * 1024) {
            unsigned char *grown = realloc(answer->data, capacity * 2);
            if (!grown)
                return false;
            answer->data = grown;
            capacity *= 2;
        }
        if ((stop && stop(context)) ||
            !WinHttpReadData(request, answer->data + answer->size,
                             (DWORD)(capacity - answer->size > 1 << 20 ? 1 << 20
                                         : capacity - answer->size - 1), &got))
            return false;
        answer->size += got;
        if (answer->size > limit)
            return false;
        if (got == 0) {
            answer->data[answer->size] = 0;
            return true;
        }
    }
    return false;
}

HttpAnswer http_fetch(Http *http, const char *url, const char *json, size_t limit,
                      bool (*stop)(void *context), void *context)
{
    HttpAnswer answer = {0};
    if (!http || strncmp(url, "https://", 8) != 0 || (stop && stop(context)))
        return answer;
    wchar_t wide[2048], host[256];
    if (!MultiByteToWideChar(CP_UTF8, 0, url, -1, wide, 2048))
        return answer;
    URL_COMPONENTS parts = {.dwStructSize = sizeof parts, .lpszHostName = host,
                            .dwHostNameLength = 256, .dwUrlPathLength = (DWORD)-1};
    if (!WinHttpCrackUrl(wide, 0, 0, &parts))
        return answer;
    if (!http->server || wcscmp(host, http->host) != 0 || parts.nPort != http->port) {
        if (http->server)
            WinHttpCloseHandle(http->server);
        http->server = WinHttpConnect(http->session, host, parts.nPort, 0);
        wcscpy(http->host, host);
        http->port = parts.nPort;
    }
    HINTERNET request = NULL;
    if (http->server)
        request = WinHttpOpenRequest(http->server, json ? L"POST" : L"GET", parts.lpszUrlPath,
                                     NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     WINHTTP_FLAG_SECURE);
    if (!request)
        return answer;
    DWORD length = json ? (DWORD)strlen(json) : 0, status = 0, size = sizeof status;
    DWORD certificate = 0; // what is wrong with it
    bool ok = WinHttpSendRequest(request,
                                 json ? L"Content-Type: application/json" : WINHTTP_NO_ADDITIONAL_HEADERS,
                                 json ? (DWORD)-1 : 0, json ? (void *)json : WINHTTP_NO_REQUEST_DATA,
                                 length, length, (DWORD_PTR)&certificate) &&
              WinHttpReceiveResponse(request, NULL) &&
              WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                  WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                                  WINHTTP_NO_HEADER_INDEX) &&
              read_answer(request, &answer, limit, stop, context);
    DWORD error = ok ? 0 : GetLastError();
    char value[100];
    if (ok) {
        answer.status = (int)status;
        answer.cached = header(request, L"X-Cache", value, sizeof value) &&
                        _strnicmp(value, "HIT", 3) == 0;
        if (header(request, L"Retry-After", value, sizeof value))
            answer.wait = atoi(value);
        else if (header(request, L"X-RateLimit-Retry-After", value, sizeof value))
            answer.wait = (int)(_strtoi64(value, NULL, 10) - (long long)time(NULL));
        answer.wait = answer.wait > 0 ? answer.wait : 0;
    }
    WinHttpCloseHandle(request);
    if (!ok) {
        free(answer.data);
        answer = (HttpAnswer){.problem = problem_of(error, certificate)};
    }
    return answer;
}
