#include "render_cpu.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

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

// ---------------------------------------------------------------- Glass

// What is behind it: squares of `cell` pixels, averaged and blurred.
typedef struct {
    float *cells; // red, green, blue; 0 to 1
    int left, top, columns, rows; // in cells, from the corner of the window
    int cell;
} Blur;

static void blur_line(float *cells, int count, int step) // step: to the next one
{
    float before[2][3], now[3], *p = cells;
#define CELL(i) (cells + ((i) < 0 ? 0 : (i) >= count ? count - 1 : (i)) * step)
    memcpy(before[0], p, sizeof now);
    memcpy(before[1], p, sizeof now);
    for (int i = 0; i < count; i++, p += step) {
        memcpy(now, p, sizeof now);
        for (int k = 0; k < 3; k++)
            p[k] = 0.0625f * (before[0][k] + CELL(i + 2)[k]) +
                   0.25f * (before[1][k] + CELL(i + 1)[k]) + 0.375f * now[k];
        memcpy(before[0], before[1], sizeof now);
        memcpy(before[1], now, sizeof now);
    }
#undef CELL
}

// Of what is between x0 and x1, and y0 and y1.
static bool blur_make(Blur *b, const DrawList *list, const uint32_t *pixels, int stride, float x0,
                      float x1, float y0, float y1)
{
    int cell = b->cell = draw_glass_cell(list->scale);
    int all_columns = (list->width + cell - 1) / cell, all_rows = (list->height + cell - 1) / cell;
    b->left = clamp(x0 / (float)cell - 3, 0, all_columns - 1);
    b->top = clamp(y0 / (float)cell - 3, 0, all_rows - 1);
    b->columns = clamp(x1 / (float)cell + 4, b->left + 1, all_columns) - b->left;
    b->rows = clamp(y1 / (float)cell + 4, b->top + 1, all_rows) - b->top;
    b->cells = malloc((size_t)b->columns * (size_t)b->rows * 3 * sizeof *b->cells);
    if (!b->cells)
        return false;
    for (int row = 0; row < b->rows; row++) {
        for (int column = 0; column < b->columns; column++) {
            int left = (b->left + column) * cell, top = (b->top + row) * cell;
            int right = left + cell < list->width ? left + cell : list->width;
            int bottom = top + cell < list->height ? top + cell : list->height;
            uint32_t red = 0, green = 0, blue = 0;
            for (int y = top; y < bottom; y++) {
                const uint32_t *from = pixels + (size_t)y * (size_t)stride;
                for (int x = left; x < right; x++) {
                    red += from[x] >> 16 & 255;
                    green += from[x] >> 8 & 255;
                    blue += from[x] & 255;
                }
            }
            float *to = b->cells + (row * b->columns + column) * 3;
            float part = 1 / (255 * (float)((right - left) * (bottom - top)));
            to[0] = (float)red * part;
            to[1] = (float)green * part;
            to[2] = (float)blue * part;
        }
    }
    for (int row = 0; row < b->rows; row++)
        blur_line(b->cells + row * b->columns * 3, b->columns, 3);
    for (int column = 0; column < b->columns; column++)
        blur_line(b->cells + column * 3, b->rows, b->columns * 3);
    return true;
}

static void blur_sample(const Blur *b, float x, float y, float color[3])
{
    x = fminf(fmaxf(x / (float)b->cell - 0.5f - (float)b->left, 0), (float)(b->columns - 1));
    y = fminf(fmaxf(y / (float)b->cell - 0.5f - (float)b->top, 0), (float)(b->rows - 1));
    int column = (int)x, row = (int)y;
    float fx = x - (float)column, fy = y - (float)row;
    const float *p = b->cells + (row * b->columns + column) * 3;
    int right = column + 1 < b->columns ? 3 : 0, below = row + 1 < b->rows ? b->columns * 3 : 0;
    for (int k = 0; k < 3; k++)
        color[k] = (p[k] * (1 - fx) + p[k + right] * fx) * (1 - fy) +
                   (p[k + below] * (1 - fx) + p[k + below + right] * fx) * fy;
}

static float gray_of(const float color[3])
{
    return color[0] * 0.2126f + color[1] * 0.7152f + color[2] * 0.0722f;
}

static void blend(float color[3], const float over[3], float opacity)
{
    for (int k = 0; k < 3; k++)
        color[k] += (over[k] - color[k]) * opacity;
}

static void unpack(uint32_t from, float color[3])
{
    for (int k = 0; k < 3; k++)
        color[k] = (float)(from >> (16 - 8 * k) & 255) / 255;
}

