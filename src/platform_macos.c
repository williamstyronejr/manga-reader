// Native window for macOS.
//
// The first frame is drawn by the CPU, so the window shows up right away. Meanwhile a second
// thread loads the GPU driver; then Metal takes over the same window. If there is no Metal, the
// CPU goes on drawing.
#include "glass_macos.h"
#include "last_frame.h"
#include "objc.h"
#include "platform_internal.h"
#include "present.h"
#include "render_cpu.h"
#include "render_metal.h"
#include "thread.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// How often to redraw while the GPU is loading, which drawing with the CPU slows down.
#define LOADING_FRAME_NS 150000000u
// Between two frames if nothing else sets the pace: with the CPU, and after one that changed
// nothing. A mouse can move a thousand times a second.
#define FRAME_NS 16000000u

// Of AppKit and QuartzCore. There are no headers of them for C.
extern const CFStringRef NSEventTrackingRunLoopMode, NSDefaultRunLoopMode, NSPasteboardTypeString,
    kCAGravityTopLeft;

typedef unsigned long Number; // NSUInteger
typedef struct {
    Number start, length;
} Range; // NSRange
static const Range NOWHERE = {(Number)(~0UL >> 1), 0}; // NSNotFound

enum { SHIFT = 1 << 17, CONTROL = 1 << 18, OPTION = 1 << 19, COMMAND = 1 << 20 }; // event flags
enum { TITLED = 1, CLOSABLE = 2, MINIATURIZABLE = 4, RESIZABLE = 8,              // window style
       FULL_SCREEN = 1 << 14, BELOW_TITLE_BAR = 1 << 15 };
// On the title bar, the pointer is not for the app down to here, in points. The title bar is a
// little higher, but there the buttons of the app begin.
#define TITLE_BAR_ONLY 24.0f

typedef enum { GPU_NONE, GPU_LOADING, GPU_LOADED, GPU_ACTIVE } GpuState;

static struct {
    id app, window, view;
    id layer;    // CAMetalLayer, on top of the one that the CPU draws to
    bool open;   // messages before and after that are not for us
    bool shown;
    bool failed;
    int width, height; // in pixels
    float scale;
    bool resized;
    bool drawing;
    bool hidden;         // nobody can see the window
    uint64_t next_frame; // not before this, unless the size has changed
    LastFrame last;
    GlassLayers glass;
    bool has_glass; // the window shows that of the system
    uint32_t color; // 0xFFRRGGBB, of the window itself. 0: not set yet

    GpuState state;
    Thread loading;
    _Atomic int loaded; // what that gave: 1 is good, -1 is not
    id drawable;        // the next one to draw to, if there is one already
    bool in_step;       // it will show together with the views, see metal_finish
    bool has_cpu_frame; // below the layer

    float x, y; // pointer, in pixels
    bool inside, pressed;
    bool command;  // that key is down
    bool composing; // an input method is not done yet
    bool typed;
    int opener;     // the key that has opened the text box, while it is being held, or -1
} w = {.opener = -1};

static _Atomic bool poked; // there is an event of ours that nobody has seen yet

static void fail(const char *message)
{
    fprintf(stderr, "manga-reader: %s\n", message);
    w.failed = true;
    plat_quit();
}

static id text_of(const char *text)
{
    return SEND(id, const char *)(CLASS("NSString"), NAME("stringWithUTF8String:"), text);
}

// Ends the wait for events. Callable from any thread.
static void poke(void)
{
    if (atomic_exchange(&poked, true))
        return;
    void *pool = objc_autoreleasePoolPush();
    id event = SEND(id, Number, CGPoint, Number, double, long, id, short, long, long)(
        CLASS("NSEvent"),
        NAME("otherEventWithType:location:modifierFlags:timestamp:windowNumber:context:subtype:"
             "data1:data2:"),
        15, CGPointMake(0, 0), 0, 0, 0, NULL, 0, 0, 0); // NSEventTypeApplicationDefined
    SEND(void, id, BOOL)(w.app, NAME("postEvent:atStart:"), event, YES);
    objc_autoreleasePoolPop(pool);
}

// ---------------------------------------------------------------- GPU

THREAD_FUNCTION(gpu_thread)
{
    (void)arg;
    atomic_store(&w.loaded, metal_init() ? 1 : -1);
    poke();
    return 0;
}

static void gpu_start(void)
{
    if (thread_start(&w.loading, gpu_thread, NULL))
        w.state = GPU_LOADING;
}

// Collects the result of the loading thread, waiting for it if necessary.
static void gpu_finish_loading(void)
{
    thread_join(w.loading);
    w.state = atomic_load(&w.loaded) > 0 ? GPU_LOADED : GPU_NONE;
    if (w.state == GPU_NONE)
        fprintf(stderr, "manga-reader: no Metal, drawing with the CPU instead\n");
    w.next_frame = 0;
    plat.dirty = true;
}

static id layer_of_view(void)
{
    return SEND(id)(w.view, NAME("layer"));
}

// Moves the window from CPU to GPU drawing.
static void gpu_take_over(void)
{
    w.layer = NEW("CAMetalLayer");
    if (!w.layer) {
        fprintf(stderr, "manga-reader: Metal cannot draw to the window, using the CPU\n");
        metal_shutdown();
        w.state = GPU_NONE;
        return;
    }
    SEND(void, id)(w.layer, NAME("setDevice:"), metal_device());
    SEND(void, Number)(w.layer, NAME("setPixelFormat:"), METAL_PIXELS);
    SEND(void, BOOL)(w.layer, NAME("setFramebufferOnly:"), NO); // glass has to read it
    SEND(void, Number)(w.layer, NAME("setMaximumDrawableCount:"), 2);
    // Should a frame come too late for a new size, nothing is stretched.
    SEND(void, CFStringRef)(w.layer, NAME("setContentsGravity:"), kCAGravityTopLeft);
    CGColorSpaceRef colors = CGColorSpaceCreateWithName(kCGColorSpaceSRGB); // as with the CPU
    SEND(void, CGColorSpaceRef)(w.layer, NAME("setColorspace:"), colors);
    CGColorSpaceRelease(colors);
    SEND(void, id)(layer_of_view(), NAME("addSublayer:"), w.layer);
    w.state = GPU_ACTIVE;
    w.has_cpu_frame = true;
    w.resized = true;
    present_shutdown();
}

