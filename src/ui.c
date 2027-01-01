#include "ui.h"
#include "trash.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

Ui ui;

static struct {
    bool open;
    bool drawing;    // the pointer counts again
    float x, y, w, h; // of what it belongs to
    int selected;    // -1: not known yet
    int first;       // the row at the top
    int rows;        // that fit
    float wheel;     // not yet enough for a row
    bool show_selected, enter, pointed;
} menu;

enum { MAX_ANSWERS = 5 };
static struct {
    bool open;
    bool drawing; // as above
    char question[100], about[300];
    char answers[MAX_ANSWERS][300];
    int count;
    int selected; // -1: none, so that Enter meant for something else does no harm
    int answer;   // from the keys, or -1
} question;

void ui_event(const Event *event)
{
    if (event->type == EVENT_POINTER_LEFT || (event->touch && (event->type == EVENT_SCROLL || event->type == EVENT_ZOOM)))
        ui.has_pointer = false;
    if (event->type == EVENT_TOUCH)
        ui.ignore_tap = false; // until something says otherwise
    if (event->type != EVENT_POINTER && event->type != EVENT_CLICK)
        return;
    if (event->type == EVENT_CLICK && event->touch && ui.ignore_tap)
        return;
    ui.tapped = event->type == EVENT_CLICK && event->touch;
    ui.has_pointer = true;
    ui.pointer_x = event->x;
    ui.pointer_y = event->y;
    ui.clicked = ui.clicked || event->type == EVENT_CLICK;
}

float ui_begin(void)
{
    static uint64_t last;
    uint64_t now = plat_now_ns();
    // When nothing was moving, the time since the last frame means nothing.
    float dt = ui.moving ? fminf((float)(now - last) / 1e9f, 0.25f) : 1 / 60.0f;
    last = now;
    ui.moving = false;
    return dt;
}

void ui_end(void)
{
    ui.clicked = false;
    if (ui.tapped) { // nothing stays under a finger that is gone
        ui.tapped = ui.has_pointer = false;
        plat_request_redraw();
    }
    if (ui.moving)
        plat_request_redraw();
}

bool ui_hover(float x, float y, float w, float h)
{
    return (!menu.open || menu.drawing) && (!question.open || question.drawing) &&
           ui.has_pointer && ui.pointer_x >= x && ui.pointer_x < x + w &&
           ui.pointer_y >= y && ui.pointer_y < y + h;
}

bool ui_clicked(float x, float y, float w, float h)
{
    return ui.clicked && ui_hover(x, y, w, h);
}

float ui_approach(float value, float target, float speed, float dt, float close_enough)
{
    value += (target - value) * (1 - expf(-dt * speed));
    if (fabsf(target - value) < close_enough)
        return target;
    ui.moving = true;
    return value;
}

uint32_t ui_opacity(uint32_t color, float opacity)
{
    return (color & 0xFFFFFF) | (uint32_t)(opacity * 255 + 0.5f) << 24;
}

uint64_t ui_seconds_from_now(float seconds)
{
    return plat_now_ns() + (uint64_t)(seconds * 1e9f);
}

float ui_fade_out(uint64_t gone, float seconds)
{
    uint64_t now = plat_now_ns(), length = (uint64_t)(seconds * 1e9f);
    if (now >= gone)
        return 0;
    if (gone - now > length) {
        plat_redraw_at(gone - length);
        return 1;
    }
    ui.moving = true;
    return (float)(gone - now) / (float)length;
}

void ui_centered(DrawList *list, const char *text, float y, float size, uint32_t color)
{
    float width = text_width(text, size), room = (float)list->width - 56 * list->scale;
    float x = ((float)list->width - fminf(width, room)) / 2;
    text_draw(list, text, x, y, size, color, room);
}

float ui_baseline(float y, float h, float size)
{
    return roundf(y + h / 2 + size * 0.36f);
}

int ui_lines(DrawList *list, const char *text, float s, float x, float y, float width,
             uint32_t color, int most)
{
    float size = 13 * s;
    int lines = 0;
    while (*text && lines < most) {
        size_t length = text_fit(text, size, width, true);
        length = length ? length : strlen(text); // too narrow for a single letter
        if (list) {
            char line[600];
            bool last = lines == most - 1 && text[length];
            // If there is more, the dots at the end say so.
            snprintf(line, sizeof line, "%.*s", last ? (int)sizeof line - 1 : (int)length, text);
            text_draw(list, line, x, y + (float)lines * LINE * s, size, color, last ? width : 0);
        }
        text += length;
        text += strspn(text, " \n");
        lines++;
    }
    return lines;
}

