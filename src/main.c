#include "app.h"
#include "fs.h"
#include "platform.h"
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
    };
    const char *folder = NULL;
    for (int i = 1; i < argc; i++) {
        // Print the time from main() to the first frame, then exit.
        if (strcmp(argv[i], "--bench-startup") == 0) {
            app.presented = report_startup;
        } else if (strcmp(argv[i], "--cpu") == 0) {
            app.cpu_only = true;
        } else if (argv[i][0] == '-' || folder) {
            fprintf(stderr, "usage: manga-reader [--cpu] [--bench-startup] [library folder]\n");
            return EXIT_FAILURE;
        } else {
            folder = argv[i];
        }
    }

    if (!folder && settings_get()->library[0])
        folder = settings_get()->library;
    char *fallback = folder ? NULL : fs_default_library();
    // Started before the window, so the library is usually there in time for
    // the first frame.
    app_start(folder ? folder : fallback ? fallback : "Manga");
    int exit_code = plat_run(&app);
    app_stop();
    free(fallback);
    return exit_code;
}