static void fit_layer(void)
{
    SEND(void, CGFloat)(w.layer, NAME("setContentsScale:"), (CGFloat)w.scale);
    SEND(void, CGRect)(w.layer, NAME("setFrame:"), SEND_FOR_STRUCT(CGRect)(w.view, NAME("bounds")));
    SEND(void, CGSize)(w.layer, NAME("setDrawableSize:"), CGSizeMake(w.width, w.height));
    RELEASE(w.drawable);
}

// Waits until the screen can take another frame, if it has to. That is why it comes before the
// app describes the frame, which then knows the latest events. in_step costs time.
static bool get_drawable(bool in_step)
{
    if (in_step != w.in_step) {
        RELEASE(w.drawable);
        SEND(void, BOOL)(w.layer, NAME("setPresentsWithTransaction:"), in_step ? YES : NO);
        w.in_step = in_step;
    }
    if (!w.drawable)
        w.drawable = SEND(id)(SEND(id)(w.layer, NAME("nextDrawable")), NAME("retain"));
    return w.drawable != NULL;
}

static void gpu_shutdown(void)
{
    if (w.state == GPU_LOADING)
        gpu_finish_loading();
    RELEASE(w.drawable);
    if (w.layer)
        SEND(void)(w.layer, NAME("removeFromSuperlayer"));
    RELEASE(w.layer);
    if (w.state != GPU_NONE)
        metal_shutdown();
}

// ---------------------------------------------------------------- Drawing

// Draws the frame with the glass of the system, if the app wants it and it is there. Returns
// false if it is not, and nothing has been drawn.
static bool draw_with_system_glass(id target, bool *complete)
{
    static uint32_t *pixels;
    static size_t capacity;
    static bool told;
    const DrawList *list = &plat.list;
    if (list->system_glass && !glass_available() && !told) {
        fprintf(stderr, "manga-reader: only macOS 26 and later have Apple's glass, "
                        "so this is the app's own\n");
        told = true;
    }
    CGRect points = SEND_FOR_STRUCT(CGRect)(w.view, NAME("bounds"));
    if (!list->system_glass || !glass_available() || !glass_split(&w.glass, list) ||
        !glass_begin(w.view, (int)points.size.width, (int)points.size.height, list)) {
        glass_forget(&w.glass);
        glass_hide();
        return false;
    }
    *complete = true;
    for (int i = 0; i < w.glass.count; i++) {
        const GlassLayer *layer = &w.glass.layers[i];
        size_t need = (size_t)layer->w * (size_t)layer->h;
        bool changed = need && !layer->same;
        if (changed && need > capacity) {
            free(pixels);
            pixels = malloc(need * sizeof *pixels);
            capacity = pixels ? need : 0;
        }
        if (changed && pixels)
            *complete = metal_render_part(&layer->on_top, layer->x, layer->y, layer->w, layer->h,
                                          pixels) && *complete;
        glass_put(i, layer, changed ? pixels : NULL);
    }
    glass_end(w.glass.count);
    *complete = metal_render(&w.glass.below, target) && *complete;
    return true;
}

static void present_gpu(void)
{
    id target = SEND(id)(w.drawable, NAME("texture"));
    bool complete;
    w.has_glass = draw_with_system_glass(target, &complete);
    if (!w.has_glass)
        complete = metal_render(&plat.list, target);
    metal_finish(w.drawable, w.in_step);
    RELEASE(w.drawable);
    if (complete) {
        last_frame_set(&w.last, &plat.list);
    } else {
        last_frame_forget(&w.last);
        plat.dirty = true;
    }
}

static void present_cpu(void)
{
    int stride;
    uint32_t *pixels = present_acquire(w.width, w.height, &stride);
    if (!pixels) {
        fail("could not get a window buffer");
        return;
    }
    cpu_render(&plat.list, pixels, stride);
    present_commit(w.width, w.height);
}

// The app draws below the title bar as well. In full screen that is only there while the pointer
// is at the top edge.
static int title_bar_height(CGFloat height, CGFloat scale)
{
    if (SEND(Number)(w.window, NAME("styleMask")) & FULL_SCREEN)
        return 0;
    CGRect rest = SEND_FOR_STRUCT(CGRect)(w.window, NAME("contentLayoutRect")); // from the bottom
    return (int)fmax(lround((height - rest.origin.y - rest.size.height) * scale), 0);
}

static void measure(void)
{
    CGSize points = SEND_FOR_STRUCT(CGRect)(w.view, NAME("bounds")).size;
    CGFloat scale = SEND(CGFloat)(w.window, NAME("backingScaleFactor"));
    int width = (int)lround(points.width * scale), height = (int)lround(points.height * scale);
    w.resized = w.resized || width != w.width || height != w.height || (float)scale != w.scale;
    w.width = width;
    w.height = height;
    w.scale = (float)scale;
    plat.list.title_bar = title_bar_height(points.height, scale);
    plat.list.full_bars = true;
}