bool ui_back(DrawList *list, const char *text, float x, float y, float room)
{
    float s = list->scale, h = roundf(BACK_HEIGHT * s), size = 14 * s, icon = roundf(16 * s);
    float text_x = x + icon + 7 * s, text_w = fminf(text_width(text, size), fmaxf(room - icon - 7 * s, 1));
    Quad box = {.x = x - 10 * s, .y = y, .w = text_x - x + text_w + 22 * s, .h = h,
                .radius = theme_radius(8 * s), .color = ui_card(false)};
    bool hover = ui_hover(box.x, box.y, box.w, box.h);
    if (hover)
        draw_quad(list, box);
    uint32_t color = hover ? theme.text : theme.text_normal;
    icon_draw(list, ICON_BACK, x - s, y + (h - icon) / 2, icon, color);
    text_draw(list, text, text_x, ui_baseline(y, h, size), size, color, text_w + 1);
    return ui_clicked(box.x, box.y, box.w, box.h);
}

uint32_t ui_card(bool hover)
{
    return ui.on_light ? ui_opacity(theme.text, hover ? 0.17f : 0.09f)
           : hover     ? theme.card_hover : theme.card;
}

void ui_line(DrawList *list, float x, float y, float w)
{
    draw_quad(list, (Quad){.x = x, .y = y, .w = w, .h = fmaxf(floorf(list->scale), 1),
                           .color = ui_opacity(theme.text, 0.08f)});
}

// Boxes on top of each other, each a little smaller, so that it gets darker towards the middle.
void ui_shadow(DrawList *list, Quad box, float height, float opacity)
{
    enum { LAYERS = 8 };
    float s = list->scale, strength = theme_is_light() ? 0.018f : 0.05f;
    for (int i = LAYERS; i > 0; i--) {
        float out = height * s * (float)i / LAYERS;
        draw_quad(list, (Quad){.x = box.x - out, .y = box.y - out + height * 0.4f * s,
                               .w = box.w + 2 * out, .h = box.h + 2 * out,
                               .radius = box.radius + out,
                               .color = ui_opacity(0, strength * opacity)});
    }
}

void ui_ring(DrawList *list, Quad box)
{
    float s = list->scale;
    const float out[] = {roundf(5 * s), roundf(3 * s)};
    for (int i = 0; i < 2; i++)
        draw_quad(list, (Quad){.x = box.x - out[i], .y = box.y - out[i], .w = box.w + 2 * out[i],
                               .h = box.h + 2 * out[i], .radius = box.radius + out[i],
                               .color = i ? theme.background : theme.accent});
}

void ui_cover(DrawList *list, Quad card, Image *cover, float fade, const char *title)
{
    bool has_cover = cover && cover->width;
    // A dark cover would have no edge on a dark background.
    float line = fmaxf(floorf(list->scale), 1);
    draw_quad(list, (Quad){.x = card.x - line, .y = card.y - line, .w = card.w + 2 * line,
                           .h = card.h + 2 * line, .radius = card.radius + line,
                           .color = ui_opacity(theme.text, 0.1f)});
    // Pixels still being around means that the GPU may not have the picture yet.
    if (!has_cover || cover->pixels || fade < 1)
        draw_quad(list, card);
    if (has_cover) {
        card.kind = QUAD_IMAGE;
        card.image = cover;
        card.color = ui_opacity(0, fade);
        draw_quad(list, card);
    } else if (title) {
        char letter[5] = {title[0]}; // with the rest of its UTF-8 bytes
        for (int i = 1; i < 4 && ((unsigned char)title[i] >> 6) == 2; i++)
            letter[i] = title[i];
        float size = 56 * list->scale;
        heading_draw(list, letter, card.x + (card.w - heading_width(letter, size)) / 2,
                     ui_baseline(card.y, card.h, size), size, theme.text_faint, 0);
    }
}

void ui_make_glass(Quad *quad, float opacity)
{
    if (!theme.glass)
        return;
    quad->kind = QUAD_GLASS;
    quad->color = ui_opacity(quad->color, theme.glass_tint / 100);
    quad->u = 0;
    quad->v = opacity;
}

void ui_panel(DrawList *list, float x, float y, float w, float h, float radius, float opacity)
{
    ui_panel_above(list, x, y, w, h, radius, 24, opacity);
}

