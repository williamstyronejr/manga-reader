// Native X11 backend. Like that for Wayland, it shows a CPU-drawn frame while a second thread
// loads the GPU driver. The libraries of X11 are loaded at runtime, because most people have
// Wayland and should not wait for them.
#include "gpu_egl.h"
#include "last_frame.h"
#include "linux_keys.h"
#include "platform_internal.h"
#include "render_cpu.h"
#include "render_gl.h"
#include "touch.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <locale.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <EGL/eglext.h>
#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/extensions/XInput2.h>
#include <X11/keysym.h>

enum {
    WHEEL_STEP = 120,      // logical units per click of the wheel
    CODE_OFFSET = 8,       // from the codes in linux/input-event-codes.h to those of X11
    MAX_CODE = 256,
    BUTTON_BACK = 8,       // the one on the side of a mouse
    MAX_AXES = 32,
    MAX_PASTE = 64 * 1024,
};
// How often to redraw while the GPU is loading, see platform_wayland.c.
#define LOADING_FRAME_NS 150000000u
// Nothing else limits how many frames the CPU draws. The GPU waits for the screen, except with
// some drivers.
#define CPU_FRAME_NS 16000000u
#define GPU_FRAME_NS 4000000u
// Steps of a wheel are told from a touchpad by being whole ones, without any parts of one just
// before.
#define PARTS_NS 300000000u

#define X11_FUNCTIONS(X)                                                                  \
    X(XCloseDisplay)                                                                      \
    X(XCloseIM)                                                                           \
    X(XConvertSelection)                                                                  \
    X(XCreateColormap)                                                                    \
    X(XCreateFontCursor)                                                                  \
    X(XCreateGC)                                                                          \
    X(XCreateIC)                                                                          \
    X(XCreateImage)                                                                       \
    X(XCreateWindow)                                                                      \
    X(XDefineCursor)                                                                      \
    X(XDestroyIC)                                                                         \
    X(XDestroyWindow)                                                                     \
    X(XFilterEvent)                                                                       \
    X(XFlush)                                                                             \
    X(XFree)                                                                              \
    X(XFreeEventData)                                                                     \
    X(XGetEventData)                                                                      \
    X(XGetWindowProperty)                                                                 \
    X(XInitThreads)                                                                       \
    X(XInternAtoms)                                                                       \
    X(XLookupString)                                                                      \
    X(XMapWindow)                                                                         \
    X(XMatchVisualInfo)                                                                   \
    X(XNextEvent)                                                                         \
    X(XOpenDisplay)                                                                       \
    X(XOpenIM)                                                                            \
    X(XPending)                                                                           \
    X(XPutImage)                                                                          \
    X(XQueryExtension)                                                                    \
    X(XSelectInput)                                                                       \
    X(XSendEvent)                                                                         \
    X(XSetErrorHandler)                                                                   \
    X(XSetICFocus)                                                                        \
    X(XSetIMValues)                                                                       \
    X(XSetLocaleModifiers)                                                                \
    X(XSetWMProperties)                                                                   \
    X(XSetWMProtocols)                                                                    \
    X(XStoreName)                                                                         \
    X(XChangeProperty)                                                                    \
    X(XSync)                                                                              \
    X(XUnsetICFocus)                                                                      \
    X(XkbKeycodeToKeysym)                                                                 \
    X(XkbSetDetectableAutoRepeat)                                                         \
    X(Xutf8LookupString)
#define XI_FUNCTIONS(X)                                                                   \
    X(XIFreeDeviceInfo)                                                                   \
    X(XIQueryDevice)                                                                      \
    X(XIQueryVersion)                                                                     \
    X(XISelectEvents)
#define DECLARE(name) __typeof__(&name) name;

#define ATOMS(X)                                                                          \
    X(WM_PROTOCOLS)                                                                       \
    X(WM_DELETE_WINDOW)                                                                   \
    X(_NET_WM_PING)                                                                       \
    X(_NET_WM_PID)                                                                        \
    X(_NET_WM_NAME)                                                                       \
    X(UTF8_STRING)                                                                        \
    X(CLIPBOARD)                                                                          \
    X(INCR)                                                                               \
    X(MANGA_READER_PASTE)
#define NUMBER(name) ATOM_##name,
#define NAME(name) #name,
enum { ATOMS(NUMBER) ATOM_COUNT };

