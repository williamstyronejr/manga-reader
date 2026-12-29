// Everything the app needs from the OS. No library or OS types may leak through
// here, so the implementation behind it can be replaced without touching the app.
#ifndef PLATFORM_H
#define PLATFORM_H

#include <stdbool.h>
#include <stdint.h>

#include "draw.h"

typedef struct {
    const char *title;
    int width, height;             // initial size in logical units
    bool cpu_only;                 // never use the GPU
    void (*draw)(DrawList *list);  // called only when the window needs a new frame
    // Optional, called after each frame goes to the OS. The first frames may be
    // drawn by the CPU while the GPU loads; settled means that is over.
    void (*presented)(bool gpu, bool settled);
} AppDesc;

// Opens the window and blocks until it is closed. Returns a process exit code.
int plat_run(const AppDesc *app);

// Call these only from inside the callbacks above.
void plat_request_redraw(void);
void plat_quit(void);

uint64_t plat_now_ns(void); // monotonic; usable before plat_run()

#endif