// The fragment shader in render_gl.c does the same math.
static void render_glass(const DrawList *list, const Quad *q, uint32_t *pixels, int stride)
{
    int x0 = clamp(floorf(q->x), 0, list->width), x1 = clamp(ceilf(q->x + q->w), 0, list->width);
    int y0 = clamp(floorf(q->y), 0, list->height), y1 = clamp(ceilf(q->y + q->h), 0, list->height);
    if (x0 >= x1 || y0 >= y1)
        return;
    float mirror = q->u > 0 ? 2 * (q->x + q->w) : 2 * q->x; // the other place, plus this one
    Blur blur;
    if (!blur_make(&blur, list, pixels, stride, q->u != 0 ? mirror - (float)x1 : (float)x0,
                   q->u != 0 ? mirror - (float)x0 : (float)x1, (float)y0, (float)y1))
        return;
    // What was there, for the lens, which looks further inside.
    size_t width = (size_t)(x1 - x0);
    uint32_t *copy = malloc(width * (size_t)(y1 - y0) * sizeof *copy);
    for (int y = y0; copy && y < y1; y++)
        memcpy(copy + (size_t)(y - y0) * width, pixels + (size_t)y * (size_t)stride + x0,
               width * sizeof *copy);

    float fill[3], cx = q->x + q->w / 2, cy = q->y + q->h / 2;
    unpack(q->color, fill);
    float tint = (float)(q->color >> 24) / 255, edge = GLASS_EDGE * list->scale;
    float shine_width = fmaxf(GLASS_SHINE * list->scale, 1);
    bool dark = gray_of(fill) < 0.5f;
    const float shine_color[3] = {dark, dark, dark};
    for (int y = y0; y < y1; y++) {
        uint32_t *row = pixels + (size_t)y * (size_t)stride;
        for (int x = x0; x < x1; x++) {
            float at_x = (float)x + 0.5f, at_y = (float)y + 0.5f, px = at_x - cx, py = at_y - cy;
            float qx = fabsf(px) - q->w / 2 + q->radius, qy = fabsf(py) - q->h / 2 + q->radius;
            float ox = fmaxf(qx, 0), oy = fmaxf(qy, 0), corner = sqrtf(ox * ox + oy * oy);
            float distance = corner + fminf(fmaxf(qx, qy), 0) - q->radius;
            float cover = fminf(fmaxf(0.5f - distance, 0), 1) * q->v;
            if (cover <= 0)
                continue;
            float color[3];
            blur_sample(&blur, q->u != 0 ? mirror - at_x : at_x, at_y, color);
            float gray = gray_of(color);
            for (int k = 0; k < 3; k++)
                color[k] = fminf(fmaxf(gray + (color[k] - gray) * 1.5f, 0), 1);
            float lens = fminf(fmaxf(1 + distance / edge, 0), 1);
            if (lens > 0) {
                float nx = qx > qy, ny = !(qx > qy);
                if (qx > 0 && qy > 0) {
                    nx = qx / corner;
                    ny = qy / corner;
                }
                nx = px < 0 ? -nx : nx;
                ny = py < 0 ? -ny : ny;
                lens *= lens;
                if (q->u == 0 && copy) {
                    int from_x = clamp(at_x - nx * lens * edge * 2, x0, x1 - 1) - x0;
                    int from_y = clamp(at_y - ny * lens * edge * 2, y0, y1 - 1) - y0;
                    float sharp[3];
                    unpack(copy[(size_t)from_y * width + (size_t)from_x], sharp);
                    blend(color, sharp, lens * 0.5f);
                }
                blend(color, fill, tint);
                float light = nx * -0.4472f + ny * -0.8944f;
                float line = fminf(fmaxf(1 + distance / shine_width, 0), 1);
                blend(color, shine_color, line * (dark ? 0.12f + 0.4f * light * light
                                                       : 0.14f + 0.1f * fabsf(light)));
            } else {
                blend(color, fill, tint);
            }
            uint32_t packed = (uint32_t)(color[0] * 255 + 0.5f) << 16 |
                              (uint32_t)(color[1] * 255 + 0.5f) << 8 |
                              (uint32_t)(color[2] * 255 + 0.5f);
            row[x] = mix(row[x], packed, (uint32_t)(cover * 256 + 0.5f));
        }
    }
    free(copy);
    free(blur.cells);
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
        else if (q->kind == QUAD_GLASS)
            render_glass(list, q, pixels, stride);
        else if (q->kind == QUAD_SOLID || q->image->pixels)
            render_quad(list, q, pixels, stride);
    }
}