// What a wheel or a touchpad turns when it scrolls down.
typedef struct {
    int device, number;
    double increment; // for one step
    double value;
    uint64_t parts_at; // when it last moved by less than a step
} Axis;

static struct {
    X11_FUNCTIONS(DECLARE)
} x;
static struct {
    XI_FUNCTIONS(DECLARE)
} xi;

static struct {
    int input_opcode; // of events from the extension for touch, touchpads and so on, or 0

    Display *display;
    Display *gpu_display; // of its own, because another thread loads the driver
    Window root, window;
    Visual *visual;
    GC gc;
    Atom atoms[ATOM_COUNT];
    bool has_cursor;

    int width, height; // pixels
    float scale;
    bool mapped;
    bool resized;
    uint64_t next_frame; // not before then, unless resized; ns
    LastFrame last;      // drawn by the GPU
    int gpu_width, gpu_height; // that the GPU knows of
    uint32_t *pixels;    // drawn by the CPU
    size_t capacity;     // of that, in pixels
    bool failed;

    float x, y; // pointer, in pixels
    bool inside, held; // the pointer is in the window; the main button is down
    float pinched;     // by how much since two fingers were put on the touchpad
    Axis axes[MAX_AXES];
    int axis_count;

    bool down[MAX_CODE];
    uint32_t mute; // the key that has opened a text box is not meant to type into it
    bool focused, typing;
    XIM im; // input method; not before something is typed
    XIC ic;
    bool im_tried;

    Time time; // of the last event that has one
    bool pasting; // in several parts
    char *pasted;
    size_t pasted_size;

    int wake[2]; // written to by other threads to interrupt poll()
} w;

static void fail(const char *message)
{
    fprintf(stderr, "manga-reader: %s\n", message);
    w.failed = true;
    plat_quit();
}

// ---------------------------------------------------------------- Drawing

// On the thread that loads the GPU driver.
static void *connect_gpu(void)
{
    w.gpu_display = x.XOpenDisplay(NULL);
    return w.gpu_display;
}

static void finish_loading(void)
{
    gpu_finish_loading();
    w.next_frame = 0;
    plat.dirty = true;
}

static bool should_draw(void)
{
    if (!plat.dirty || !w.mapped)
        return false;
    return w.resized || plat_now_ns() >= w.next_frame;
}

static bool draw_with_cpu(void)
{
    size_t need = (size_t)w.width * (size_t)w.height;
    if (need > w.capacity) {
        free(w.pixels);
        w.pixels = malloc(need * sizeof *w.pixels);
        w.capacity = w.pixels ? need : 0;
    }
    if (!w.pixels)
        return false;
    cpu_render(&plat.list, w.pixels, w.width);
    XImage *image = x.XCreateImage(w.display, w.visual, 24, ZPixmap, 0, (char *)w.pixels,
                                     (unsigned)w.width, (unsigned)w.height, 32, w.width * 4);
    if (!image)
        return false;
    x.XPutImage(w.display, w.window, w.gc, image, 0, 0, 0, 0, (unsigned)w.width,
                  (unsigned)w.height);
    x.XFree(image); // only the description; the pixels are ours
    x.XFlush(w.display);
    return true;
}

static bool draw_with_gpu(void)
{
    bool stale = false;
    if (w.gpu_width != w.width || w.gpu_height != w.height) {
        // The driver finds out about the new size by itself. This makes it look now; if it
        // still does not know, there has to be another frame.
        gpu_get_size(&w.gpu_width, &w.gpu_height);
        stale = w.gpu_width != w.width || w.gpu_height != w.height;
    }
    if (gl_render(&plat.list) && !stale) {
        last_frame_set(&w.last, &plat.list);
    } else {
        last_frame_forget(&w.last);
        plat.dirty = true;
    }
    return gpu_swap();
}