// The window has a color of its own, which may show for a moment while its size changes. The
// buttons in the title bar, which is transparent, follow the theme as well, not the system.
static void color_window(uint32_t color)
{
    color |= 0xFF000000;
    if (color == w.color)
        return;
    w.color = color;
    SEND(void, id)(w.window, NAME("setAppearance:"), glass_appearance(color));
    SEND(void, id)(w.window, NAME("setBackgroundColor:"),
                   SEND(id, CGFloat, CGFloat, CGFloat, CGFloat)(
                       CLASS("NSColor"), NAME("colorWithSRGBRed:green:blue:alpha:"),
                       (CGFloat)(color >> 16 & 255) / 255, (CGFloat)(color >> 8 & 255) / 255,
                       (CGFloat)(color & 255) / 255, 1));
}

// Returns whether the window shows a new frame.
static bool draw_contents(void)
{
    uint64_t start = plat_now_ns();
    bool take_over = w.state == GPU_LOADED;
    if (take_over)
        gpu_take_over();
    bool resized = w.resized;
    w.resized = false;
    if (w.state == GPU_ACTIVE) {
        if (resized)
            fit_layer();
        if (!get_drawable(resized || w.has_glass)) {
            w.next_frame = start + FRAME_NS;
            return false; // try again
        }
    }
    plat_build_frame(w.width, w.height, w.scale);
    color_window(plat.list.background);
    w.next_frame = w.state == GPU_LOADING ? start + LOADING_FRAME_NS
                   : w.state == GPU_NONE ? start + FRAME_NS : 0;
    if (w.state != GPU_ACTIVE) {
        present_cpu();
        return true;
    }
    if (last_frame_is(&w.last, &plat.list)) {
        w.next_frame = start + FRAME_NS;
        return false;
    }
    present_gpu();
    if (w.has_cpu_frame && !take_over) { // by now the other layer hides it
        SEND(void, id)(layer_of_view(), NAME("setContents:"), NULL);
        w.has_cpu_frame = false;
    }
    return true;
}

static void show_window(void)
{
    w.shown = true;
    SEND(void, id)(w.window, NAME("makeKeyAndOrderFront:"), NULL);
    SEND(void, BOOL)(w.app, NAME("activateIgnoringOtherApps:"), YES);
}

static void draw_frame(void)
{
    measure();
    if (w.width <= 0 || w.height <= 0)
        return;
    w.drawing = true;
    void *pool = objc_autoreleasePoolPush();
    // Everything that changes in the window does so at once, and without animation.
    SEND(void)(CLASS("CATransaction"), NAME("begin"));
    SEND(void, BOOL)(CLASS("CATransaction"), NAME("setDisableActions:"), YES);
    bool news = draw_contents();
    SEND(void)(CLASS("CATransaction"), NAME("commit"));
    if (!w.shown)
        show_window();
    objc_autoreleasePoolPop(pool);
    if (news && plat.app->presented)
        plat.app->presented(w.state == GPU_ACTIVE, w.state != GPU_LOADING);
    w.drawing = false;
}

static bool should_draw(void)
{
    if (!plat.dirty || !w.width || !w.height || w.drawing || plat.quit || w.hidden)
        return false;
    return w.resized || plat_now_ns() >= w.next_frame;
}

static void paste(void)
{
    plat.paste = false;
    id board = SEND(id)(CLASS("NSPasteboard"), NAME("generalPasteboard"));
    id found = SEND(id, CFStringRef)(board, NAME("stringForType:"), NSPasteboardTypeString);
    const char *text = found ? SEND(const char *)(found, NAME("UTF8String")) : NULL;
    if (text)
        plat_event((Event){.type = EVENT_PASTE, .text = text});
}

// Does everything that is due now. Returns false if there is no reason to do it again before
// something happens.
static bool take_turn(void)
{
    atomic_store(&poked, false); // before looking at what it was about
    plat_check_wake();
    if (plat.paste)
        paste();
    if (w.state == GPU_LOADING && atomic_load(&w.loaded))
        gpu_finish_loading();
    if (!should_draw())
        return false;
    draw_frame();
    return true;
}

// ---------------------------------------------------------------- Keys

static Key translate_key(int code)
{
    switch (code) { // places on the keyboard, named after the US layout
    case 0x7B: return KEY_LEFT;
    case 0x7C: return KEY_RIGHT;
    case 0x7E: return KEY_UP;
    case 0x7D: return KEY_DOWN;
    case 0x74: return KEY_PAGE_UP;
    case 0x31: // space bar
    case 0x79: return KEY_PAGE_DOWN;
    case 0x73: return KEY_HOME;
    case 0x77: return KEY_END;
    case 0x4C: // keypad
    case 0x24: return KEY_ENTER;
    case 0x33: return KEY_BACKSPACE;
    case 0x75: return KEY_DELETE;
    case 0x35: return KEY_BACK;
    case 0x7A: return KEY_HELP; // F1
    case 0x60: return KEY_F5;
    case 0x45: // keypad
    case 0x18: return KEY_ZOOM_IN;
    case 0x4E: // keypad
    case 0x1B: return KEY_ZOOM_OUT;
    case 0x52: // keypad
    case 0x1D: return KEY_ZOOM_RESET;
    case 0x12: return KEY_1;
    case 0x13: return KEY_2;
    case 0x14: return KEY_3;
    case 0x00: return KEY_A;
    case 0x02: return KEY_D;
    case 0x03: return KEY_F;
    case 0x25: return KEY_L;
    case 0x1F: return KEY_O;
    case 0x0F: return KEY_R;
    case 0x01: return KEY_S;
    case 0x11: return KEY_T;
    default: return KEY_NONE;
    }
}

enum { PLACE_V = 0x09 };

// Where the US layout has this letter.
static int place_of_letter(char letter)
{
    static const unsigned char places[] = {0x00, 0x0B, 0x08, 0x02, 0x0E, 0x03, 0x05, 0x04, 0x22,
                                           0x26, 0x28, 0x25, 0x2E, 0x2D, 0x1F, 0x23, 0x0C, 0x0F,
                                           0x01, 0x11, 0x20, PLACE_V, 0x0D, 0x07, 0x10, 0x06};
    return places[letter - 'a'];
}