void ui_panel_above(DrawList *list, float x, float y, float w, float h, float radius, float height,
                    float opacity)
{
    float line = fmaxf(floorf(list->scale), 1);
    if (!theme.glass) {
        ui_shadow(list, (Quad){.x = x, .y = y, .w = w, .h = h, .radius = radius}, height, opacity);
        draw_quad(list, (Quad){.x = x - line, .y = y - line, .w = w + 2 * line, .h = h + 2 * line,
                               .radius = radius + line,
                               .color = ui_opacity(theme.panel_border, opacity)});
    }
    Quad panel = {.x = x, .y = y, .w = w, .h = h, .radius = radius,
                  .color = ui_opacity(theme.panel, opacity)};
    ui_make_glass(&panel, opacity);
    draw_quad(list, panel);
}

uint32_t ui_panel_selected(void)
{
    return theme.glass ? ui_opacity(theme.text, 0.14f) : theme.panel_selected;
}

// ---------------------------------------------------------------- Menu

#define MENU_ROW 34.0f
#define WHEEL_ROW 40.0f // how far to scroll for one row

#define SMALL_ICON 15.0f

float ui_menu_button_width(const char *label, const char *value, float s)
{
    return roundf(text_width(label, 13 * s) + (label[0] ? 6 * s : 0) + text_width(value, 13 * s) +
                  roundf(SMALL_ICON * s) + 27 * s);
}

bool ui_menu_button(DrawList *list, const char *label, const char *value, float x, float y)
{
    float s = list->scale, h = roundf(MENU_BUTTON * s), size = 13 * s;
    float label_w = label[0] ? text_width(label, size) + 6 * s : 0, icon = roundf(SMALL_ICON * s);
    float w = ui_menu_button_width(label, value, s);
    x = roundf(x);
    y = roundf(y);
    draw_quad(list, (Quad){.x = x, .y = y, .w = w, .h = h, .radius = theme_radius(8 * s),
                           .color = ui_card(ui_hover(x, y, w, h))});
    float baseline = ui_baseline(y, h, size);
    text_draw(list, label, x + 12 * s, baseline, size, theme.text_dim, 0);
    text_draw(list, value, x + 12 * s + label_w, baseline, size, theme.text, 0);
    icon_draw(list, ICON_OPEN, x + w - icon - 9 * s, y + (h - icon) / 2, icon, theme.text_dim);
    return ui_clicked(x, y, w, h);
}

float ui_button_width(Icon icon, const char *text, float s)
{
    return roundf(text_width(text, 13 * s) + 24 * s + (icon ? roundf(SMALL_ICON * s) + 6 * s : 0));
}

bool ui_button(DrawList *list, Icon icon, const char *text, float x, float y)
{
    float s = list->scale, h = roundf(MENU_BUTTON * s), w = ui_button_width(icon, text, s);
    float left = x + 12 * s, size = roundf(SMALL_ICON * s);
    bool hover = ui_hover(x, y, w, h);
    draw_quad(list, (Quad){.x = x, .y = y, .w = w, .h = h, .radius = theme_radius(8 * s),
                           .color = ui_card(hover)});
    if (icon) {
        icon_draw(list, icon, left - s, y + (h - size) / 2, size,
                  hover ? theme.text : theme.text_normal);
        left += size + 6 * s;
    }
    text_draw(list, text, left, ui_baseline(y, h, 13 * s), 13 * s, theme.text, 0);
    return ui_clicked(x, y, w, h);
}

bool ui_main_button(DrawList *list, Icon icon, const char *text, Quad box)
{
    float s = list->scale, size = fminf(box.h * 0.36f, 15 * s), icon_size = roundf(size * 1.15f);
    float text_w = heading_width(text, size), all = text_w + (icon ? icon_size + 7 * s : 0);
    float left = box.x + (box.w - all) / 2;
    box.radius = theme_radius(fminf(box.h * 0.25f, 11 * s));
    box.color = ui_hover(box.x, box.y, box.w, box.h) ? theme.accent_hover : theme.accent;
    draw_quad(list, box);
    if (icon)
        icon_draw(list, icon, left, box.y + (box.h - icon_size) / 2, icon_size, theme.accent_text);
    heading_draw(list, text, left + all - text_w, ui_baseline(box.y, box.h, size), size,
                 theme.accent_text, 0);
    return ui_clicked(box.x, box.y, box.w, box.h);
}

