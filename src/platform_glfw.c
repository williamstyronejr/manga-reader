// The former window of every system, in case something is wrong with the native ones: see
// MANGA_GLFW in CMakeLists.txt. Draws with OpenGL, or with the CPU if that is not available.
#include "platform_internal.h"
#include "present.h"
#include "render_cpu.h"
#include "render_gl.h"

#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#include "touch.h"
#define GLFW_EXPOSE_NATIVE_WIN32
#elif defined(__APPLE__)
#include "gestures_macos.h"
#include "glass_macos.h"
#define GLFW_EXPOSE_NATIVE_COCOA
#else
#define GLFW_EXPOSE_NATIVE_WAYLAND
#define GLFW_EXPOSE_NATIVE_X11
#endif
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#ifdef _WIN32
#include <windowsx.h>
#endif

static struct {
    GLFWwindow *window;
    bool gpu;
    bool failed;
    float x, y; // pointer, in pixels
    uint64_t ignore_text; // until then, unless another key comes first: see on_char
    bool repeated;        // the last key is being held
} g;

static NativeWindow native_window(void)
{
#ifdef _WIN32
    return (NativeWindow){.window = glfwGetWin32Window(g.window)};
#elif defined(__APPLE__)
    return (NativeWindow){.window = glfwGetCocoaView(g.window)};
#else
    if (glfwGetPlatform() == GLFW_PLATFORM_WAYLAND)
        return (NativeWindow){.window = glfwGetWaylandWindow(g.window),
                              .display = glfwGetWaylandDisplay()};
    return (NativeWindow){.display = glfwGetX11Display(), .x11 = glfwGetX11Window(g.window)};
#endif
}

#ifdef __APPLE__
// Draws the frame with the glass of the system, if the app wants it and it is there.
static bool draw_with_system_glass(void)
{
    static GlassLayers layers;
    static uint32_t *pixels;
    static size_t capacity;
    static bool told;
    const DrawList *list = &plat.list;
    int width, height; // in points
    glfwGetWindowSize(g.window, &width, &height);
    if (list->system_glass && !glass_available() && !told) {
        fprintf(stderr, "manga-reader: only macOS 26 and later have Apple's glass, "
                        "so this is the app's own\n");
        told = true;
    }
    if (!list->system_glass || !glass_available() || !glass_split(&layers, list) ||
        !glass_begin(native_window().window, width, height, list)) {
        glass_forget(&layers);
        glass_hide();
        return false;
    }
    bool complete = true;
    for (int i = 0; i < layers.count; i++) {
        const GlassLayer *layer = &layers.layers[i];
        size_t need = (size_t)layer->w * (size_t)layer->h;
        bool changed = need && !layer->same;
        if (changed && need > capacity) {
            free(pixels);
            pixels = malloc(need * sizeof *pixels);
            capacity = pixels ? need : 0;
        }
        if (changed && pixels)
            complete = gl_render_part(&layer->on_top, layer->x, layer->y, layer->w, layer->h,
                                      pixels) && complete;
        glass_put(i, layer, changed ? pixels : NULL);
    }
    glass_end(layers.count);
    if (!gl_render(&layers.below) || !complete)
        plat.dirty = true;
    return true;
}
#else
static bool draw_with_system_glass(void)
{
    return false;
}
#endif

static void draw_frame(void)
{
    int width, height;
    float scale;
    glfwGetFramebufferSize(g.window, &width, &height);
    glfwGetWindowContentScale(g.window, &scale, NULL);
    plat.dirty = false;
    if (width <= 0 || height <= 0)
        return; // minimized

    if (g.gpu) {
        plat_build_frame(width, height, scale);
        if (!draw_with_system_glass() && !gl_render(&plat.list))
            plat.dirty = true;
        glfwSwapBuffers(g.window);
    } else {
        int stride;
        uint32_t *pixels = present_acquire(width, height, &stride);
        if (!pixels) {
            fprintf(stderr, "manga-reader: could not get a %dx%d window buffer\n", width, height);
            g.failed = true;
            plat_quit();
            return;
        }
        plat_build_frame(width, height, scale);
        cpu_render(&plat.list, pixels, stride);
        present_commit(width, height);
    }
    if (plat.app->presented)
        plat.app->presented(g.gpu, true);
}

static void on_error(int code, const char *message)
{
    fprintf(stderr, "manga-reader: GLFW error 0x%x: %s\n", (unsigned)code, message);
}

