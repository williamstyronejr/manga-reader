// Shared by the window backends; the app must not include this.
#ifndef PLATFORM_INTERNAL_H
#define PLATFORM_INTERNAL_H

#include "platform.h"

typedef struct {
    const AppDesc *app;
    DrawList list;
    bool dirty; // needs a new frame
    bool quit;
} Platform;

extern Platform plat;

// Has the app describe a frame of this size in plat.list.
void plat_build_frame(int width, int height, float scale);

int glfw_run(void);

// Native Wayland backend. Returns false, with nothing opened, if this is not a
// Wayland session or the compositor lacks something the backend relies on.
bool wayland_run(int *exit_code);

#endif
