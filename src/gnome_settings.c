#define _GNU_SOURCE // pipe2
#include "gnome_settings.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static struct {
    pid_t child; // or 0
    int from;
    char text[512];
    size_t size;
} g;

int gnome_settings_start(void)
{
    // One line each, in this order; empty if that one is unknown.
    static const char script[] =
        "for key in 'wm.preferences button-layout' 'interface cursor-theme' "
        "'interface cursor-size'; do gsettings get org.gnome.desktop.$key || echo; done";
    const char *const command[] = {"sh", "-c", script, NULL};
    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    int ends[2];
    if (!desktop || !strstr(desktop, "GNOME") || pipe2(ends, O_CLOEXEC) != 0)
        return -1;
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, ends[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    int error = posix_spawnp(&g.child, command[0], &actions, NULL, (char *const *)command, environ);
    posix_spawn_file_actions_destroy(&actions);
    close(ends[1]);
    if (error) {
        close(ends[0]);
        g.child = 0;
        return -1;
    }
    fcntl(ends[0], F_SETFL, O_NONBLOCK);
    g.size = 0;
    g.from = ends[0];
    return g.from;
}

// Copies the next line without its quotes and returns what comes after it.
static const char *take_line(const char *text, char *to, size_t room)
{
    size_t length = strcspn(text, "\n"), used = 0;
    for (size_t i = 0; i < length && used + 1 < room; i++)
        if (text[i] != '\'')
            to[used++] = text[i];
    to[used] = 0;
    return text[length] ? text + length + 1 : text + length;
}

bool gnome_settings_read(GnomeSettings *settings)
{
    ssize_t got = read(g.from, g.text + g.size, sizeof g.text - 1 - g.size);
    if (got < 0 && (errno == EAGAIN || errno == EINTR))
        return false;
    if (got > 0) {
        g.size += (size_t)got;
        if (g.size < sizeof g.text - 1)
            return false;
    }
    g.text[g.size] = 0;
    char size[16];
    const char *rest = take_line(g.text, settings->buttons, sizeof settings->buttons);
    rest = take_line(rest, settings->cursor_theme, sizeof settings->cursor_theme);
    take_line(rest, size, sizeof size);
    settings->cursor_size = atoi(size);
    gnome_settings_stop();
    return true;
}

void gnome_settings_stop(void)
{
    if (!g.child)
        return;
    close(g.from);
    kill(g.child, SIGTERM); // in case it hangs; usually it has ended by now
    waitpid(g.child, NULL, 0);
    g.child = 0;
}