// Draws immediately instead of just marking the window dirty: Windows and macOS
// run their own event loop during a live resize, so ours is not running.
static void on_refresh(GLFWwindow *window)
{
    (void)window;
    draw_frame();
}

static void on_framebuffer_size(GLFWwindow *window, int width, int height)
{
    (void)window, (void)width, (void)height;
    plat.dirty = true;
}

static void on_cursor(GLFWwindow *window, double x, double y)
{
    // The cursor position counts in window units, which are not always pixels.
    int window_width, window_height, width, height;
    glfwGetWindowSize(window, &window_width, &window_height);
    glfwGetFramebufferSize(window, &width, &height);
    if (window_width <= 0 || window_height <= 0)
        return;
    g.x = (float)(x * width / window_width);
    g.y = (float)(y * height / window_height);
    plat_event((Event){.type = EVENT_POINTER, .x = g.x, .y = g.y});
}

static void on_cursor_enter(GLFWwindow *window, int entered)
{
    (void)window;
    if (!entered)
        plat_event((Event){.type = EVENT_POINTER_LEFT});
}

static void on_button(GLFWwindow *window, int button, int action, int mods)
{
    (void)window, (void)mods;
    if (button == GLFW_MOUSE_BUTTON_LEFT)
        plat_event((Event){.type = action == GLFW_PRESS ? EVENT_CLICK : EVENT_RELEASE,
                           .x = g.x, .y = g.y});
    else if (button == GLFW_MOUSE_BUTTON_4 && action == GLFW_PRESS)
        plat_event((Event){.type = EVENT_KEY, .key = KEY_BACK});
}

