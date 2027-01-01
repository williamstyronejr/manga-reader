#include "platform_internal.h"
#include "thread.h"

#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <spawn.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
extern char **environ;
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

uint64_t plat_elapsed_ns(void)
{
#ifdef __linux__ // elsewhere the usual clock does that
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0)
        return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
#endif
    return plat_now_ns();
}

#ifdef _WIN32
void plat_notify(const char *title, const char *text)
{
    (void)title, (void)text;
}
#else
// By a program that comes with the system, or with most desktops. Without it nothing happens.
// There is no shell in between that could take a title for a command.
void plat_notify(const char *title, const char *text)
{
    static pid_t last;
    if (last > 0 && waitpid(last, NULL, WNOHANG) == 0)
        return; // the one before is stuck
    last = 0;
#ifdef __APPLE__
    const char *const command[] = {
        "osascript", "-e", "on run argv", "-e",
        "display notification (item 2 of argv) with title (item 1 of argv)", "-e", "end run",
        title, text, NULL};
#else
    char safe[1200]; // the text may have markup
    size_t used = 0;
    for (; *text && used < sizeof safe - 6; text++) {
        if (used > sizeof safe - 10 && (*text & 0xC0) != 0x80)
            break; // the next letter may not fit as a whole
        const char *as = *text == '&'   ? "&amp;"
                         : *text == '<' ? "&lt;"
                         : *text == '>' ? "&gt;" : NULL;
        if (as)
            used += strlen(strcpy(safe + used, as));
        else
            safe[used++] = *text;
    }
    safe[used] = 0;
    const char *const command[] = {"notify-send", "--app-name=Manga Reader", "--", title, safe,
                                   NULL};
#endif
    if (posix_spawnp(&last, command[0], NULL, NULL, (char *const *)command, environ) != 0)
        last = 0;
}
#endif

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
    bool news = wake.pending;
    wake.pending = false;
    mutex_unlock(&wake.lock);
    if (plat.redraw_at && plat_now_ns() >= plat.redraw_at) {
        news = true;
        plat.redraw_at = 0;
    }
    if (!news)
        return;
    plat.dirty = true;
    if (plat.app->work)
        plat.app->work();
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
#ifdef HAVE_WIN32_BACKEND
    exit_code = win32_run();
#elif defined(HAVE_MACOS_BACKEND)
    exit_code = macos_run();
#elif defined(HAVE_LINUX_BACKENDS)
    if (!wayland_run(&exit_code) && !x11_run(&exit_code)) {
        fprintf(stderr, "manga-reader: could not open a window. This takes X11, or Wayland with "
                        "fractional scaling\n");
        exit_code = EXIT_FAILURE;
    }
#else
    exit_code = glfw_run();
#endif
    draw_list_free(&plat.list);
    return exit_code;
}