static void draw_frame(void)
{
    uint64_t start = plat_now_ns();
    plat_build_frame(w.width, w.height, w.scale);
    w.resized = false;
    w.next_frame = start + (gpu_state() == GPU_ACTIVE    ? GPU_FRAME_NS
                            : gpu_state() == GPU_LOADING ? LOADING_FRAME_NS
                                                         : CPU_FRAME_NS);
    if (gpu_state() == GPU_ACTIVE && last_frame_is(&w.last, &plat.list)) {
        w.next_frame = start + CPU_FRAME_NS;
        return;
    }
    if (gpu_state() == GPU_LOADED) {
        // What the CPU has drawn must not arrive after the first frame of the GPU.
        x.XSync(w.display, False);
        if (gpu_take_over((EGLNativeWindowType)w.window, true)) {
            free(w.pixels);
            w.pixels = NULL;
            w.capacity = 0;
        }
    }
    if (gpu_state() == GPU_ACTIVE ? !draw_with_gpu() : !draw_with_cpu()) {
        fail(gpu_state() == GPU_ACTIVE ? "the GPU stopped responding"
                                       : "could not draw the window");
        return;
    }
    if (plat.app->presented)
        plat.app->presented(gpu_state() == GPU_ACTIVE, gpu_state() != GPU_LOADING);
}

// Desktops say how large things should be as a resource of the name Xft.dpi, where 96 is the
// usual size.
static float read_scale(void)
{
    Atom type;
    int format;
    unsigned long count, rest;
    unsigned char *text = NULL;
    float scale = 1;
    if (x.XGetWindowProperty(w.display, w.root, XA_RESOURCE_MANAGER, 0, 100000, False, XA_STRING,
                               &type, &format, &count, &rest, &text) == Success && text) {
        const char *found = format == 8 ? strstr((const char *)text, "Xft.dpi:") : NULL;
        float dpi = found ? strtof(found + strlen("Xft.dpi:"), NULL) : 0;
        if (dpi >= 48 && dpi <= 960)
            scale = dpi / 96;
    }
    if (text)
        x.XFree(text);
    return scale;
}

// ---------------------------------------------------------------- Pointer

static void pointer_moved(float to_x, float to_y)
{
    w.x = to_x;
    w.y = to_y;
    plat_event((Event){.type = EVENT_POINTER, .x = to_x, .y = to_y});
}

static void pointer_left(void)
{
    w.inside = false;
    plat_event((Event){.type = EVENT_POINTER_LEFT});
}

static void button_changed(unsigned button, bool pressed, bool control)
{
    if (button == Button1) {
        w.held = pressed;
        plat_event((Event){.type = pressed ? EVENT_CLICK : EVENT_RELEASE, .x = w.x, .y = w.y});
        if (!pressed && !w.inside)
            pointer_left();
    } else if (pressed && (button == Button4 || button == Button5)) { // the wheel
        plat_event((Event){.type = EVENT_SCROLL, .control = control,
                           .amount = button == Button4 ? -WHEEL_STEP : WHEEL_STEP});
    } else if (pressed && button == BUTTON_BACK) {
        plat_event((Event){.type = EVENT_KEY, .key = KEY_BACK});
    }
}

// Scrolling comes as a number that grows. Where it stands is only known by asking, also after
// the pointer was elsewhere.
static void find_axes(void)
{
    int count = 0;
    w.axis_count = 0;
    XIDeviceInfo *devices = xi.XIQueryDevice(w.display, XIAllDevices, &count);
    for (int i = 0; devices && i < count; i++) {
        const XIDeviceInfo *device = &devices[i];
        for (int k = 0; k < device->num_classes && w.axis_count < MAX_AXES; k++) {
            const XIScrollClassInfo *scroll = (const XIScrollClassInfo *)device->classes[k];
            if (scroll->type != XIScrollClass || scroll->scroll_type != XIScrollTypeVertical ||
                scroll->increment == 0)
                continue;
            Axis *axis = &w.axes[w.axis_count++];
            *axis = (Axis){.device = device->deviceid, .number = scroll->number,
                           .increment = scroll->increment};
            for (int n = 0; n < device->num_classes; n++) {
                const XIValuatorClassInfo *valuator =
                    (const XIValuatorClassInfo *)device->classes[n];
                if (valuator->type == XIValuatorClass && valuator->number == scroll->number)
                    axis->value = valuator->value;
            }
        }
    }
    if (devices)
        xi.XIFreeDeviceInfo(devices);
}

static void scrolled(Axis *axis, double value, bool control)
{
    double steps = (value - axis->value) / axis->increment;
    uint64_t now = plat_now_ns();
    axis->value = value;
    if (steps == 0 || fabs(steps) > 1000)
        return;
    // Wheels with finer steps count 120 for each click.
    bool fine_wheel = fabs(axis->increment) == 120;
    if (!fine_wheel && fabs(steps - round(steps)) > 1e-3)
        axis->parts_at = now;
    bool smooth = axis->parts_at && now - axis->parts_at < PARTS_NS;
    // For touchpads, libinput says that a step is 15 units, and Xwayland that 10 are 1.
    double unit = !smooth ? WHEEL_STEP : fabs(axis->increment) > 1 ? 15 : 10;
    plat_event((Event){.type = EVENT_SCROLL, .amount = (float)(steps * unit), .smooth = smooth,
                       .control = control});
}

