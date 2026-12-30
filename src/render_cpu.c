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

// Where a row or column of the screen falls in a picture, in 1/256 pixels.
static int position(float center, float step, int size)
{
    int p = (int)((center * step - 0.5f) * 256);
    return p < 0 ? 0 : p > (size - 1) * 256 ? (size - 1) * 256 : p;
}

// Blends the four picture pixels around a point.
static uint32_t bilinear(const Image *image, int u, int v)
{
    int x = u >> 8, y = v >> 8;
    int right = x + 1 < image->width, below = y + 1 < image->height ? image->width : 0;
    uint32_t fx = (uint32_t)u & 255, fy = (uint32_t)v & 255;
    const uint32_t *p = image->pixels + (size_t)y * (size_t)image->width + x;
    return mix(mix(p[0], p[right], fx), mix(p[below], p[below + right], fx), fy);
}

// Averages n x n picture pixels around a point. Without this, thin lines would
// vanish from pictures drawn at less than half their size.
static uint32_t average(const Image *image, int u, int v, int n)
{
    int x = (u + 128 - (n - 1) * 128) >> 8, y = (v + 128 - (n - 1) * 128) >> 8;
    int x1 = x + n < image->width ? x + n : image->width;
    int y1 = y + n < image->height ? y + n : image->height;
    int x0 = x > 0 ? x : 0, y0 = y > 0 ? y : 0;
    uint32_t red = 0, green = 0, blue = 0, count = (uint32_t)((x1 - x0) * (y1 - y0));
    for (y = y0; y < y1; y++) {
        const uint32_t *row = image->pixels + (size_t)y * (size_t)image->width;
        for (x = x0; x < x1; x++) {
            red += row[x] >> 16 & 255;
            green += row[x] >> 8 & 255;
            blue += row[x] & 255;
        }
    }
    return red / count << 16 | green / count << 8 | blue / count;
}

static uint32_t sample(const Image *image, int u, int v, int n)
{
    return n > 1 ? average(image, u, v, n) : bilinear(image, u, v);
}

static void render_glyph(const DrawList *list, const Quad *q, uint32_t *pixels, int stride)
{
    int left = (int)q->x, top = (int)q->y, w = (int)q->w, h = (int)q->h;
    uint32_t opacity = (q->color >> 24) + (q->color >> 31); // 0..256
    const GlyphAtlas *atlas = list->glyphs;
    for (int y = top < 0 ? -top : 0; y < h && top + y < list->height; y++) {
        const uint8_t *from = atlas->pixels + ((int)q->v + y) * atlas->size + (int)q->u;
        uint32_t *to = pixels + (size_t)(top + y) * (size_t)stride + left;
        for (int x = left < 0 ? -left : 0; x < w && left + x < list->width; x++) {
            uint32_t alpha = (uint32_t)from[x] + (from[x] >> 7);
            if (alpha)
                to[x] = mix(to[x], q->color, alpha * opacity >> 8);
        }
    }
}

static void render_quad(const DrawList *list, const Quad *q, uint32_t *pixels, int stride)
{
    const Image *image = q->kind == QUAD_IMAGE ? q->image : NULL;
    float cx = q->x + q->w / 2, cy = q->y + q->h / 2;
    float opacity = (float)(q->color >> 24) / 255 * 256;
    int x0 = clamp(floorf(q->x - 1), 0, list->width);
    int x1 = clamp(ceilf(q->x + q->w + 1), 0, list->width);
    int y0 = clamp(floorf(q->y - 1), 0, list->height);
    int y1 = clamp(ceilf(q->y + q->h + 1), 0, list->height);
    float du = image ? (float)image->width / q->w : 0;
    float dv = image ? (float)image->height / q->h : 0;
    int n = clamp(fminf(du, dv), 1, 64); // picture pixels per screen pixel

    for (int y = y0; y < y1; y++) {
        uint32_t *row = pixels + (size_t)y * (size_t)stride;
        float py = (float)y + 0.5f - cy;
        int v = image ? position((float)y + 0.5f - q->y, dv, image->height) : 0;

        // Away from the left and right edges, coverage is the same for the whole
        // row. Edges are only wide where the corners are rounded.
        float edge = fabsf(py) < q->h / 2 - q->radius ? 1 : q->radius + 1;
        int span0 = clamp(ceilf(q->x + edge), x0, x1);
        int span1 = clamp(floorf(q->x + q->w - edge), span0, x1);
        uint32_t span_alpha = (uint32_t)(coverage(q, 0, py) * opacity + 0.5f);

        for (int x = x0; x < x1; x++) {
            if (x == span0 && span1 > span0) {
                if (image) {
                    for (; x < span1; x++) {
                        int u = position((float)x + 0.5f - q->x, du, image->width);
                        uint32_t color = sample(image, u, v, n);
                        row[x] = span_alpha == 256 ? color : mix(row[x], color, span_alpha);
                    }
                } else if (span_alpha == 256) {
                    for (; x < span1; x++)
                        row[x] = q->color & 0xFFFFFF;
                } else {
                    for (; x < span1; x++)
                        row[x] = mix(row[x], q->color, span_alpha);
                }
                if (x == x1)
                    break;
            }
            uint32_t alpha =
                (uint32_t)(coverage(q, (float)x + 0.5f - cx, py) * opacity + 0.5f);
            if (alpha) {
                int u = image ? position((float)x + 0.5f - q->x, du, image->width) : 0;
                row[x] = mix(row[x], image ? sample(image, u, v, n) : q->color, alpha);
            }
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
    for (int i = 0; i < list->count; i++) {
        const Quad *q = &list->quads[i];
        if (q->kind == QUAD_GLYPH)
            render_glyph(list, q, pixels, stride);
        else if (q->kind == QUAD_SOLID || q->image->pixels)
            render_quad(list, q, pixels, stride);
    }
}