void ui_menu_open(float x, float y, float w, float h)
{
    memset(&menu, 0, sizeof menu);
    menu.open = true;
    menu.x = x;
    menu.y = y;
    menu.w = w;
    menu.h = h;
    menu.selected = -1;
    ui.clicked = false; // this click is not one next to the menu
    plat_request_redraw();
}

void ui_menu_close(void)
{
    menu.open = false;
}

bool ui_menu_is_open(void)
{
    return menu.open;
}

static void select_item(int index)
{
    menu.selected = index;
    menu.show_selected = true;
}

bool ui_menu_event(const Event *event)
{
    if (!menu.open)
        return false;
    if (event->type == EVENT_POINTER)
        menu.pointed = true;
    if (event->type == EVENT_SCROLL) // rows are higher than a step of the wheel
        menu.wheel += event->touch ? event->amount * WHEEL_ROW / MENU_ROW : event->amount;
    if (event->type != EVENT_KEY)
        return event->type == EVENT_SCROLL || event->type == EVENT_TOUCH ||
               event->type == EVENT_FLING || event->type == EVENT_ZOOM;
    int page = menu.rows > 1 ? menu.rows - 1 : 1;
    switch (event->key) { // cut down to what there is when drawing
    case KEY_UP:
        select_item(menu.selected - 1);
        break;
    case KEY_DOWN:
        select_item(menu.selected + 1);
        break;
    case KEY_PAGE_UP:
        select_item(menu.selected - page);
        break;
    case KEY_PAGE_DOWN:
        select_item(menu.selected + page);
        break;
    case KEY_HOME:
        select_item(0);
        break;
    case KEY_END:
        select_item(INT_MAX / 2);
        break;
    case KEY_ENTER:
        menu.enter = true;
        break;
    case KEY_BACK:
        menu.open = false;
        break;
    default:
        break;
    }
    return true;
}

static int clamp(int value, int low, int high)
{
    return value > high ? high : value < low ? low : value;
}

// Notes can be titles, which may be long.
static float note_width(const MenuItem *item, float s)
{
    return fminf(text_width(item->note, 12 * s), 260 * s);
}

int ui_menu(DrawList *list, const MenuItem *items, int count)
{
    if (!menu.open || count <= 0) {
        menu.open = false;
        return -1;
    }
    float s = list->scale, size = 14 * s, row = roundf(MENU_ROW * s), pad = roundf(6 * s);
    float gap = roundf(4 * s), edge = roundf(8 * s);
    float w = menu.w;
    for (int i = 0; i < count; i++) {
        float note = items[i].note ? note_width(&items[i], s) + 24 * s : 0;
        w = fmaxf(w, text_width(items[i].text, size) + note + 46 * s + 2 * pad);
    }
    w = roundf(fminf(w, (float)list->width - 2 * edge));

    // On the side with more room, unless it fits below.
    float below = (float)list->height - edge - (menu.y + menu.h + gap), above = menu.y - gap - edge;
    bool up = (float)count * row + 2 * pad > below && above > below;
    menu.rows = clamp((int)(((up ? above : below) - 2 * pad) / row), 1, count);
    float h = (float)menu.rows * row + 2 * pad;
    float x = roundf(fmaxf(edge, fminf(menu.x, (float)list->width - edge - w)));
    float y = roundf(up ? menu.y - gap - h : menu.y + menu.h + gap);

    if (menu.selected < 0 && !menu.show_selected) { // just opened
        for (int i = 0; i < count; i++)
            if (items[i].checked)
                menu.selected = i;
        menu.first = menu.selected - menu.rows / 2;
    }
    menu.selected = clamp(menu.selected, 0, count - 1);
    int steps = (int)(menu.wheel / WHEEL_ROW);
    menu.wheel -= (float)steps * WHEEL_ROW;
    menu.first += steps;
    if (menu.show_selected)
        menu.first = clamp(menu.first, menu.selected - menu.rows + 1, menu.selected);
    menu.first = clamp(menu.first, 0, count - menu.rows);
    menu.show_selected = false;

    menu.drawing = true;
    ui_panel(list, x, y, w, h, theme_radius(12 * s), 1);
    int chosen = menu.enter ? menu.selected : -1;
    menu.enter = false;
    for (int i = menu.first; i < menu.first + menu.rows; i++) {
        float top = y + pad + (float)(i - menu.first) * row;
        if ((menu.pointed || steps) && ui_hover(x, top, w, row))
            menu.selected = i;
        if (ui_clicked(x, top, w, row))
            chosen = i;
    }
    menu.pointed = false;
    for (int i = menu.first; i < menu.first + menu.rows; i++) {
        float top = y + pad + (float)(i - menu.first) * row, right = x + w - pad - 12 * s;
        if (i == menu.selected)
            draw_quad(list, (Quad){.x = x + pad, .y = top, .w = w - 2 * pad, .h = row,
                                   .radius = theme_radius(7 * s), .color = ui_panel_selected()});
        if (items[i].checked)
            icon_draw(list, ICON_CHECK, x + pad + 8 * s, top + (row - roundf(16 * s)) / 2,
                      roundf(16 * s), theme.accent);
        if (items[i].note) {
            float note = fminf(note_width(&items[i], s), w / 2);
            right -= note;
            text_draw(list, items[i].note, right, ui_baseline(top, row, 12 * s), 12 * s, theme.text_dim,
                      note + 1);
            right -= 12 * s;
        }
        float left = x + pad + 32 * s;
        text_draw(list, items[i].text, left, ui_baseline(top, row, size), size,
                  items[i].checked ? theme.text : theme.text_normal, fmaxf(right - left, 1));
    }
    if (count > menu.rows) { // where we are in the list
        float all = h - 2 * pad, length = fmaxf(all * (float)menu.rows / (float)count, 20 * s);
        draw_quad(list, (Quad){.x = x + w - 5 * s, .w = 3 * s, .h = length, .radius = 1.5f * s,
                               .y = y + pad + (all - length) * (float)menu.first /
                                                  (float)(count - menu.rows),
                               .color = ui_opacity(theme.scroll_bar, 0.5f)});
    }
    if (chosen >= 0 || (ui.clicked && !ui_hover(x, y, w, h)))
        menu.open = false;
    ui.clicked = false;
    menu.drawing = false;
    return chosen;
}