static bool types_something(int code)
{
    if (code <= 0x32)
        return code != 0x24 && code != 0x30; // enter and tab
    return (code >= 0x41 && code <= 0x5F && code != 0x47 && code != 0x4C); // keypad
}

// Gives the key to the input method of the user, which may turn several into one letter.
// Returns false if it has no use for it, such as for the arrows.
static bool type(id event)
{
    bool composing = w.composing;
    w.typed = false;
    id events = SEND(id, id)(CLASS("NSArray"), NAME("arrayWithObject:"), event);
    SEND(void, id)(w.view, NAME("interpretKeyEvents:"), events);
    return composing || w.composing || w.typed;
}

// - (void)keyDown:(NSEvent *)event
static void on_key_down(id self, SEL name, id event)
{
    (void)self, (void)name;
    int code = SEND(unsigned short)(event, NAME("keyCode"));
    bool repeated = SEND(BOOL)(event, NAME("isARepeat"));
    Number flags = SEND(Number)(event, NAME("modifierFlags"));
    // With Option, many layouts have more letters.
    bool control = flags & (CONTROL | COMMAND) && !(flags & OPTION);
    if (!repeated)
        w.opener = -1;
    else if (code == w.opener)
        return; // it is not meant to type something into the box that it has opened

    if (plat.text_input && !control) {
        if (type(event) || types_something(code))
            return;
    } else {
        if (w.composing) { // for a text box that is gone
            SEND(void)(SEND(id)(w.view, NAME("inputContext")), NAME("discardMarkedText"));
            w.composing = false;
        }
        id typed = SEND(id)(event, NAME("charactersIgnoringModifiers"));
        const char *text = typed ? SEND(const char *)(typed, NAME("UTF8String")) : NULL;
        bool single = text && text[0] && !text[1];
        // With Command it goes by the letter that is there, not by the place.
        if (control && single && text[0] >= 'a' && text[0] <= 'z')
            code = place_of_letter(text[0]);
        // Everywhere in the world in another place, such as where others have the minus.
        if (!control && single && text[0] == '?') {
            if (!repeated)
                plat_event((Event){.type = EVENT_KEY, .key = KEY_HELP});
            return;
        }
    }
    if (code == PLACE_V && control && !repeated)
        plat_paste();
    Key key = translate_key(code);
    if (!key || (key == KEY_HELP && repeated))
        return;
    bool before = plat.text_input;
    plat_event((Event){.type = EVENT_KEY, .key = key, .control = control});
    if (plat.text_input && !before)
        w.opener = code;
}

// - (void)keyUp:(NSEvent *)event
static void on_key_up(id self, SEL name, id event)
{
    (void)self, (void)name;
    Key key = translate_key(SEND(unsigned short)(event, NAME("keyCode")));
    if (key)
        plat_event((Event){.type = EVENT_KEY_RELEASE, .key = key});
}

static void forget_keys(void)
{
    plat_event((Event){.type = EVENT_KEY_RELEASE, .key = KEY_NONE});
}

// - (void)flagsChanged:(NSEvent *)event
static void on_flags(id self, SEL name, id event)
{
    (void)self, (void)name;
    bool command = SEND(Number)(event, NAME("modifierFlags")) & COMMAND;
    if (w.command && !command) // while it is down, macOS does not tell of other keys going up
        forget_keys();
    w.command = command;
}

// ---------------------------------------------------------------- Text (NSTextInputClient)

static id plain_text(id text) // it may come with attributes
{
    bool plain = SEND(BOOL, Class)(text, NAME("isKindOfClass:"), objc_getClass("NSString"));
    return plain ? text : SEND(id)(text, NAME("string"));
}

// - (void)insertText:(id)string replacementRange:(NSRange)range
static void insert_text(id self, SEL name, id string, Range range)
{
    (void)self, (void)name, (void)range;
    w.composing = false;
    const char *text = SEND(const char *)(plain_text(string), NAME("UTF8String"));
    while (text && *text) {
        char letter[5] = {*text++};
        for (int i = 1; i < 4 && (*text & 0xC0) == 0x80; i++)
            letter[i] = *text++;
        unsigned char first = (unsigned char)letter[0], second = (unsigned char)letter[1];
        if (first < 0x20 || first == 0x7F)
            continue;
        if (first == 0xEF && second >= 0x9C && second <= 0x9F)
            continue; // U+F700 to U+F7FF: keys without a letter
        w.typed = true;
        if (plat.text_input)
            plat_event((Event){.type = EVENT_TEXT, .text = letter});
    }
}

// - (void)setMarkedText:(id)string selectedRange:(NSRange)a replacementRange:(NSRange)b
static void set_marked_text(id self, SEL name, id string, Range selected, Range range)
{
    (void)self, (void)name, (void)selected, (void)range;
    w.composing = SEND(Number)(plain_text(string), NAME("length")) > 0;
}

static void unmark_text(id self, SEL name)
{
    (void)self, (void)name;
    w.composing = false;
}

static BOOL has_marked_text(id self, SEL name)
{
    (void)self, (void)name;
    return w.composing ? YES : NO;
}

static Range marked_range(id self, SEL name)
{
    (void)self, (void)name;
    return w.composing ? (Range){0, 1} : NOWHERE;
}

static Range selected_range(id self, SEL name)
{
    (void)self, (void)name;
    return (Range){0, 0};
}

static id no_attributes(id self, SEL name)
{
    (void)self, (void)name;
    return SEND(id)(CLASS("NSArray"), NAME("array"));
}

