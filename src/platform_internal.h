// Shared by the window backends; the app must not include this.
#ifndef PLATFORM_INTERNAL_H
#define PLATFORM_INTERNAL_H

#include "platform.h"

typedef struct {
    const AppDesc *app;
    DrawList list;
    bool dirty; // needs a new frame
    uint64_t redraw_at; // when it will need one anyway, or 0
    bool quit;
    bool lose_gpu; // see plat_lose_gpu
    bool paste; // the app wants the text in the clipboard
    bool text_input; // the app wants to know what is typed
} Platform;

extern Platform plat;

// Has the app describe a frame of this size in plat.list.
void plat_build_frame(int width, int height, float scale);

// Passes an event on to the app.
void plat_event(Event event);

// While a backend waits for events, poke must interrupt it from any thread.
void plat_set_poke(void (*poke)(void));
// Turns plat_wake() calls, and plat.redraw_at once it has come, into plat.dirty.
// Call before deciding to wait.
void plat_check_wake(void);
// How many ms a backend may wait because of plat.redraw_at, or -1 for any time.
int plat_wait_limit(void);

int win32_run(void);
int macos_run(void);

// Native Wayland backend. Returns false, with nothing opened, if this is not a
// Wayland session or the compositor lacks something the backend relies on.
bool wayland_run(int *exit_code);
// The same for X11. Also for Wayland compositors that the above does not support, as long as
// they run programs for X11.
bool x11_run(int *exit_code);

#endif
