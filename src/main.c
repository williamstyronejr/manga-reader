#include "platform.h"

#include <stdio.h>
#include <string.h>

static uint64_t start_ns;

// Empty cards where the covers will go, until there is a library to show.
static void draw(DrawList *list)
{
    float gap = 20 * list->scale, w = 160 * list->scale, h = 240 * list->scale;
    int columns = (int)(((float)list->width - gap) / (w + gap));
    if (columns < 1)
        columns = 1;
    float left = ((float)list->width - (float)columns * (w + gap) + gap) / 2;

    list->background = 0x16161C;
    for (int row = 0; gap + (float)row * (h + gap) < (float)list->height; row++)
        for (int column = 0; column < columns; column++)
            draw_rect(list, (Quad){
                                .x = left + (float)column * (w + gap),
                                .y = gap + (float)row * (h + gap),
                                .w = w,
                                .h = h,
                                .radius = 8 * list->scale,
                                .color = 0xFF24242C,
                            });
}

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

    AppDesc app = {
        .title = "Manga Reader",
        .width = 1280,
        .height = 800,
        .draw = draw,
    };
    for (int i = 1; i < argc; i++) {
        // Print the time from main() to the first frame, then exit.
        if (strcmp(argv[i], "--bench-startup") == 0)
            app.presented = report_startup;
        else if (strcmp(argv[i], "--cpu") == 0)
            app.cpu_only = true;
    }

    return plat_run(&app);
}
