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
        gl_render(&plat.list);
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
    plat.dirty = true;
    glfwShowWindow(g.window);

    while (!plat.quit && !glfwWindowShouldClose(g.window)) {
        // Wayland forbids drawing until the compositor has configured the window,
        // which GLFW reports as visible (followed by a refresh).
        if (plat.dirty && glfwGetWindowAttrib(g.window, GLFW_VISIBLE)) {
            draw_frame();
            glfwPollEvents();
        } else {
            glfwWaitEvents(); // sleeps: no CPU use while idle
        }
    }

    if (!g.gpu)
        present_shutdown();
    glfwDestroyWindow(g.window);
    glfwTerminate();
    return g.failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
