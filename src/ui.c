#include "ui.h"
#include "text.h"

#include <math.h>

Ui ui;

void ui_event(const Event *event)
{
    if (event->type == EVENT_POINTER_LEFT)
        ui.has_pointer = false;
    if (event->type != EVENT_POINTER && event->type != EVENT_CLICK)
        return;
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
    if (ui.moving)
        plat_request_redraw();
}

bool ui_hover(float x, float y, float w, float h)
{
    return ui.has_pointer && ui.pointer_x >= x && ui.pointer_x < x + w && ui.pointer_y >= y &&
           ui.pointer_y < y + h;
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

void ui_cover(DrawList *list, Quad card, Image *cover, float fade, const char *title)
{
    bool has_cover = cover && cover->width;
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
        text_draw(list, letter, card.x + (card.w - text_width(letter, size)) / 2,
                  ui_baseline(card.y, card.h, size), size, TEXT_FAINT, 0);
    }
}

void ui_scroll_event(Scroll *scroll, const Event *event)
{
    scroll->target += event->amount;
    if (event->smooth)
        scroll->position = scroll->target;
}

void ui_scroll(Scroll *scroll, float limit, float dt)
{
    float before = scroll->position;
    scroll->target = fmaxf(0, fminf(scroll->target, limit));
    scroll->position = ui_approach(scroll->position, scroll->target, 18, dt, 0.3f);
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
                           .color = ui_opacity(0x8A8A98, 0.7f * scroll->bar)});
}
