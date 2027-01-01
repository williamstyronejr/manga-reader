// Everything the app needs from the OS. No library or OS types may leak through
// here, so the implementation behind it can be replaced without touching the app.
#ifndef PLATFORM_H
#define PLATFORM_H

#include <stdbool.h>
#include <stdint.h>

#include "draw.h"

typedef enum {
    KEY_NONE,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_UP,
    KEY_DOWN,
    KEY_PAGE_UP,
    KEY_PAGE_DOWN,
    KEY_HOME,
    KEY_END,
    KEY_ENTER,
    KEY_BACK, // Escape, or the back button of the mouse
    KEY_BACKSPACE,
    KEY_DELETE,
    KEY_F5,
    KEY_ZOOM_IN,
    KEY_ZOOM_OUT,
    KEY_ZOOM_RESET,
    KEY_1,
    KEY_2,
    KEY_3,
    KEY_A,
    KEY_D,
    KEY_F,
    KEY_L,
    KEY_O,
    KEY_R,
    KEY_S,
    KEY_T,
    KEY_HELP, // the question mark, wherever it is, or F1. Does not repeat
} Key;

typedef enum {
    EVENT_POINTER,       // the pointer is now at x, y
    EVENT_POINTER_LEFT,  // the pointer has left the window
    EVENT_CLICK,         // main button pressed at x, y
    EVENT_RELEASE,       // main button let go, maybe outside the window
    EVENT_SCROLL,        // by amount, positive is down
    EVENT_TOUCH,         // a finger was put down at x, y, which stops what is moving
    EVENT_FLING,         // and lifted after scrolling; amount and side are per second
    EVENT_ZOOM,          // two fingers moved apart or together: by `zoom`, around x, y
    EVENT_KEY,           // key pressed, or repeated while held
    EVENT_KEY_RELEASE,   // key is up again. KEY_NONE: all of them, as far as we know
    EVENT_TEXT,          // something was typed; only while plat_text_input is on
    EVENT_PASTE,         // text from the clipboard, after Ctrl+V or plat_paste
} EventType;

typedef struct {
    EventType type;
    float x, y;   // physical pixels
    float amount; // logical units
    float side;   // the same to the right; only by touch
    float zoom;   // factor, since the last event; above 1 is larger. By touch, the fingers
                  // have also moved: what is at x, y now was scrolled there by the above
    bool smooth;  // the amount follows a finger, so apply it without animation
    bool touch;   // by a finger on the screen, not by a mouse or touchpad: see touch.h
    bool control; // keys and scrolling: with Ctrl held, or Command on a Mac
    Key key;
    const char *text; // only valid during the call
} Event;

typedef struct {
    const char *title;
    int width, height;             // initial size in logical units
    bool cpu_only;                 // never use the GPU
    void (*draw)(DrawList *list);  // called only when the window needs a new frame
    void (*event)(const Event *event); // causes a new frame
    // Optional, called on plat_wake and when the time of plat_redraw_at has come. Also while
    // the window is hidden, when some systems let nobody draw.
    void (*work)(void);
    // Optional: the GPU has lost its copies of all pictures, because its driver has crashed or
    // was replaced. An Image with a texture has nothing else left, so free it and load it again.
    void (*pictures_lost)(void);
    // Optional, called after each frame goes to the OS. The first frames may be
    // drawn by the CPU while the GPU loads; settled means that is over.
    void (*presented)(bool gpu, bool settled);
} AppDesc;

// Opens the window and blocks until it is closed. Returns a process exit code.
int plat_run(const AppDesc *app);

// Call these only from inside the callbacks above. A redraw requested while
// drawing gives another frame after this one, for animation.
void plat_request_redraw(void);
// The same at a later time (see plat_now_ns), for things that have to change by
// themselves. The app sleeps until then. Any frame before that makes the platform
// forget it, so whoever still needs it asks again while drawing.
void plat_redraw_at(uint64_t ns);
void plat_quit(void);
// For tests: acts as if the driver of the GPU had crashed. Does nothing but on Windows.
void plat_lose_gpu(void);
void plat_paste(void); // asks for EVENT_PASTE; nothing comes if there is no text
// While on, a key that types something gives EVENT_TEXT instead of EVENT_KEY.
void plat_text_input(bool on);

// Causes a new frame. Callable from any thread, also before plat_run().
void plat_wake(void);

uint64_t plat_now_ns(void); // monotonic; usable before plat_run()
// The same, but it also goes on while the computer sleeps. Not for plat_redraw_at.
uint64_t plat_elapsed_ns(void);

// A message of the system, which shows up on top of other programs. For news while the user
// may be elsewhere; there is none on Windows yet.
void plat_notify(const char *title, const char *text);

#endif