static void on_valuators(const XIDeviceEvent *event)
{
    const double *value = event->valuators.values;
    for (int i = 0; i < event->valuators.mask_len * 8; i++) {
        if (!XIMaskIsSet(event->valuators.mask, i))
            continue;
        for (int k = 0; k < w.axis_count; k++)
            if (w.axes[k].device == event->sourceid && w.axes[k].number == i)
                scrolled(&w.axes[k], *value, event->mods.effective & ControlMask);
        value++;
    }
}

static void on_input_event(int type, const void *data)
{
    const XIDeviceEvent *event = data;
    switch (type) {
    case XI_Motion:
        w.time = event->time;
        if (event->flags & XIPointerEmulated)
            break;
        if ((float)event->event_x != w.x || (float)event->event_y != w.y)
            pointer_moved((float)event->event_x, (float)event->event_y);
        on_valuators(event);
        break;
    case XI_ButtonPress:
    case XI_ButtonRelease:
        w.time = event->time;
        if (event->flags & XIPointerEmulated) // for programs that do not know better
            break;
        w.x = (float)event->event_x;
        w.y = (float)event->event_y;
        button_changed((unsigned)event->detail, type == XI_ButtonPress,
                       event->mods.effective & ControlMask);
        break;
    case XI_TouchBegin:
        w.time = event->time;
        touch_down(plat_event, event->detail, (float)event->event_x, (float)event->event_y,
                   w.scale);
        break;
    case XI_TouchUpdate:
        touch_move(plat_event, event->detail, (float)event->event_x, (float)event->event_y);
        break;
    case XI_TouchEnd:
        touch_up(plat_event, event->detail);
        break;
#ifdef XI_GesturePinchBegin
    case XI_GesturePinchBegin:
        w.pinched = 1;
        break;
    case XI_GesturePinchUpdate: {
        const XIGesturePinchEvent *pinch = data;
        float scale = (float)pinch->scale;
        if (scale <= 0 || w.pinched <= 0)
            break;
        plat_event((Event){.type = EVENT_ZOOM, .x = w.x, .y = w.y, .smooth = true,
                           .zoom = scale / w.pinched});
        w.pinched = scale;
        break;
    }
#endif
    case XI_DeviceChanged:
    case XI_HierarchyChanged:
        find_axes();
        break;
    default:
        break;
    }
}

