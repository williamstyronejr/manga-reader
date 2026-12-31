#include "platform_internal.h"
#include "thread.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#endif

Platform plat;

static struct {
    Mutex lock;
    bool pending;
    void (*poke)(void);
} wake = {.lock = MUTEX_INIT};

uint64_t plat_now_ns(void)
{
#ifdef _WIN32
    LARGE_INTEGER freq, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    uint64_t f = (uint64_t)freq.QuadPart, t = (uint64_t)now.QuadPart;
    return t / f * 1000000000u + t % f * 1000000000u / f;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
#endif
}

void plat_request_redraw(void)
{
    plat.dirty = true;
}

void plat_redraw_at(uint64_t ns)
{
    if (!plat.redraw_at || ns < plat.redraw_at)
        plat.redraw_at = ns;
}

int plat_wait_limit(void)
{
    if (!plat.redraw_at)
        return -1;
    uint64_t now = plat_now_ns();
    uint64_t ms = plat.redraw_at > now ? (plat.redraw_at - now + 999999) / 1000000 : 0;
    return ms < 60000 ? (int)ms : 60000;
}

void plat_wake(void)
{
    mutex_lock(&wake.lock);
    wake.pending = true;
    if (wake.poke)
        wake.poke();
    mutex_unlock(&wake.lock);
}

void plat_set_poke(void (*poke)(void))
{
    mutex_lock(&wake.lock);
    wake.poke = poke;
    mutex_unlock(&wake.lock);
}

void plat_check_wake(void)
{
    mutex_lock(&wake.lock);
    plat.dirty = plat.dirty || wake.pending;
    wake.pending = false;
    mutex_unlock(&wake.lock);
    if (plat.redraw_at && plat_now_ns() >= plat.redraw_at) {
        plat.dirty = true;
        plat.redraw_at = 0;
    }
}

void plat_event(Event event)
{
    if (plat.app->event) {
        plat.app->event(&event);
        plat.dirty = true;
    }
}

void plat_paste(void)
{
    plat.paste = true;
}

void plat_text_input(bool on)
{
    plat.text_input = on;
}

void plat_quit(void)
{
    plat.quit = true;
}

void plat_build_frame(int width, int height, float scale)
{
    plat.dirty = false;
    plat.redraw_at = 0;
    plat.list.width = width;
    plat.list.height = height;
    plat.list.scale = scale;
    plat.list.background = 0;
    plat.list.count = plat.list.upcoming_count = 0;
    plat.list.glyphs = NULL;
    plat.app->draw(&plat.list);
}

int plat_run(const AppDesc *app)
{
    plat = (Platform){.app = app};
    int exit_code = 0;
#ifdef HAVE_WAYLAND_BACKEND
    if (!wayland_run(&exit_code))
#endif
        exit_code = glfw_run();
    draw_list_free(&plat.list);
    return exit_code;
}
