#include "render_cpu.h"

#include <math.h>
#include <stddef.h>

static uint32_t mix(uint32_t under, uint32_t over, uint32_t alpha) // alpha: 0..256
{
    uint32_t rb = ((under & 0xFF00FF) * (256 - alpha) + (over & 0xFF00FF) * alpha) >> 8;
    uint32_t g = ((under & 0x00FF00) * (256 - alpha) + (over & 0x00FF00) * alpha) >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}

// How much of the pixel centered at (px, py), relative to the middle of the
// rectangle, is covered. The fragment shader in render_gl.c does the same math.
static float coverage(const Quad *q, float px, float py)
{
    float qx = fabsf(px) - q->w / 2 + q->radius;
    float qy = fabsf(py) - q->h / 2 + q->radius;
    float ox = fmaxf(qx, 0), oy = fmaxf(qy, 0);
    float distance = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0) - q->radius;
    return fminf(fmaxf(0.5f - distance, 0), 1);
}

static int clamp(float v, int low, int high)
{
    return v < (float)low ? low : v > (float)high ? high : (int)v;
}

static void render_quad(const DrawList *list, const Quad *q, uint32_t *pixels, int stride)
{
    float cx = q->x + q->w / 2, cy = q->y + q->h / 2;
    float opacity = (float)(q->color >> 24) / 255 * 256;
    int x0 = clamp(floorf(q->x - 1), 0, list->width);
    int x1 = clamp(ceilf(q->x + q->w + 1), 0, list->width);
    int y0 = clamp(floorf(q->y - 1), 0, list->height);
    int y1 = clamp(ceilf(q->y + q->h + 1), 0, list->height);

    // Between the rounded ends, coverage is the same for the whole row.
    int span0 = clamp(ceilf(q->x + q->radius + 1), x0, x1);
    int span1 = clamp(floorf(q->x + q->w - q->radius - 1), span0, x1);

    for (int y = y0; y < y1; y++) {
        uint32_t *row = pixels + (size_t)y * (size_t)stride;
        float py = (float)y + 0.5f - cy;
        for (int x = x0; x < x1; x++) {
            if (x == span0 && span1 > span0) {
                uint32_t alpha = (uint32_t)(coverage(q, 0, py) * opacity + 0.5f);
                if (alpha == 256) {
                    for (; x < span1; x++)
                        row[x] = q->color & 0xFFFFFF;
                } else {
                    for (; x < span1; x++)
                        row[x] = mix(row[x], q->color, alpha);
                }
                if (x == x1)
                    break;
            }
            float c = coverage(q, (float)x + 0.5f - cx, py);
            row[x] = mix(row[x], q->color, (uint32_t)(c * opacity + 0.5f));
        }
    }
}

void cpu_render(const DrawList *list, uint32_t *pixels, int stride)
{
    for (int y = 0; y < list->height; y++) {
        uint32_t *row = pixels + (size_t)y * (size_t)stride;
        for (int x = 0; x < list->width; x++)
            row[x] = list->background;
    }
    for (int i = 0; i < list->count; i++)
        render_quad(list, &list->quads[i], pixels, stride);
}