// Without this there are still the mouse and its wheel.
static void listen_to_devices(void)
{
    int event, error, major = 2, minor = 2;
    void *library = dlopen("libXi.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (!library)
        return;
#define LOAD_INPUT(name)                                                                  \
    *(void **)&xi.name = dlsym(library, #name);                                 \
    if (!xi.name)                                                                       \
        return;
    XI_FUNCTIONS(LOAD_INPUT)
#ifdef XI_GesturePinchBegin
    minor = 4;
#endif
    if (!x.XQueryExtension(w.display, "XInputExtension", &w.input_opcode, &event, &error) ||
        xi.XIQueryVersion(w.display, &major, &minor) != Success || major < 2 ||
        (major == 2 && minor < 2)) {
        w.input_opcode = 0;
        return;
    }

    unsigned char bits[XIMaskLen(XI_LASTEVENT)] = {0}, changes[XIMaskLen(XI_LASTEVENT)] = {0};
    XISetMask(bits, XI_Motion);
    XISetMask(bits, XI_ButtonPress);
    XISetMask(bits, XI_ButtonRelease);
    XISetMask(bits, XI_TouchBegin);
    XISetMask(bits, XI_TouchUpdate);
    XISetMask(bits, XI_TouchEnd);
#ifdef XI_GesturePinchBegin
    if (major > 2 || minor >= 4) {
        XISetMask(bits, XI_GesturePinchBegin);
        XISetMask(bits, XI_GesturePinchUpdate);
        XISetMask(bits, XI_GesturePinchEnd);
    }
#endif
    XIEventMask mask = {.deviceid = XIAllMasterDevices, .mask_len = sizeof bits, .mask = bits};
    xi.XISelectEvents(w.display, w.window, &mask, 1);
    XISetMask(changes, XI_DeviceChanged);
    XISetMask(changes, XI_HierarchyChanged);
    mask = (XIEventMask){.deviceid = XIAllDevices, .mask_len = sizeof changes, .mask = changes};
    xi.XISelectEvents(w.display, w.root, &mask, 1);
    find_axes();
}

// ---------------------------------------------------------------- Keyboard

static void on_im_gone(XIM im, XPointer data, XPointer more)
{
    (void)im, (void)data, (void)more;
    w.im = NULL; // along with the rest of it
    w.ic = NULL;
    w.im_tried = w.typing = false;
}

// Input methods are what people type Japanese with. They also put accents and letters together.
static void open_input_method(void)
{
    if (w.im_tried)
        return;
    w.im_tried = true;
    x.XSetLocaleModifiers("");
    w.im = x.XOpenIM(w.display, NULL, NULL, NULL);
    if (!w.im) { // the one that is asked for does not run
        x.XSetLocaleModifiers("@im=none");
        w.im = x.XOpenIM(w.display, NULL, NULL, NULL);
    }
    if (!w.im)
        return;
    XIMCallback gone = {.callback = on_im_gone};
    x.XSetIMValues(w.im, XNDestroyCallback, &gone, NULL);
    w.ic = x.XCreateIC(w.im, XNInputStyle, XIMPreeditNothing | XIMStatusNothing,
                         XNClientWindow, w.window, XNFocusWindow, w.window, NULL);
}

// It gets the keys only while there is something to type into.
static void update_typing(void)
{
    bool typing = plat.text_input && w.focused;
    if (typing)
        open_input_method();
    if (typing != w.typing && w.ic) {
        if (typing)
            x.XSetICFocus(w.ic);
        else
            x.XUnsetICFocus(w.ic);
    }
    w.typing = typing;
}

static void type(XKeyEvent *event, char *text, int size)
{
    Status status = XLookupNone;
    int length = 0;
    if (w.ic)
        length = x.Xutf8LookupString(w.ic, event, text, size - 1, NULL, &status);
    else
        length = x.XLookupString(event, text, size - 1, NULL, NULL);
    if (length < 0 || (w.ic && status != XLookupChars && status != XLookupBoth) ||
        (!w.ic && length > 0 && (unsigned char)text[0] >= 0x80)) // would be Latin-1
        length = 0;
    text[length] = 0;
    if ((unsigned char)text[0] < 0x20 || text[0] == 0x7F)
        text[0] = 0;
}

static char letter_on(const XKeyEvent *event)
{
    KeySym symbol = x.XkbKeycodeToKeysym(w.display, (KeyCode)event->keycode,
                                           XkbGroupForCoreState(event->state), 0);
    return symbol >= XK_a && symbol <= XK_z ? (char)symbol : 0;
}

static void on_key_press(XKeyEvent *event)
{
    uint32_t code = event->keycode - CODE_OFFSET; // input methods send text without a key
    bool real = event->keycode >= CODE_OFFSET && code < MAX_CODE;
    bool repeated = real && w.down[code];
    bool control = event->state & ControlMask && !(event->state & Mod1Mask);
    if (real)
        w.down[code] = true;
    if (!repeated)
        w.mute = MAX_CODE;
    else if (code == w.mute)
        return;

    if (plat.text_input && !control) {
        char text[256];
        type(event, text, sizeof text);
        if (text[0]) {
            plat_event((Event){.type = EVENT_TEXT, .text = text});
            return;
        }
    }
    if (!real)
        return;
    uint32_t meant = code;
    if (control) {
        meant = linux_key_by_letter(code, letter_on(event));
        if (meant == KEY_CODE_V && !repeated)
            plat_paste();
    }
    Key key = linux_key(meant);
    if (!control) {
        KeySym symbol = NoSymbol;
        char text[8];
        x.XLookupString(event, text, sizeof text, &symbol, NULL);
        if (symbol == XK_question)
            key = KEY_HELP;
    }
    if (!key || (key == KEY_HELP && repeated))
        return;
    bool text_input = plat.text_input;
    plat_event((Event){.type = EVENT_KEY, .key = key, .control = control});
    if (plat.text_input != text_input)
        w.mute = code;
}

static void on_key_release(const XKeyEvent *event)
{
    uint32_t code = event->keycode - CODE_OFFSET;
    if (event->keycode < CODE_OFFSET || code >= MAX_CODE)
        return;
    w.down[code] = false;
    Key key = linux_key(code);
    if (key)
        plat_event((Event){.type = EVENT_KEY_RELEASE, .key = key});
}

// ---------------------------------------------------------------- Clipboard

static void end_paste(void)
{
    free(w.pasted);
    w.pasted = NULL;
    w.pasted_size = 0;
    w.pasting = false;
}

static void start_paste(void)
{
    end_paste();
    x.XConvertSelection(w.display, w.atoms[ATOM_CLIPBOARD], w.atoms[ATOM_UTF8_STRING],
                          w.atoms[ATOM_MANGA_READER_PASTE], w.window, w.time);
}

// Takes what the other program has put down for us. Long texts come in several parts, and an
// empty one is the end.
static void take_paste(void)
{
    Atom type;
    int format;
    unsigned long count = 0, rest;
    unsigned char *part = NULL;
    if (x.XGetWindowProperty(w.display, w.window, w.atoms[ATOM_MANGA_READER_PASTE], 0, 1 << 24,
                               True, AnyPropertyType, &type, &format, &count, &rest,
                               &part) != Success)
        return end_paste();
    bool parts_follow = !w.pasting && type == w.atoms[ATOM_INCR];
    if (!parts_follow && format == 8 && count > 0 && w.pasted_size < MAX_PASTE) {
        size_t size = count < MAX_PASTE - w.pasted_size ? count : MAX_PASTE - w.pasted_size;
        char *grown = realloc(w.pasted, w.pasted_size + size + 1);
        if (grown) {
            w.pasted = grown;
            memcpy(w.pasted + w.pasted_size, part, size);
            w.pasted_size += size;
            w.pasted[w.pasted_size] = 0;
        }
    }
    if (part)
        x.XFree(part);
    if (parts_follow || (w.pasting && count > 0)) {
        w.pasting = true;
        return;
    }
    if (w.pasted_size > 0)
        plat_event((Event){.type = EVENT_PASTE, .text = w.pasted});
    end_paste();
}

// ---------------------------------------------------------------- Events

static void on_message(XClientMessageEvent *message)
{
    if (message->message_type != w.atoms[ATOM_WM_PROTOCOLS] || message->format != 32)
        return;
    Atom what = (Atom)message->data.l[0];
    if (what == w.atoms[ATOM_WM_DELETE_WINDOW]) {
        plat_quit();
    } else if (what == w.atoms[ATOM__NET_WM_PING]) { // do we still respond?
        XEvent reply = {.xclient = *message};
        reply.xclient.window = w.root;
        x.XSendEvent(w.display, w.root, False,
                       SubstructureNotifyMask | SubstructureRedirectMask, &reply);
    }
}

static void on_event(XEvent *event)
{
    bool key = event->type == KeyPress || event->type == KeyRelease;
    if (w.im && (!key || w.typing) && x.XFilterEvent(event, None))
        return;
    switch (event->type) {
    case GenericEvent:
        if (event->xcookie.extension == w.input_opcode && w.input_opcode &&
            x.XGetEventData(w.display, &event->xcookie)) {
            on_input_event(event->xcookie.evtype, event->xcookie.data);
            x.XFreeEventData(w.display, &event->xcookie);
        }
        break;
    case MotionNotify: // these three only without the extension
        w.time = event->xmotion.time;
        pointer_moved((float)event->xmotion.x, (float)event->xmotion.y);
        break;
    case ButtonPress:
    case ButtonRelease:
        w.time = event->xbutton.time;
        w.x = (float)event->xbutton.x;
        w.y = (float)event->xbutton.y;
        button_changed(event->xbutton.button, event->type == ButtonPress,
                       event->xbutton.state & ControlMask);
        break;
    case EnterNotify:
        if (!w.has_cursor) { // otherwise it is that of whatever is behind us
            w.has_cursor = true;
            x.XDefineCursor(w.display, w.window, x.XCreateFontCursor(w.display, XC_left_ptr));
        }
        w.inside = true;
        if (w.input_opcode)
            find_axes();
        pointer_moved((float)event->xcrossing.x, (float)event->xcrossing.y);
        break;
    case LeaveNotify:
        // The window manager may take the pointer for a moment, without it going anywhere.
        if (event->xcrossing.mode == NotifyGrab)
            break;
        if (w.held)
            w.inside = false; // it is still ours until the button is let go
        else
            pointer_left();
        break;
    case KeyPress:
        w.time = event->xkey.time;
        on_key_press(&event->xkey);
        break;
    case KeyRelease:
        on_key_release(&event->xkey);
        break;
    case FocusIn:
        w.focused = true;
        break;
    case FocusOut:
        w.focused = false;
        memset(w.down, 0, sizeof w.down);
        plat_event((Event){.type = EVENT_KEY_RELEASE});
        break;
    case ConfigureNotify:
        if (event->xconfigure.width != w.width || event->xconfigure.height != w.height) {
            w.width = event->xconfigure.width;
            w.height = event->xconfigure.height;
            w.resized = true;
            last_frame_forget(&w.last);
            plat.dirty = true;
        }
        break;
    case MapNotify:
        w.mapped = true;
        break;
    case UnmapNotify: // minimized, or on another workspace
        w.mapped = false;
        break;
    case Expose:
        if (event->xexpose.count == 0) {
            last_frame_forget(&w.last);
            plat.dirty = true;
        }
        break;
    case PropertyNotify:
        if (event->xproperty.window == w.root && event->xproperty.atom == XA_RESOURCE_MANAGER) {
            float scale = read_scale();
            plat.dirty = plat.dirty || scale != w.scale;
            w.scale = scale;
        } else if (w.pasting && event->xproperty.window == w.window &&
                   event->xproperty.state == PropertyNewValue &&
                   event->xproperty.atom == w.atoms[ATOM_MANGA_READER_PASTE]) {
            take_paste();
        }
        break;
    case SelectionNotify:
        if (event->xselection.property != None)
            take_paste();
        break;
    case ClientMessage:
        on_message(&event->xclient);
        break;
    default:
        break;
    }
}

// ---------------------------------------------------------------- Setup and loop

// The usual one ends the program. What can go wrong here is harmless, such as an answer to a
// program that is gone.
static int on_error(Display *display, XErrorEvent *error)
{
    (void)display, (void)error;
    return 0;
}

static bool open_display(void)
{
    const char *name = getenv("DISPLAY");
    if (!name || !*name)
        return false;
    void *library = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (!library)
        return false;
#define LOAD(name)                                                                        \
    *(void **)&x.name = dlsym(library, #name);                                        \
    if (!x.name)                                                                        \
        return false;
    X11_FUNCTIONS(LOAD)
    x.XInitThreads();
    x.XSetErrorHandler(on_error);
    w.display = x.XOpenDisplay(NULL);
    return w.display;
}

static bool create_window(void)
{
    static char *names[] = {ATOMS(NAME)};
    int screen = DefaultScreen(w.display);
    w.root = RootWindow(w.display, screen);
    x.XInternAtoms(w.display, names, ATOM_COUNT, False, w.atoms);

    XVisualInfo visual;
    if (!x.XMatchVisualInfo(w.display, screen, 24, TrueColor, &visual) ||
        visual.red_mask != 0xFF0000 || visual.blue_mask != 0xFF)
        return false;
    w.visual = visual.visual;

    w.scale = read_scale();
    w.width = (int)((float)plat.app->width * w.scale + 0.5f);
    w.height = (int)((float)plat.app->height * w.scale + 0.5f);
    if (w.width > DisplayWidth(w.display, screen))
        w.width = DisplayWidth(w.display, screen);
    if (w.height > DisplayHeight(w.display, screen))
        w.height = DisplayHeight(w.display, screen);

    XSetWindowAttributes attributes = {
        .background_pixmap = None, // it would flicker while the size changes
        .border_pixel = 0,
        .bit_gravity = NorthWestGravity,
        .colormap = x.XCreateColormap(w.display, w.root, w.visual, AllocNone),
        .event_mask = KeyPressMask | KeyReleaseMask | EnterWindowMask | LeaveWindowMask |
                      FocusChangeMask | StructureNotifyMask | ExposureMask | PropertyChangeMask |
                      PointerMotionMask | ButtonPressMask | ButtonReleaseMask,
    };
    w.window = x.XCreateWindow(w.display, w.root, 0, 0, (unsigned)w.width, (unsigned)w.height, 0,
                                 24, InputOutput, w.visual,
                                 CWBackPixmap | CWBorderPixel | CWBitGravity | CWColormap |
                                     CWEventMask, &attributes);
    w.gc = x.XCreateGC(w.display, w.window, 0, NULL);
    x.XSelectInput(w.display, w.root, PropertyChangeMask); // for the scale

    char class[] = "manga-reader";
    XClassHint class_hint = {.res_name = class, .res_class = class};
    XWMHints hints = {.flags = InputHint | StateHint, .input = True, .initial_state = NormalState};
    XSizeHints size = {.flags = PMinSize, .min_width = 200, .min_height = 200};
    x.XStoreName(w.display, w.window, plat.app->title);
    x.XChangeProperty(w.display, w.window, w.atoms[ATOM__NET_WM_NAME],
                        w.atoms[ATOM_UTF8_STRING], 8, PropModeReplace,
                        (const unsigned char *)plat.app->title, (int)strlen(plat.app->title));
    x.XSetWMProperties(w.display, w.window, NULL, NULL, NULL, 0, &size, &hints, &class_hint);
    long process = getpid();
    x.XChangeProperty(w.display, w.window, w.atoms[ATOM__NET_WM_PID], XA_CARDINAL, 32,
                        PropModeReplace, (const unsigned char *)&process, 1);
    Atom protocols[] = {w.atoms[ATOM_WM_DELETE_WINDOW], w.atoms[ATOM__NET_WM_PING]};
    x.XSetWMProtocols(w.display, w.window, protocols, 2);
    // Otherwise a key that is held looks as if it was pressed again and again.
    x.XkbSetDetectableAutoRepeat(w.display, True, NULL);
    listen_to_devices();
    x.XMapWindow(w.display, w.window);
    return true;
}

static void wait_events(void)
{
    int timeout = plat_wait_limit();
    if (plat.dirty && w.mapped) {
        uint64_t now = plat_now_ns();
        int left = now < w.next_frame ? (int)((w.next_frame - now) / 1000000) + 1 : 0;
        timeout = timeout < 0 || left < timeout ? left : timeout;
    }
    struct pollfd fds[3] = {
        {.fd = ConnectionNumber(w.display), .events = POLLIN},
        {.fd = gpu_wait_fd(), .events = POLLIN},
        {.fd = w.wake[0], .events = POLLIN},
    };
    if (poll(fds, 3, timeout) <= 0)
        return;
    if (fds[1].revents)
        finish_loading();
    if (fds[2].revents) {
        char drain[64];
        while (read(w.wake[0], drain, sizeof drain) > 0)
            ;
    }
}

static void poke(void)
{
    // If the pipe is full, poll() is going to wake up anyway.
    if (write(w.wake[1], "", 1) < 0)
        return;
}

bool x11_run(int *exit_code)
{
    w.mute = MAX_CODE;
    if (!open_display())
        return false;
    setlocale(LC_CTYPE, ""); // input methods need it
    if (!create_window() || pipe(w.wake) != 0) {
        x.XCloseDisplay(w.display);
        return false;
    }
    for (int i = 0; i < 2; i++)
        fcntl(w.wake[i], F_SETFL, O_NONBLOCK);
    plat_set_poke(poke);
    x.XFlush(w.display); // let the others work while we continue
    if (!plat.app->cpu_only) {
        XVisualInfo visual;
        x.XMatchVisualInfo(w.display, DefaultScreen(w.display), 24, TrueColor, &visual);
        gpu_start(EGL_PLATFORM_X11_KHR, connect_gpu, (EGLint)visual.visualid);
    }

    while (!plat.quit) {
        plat_check_wake();
        if (plat.paste) {
            plat.paste = false;
            start_paste();
        }
        update_typing();
        if (x.XPending(w.display) > 0) { // this also sends what is waiting
            XEvent event;
            x.XNextEvent(w.display, &event);
            on_event(&event);
        } else if (should_draw()) {
            draw_frame();
        } else {
            wait_events();
        }
    }

    plat_set_poke(NULL);
    end_paste();
    close(w.wake[0]);
    close(w.wake[1]);
    if (w.ic)
        x.XDestroyIC(w.ic);
    if (w.im)
        x.XCloseIM(w.im);
    gpu_shutdown();
    last_frame_free(&w.last);
    free(w.pixels);
    x.XDestroyWindow(w.display, w.window);
    if (w.gpu_display)
        x.XCloseDisplay(w.gpu_display);
    x.XCloseDisplay(w.display);
    *exit_code = w.failed ? EXIT_FAILURE : EXIT_SUCCESS;
    return true;
}