static id no_text(id self, SEL name, Range range, Range *actual)
{
    (void)self, (void)name, (void)range, (void)actual;
    return NULL;
}

static Number no_index(id self, SEL name, CGPoint point)
{
    (void)self, (void)name, (void)point;
    return 0;
}

// Where the input method shows what there is to choose from: below the pointer, which has
// often just clicked into the text box.
static CGRect place_for_choices(id self, SEL name, Range range, Range *actual)
{
    (void)self, (void)name, (void)range, (void)actual;
    CGRect at = CGRectMake((CGFloat)(w.x / w.scale), (CGFloat)(((float)w.height - w.y) / w.scale),
                           1, 20);
    return SEND_FOR_STRUCT(CGRect, CGRect)(w.window, NAME("convertRectToScreen:"), at);
}

static void do_command(id self, SEL name, SEL command)
{
    (void)self, (void)name, (void)command; // the key does that, see on_key_down
}

// ---------------------------------------------------------------- Pointer

static void find_pointer(id event)
{
    CGPoint at = SEND(CGPoint)(event, NAME("locationInWindow")); // from the bottom, in points
    w.x = (float)at.x * w.scale;
    w.y = (float)w.height - (float)at.y * w.scale;
}

static void pointer_left(void)
{
    if (w.inside)
        plat_event((Event){.type = EVENT_POINTER_LEFT});
    w.inside = false;
}

static bool on_title_bar(void)
{
    return plat.list.title_bar && w.y < TITLE_BAR_ONLY * w.scale;
}

// What the title bar usually does by itself.
static void click_title_bar(id event)
{
    if (SEND(long)(event, NAME("clickCount")) != 2) {
        SEND(void, id)(w.window, NAME("performWindowDragWithEvent:"), event);
        return;
    }
    id defaults = SEND(id)(CLASS("NSUserDefaults"), NAME("standardUserDefaults"));
    id chosen = SEND(id, id)(defaults, NAME("stringForKey:"), text_of("AppleActionOnDoubleClick"));
    const char *action = chosen ? SEND(const char *)(chosen, NAME("UTF8String")) : "Maximize";
    if (strcmp(action, "Minimize") == 0)
        SEND(void, id)(w.window, NAME("performMiniaturize:"), NULL);
    else if (strcmp(action, "None") != 0)
        SEND(void, id)(w.window, NAME("performZoom:"), NULL);
}

// - (void)mouseMoved:(NSEvent *)event, and while a button is held
static void on_mouse_move(id self, SEL name, id event)
{
    (void)self, (void)name;
    find_pointer(event);
    if (!w.pressed && on_title_bar()) {
        pointer_left();
        return;
    }
    w.inside = true;
    plat_event((Event){.type = EVENT_POINTER, .x = w.x, .y = w.y});
}

static void on_mouse_exit(id self, SEL name, id event)
{
    (void)self, (void)name, (void)event;
    if (!w.pressed) // otherwise it can still drag something
        pointer_left();
}

static void on_mouse_down(id self, SEL name, id event)
{
    (void)self, (void)name;
    find_pointer(event);
    if (on_title_bar()) {
        click_title_bar(event);
        return;
    }
    w.pressed = true;
    plat_event((Event){.type = EVENT_CLICK, .x = w.x, .y = w.y});
}

static void on_mouse_up(id self, SEL name, id event)
{
    (void)self, (void)name;
    find_pointer(event);
    if (w.pressed)
        plat_event((Event){.type = EVENT_RELEASE, .x = w.x, .y = w.y});
    w.pressed = false;
    if (w.x < 0 || w.y < 0 || w.x >= (float)w.width || w.y >= (float)w.height)
        pointer_left();
}

static void on_other_button(id self, SEL name, id event)
{
    (void)self, (void)name;
    if (SEND(long)(event, NAME("buttonNumber")) == 3)
        plat_event((Event){.type = EVENT_KEY, .key = KEY_BACK});
}

static void on_scroll(id self, SEL name, id event)
{
    (void)self, (void)name;
    // A touchpad gives points. A wheel gives lines, and more of them the faster it turns.
    bool smooth = SEND(BOOL)(event, NAME("hasPreciseScrollingDeltas"));
    float amount = (float)-SEND(CGFloat)(event, NAME("scrollingDeltaY")) * (smooth ? 1 : 10);
    Number flags = SEND(Number)(event, NAME("modifierFlags"));
    if (amount != 0)
        plat_event((Event){.type = EVENT_SCROLL, .amount = amount, .smooth = smooth,
                           .control = flags & (CONTROL | COMMAND)});
}

static void on_magnify(id self, SEL name, id event)
{
    (void)self, (void)name;
    // How much larger it gets by this event alone: 0.1 is a tenth.
    CGFloat more = SEND(CGFloat)(event, NAME("magnification"));
    find_pointer(event);
    if (more > -1)
        plat_event((Event){.type = EVENT_ZOOM, .x = w.x, .y = w.y, .zoom = (float)(1 + more),
                           .smooth = true});
}

// ---------------------------------------------------------------- View and window

static BOOL say_yes(id self, SEL name)
{
    (void)self, (void)name;
    return YES;
}

static BOOL say_yes_to(id self, SEL name, id about)
{
    (void)self, (void)name, (void)about;
    return YES;
}

// - (void)updateLayer: the system wants a frame. Also for each step while the user resizes the
// window, when it does not return to our loop.
static void on_display(id self, SEL name)
{
    (void)self, (void)name;
    if (!w.open)
        return;
    last_frame_forget(&w.last);
    plat.dirty = true;
    measure();
    // Right now, so that the frame changes together with the border of the window.
    if (w.resized && w.shown && !w.drawing && !plat.quit)
        draw_frame();
}

static void on_change(id self, SEL name, id about) // of the size, or what the title bar covers
{
    (void)self, (void)name, (void)about;
    plat.dirty = true;
}

