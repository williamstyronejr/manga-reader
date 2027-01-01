#include "gpu_egl.h"

#include "render_gl.h"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

#include <EGL/eglext.h>

// Loaded at runtime: linking to EGL would load the driver before main().
#define EGL_FUNCTIONS(X)                                                                  \
    X(eglGetProcAddress)                                                                  \
    X(eglGetPlatformDisplay)                                                              \
    X(eglInitialize)                                                                      \
    X(eglTerminate)                                                                       \
    X(eglBindAPI)                                                                         \
    X(eglChooseConfig)                                                                    \
    X(eglGetConfigAttrib)                                                                 \
    X(eglCreateContext)                                                                   \
    X(eglMakeCurrent)                                                                     \
    X(eglCreateWindowSurface)                                                             \
    X(eglDestroySurface)                                                                  \
    X(eglQuerySurface)                                                                    \
    X(eglSwapBuffers)                                                                     \
    X(eglSwapInterval)
#define DECLARE(name) __typeof__(&name) name;

static struct {
    GpuState state;
    pthread_t thread;
    int wake[2]; // the thread writes one byte when it is done
    struct {
        EGL_FUNCTIONS(DECLARE)
    } egl;
    EGLenum platform;
    void *(*connect)(void);
    EGLint visual;
    EGLDisplay display;
    EGLConfig config;
    EGLContext context;
    EGLSurface surface;
} gpu;

GpuState gpu_state(void)
{
    return gpu.state;
}

static bool choose_config(void)
{
    const EGLint wanted[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 0, EGL_NONE,
    };
    EGLConfig configs[256];
    EGLint count = 0;
    if (!gpu.egl.eglChooseConfig(gpu.display, wanted, configs, 256, &count))
        return false;
    for (EGLint i = 0; i < count; i++) {
        EGLint visual = 0;
        gpu.config = configs[i];
        if (!gpu.visual || (gpu.egl.eglGetConfigAttrib(gpu.display, configs[i],
                                                       EGL_NATIVE_VISUAL_ID, &visual) &&
                            visual == gpu.visual))
            return true;
    }
    return false;
}

static bool gpu_load(void)
{
    void *lib = dlopen("libEGL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!lib)
        return false;
#define LOAD(name)                                                                        \
    *(void **)&gpu.egl.name = dlsym(lib, #name);                                          \
    if (!gpu.egl.name)                                                                    \
        return false;
    EGL_FUNCTIONS(LOAD)

    void *connection = gpu.connect();
    if (!connection)
        return false;
    gpu.display = gpu.egl.eglGetPlatformDisplay(gpu.platform, connection, NULL);
    if (!gpu.display || !gpu.egl.eglInitialize(gpu.display, NULL, NULL))
        return false;

    const EGLint context[] = {
        EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3,
        EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE,
    };
    if (!gpu.egl.eglBindAPI(EGL_OPENGL_API) || !choose_config())
        return false;
    gpu.context = gpu.egl.eglCreateContext(gpu.display, gpu.config, EGL_NO_CONTEXT, context);
    if (!gpu.context ||
        !gpu.egl.eglMakeCurrent(gpu.display, EGL_NO_SURFACE, EGL_NO_SURFACE, gpu.context))
        return false;

    bool ok = gl_init((GlLoader)gpu.egl.eglGetProcAddress);
    // Let go of the context, so the main thread can take it.
    gpu.egl.eglMakeCurrent(gpu.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    return ok;
}

static void *gpu_thread(void *arg)
{
    (void)arg;
    char ok = (char)gpu_load();
    while (write(gpu.wake[1], &ok, 1) < 0 && errno == EINTR)
        ;
    return NULL;
}

void gpu_start(EGLenum platform, void *(*connect)(void), EGLint visual)
{
    gpu.platform = platform;
    gpu.connect = connect;
    gpu.visual = visual;
    if (pipe(gpu.wake) != 0)
        return;
    if (pthread_create(&gpu.thread, NULL, gpu_thread, NULL) != 0) {
        close(gpu.wake[0]);
        close(gpu.wake[1]);
        return;
    }
    gpu.state = GPU_LOADING;
}

int gpu_wait_fd(void)
{
    return gpu.state == GPU_LOADING ? gpu.wake[0] : -1;
}

void gpu_finish_loading(void)
{
    char ok = 0;
    pthread_join(gpu.thread, NULL);
    if (read(gpu.wake[0], &ok, 1) != 1)
        ok = 0;
    close(gpu.wake[0]);
    close(gpu.wake[1]);
    gpu.state = ok ? GPU_LOADED : GPU_NONE;
    if (!ok)
        fprintf(stderr, "manga-reader: no OpenGL 3.3, drawing with the CPU instead\n");
}

bool gpu_take_over(EGLNativeWindowType window, bool wait)
{
    if (window)
        gpu.surface = gpu.egl.eglCreateWindowSurface(gpu.display, gpu.config, window, NULL);
    // The API is chosen per thread, so it has to be chosen here again.
    if (!gpu.surface || !gpu.egl.eglBindAPI(EGL_OPENGL_API) ||
        !gpu.egl.eglMakeCurrent(gpu.display, gpu.surface, gpu.surface, gpu.context)) {
        fprintf(stderr, "manga-reader: OpenGL cannot draw to the window, using the CPU\n");
        gpu.state = GPU_NONE;
        return false;
    }
    gpu.egl.eglSwapInterval(gpu.display, wait);
    gpu.state = GPU_ACTIVE;
    return true;
}

bool gpu_swap(void)
{
    return gpu.egl.eglSwapBuffers(gpu.display, gpu.surface);
}

void gpu_get_size(int *width, int *height)
{
    gpu.egl.eglQuerySurface(gpu.display, gpu.surface, EGL_WIDTH, width);
    gpu.egl.eglQuerySurface(gpu.display, gpu.surface, EGL_HEIGHT, height);
}

void gpu_shutdown(void)
{
    if (gpu.state == GPU_LOADING)
        gpu_finish_loading();
    if (!gpu.display)
        return;
    gpu.egl.eglMakeCurrent(gpu.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (gpu.surface)
        gpu.egl.eglDestroySurface(gpu.display, gpu.surface);
    gpu.egl.eglTerminate(gpu.display);
}
