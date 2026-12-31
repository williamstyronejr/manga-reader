#include "wayland_text.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

#define XKB_FUNCTIONS(X)                                                                  \
    X(xkb_context_new)                                                                    \
    X(xkb_context_unref)                                                                  \
    X(xkb_keymap_new_from_buffer)                                                         \
    X(xkb_keymap_unref)                                                                   \
    X(xkb_state_new)                                                                      \
    X(xkb_state_unref)                                                                    \
    X(xkb_state_update_mask)                                                              \
    X(xkb_state_key_get_utf8)                                                             \
    X(xkb_state_key_get_one_sym)                                                          \
    X(xkb_compose_table_new_from_locale)                                                  \
    X(xkb_compose_table_unref)                                                            \
    X(xkb_compose_state_new)                                                              \
    X(xkb_compose_state_unref)                                                            \
    X(xkb_compose_state_reset)                                                            \
    X(xkb_compose_state_feed)                                                             \
    X(xkb_compose_state_get_status)                                                       \
    X(xkb_compose_state_get_utf8)

enum {
    CODE_OFFSET = 8,       // between the numbers of Linux and those of xkb
    COMMANDS = 4 | 8 | 64, // Ctrl, Alt and Super; keys do not type with these
};

static struct {
    int fd; // of the keymap, or -1
    uint32_t size;
    uint32_t depressed, latched, locked, group;

    void *library;
    bool broken; // do not try again
#define X(name) __typeof__(name) *name;
    struct {
        XKB_FUNCTIONS(X)
    } xkb;
#undef X
    struct xkb_context *context;
    struct xkb_state *state; // NULL until needed
    struct xkb_compose_state *compose;
    bool compose_tried;
} k = {.fd = -1};

static bool load_library(void)
{
    if (k.context || k.broken)
        return k.context != NULL;
    k.broken = true;
    k.library = dlopen("libxkbcommon.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!k.library)
        return false;
#define X(name)                                                                           \
    *(void **)&k.xkb.name = dlsym(k.library, #name);                                      \
    if (!k.xkb.name)                                                                      \
        return false;
    XKB_FUNCTIONS(X)
#undef X
    k.context = k.xkb.xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    k.broken = !k.context;
    return !k.broken;
}

static void update_modifiers(void)
{
    k.xkb.xkb_state_update_mask(k.state, k.depressed, k.latched, k.locked, 0, 0, k.group);
}

static bool ready(void)
{
    if (k.state)
        return true;
    if (k.fd < 0 || k.size == 0 || !load_library())
        return false;
    char *text = mmap(NULL, k.size, PROT_READ, MAP_PRIVATE, k.fd, 0);
    if (text != MAP_FAILED) {
        size_t length = text[k.size - 1] ? k.size : k.size - 1;
        struct xkb_keymap *keymap = k.xkb.xkb_keymap_new_from_buffer(
            k.context, text, length, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
        munmap(text, k.size);
        if (keymap) {
            k.state = k.xkb.xkb_state_new(keymap);
            k.xkb.xkb_keymap_unref(keymap); // the state holds on to it
        }
    }
    close(k.fd); // no second attempt if it is no good
    k.fd = -1;
    if (k.state)
        update_modifiers();
    return k.state != NULL;
}

void wayland_text_keymap(int fd, uint32_t size)
{
    if (k.state)
        k.xkb.xkb_state_unref(k.state);
    k.state = NULL;
    if (k.fd >= 0)
        close(k.fd);
    k.fd = fd;
    k.size = size;
}

void wayland_text_modifiers(uint32_t depressed, uint32_t latched, uint32_t locked,
                            uint32_t group)
{
    k.depressed = depressed;
    k.latched = latched;
    k.locked = locked;
    k.group = group;
    if (k.state)
        update_modifiers();
}

void wayland_text_close(void)
{
    wayland_text_keymap(-1, 0);
    if (k.compose)
        k.xkb.xkb_compose_state_unref(k.compose);
    if (k.context)
        k.xkb.xkb_context_unref(k.context);
    k.compose = NULL;
    k.context = NULL;
    k.broken = true;
}

// Rules for putting letters together are many, and few people need them.
static void load_compose(void)
{
    if (k.compose_tried)
        return;
    k.compose_tried = true;
    static const char *const names[] = {"LC_ALL", "LC_CTYPE", "LANG"};
    const char *locale = NULL;
    for (int i = 0; i < 3 && !(locale && *locale); i++)
        locale = getenv(names[i]);
    struct xkb_compose_table *table = k.xkb.xkb_compose_table_new_from_locale(
        k.context, locale && *locale ? locale : "C", XKB_COMPOSE_COMPILE_NO_FLAGS);
    if (!table)
        return;
    k.compose = k.xkb.xkb_compose_state_new(table, XKB_COMPOSE_STATE_NO_FLAGS);
    k.xkb.xkb_compose_table_unref(table);
}

bool wayland_text_type(uint32_t code, char *text, size_t size)
{
    text[0] = 0;
    if (k.depressed & COMMANDS || !ready())
        return false;
    code += CODE_OFFSET;
    xkb_keysym_t symbol = k.xkb.xkb_state_key_get_one_sym(k.state, code);
    if ((symbol >= XKB_KEY_dead_grave && symbol <= XKB_KEY_dead_longsolidusoverlay) ||
        symbol == XKB_KEY_Multi_key)
        load_compose();
    if (k.compose && symbol != XKB_KEY_NoSymbol) {
        k.xkb.xkb_compose_state_feed(k.compose, symbol);
        switch (k.xkb.xkb_compose_state_get_status(k.compose)) {
        case XKB_COMPOSE_COMPOSING:
            return true;
        case XKB_COMPOSE_COMPOSED:
            k.xkb.xkb_compose_state_get_utf8(k.compose, text, size);
            k.xkb.xkb_compose_state_reset(k.compose);
            return true;
        case XKB_COMPOSE_CANCELLED: // these two do not go together
            k.xkb.xkb_compose_state_reset(k.compose);
            return true;
        default:
            break;
        }
    }
    int length = k.xkb.xkb_state_key_get_utf8(k.state, code, text, size);
    if (length > 0 && (size_t)length < size && (unsigned char)text[0] >= 0x20 && text[0] != 0x7F)
        return true;
    text[0] = 0;
    return false;
}

bool wayland_text_is_question_mark(uint32_t code)
{
    return ready() && k.xkb.xkb_state_key_get_one_sym(k.state, code + CODE_OFFSET) ==
                          XKB_KEY_question;
}

char wayland_text_letter(uint32_t code)
{
    if (!ready())
        return 0;
    xkb_keysym_t symbol = k.xkb.xkb_state_key_get_one_sym(k.state, code + CODE_OFFSET);
    if (symbol >= XKB_KEY_A && symbol <= XKB_KEY_Z)
        return (char)(symbol - XKB_KEY_A + 'a');
    return symbol >= XKB_KEY_a && symbol <= XKB_KEY_z ? (char)symbol : 0;
}