// While the title bar of a full screen shows, it lies on top of the app, so then it is solid.
static void on_full_screen(id self, SEL name, id about)
{
    (void)self, (void)name, (void)about;
    SEND(void, BOOL)(w.window, NAME("setTitlebarAppearsTransparent:"), NO);
    plat.dirty = true;
}

static void on_full_screen_ends(id self, SEL name, id about)
{
    (void)self, (void)name, (void)about;
    SEND(void, BOOL)(w.window, NAME("setTitlebarAppearsTransparent:"), YES);
}

static void on_scale(id self, SEL name)
{
    (void)self, (void)name;
    last_frame_forget(&w.last);
    plat.dirty = true;
    if (w.open)
        measure();
}

static void on_visibility(id self, SEL name, id about)
{
    (void)self, (void)name, (void)about;
    bool visible = SEND(Number)(w.window, NAME("occlusionState")) & 2;
    if (visible && w.hidden) {
        last_frame_forget(&w.last);
        plat.dirty = true;
    }
    w.hidden = !visible;
}

static void on_focus_lost(id self, SEL name, id about)
{
    (void)self, (void)name, (void)about;
    w.command = false;
    forget_keys();
}

static BOOL on_close(id self, SEL name, id window)
{
    (void)self, (void)name, (void)window;
    plat_quit();
    return NO; // that is up to us
}

static Number on_terminate(id self, SEL name, id app)
{
    (void)self, (void)name, (void)app;
    plat_quit();
    return 0; // NSTerminateCancel: otherwise AppKit ends the program right here
}

// A program without a bundle has no icon of its own in the Dock, unless it brings one.
static void set_icon(void)
{
    extern const unsigned char app_icon_data[];
    extern const unsigned app_icon_data_size;
    id file = SEND(id, const void *, unsigned long)(CLASS("NSData"), NAME("dataWithBytes:length:"),
                                                    app_icon_data, app_icon_data_size);
    id icon = SEND(id, id)(SEND(id)(CLASS("NSImage"), NAME("alloc")), NAME("initWithData:"), file);
    if (!icon)
        return;
    SEND(void, id)(w.app, NAME("setApplicationIconImage:"), icon);
    RELEASE(icon);
}

static void on_launched(id self, SEL name, id about)
{
    (void)self, (void)name, (void)about;
    set_icon();
    // Before this, the menu of a program without a bundle may not react.
    SEND(void, BOOL)(w.app, NAME("activateIgnoringOtherApps:"), YES);
}

typedef struct {
    const char *name;
    IMP function;
    const char *types; // what it returns, self, its name, and the arguments
} Handler;

static id new_object(const char *super, const char *name, const Handler *methods, int count)
{
    Class class = objc_allocateClassPair(objc_getClass(super), name, 0);
    if (!class)
        return NULL;
    for (int i = 0; i < count; i++)
        class_addMethod(class, NAME(methods[i].name), methods[i].function, methods[i].types);
    Protocol *text_input = objc_getProtocol("NSTextInputClient");
    if (text_input)
        class_addProtocol(class, text_input);
    objc_registerClassPair(class);
    return SEND(id)((id)class, NAME("new"));
}

#define COUNT(list) (int)(sizeof(list) / sizeof *(list))
#define RANGE "{_NSRange=QQ}"
#define POINT "{CGPoint=dd}"
#define RECT "{CGRect={CGPoint=dd}{CGSize=dd}}"

static id new_view(void)
{
    static const Handler methods[] = {
        {"acceptsFirstResponder", (IMP)say_yes, "B@:"},
        {"acceptsFirstMouse:", (IMP)say_yes_to, "B@:@"},
        {"isOpaque", (IMP)say_yes, "B@:"},
        {"wantsUpdateLayer", (IMP)say_yes, "B@:"},
        {"updateLayer", (IMP)on_display, "v@:"},
        {"viewDidChangeBackingProperties", (IMP)on_scale, "v@:"},
        {"mouseMoved:", (IMP)on_mouse_move, "v@:@"},
        {"mouseDragged:", (IMP)on_mouse_move, "v@:@"},
        {"mouseEntered:", (IMP)on_mouse_move, "v@:@"},
        {"mouseExited:", (IMP)on_mouse_exit, "v@:@"},
        {"mouseDown:", (IMP)on_mouse_down, "v@:@"},
        {"mouseUp:", (IMP)on_mouse_up, "v@:@"},
        {"otherMouseDown:", (IMP)on_other_button, "v@:@"},
        {"scrollWheel:", (IMP)on_scroll, "v@:@"},
        {"magnifyWithEvent:", (IMP)on_magnify, "v@:@"},
        {"keyDown:", (IMP)on_key_down, "v@:@"},
        {"keyUp:", (IMP)on_key_up, "v@:@"},
        {"flagsChanged:", (IMP)on_flags, "v@:@"},
        {"insertText:replacementRange:", (IMP)insert_text, "v@:@" RANGE},
        {"setMarkedText:selectedRange:replacementRange:", (IMP)set_marked_text, "v@:@" RANGE RANGE},
        {"unmarkText", (IMP)unmark_text, "v@:"},
        {"hasMarkedText", (IMP)has_marked_text, "B@:"},
        {"markedRange", (IMP)marked_range, RANGE "@:"},
        {"selectedRange", (IMP)selected_range, RANGE "@:"},
        {"validAttributesForMarkedText", (IMP)no_attributes, "@@:"},
        {"attributedSubstringForProposedRange:actualRange:", (IMP)no_text, "@@:" RANGE "^" RANGE},
        {"characterIndexForPoint:", (IMP)no_index, "Q@:" POINT},
        {"firstRectForCharacterRange:actualRange:", (IMP)place_for_choices,
         RECT "@:" RANGE "^" RANGE},
        {"doCommandBySelector:", (IMP)do_command, "v@::"},
    };
    return new_object("NSView", "MangaReaderView", methods, COUNT(methods));
}

