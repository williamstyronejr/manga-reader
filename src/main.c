#include "app.h"
#include "config.h"
#include "fs.h"
#include "platform.h"
#include "screenshot.h"
#include "settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif

static uint64_t start_ns;

static void report_startup(bool gpu, bool settled)
{
    static bool first = true, done = false;
    if (done)
        return;
    double ms = (double)(plat_now_ns() - start_ns) / 1e6;
    if (first)
        printf("first frame: %.2f ms (%s)\n", ms, gpu ? "GPU" : "CPU");
    else if (settled)
        printf("settled:     %.2f ms (%s)\n", ms, gpu ? "GPU" : "CPU");
    first = false;
    done = settled;
    if (done)
        plat_quit();
}

#ifdef _WIN32
// Acts as if the driver of the GPU crashed, often enough to end up without the GPU, and prints
// how long it takes each time until the window is drawn again.
static void report_recovery(bool gpu, bool settled)
{
    static int crashes;
    if (!settled)
        return;
    if (crashes)
        printf("recovered:   %.2f ms\n", (double)(plat_now_ns() - start_ns) / 1e6);
    fflush(stdout);
    if (!gpu || crashes++ == 5) {
        puts(gpu ? "done" : "no GPU");
        plat_quit();
        return;
    }
    start_ns = plat_now_ns();
    plat_lose_gpu();
    plat_request_redraw();
}
#endif

int main(int argc, char **argv)
{
    start_ns = plat_now_ns();
#ifdef __GLIBC__
    // Give the memory of pictures back as soon as it is freed. Otherwise the C library
    // comes to keep it for later, which can be hundreds of megabytes.
    mallopt(M_MMAP_THRESHOLD, 1 << 20);
#endif

    AppDesc app = {
        .title = "Manga Reader",
        .width = 1280,
        .height = 800,
        .draw = app_draw,
        .event = app_event,
        .work = app_work,
        .pictures_lost = app_pictures_lost,
    };
    const char *folder = NULL, *picture = NULL, *screen = "library";
    int width = app.width, height = app.height;
    for (int i = 1; i < argc; i++) {
        const char *next = i + 1 < argc ? argv[i + 1] : NULL;
        // Print the time from main() to the first frame, then exit.
        if (strcmp(argv[i], "--bench-startup") == 0) {
            app.presented = report_startup;
#ifdef _WIN32
        } else if (strcmp(argv[i], "--bench-recovery") == 0) {
            app.presented = report_recovery;
#endif
        } else if (strcmp(argv[i], "--cpu") == 0) {
            app.cpu_only = true;
        } else if (strcmp(argv[i], "--show-config") == 0) {
            char *text = config_template();
            fputs(text ? text : "", stdout);
            free(text);
            return EXIT_SUCCESS;
        } else if (strcmp(argv[i], "--check-config") == 0) {
            return config_check(stdout) ? EXIT_SUCCESS : EXIT_FAILURE;
        } else if (strcmp(argv[i], "--screenshot") == 0 && next) {
            picture = argv[++i];
        } else if (strcmp(argv[i], "--screen") == 0 && next) {
            screen = argv[++i];
        } else if (strcmp(argv[i], "--size") == 0 && next &&
                   sscanf(next, "%dx%d", &width, &height) == 2 && width >= 200 &&
                   width <= 8000 && height >= 200 && height <= 8000) {
            i++;
        } else if (argv[i][0] == '-' || folder) {
            fprintf(stderr,
                    "usage: manga-reader [--cpu] [--bench-startup] [library folder]\n"
                    "       manga-reader --show-config | --check-config\n"
                    "       manga-reader --screenshot FILE.png [--screen NAME] [--size 1280x800] "
                    "[library folder]\n"
                    "Screens: %s\n", config_screens);
            return EXIT_FAILURE;
        } else {
            folder = argv[i];
        }
    }

    if (!folder && settings_get()->library[0])
        folder = settings_get()->library;
    char *fallback = folder ? NULL : fs_default_library();
    if (!folder)
        folder = fallback ? fallback : "Manga";
    if (picture) {
        bool ok = screenshot(picture, screen, width, height, folder);
        free(fallback);
        return ok ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    // Started before the window, so the library is usually there in time for
    // the first frame.
    app_start(folder);
    int exit_code = plat_run(&app);
    app_stop();
    free(fallback);
    return exit_code;
}
