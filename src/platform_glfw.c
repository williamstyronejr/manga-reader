// Window backend for Windows, macOS, X11 and the Wayland compositors that the
// native backend does not support. Draws with OpenGL, or with the CPU if that
// is not available.
#include "platform_internal.h"
#include "present.h"
#include "render_cpu.h"
#include "render_gl.h"

#include <stdio.h>
#include <stdlib.h>

static struct {
    GLFWwindow *window;
    bool gpu;
    bool failed;
    float x, y; // pointer, in pixels
} g;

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
        if (!gl_render(&plat.list))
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
                       .zoom = glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ||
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
    case GLFW_KEY_ENTER: return KEY_ENTER;
    case GLFW_KEY_BACKSPACE:
    case GLFW_KEY_ESCAPE: return KEY_BACK;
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
    case GLFW_KEY_D: return KEY_D;
    case GLFW_KEY_L: return KEY_L;
    case GLFW_KEY_R: return KEY_R;
    case GLFW_KEY_S: return KEY_S;
    default: return KEY_NONE;
    }
}

static void on_key(GLFWwindow *window, int code, int scancode, int action, int mods)
{
    (void)window, (void)scancode;
    if (code == GLFW_KEY_V && action == GLFW_PRESS && mods & (GLFW_MOD_CONTROL | GLFW_MOD_SUPER))
        plat_paste();
    Key key = translate_key(code);
    if (key && action != GLFW_RELEASE)
        plat_event((Event){.type = EVENT_KEY, .key = key});
}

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
    return g.window && present_init(g.window);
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
        } else {
            glfwWaitEvents(); // sleeps: no CPU use while idle
        }
    }

    plat_set_poke(NULL);
    if (!g.gpu)
        present_shutdown();
    glfwDestroyWindow(g.window);
    glfwTerminate();
    return g.failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