static id new_delegate(void) // of both the app and the window
{
    static const Handler methods[] = {
        {"applicationDidFinishLaunching:", (IMP)on_launched, "v@:@"},
        {"applicationShouldTerminate:", (IMP)on_terminate, "Q@:@"},
        {"applicationSupportsSecureRestorableState:", (IMP)say_yes_to, "B@:@"},
        {"windowShouldClose:", (IMP)on_close, "B@:@"},
        {"windowDidResize:", (IMP)on_change, "v@:@"},
        {"windowDidEnterFullScreen:", (IMP)on_full_screen, "v@:@"},
        {"windowWillExitFullScreen:", (IMP)on_full_screen_ends, "v@:@"},
        {"windowDidExitFullScreen:", (IMP)on_change, "v@:@"}, // the title bar is back
        {"windowDidResignKey:", (IMP)on_focus_lost, "v@:@"},
        {"windowDidChangeOcclusionState:", (IMP)on_visibility, "v@:@"},
    };
    return new_object("NSObject", "MangaReaderDelegate", methods, COUNT(methods));
}

static id add_item(id menu, const char *title, const char *action, const char *key,
                   Number modifiers)
{
    id item = SEND(id, id, SEL, id)(menu, NAME("addItemWithTitle:action:keyEquivalent:"),
                                    text_of(title), action ? NAME(action) : NULL, text_of(key));
    if (modifiers)
        SEND(void, Number)(item, NAME("setKeyEquivalentModifierMask:"), modifiers);
    return item;
}

static void add_line(id menu)
{
    SEND(void, id)(menu, NAME("addItem:"), SEND(id)(CLASS("NSMenuItem"), NAME("separatorItem")));
}

static id add_menu(id bar, const char *title)
{
    id menu = SEND(id, id)(SEND(id)(CLASS("NSMenu"), NAME("alloc")), NAME("initWithTitle:"),
                           text_of(title));
    SEND(void, id)(add_item(bar, title, NULL, "", 0), NAME("setSubmenu:"), menu);
    return menu; // never freed
}

static void make_menus(void)
{
    char text[100];
    const char *title = plat.app->title;
    id bar = NEW("NSMenu");
    id app = add_menu(bar, title); // macOS shows the name of the program instead
    snprintf(text, sizeof text, "About %s", title);
    add_item(app, text, "orderFrontStandardAboutPanel:", "", 0);
    add_line(app);
    snprintf(text, sizeof text, "Hide %s", title);
    add_item(app, text, "hide:", "h", 0);
    add_item(app, "Hide Others", "hideOtherApplications:", "h", OPTION | COMMAND);
    add_item(app, "Show All", "unhideAllApplications:", "", 0);
    add_line(app);
    snprintf(text, sizeof text, "Quit %s", title);
    add_item(app, text, "terminate:", "q", 0);

    id window = add_menu(bar, "Window");
    add_item(window, "Close", "performClose:", "w", 0);
    add_item(window, "Minimize", "performMiniaturize:", "m", 0);
    add_item(window, "Zoom", "performZoom:", "", 0);
    add_item(window, "Enter Full Screen", "toggleFullScreen:", "f", CONTROL | COMMAND);
    SEND(void, id)(w.app, NAME("setMainMenu:"), bar);
    SEND(void, id)(w.app, NAME("setWindowsMenu:"), window);
}

static void do_nothing_thread(void)
{
    // AppKit only uses locks once there was a thread of its own kind.
    id object = NEW("NSObject");
    SEND(void, SEL, id, id)(CLASS("NSThread"), NAME("detachNewThreadSelector:toTarget:withObject:"),
                            NAME("isEqual:"), object, NULL);
    RELEASE(object); // the thread keeps it
}

static void set_default(const char *name, BOOL value)
{
    id number = SEND(id, BOOL)(CLASS("NSNumber"), NAME("numberWithBool:"), value);
    id defaults = SEND(id, id, id)(CLASS("NSDictionary"), NAME("dictionaryWithObject:forKey:"),
                                   number, text_of(name));
    SEND(void, id)(SEND(id)(CLASS("NSUserDefaults"), NAME("standardUserDefaults")),
                   NAME("registerDefaults:"), defaults);
}