bool ui_delete_menu(DrawList *list, const char *what)
{
    char text[200];
    snprintf(text, sizeof text, "Move %s to %s", what, trash_name);
    return ui_menu(list, (MenuItem[]){{.text = text}, {.text = "Cancel"}}, 2) == 0;
}

// ---------------------------------------------------------------- Question

void ui_ask(const char *text, const char *about, const char *const *answers, int count)
{
    memset(&question, 0, sizeof question);
    question.open = true;
    question.selected = question.answer = -1;
    snprintf(question.question, sizeof question.question, "%s", text);
    snprintf(question.about, sizeof question.about, "%s", about);
    question.count = count < MAX_ANSWERS ? count : MAX_ANSWERS;
    for (int i = 0; i < question.count; i++)
        snprintf(question.answers[i], sizeof question.answers[i], "%s", answers[i]);
    plat_request_redraw();
}

bool ui_is_asking(void)
{
    return question.open;
}

void ui_stop_asking(void)
{
    question.open = false;
}

void ui_question_event(const Event *event)
{
    if (event->type != EVENT_KEY)
        return;
    if (event->key == KEY_DOWN)
        question.selected = question.selected < question.count - 1 ? question.selected + 1 : 0;
    else if (event->key == KEY_UP)
        question.selected = question.selected > 0 ? question.selected - 1 : question.count - 1;
    else if (event->key == KEY_ENTER)
        question.answer = question.selected;
    else if (event->key == KEY_BACK)
        question.answer = question.count - 1;
}