static void on_scroll(GLFWwindow *window, double dx, double dy)
{
    (void)dx;
    // GLFW does not say what the numbers mean: on macOS and Wayland a touchpad
    // gives tenths of a unit moved, otherwise 1 is one step of the wheel.
    int platform = glfwGetPlatform();
    bool smooth = platform == GLFW_PLATFORM_COCOA ||
                  (platform == GLFW_PLATFORM_WAYLAND && dy != (double)(int)dy);
    plat_event((Event){.type = EVENT_SCROLL, .amount = (float)-dy * (smooth ? 10 : 120),
                       .smooth = smooth,
                       .control = glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ||
                                  glfwGetKey(window, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS});
}

static Key translate_key(int code)
{
    switch (code) {
    case GLFW_KEY_LEFT: return KEY_LEFT;
    case GLFW_KEY_RIGHT: return KEY_RIGHT;
    case GLFW_KEY_UP: return KEY_UP;
    case GLFW_KEY_DOWN: return KEY_DOWN;
    case GLFW_KEY_PAGE_UP: return KEY_PAGE_UP;
    case GLFW_KEY_SPACE:
    case GLFW_KEY_PAGE_DOWN: return KEY_PAGE_DOWN;
    case GLFW_KEY_HOME: return KEY_HOME;
    case GLFW_KEY_END: return KEY_END;
    case GLFW_KEY_KP_ENTER:
    case GLFW_KEY_ENTER: return KEY_ENTER;
    case GLFW_KEY_BACKSPACE: return KEY_BACKSPACE;
    case GLFW_KEY_DELETE: return KEY_DELETE;
    case GLFW_KEY_ESCAPE: return KEY_BACK;
    case GLFW_KEY_F1: return KEY_HELP;
    case GLFW_KEY_F5: return KEY_F5;
    case GLFW_KEY_EQUAL:
    case GLFW_KEY_KP_ADD: return KEY_ZOOM_IN;
    case GLFW_KEY_MINUS:
    case GLFW_KEY_KP_SUBTRACT: return KEY_ZOOM_OUT;
    case GLFW_KEY_0:
    case GLFW_KEY_KP_0: return KEY_ZOOM_RESET;
    case GLFW_KEY_1: return KEY_1;
    case GLFW_KEY_2: return KEY_2;
    case GLFW_KEY_3: return KEY_3;
    case GLFW_KEY_A: return KEY_A;
    case GLFW_KEY_D: return KEY_D;
    case GLFW_KEY_F: return KEY_F;
    case GLFW_KEY_L: return KEY_L;
    case GLFW_KEY_O: return KEY_O;
    case GLFW_KEY_R: return KEY_R;
    case GLFW_KEY_S: return KEY_S;
    case GLFW_KEY_T: return KEY_T;
    default: return KEY_NONE;
    }
}

static bool types_something(int code)
{
    return (code >= GLFW_KEY_SPACE && code <= GLFW_KEY_WORLD_2) ||
           (code >= GLFW_KEY_KP_0 && code <= GLFW_KEY_KP_EQUAL && code != GLFW_KEY_KP_ENTER);
}

static void on_key(GLFWwindow *window, int code, int scancode, int action, int mods)
{
    (void)window;
    if (action == GLFW_RELEASE) { // also when the window loses the keyboard
        Key up = translate_key(code);
        if (up)
            plat_event((Event){.type = EVENT_KEY_RELEASE, .key = up});
        return;
    }
    g.ignore_text = 0;
    g.repeated = action == GLFW_REPEAT;
    // Windows reports the right Alt key, which many layouts need to type, as both.
    bool control = mods & (GLFW_MOD_CONTROL | GLFW_MOD_SUPER) && !(mods & GLFW_MOD_ALT);
    if (control && types_something(code)) {
        // Codes are places on the keyboard. This goes by the letter that is there.
        const char *name = glfwGetKeyName(code, scancode);
        if (name && !name[1] && name[0] >= 'a' && name[0] <= 'z')
            code = GLFW_KEY_A + name[0] - 'a';
    }
    if (code == GLFW_KEY_V && control && action == GLFW_PRESS)
        plat_paste();
    Key key = translate_key(code);
    if (key == KEY_HELP && g.repeated)
        return;
    // In some layouts the question mark is where others have the minus.
    if (key == KEY_ZOOM_OUT && mods & GLFW_MOD_SHIFT && code == GLFW_KEY_MINUS)
        return;
    if (!key || (plat.text_input && !control && types_something(code)))
        return;
    bool before = plat.text_input;
    plat_event((Event){.type = EVENT_KEY, .key = key, .control = control});
    if (plat.text_input && !before)
        g.ignore_text = plat_now_ns() + 500000000u;
}

static void on_char(GLFWwindow *window, unsigned c)
{
    (void)window;
    if (!plat.text_input && c == '?' && !g.repeated)
        plat_event((Event){.type = EVENT_KEY, .key = KEY_HELP});
    if (!plat.text_input || c < 0x20 || c == 0x7F || c > 0x10FFFF)
        return;
    // The key that has opened the text box is not meant to type something into it.
    // With the input methods of X11 its letter only comes a little later.
    if (plat_now_ns() < g.ignore_text) {
        g.ignore_text = 0;
        return;
    }
    char text[5] = {0};
    int extra = c < 0x80 ? 0 : c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
    static const unsigned char first[] = {0, 0xC0, 0xE0, 0xF0};
    text[0] = (char)(first[extra] | c >> 6 * extra);
    for (int i = 1; i <= extra; i++)
        text[i] = (char)(0x80 | (c >> 6 * (extra - i) & 0x3F));
    plat_event((Event){.type = EVENT_TEXT, .text = text});
}

#ifdef _WIN32
// GLFW has no touch screens: Windows would only make up a mouse from the finger. It does
// not do that for the messages that are dealt with here.
static WNDPROC glfw_messages;

static LRESULT CALLBACK on_message(HWND window, UINT message, WPARAM wide, LPARAM large)
{
    // Two fingers on a touchpad come as the wheel with Ctrl, but only this message says so:
    // the key is not down.
    if (message == WM_MOUSEWHEEL && GET_KEYSTATE_WPARAM(wide) & MK_CONTROL) {
        float steps = (float)GET_WHEEL_DELTA_WPARAM(wide) / WHEEL_DELTA;
        plat_event((Event){.type = EVENT_SCROLL, .amount = -steps * 120, .control = true});
        return 0;
    }
    POINTER_INPUT_TYPE type;
    bool pointer = message == WM_POINTERDOWN || message == WM_POINTERUPDATE ||
                   message == WM_POINTERUP || message == WM_POINTERCAPTURECHANGED;
    if (!pointer || !GetPointerType(GET_POINTERID_WPARAM(wide), &type) || type != PT_TOUCH)
        return CallWindowProcW(glfw_messages, window, message, wide, large);
    if (message == WM_POINTERCAPTURECHANGED) {
        touch_cancel(plat_event);
        return 0;
    }
    int64_t finger = GET_POINTERID_WPARAM(wide);
    POINT at = {GET_X_LPARAM(large), GET_Y_LPARAM(large)};
    ScreenToClient(window, &at);
    float scale;
    glfwGetWindowContentScale(g.window, &scale, NULL);
    if (message == WM_POINTERDOWN)
        touch_down(plat_event, finger, (float)at.x, (float)at.y, scale);
    else if (message == WM_POINTERUP)
        touch_up(plat_event, finger);
    else
        touch_move(plat_event, finger, (float)at.x, (float)at.y);
    return 0;
}

static void listen_to_fingers(void)
{
    HWND window = glfwGetWin32Window(g.window);
    glfw_messages = (WNDPROC)SetWindowLongPtrW(window, GWLP_WNDPROC, (LONG_PTR)on_message);
}
#elif defined(__APPLE__)
static void on_magnify(float factor)
{
    plat_event((Event){.type = EVENT_ZOOM, .x = g.x, .y = g.y, .zoom = factor, .smooth = true});
}

static void listen_to_fingers(void)
{
    gestures_listen(native_window().window, on_magnify);
}
#endif

static GLFWwindow *create_window(bool gpu)
{
    glfwDefaultWindowHints();
    if (gpu) {
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
        glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
        glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE); // macOS requires it
        glfwWindowHint(GLFW_DEPTH_BITS, 0);
        glfwWindowHint(GLFW_STENCIL_BITS, 0);
    } else {
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    }
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
    // Shown only once the callbacks are set, so the first refresh is not missed.
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHintString(GLFW_WAYLAND_APP_ID, "manga-reader");
    glfwWindowHintString(GLFW_X11_CLASS_NAME, "manga-reader");
    glfwWindowHintString(GLFW_X11_INSTANCE_NAME, "manga-reader");
    return glfwCreateWindow(plat.app->width, plat.app->height, plat.app->title, NULL, NULL);
}

