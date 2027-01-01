#include "textbox.h"
#include "text.h"
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static bool inside_letter(char c)
{
    return ((unsigned char)c & 0xC0) == 0x80;
}

// Where the cursor goes from here, by a letter or by a word.
static int before(const TextBox *box, bool word)
{
    int i = box->cursor;
    while (word && i > 0 && box->text[i - 1] == ' ')
        i--;
    do {
        i -= i > 0;
        while (i > 0 && inside_letter(box->text[i]))
            i--;
    } while (word && i > 0 && box->text[i - 1] != ' ');
    return i;
}

static int after(const TextBox *box, bool word)
{
    int i = box->cursor;
    do {
        i += box->text[i] != 0;
        while (inside_letter(box->text[i]))
            i++;
    } while (word && box->text[i] && box->text[i] != ' ');
    while (word && box->text[i] == ' ')
        i++;
    return i;
}

static void delete(TextBox *box, int from, int to)
{
    if (box->all) {
        from = 0;
        to = (int)strlen(box->text);
    }
    memmove(box->text + from, box->text + to, strlen(box->text + to) + 1);
    box->cursor = from;
    box->all = false;
}

static void insert(TextBox *box, const char *text)
{
    if (box->all)
        delete(box, 0, 0);
    int length = (int)strlen(box->text), room = (int)sizeof box->text - 1 - length;
    int count = (int)strlen(text);
    if (count > room) // no half letters
        for (count = room; count > 0 && inside_letter(text[count]);)
            count--;
    char *at = box->text + box->cursor;
    memmove(at + count, at, (size_t)(length - box->cursor) + 1);
    for (int i = 0; i < count; i++)
        at[i] = (unsigned char)text[i] < 0x20 || text[i] == 0x7F ? ' ' : text[i];
    box->cursor += count;
}

static void paste(TextBox *box, const char *text)
{
    char line[sizeof box->text];
    text += strspn(text, " \t\r\n");
    size_t length = strlen(text);
    while (length && strchr(" \t\r\n", text[length - 1]))
        length--;
    if (length >= sizeof line)
        for (length = sizeof line - 1; length > 0 && inside_letter(text[length]);)
            length--;
    memcpy(line, text, length);
    line[length] = 0;
    if (length)
        insert(box, line);
}

static void move(TextBox *box, int to)
{
    box->cursor = to;
    box->all = false;
}

void textbox_set(TextBox *box, const char *text)
{
    *box = (TextBox){0};
    paste(box, text);
    box->all = box->text[0] != 0;
}

bool textbox_event(TextBox *box, const Event *event)
{
    if (event->type == EVENT_TEXT)
        insert(box, event->text);
    else if (event->type == EVENT_PASTE)
        paste(box, event->text);
    if (event->type != EVENT_KEY)
        return event->type == EVENT_TEXT || event->type == EVENT_PASTE;
    int end = (int)strlen(box->text);
    switch (event->key) {
    case KEY_LEFT:
        move(box, box->all ? 0 : before(box, event->control));
        break;
    case KEY_RIGHT:
        move(box, box->all ? end : after(box, event->control));
        break;
    case KEY_HOME:
        move(box, 0);
        break;
    case KEY_END:
        move(box, end);
        break;
    case KEY_BACKSPACE:
        delete(box, before(box, event->control), box->cursor);
        break;
    case KEY_DELETE:
        delete(box, box->cursor, after(box, event->control));
        break;
    case KEY_A:
        box->all = event->control && end > 0;
        break;
    default:
        return false;
    }
    return true;
}

static float width_of(const TextBox *box, int from, int to, float size)
{
    char part[sizeof box->text];
    snprintf(part, sizeof part, "%.*s", to - from, box->text + from);
    return text_width(part, size);
}

void textbox_draw(DrawList *list, TextBox *box, Icon icon, const char *hint, float x, float y,
                  float w, float h)
{
    float s = list->scale, size = 16 * s, pad = roundf(14 * s);
    float before_text = icon ? roundf(28 * s) : 0, room = w - 2 * pad - before_text;
    float edge = fmaxf(roundf(s), 1), left = x + pad + before_text, baseline = ui_baseline(y, h, size);
    draw_quad(list, (Quad){.x = x, .y = y, .w = w, .h = h, .radius = theme_radius(11 * s),
                           .color = box->idle ? theme.card_hover : theme.accent});
    draw_quad(list, (Quad){.x = x + edge, .y = y + edge, .w = w - 2 * edge, .h = h - 2 * edge,
                           .radius = theme_radius(11 * s) - edge, .color = theme.card});

    icon_draw(list, icon, x + pad - s, y + (h - roundf(18 * s)) / 2, roundf(18 * s), theme.text_dim);

    // The part of a long text that is visible follows the cursor.
    int end = (int)strlen(box->text);
    if (box->first > box->cursor)
        box->first = box->cursor;
    while (box->first < box->cursor && width_of(box, box->first, box->cursor, size) > room) {
        box->first++;
        while (inside_letter(box->text[box->first]))
            box->first++;
    }
    while (box->first > 0) { // deleting has made room
        int more = box->first - 1;
        while (more > 0 && inside_letter(box->text[more]))
            more--;
        if (width_of(box, more, end, size) > room)
            break;
        box->first = more;
    }
    char visible[sizeof box->text];
    int length = (int)text_fit(box->text + box->first, size, room, false);
    snprintf(visible, sizeof visible, "%.*s", length, box->text + box->first);

    if (ui_clicked(x, y, w, h)) {
        float to = ui.pointer_x - left;
        int at = to > 0 ? (int)text_fit(visible, size, to, false) : 0;
        TextBox probe = *box;
        probe.cursor = box->first + at;
        int next = after(&probe, false);
        bool right_half = at < length && to - width_of(box, box->first, probe.cursor, size) >
                                             width_of(box, probe.cursor, next, size) / 2;
        move(box, right_half ? next : probe.cursor);
    }
    if (box->all && !box->idle)
        draw_quad(list, (Quad){.x = left - 2 * s, .y = y + h / 2 - 12 * s,
                               .w = text_width(visible, size) + 4 * s, .h = 24 * s,
                               .radius = 4 * s, .color = theme.text_selected});
    if (box->text[0])
        text_draw(list, visible, left, baseline, size, theme.text, 0);
    else
        text_draw(list, hint, left, baseline, size, theme.text_dim, room);
    // It does not blink: that would keep the whole computer awake.
    if (!box->all && !box->idle)
        draw_quad(list, (Quad){.x = roundf(left + width_of(box, box->first, box->cursor, size)),
                               .y = roundf(y + h / 2 - 11 * s), .w = fmaxf(roundf(1.5f * s), 1),
                               .h = roundf(22 * s), .color = theme.accent});
}