int ui_draw_question(DrawList *list)
{
    if (!question.open)
        return -1;
    float s = list->scale, pad = roundf(22 * s), row = roundf(38 * s);
    float w = roundf(fminf(540 * s, (float)list->width - 24 * s));
    float h = roundf(84 * s) + (float)question.count * row + pad;
    float x = roundf(((float)list->width - w) / 2), y = roundf(((float)list->height - h) / 2);
    y = fmaxf(y, 0);
    draw_quad(list, (Quad){.w = (float)list->width, .h = (float)list->height,
                           .color = theme.shade});
    ui_panel(list, x, y, w, h, theme_radius(16 * s), 1);
    float room = fmaxf(w - 2 * pad, 1);
    heading_draw(list, question.question, x + pad, y + 36 * s, 18 * s, theme.text, room);
    text_draw(list, question.about, x + pad, y + 61 * s, 14 * s, theme.text_normal, room);
    question.drawing = true;
    int chosen = question.answer;
    for (int i = 0; i < question.count; i++) {
        float top = y + roundf(84 * s) + (float)i * row, left = x + pad - roundf(12 * s);
        float width = w - 2 * (pad - roundf(12 * s));
        bool hover = ui_hover(left, top, width, row);
        if (hover || i == question.selected)
            draw_quad(list, (Quad){.x = left, .y = top + s, .w = width, .h = row - 2 * s,
                                   .radius = theme_radius(8 * s), .color = ui_panel_selected()});
        if (i == question.selected)
            draw_quad(list, (Quad){.x = left, .y = top + 9 * s, .w = 3 * s, .h = row - 18 * s,
                                   .radius = 1.5f * s, .color = theme.accent});
        text_draw(list, question.answers[i], x + pad, ui_baseline(top, row, 15 * s), 15 * s,
                  hover || i == question.selected ? theme.text : theme.text_normal, room);
        if (ui_clicked(left, top, width, row))
            chosen = i;
    }
    question.drawing = false;
    question.answer = -1;
    question.open = chosen < 0;
    return chosen;
}

// ---------------------------------------------------------------- Message

static struct {
    char text[256];
    bool stays;
    uint64_t gone; // when it is, unless it stays
} message;

void ui_say(const char *text, bool stays)
{
    snprintf(message.text, sizeof message.text, "%s", text);
    message.stays = stays;
    message.gone = ui_seconds_from_now(5);
    plat_request_redraw();
}

void ui_draw_message(DrawList *list, float bottom)
{
    float s = list->scale, opacity = message.stays ? 1 : ui_fade_out(message.gone, 1);
    if (opacity <= 0 || !message.text[0])
        return;
    float size = 14 * s;
    float room = (float)list->width - 80 * s, h = roundf(40 * s);
    float w = roundf(fminf(text_width(message.text, size), room) + 36 * s);
    float x = roundf(((float)list->width - w) / 2);
    float y = roundf((float)list->height - h - bottom * s);
    ui_panel(list, x, y, w, h, h / 2, opacity);
    text_draw(list, message.text, x + 18 * s, ui_baseline(y, h, size), size,
              ui_opacity(theme.text, opacity), room + 1);
}

// ---------------------------------------------------------------- Scrolling

void ui_scroll_event(Scroll *scroll, const Event *event)
{
    // Lists cannot be zoomed, but two fingers scroll them as well as one.
    if (event->type == EVENT_SCROLL || (event->type == EVENT_ZOOM && event->touch)) {
        // A finger holds on to what is below it.
        scroll->target = (event->touch ? scroll->position : scroll->target) + event->amount;
        if (event->smooth)
            scroll->position = scroll->target;
    } else if (event->type == EVENT_TOUCH) {
        ui.ignore_tap = fabsf(scroll->target - scroll->position) > 1;
        scroll->target = scroll->position;
    } else if (event->type == EVENT_FLING) {
        scroll->target = scroll->glide_to = scroll->position + event->amount / GLIDE;
        scroll->gliding = true;
    }
}

void ui_scroll(Scroll *scroll, float limit, float dt)
{
    float before = scroll->position;
    scroll->gliding = scroll->gliding && scroll->target == scroll->glide_to;
    scroll->target = scroll->glide_to = fmaxf(0, fminf(scroll->target, limit));
    scroll->position = ui_approach(scroll->position, scroll->target,
                                   scroll->gliding ? GLIDE : 18, dt, 0.3f);
    scroll->gliding = scroll->gliding && scroll->position != scroll->target;
    scroll->position = fmaxf(0, fminf(scroll->position, limit));
    if (scroll->position != before) {
        scroll->bar = 1;
        ui.moving = true; // the bar has yet to fade
    } else {
        scroll->bar = ui_approach(scroll->bar, 0, 3, dt, 0.02f);
    }
}

void ui_scroll_bar(DrawList *list, const Scroll *scroll, float limit)
{
    if (scroll->bar <= 0 || limit <= 0)
        return;
    float s = list->scale, view = (float)list->height;
    float length = fmaxf(view * view / (limit * s + view), 30 * s);
    draw_quad(list, (Quad){.x = (float)list->width - 8 * s,
                           .y = (view - length) * scroll->position / limit + 2 * s,
                           .w = 5 * s, .h = length - 4 * s, .radius = 3 * s,
                           .color = ui_opacity(theme.scroll_bar, 0.7f * scroll->bar)});
}
