// OpenGL for render_test.c. On Linux it draws to memory, so there is no need for a screen.
#include "../src/render_gl.h"
#include "render_test.h"

#ifdef __linux__ // before glad, which has some of the same definitions
#include <EGL/egl.h>
#include <EGL/eglext.h>
#endif
#include <glad/gl.h>
#include <stdio.h>

static int width, height;

#ifdef __linux__
static EGLDisplay display;

static bool open_context(void)
{
    // Mesa can do without any screen. Other drivers may need the one that is there.
    display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    if (!display || !eglInitialize(display, NULL, NULL)) {
        display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (!display || !eglInitialize(display, NULL, NULL))
            return false;
    }
    const EGLint wanted[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE,
    };
    const EGLint size[] = {EGL_WIDTH, width, EGL_HEIGHT, height, EGL_NONE};
    const EGLint version[] = {
        EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3,
        EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE,
    };
    EGLConfig config;
    EGLint count = 0;
    if (!eglBindAPI(EGL_OPENGL_API) || !eglChooseConfig(display, wanted, &config, 1, &count) ||
        !count)
        return false;
    EGLSurface surface = eglCreatePbufferSurface(display, config, size);
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
    return surface && context && eglMakeCurrent(display, surface, surface, context) &&
           gl_init((GlLoader)eglGetProcAddress);
}

static void gl_close(void)
{
    eglTerminate(display);
}
#else // until these systems have renderers of their own
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

static bool open_context(void)
{
    if (!glfwInit())
        return false;
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
    glfwWindowHint(GLFW_COCOA_RETINA_FRAMEBUFFER, GLFW_FALSE);
    GLFWwindow *window = glfwCreateWindow(width, height, "render_test", NULL, NULL);
    if (!window)
        return false;
    glfwMakeContextCurrent(window);
    return gl_init(glfwGetProcAddress);
}

static void gl_close(void)
{
    glfwTerminate();
}
#endif

static bool gl_open(int w, int h)
{
    width = w;
    height = h;
    if (!open_context())
        return false;
    printf("%s\n", (const char *)glGetString(GL_RENDERER));
    return true;
}

static bool gl_read(uint32_t *pixels)
{
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    for (int y = 0; y < height; y++) // OpenGL starts at the bottom
        glReadPixels(0, height - 1 - y, width, 1, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV,
                     pixels + y * width);
    return glGetError() == GL_NO_ERROR;
}

const TestRenderer test_renderer = {"OpenGL 3.3", gl_open, gl_render, gl_render_part, gl_read,
                                    gl_close};