static bool open_window(void)
{
    const Number style = TITLED | CLOSABLE | MINIATURIZABLE | RESIZABLE | BELOW_TITLE_BAR;
    CGRect inside = CGRectMake(0, 0, plat.app->width, plat.app->height);
    id screen = SEND(id)(CLASS("NSScreen"), NAME("mainScreen"));
    if (screen) { // without the menu and the Dock
        CGRect room = SEND_FOR_STRUCT(CGRect)(screen, NAME("visibleFrame"));
        room = SEND_FOR_STRUCT(CGRect, CGRect, Number)(
            CLASS("NSWindow"), NAME("contentRectForFrameRect:styleMask:"), room, style);
        inside.size.width = fmin(inside.size.width, room.size.width);
        inside.size.height = fmin(inside.size.height, room.size.height);
    }
    w.window = SEND(id, CGRect, Number, Number, BOOL)(
        SEND(id)(CLASS("NSWindow"), NAME("alloc")),
        NAME("initWithContentRect:styleMask:backing:defer:"), inside, style, 2, NO); // buffered
    w.view = new_view();
    id delegate = SEND(id)(w.app, NAME("delegate"));
    if (!w.window || !w.view || !delegate)
        return false;
    SEND(void, BOOL)(w.window, NAME("setReleasedWhenClosed:"), NO);
    SEND(void, BOOL)(w.window, NAME("setRestorable:"), NO);
    SEND(void, long)(w.window, NAME("setTabbingMode:"), 2);               // no tabs
    SEND(void, Number)(w.window, NAME("setCollectionBehavior:"), 1 << 7); // can fill the screen
    SEND(void, id)(w.window, NAME("setTitle:"), text_of(plat.app->title));
    SEND(void, BOOL)(w.window, NAME("setTitlebarAppearsTransparent:"), YES);
    SEND(void, long)(w.window, NAME("setTitleVisibility:"), 1); // hidden, but not in menus
    if (SEND(BOOL, SEL)(w.window, NAME("respondsToSelector:"), NAME("setTitlebarSeparatorStyle:")))
        SEND(void, long)(w.window, NAME("setTitlebarSeparatorStyle:"), 1); // none
    // Both renderers give these, and the glass asks the window.
    SEND(void, id)(w.window, NAME("setColorSpace:"),
                   SEND(id)(CLASS("NSColorSpace"), NAME("sRGBColorSpace")));

    SEND(void, BOOL)(w.view, NAME("setWantsLayer:"), YES);
    SEND(void, long)(w.view, NAME("setLayerContentsRedrawPolicy:"), 2); // while it is resized
    // Tells of the pointer while the window has the keyboard, wherever the view is.
    id area = SEND(id, CGRect, Number, id, id)(
        SEND(id)(CLASS("NSTrackingArea"), NAME("alloc")),
        NAME("initWithRect:options:owner:userInfo:"), CGRectMake(0, 0, 0, 0),
        0x01 | 0x02 | 0x20 | 0x200, // enters and exits, moves, key window, visible part
        w.view, NULL);
    SEND(void, id)(w.view, NAME("addTrackingArea:"), area);
    RELEASE(area);
    SEND(void, id)(w.window, NAME("setContentView:"), w.view);
    SEND(BOOL, id)(w.window, NAME("makeFirstResponder:"), w.view);
    SEND(void, id)(w.window, NAME("setDelegate:"), delegate);
    SEND(void)(w.window, NAME("center"));
    return true;
}

static bool open_app(void)
{
    w.app = SEND(id)(CLASS("NSApplication"), NAME("sharedApplication"));
    id delegate = new_delegate();
    if (!w.app || !delegate)
        return false;
    do_nothing_thread();
    SEND(void, id)(w.app, NAME("setDelegate:"), delegate);
    SEND(BOOL, long)(w.app, NAME("setActivationPolicy:"), 0); // with a menu and in the Dock
    set_default("ApplePressAndHoldEnabled", NO); // a letter that is held repeats
    make_menus();
    SEND(void)(w.app, NAME("finishLaunching"));
    return true;
}

// ---------------------------------------------------------------- Loop

// While the user resizes the window, or has a menu open, AppKit does not return to our loop.
static void on_timer(CFRunLoopTimerRef timer, void *info)
{
    (void)timer, (void)info;
    void *pool = objc_autoreleasePoolPush();
    take_turn();
    objc_autoreleasePoolPop(pool);
}

static id wait_until(void) // an NSDate
{
    double seconds = -1;
    int limit = plat_wait_limit();
    if (limit >= 0)
        seconds = limit / 1000.0;
    uint64_t now = plat_now_ns();
    if (plat.dirty && !w.hidden && now < w.next_frame) {
        double left = (double)(w.next_frame - now) / 1e9;
        seconds = seconds < 0 || left < seconds ? left : seconds;
    }
    if (seconds < 0)
        return SEND(id)(CLASS("NSDate"), NAME("distantFuture"));
    return SEND(id, double)(CLASS("NSDate"), NAME("dateWithTimeIntervalSinceNow:"), seconds);
}

static id next_event(id until)
{
    return SEND(id, Number, id, CFStringRef, BOOL)(
        w.app, NAME("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until,
        NSDefaultRunLoopMode, YES);
}

static void run(void)
{
    while (!plat.quit) {
        void *pool = objc_autoreleasePoolPush();
        id now = SEND(id)(CLASS("NSDate"), NAME("distantPast"));
        id until = take_turn() ? now : wait_until();
        if (!plat.dirty)
            RELEASE(w.drawable); // not to keep it from the system for a long time
        for (id event; !plat.quit && (event = next_event(until)); until = now)
            SEND(void, id)(w.app, NAME("sendEvent:"), event);
        objc_autoreleasePoolPop(pool);
    }
}

int macos_run(void)
{
    void *pool = objc_autoreleasePoolPush();
    if (!open_app() || !open_window() || !present_init(w.view)) {
        fprintf(stderr, "manga-reader: could not open a window\n");
        return EXIT_FAILURE;
    }
    plat_set_poke(poke);
    if (!plat.app->cpu_only)
        gpu_start();
    CFRunLoopTimerRef timer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent(), 1 / 60.0, 0,
                                                   0, on_timer, NULL);
    CFRunLoopAddTimer(CFRunLoopGetMain(), timer, NSEventTrackingRunLoopMode);
    w.open = plat.dirty = true;
    draw_frame(); // also shows the window
    run();

    w.open = false;
    plat_set_poke(NULL);
    CFRunLoopTimerInvalidate(timer);
    CFRelease(timer);
    // Take the window away first: if the GPU is still loading, we have to wait.
    SEND(void, id)(w.window, NAME("orderOut:"), NULL);
    SEND(void)(CLASS("CATransaction"), NAME("flush"));
    SEND(void, id)(w.window, NAME("setDelegate:"), NULL);
    if (w.state != GPU_ACTIVE)
        present_shutdown();
    gpu_shutdown();
    glass_layers_free(&w.glass);
    last_frame_free(&w.last);
    objc_autoreleasePoolPop(pool);
    return w.failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