static bool open_window(void)
{
    if (!plat.app->cpu_only) {
        g.window = create_window(true);
        if (g.window) {
            glfwMakeContextCurrent(g.window);
            if (gl_init(glfwGetProcAddress)) {
                glfwSwapInterval(1);
                g.gpu = true;
                return true;
            }
            // Start over: a window that has had a GPU context cannot be used
            // for plain pixels on every OS.
            glfwMakeContextCurrent(NULL);
            glfwDestroyWindow(g.window);
        }
        fprintf(stderr, "manga-reader: no OpenGL 3.3, drawing with the CPU instead\n");
    }
    g.window = create_window(false);
    return g.window && present_init(native_window());
}

int glfw_run(void)
{
    glfwSetErrorCallback(on_error);
    if (!glfwInit())
        return EXIT_FAILURE;
    if (!open_window()) {
        fprintf(stderr, "manga-reader: could not open a window\n");
        glfwTerminate();
        return EXIT_FAILURE;
    }

    glfwSetWindowRefreshCallback(g.window, on_refresh);
    glfwSetFramebufferSizeCallback(g.window, on_framebuffer_size);
    glfwSetCursorPosCallback(g.window, on_cursor);
    glfwSetCursorEnterCallback(g.window, on_cursor_enter);
    glfwSetMouseButtonCallback(g.window, on_button);
    glfwSetScrollCallback(g.window, on_scroll);
    glfwSetKeyCallback(g.window, on_key);
    glfwSetCharCallback(g.window, on_char);
#if defined(_WIN32) || defined(__APPLE__)
    listen_to_fingers();
#endif
    plat_set_poke(glfwPostEmptyEvent);
    plat.dirty = true;
    glfwShowWindow(g.window);

    while (!plat.quit && !glfwWindowShouldClose(g.window)) {
        // Wayland forbids drawing until the compositor has configured the window,
        // which GLFW reports as visible (followed by a refresh).
        plat_check_wake();
        if (plat.paste) {
            plat.paste = false;
            const char *text = glfwGetClipboardString(g.window);
            if (text)
                plat_event((Event){.type = EVENT_PASTE, .text = text});
        }
        if (plat.dirty && glfwGetWindowAttrib(g.window, GLFW_VISIBLE)) {
            uint64_t start = plat_now_ns();
            draw_frame();
            double rest = 1 / 60.0 - (double)(plat_now_ns() - start) / 1e9;
            if (!g.gpu && plat.dirty && rest > 0)
                glfwWaitEventsTimeout(rest); // nothing else limits the frame rate
            else
                glfwPollEvents();
        } else { // sleeps: no CPU use while idle
            int limit = plat_wait_limit();
            if (limit < 0)
                glfwWaitEvents();
            else
                glfwWaitEventsTimeout(limit / 1000.0);
        }
    }

    plat_set_poke(NULL);
    if (!g.gpu)
        present_shutdown();
    glfwDestroyWindow(g.window);
    glfwTerminate();
    return g.failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
