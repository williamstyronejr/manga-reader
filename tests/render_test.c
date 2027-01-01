// Draws the same list with the GPU and with the CPU, and compares: they must give the same
// picture. Needs a driver, so it is not one of the usual tests. With the name of a folder it
// leaves both pictures there.
#include "render_test.h"
#include "../src/render_cpu.h"

#include <stdio.h>
#include <stdlib.h>

enum { W = 901, H = 640, SIDE = 256 };

static uint32_t *new_pixels(int count)
{
    uint32_t *pixels = malloc((size_t)count * sizeof *pixels);
    if (!pixels)
        exit(EXIT_FAILURE);
    return pixels;
}

static Image new_image(void) // smooth, because pictures are scaled in different ways
{
    Image image = {.width = SIDE, .height = SIDE, .pixels = new_pixels(SIDE * SIDE)};
    for (int y = 0; y < SIDE; y++)
        for (int x = 0; x < SIDE; x++)
            image.pixels[y * SIDE + x] = (uint32_t)x << 16 | (uint32_t)y << 8 | 0x80;
    return image;
}

// Letters are squares here, each with edges that fade out in its own way.
static void draw_letters(GlyphAtlas *atlas, int top, int bottom)
{
    for (int y = top; y < bottom; y++)
        for (int x = 0; x < atlas->size; x++)
            atlas->pixels[y * atlas->size + x] =
                (uint8_t)((x % 16) * (y % 16) + (x / 16 + y / 16 * 3) % 4 * 10);
    atlas->dirty_top = top;
    atlas->dirty_bottom = bottom;
}

static GlyphAtlas new_atlas(int size) // the lower half is still empty
{
    GlyphAtlas atlas = {.pixels = calloc((size_t)size, (size_t)size), .size = size};
    if (!atlas.pixels)
        exit(EXIT_FAILURE);
    draw_letters(&atlas, 0, size / 2);
    return atlas;
}

static void describe(DrawList *list, Image *image, GlyphAtlas *atlas, float scale)
{
    *list = (DrawList){.width = W, .height = H, .scale = scale, .background = 0xFF16161C};
    draw_quad(list, (Quad){.x = 220, .y = 40, .w = 256, .h = 256, .radius = 12,
                           .color = 0xFF000000, .kind = QUAD_IMAGE, .image = image});
    draw_quad(list, (Quad){.x = 500, .y = 60, .w = 200, .h = 300, .radius = 20,
                           .color = 0xFFE04030});
    draw_quad(list, (Quad){.x = 240, .y = 330, .w = 300, .h = 200, .color = 0xFFFFFFFF});
    draw_quad(list, (Quad){.x = 740, .y = 100, .w = 120, .h = 400, .color = 0xFF30C060});
    // Dark, light, see-through, mirrored at both edges, and one on top of another.
    draw_quad(list, (Quad){.x = 350, .y = 150, .w = 260, .h = 240, .radius = 16,
                           .color = 0x992B2B35, .kind = QUAD_GLASS, .v = 1});
    draw_quad(list, (Quad){.x = 380, .y = 420, .w = 400, .h = 60, .radius = 30,
                           .color = 0x99FFFFFF, .kind = QUAD_GLASS, .v = 1});
    draw_quad(list, (Quad){.x = 230, .y = 500, .w = 300, .h = 100, .radius = 10,
                           .color = 0x80202060, .kind = QUAD_GLASS, .v = 0.5f});
    draw_quad(list, (Quad){.x = 10, .y = 10, .w = 190, .h = H - 20, .radius = 18,
                           .color = 0x80111116, .kind = QUAD_GLASS, .u = 1, .v = 1});
    draw_quad(list, (Quad){.x = 860, .y = 10, .w = 36, .h = H - 20, .radius = 8,
                           .color = 0x80F0F0F0, .kind = QUAD_GLASS, .u = -1, .v = 1});
    draw_quad(list, (Quad){.x = 560, .y = 300, .w = 150, .h = 160, .radius = 16,
                           .color = 0x992B2B35, .kind = QUAD_GLASS, .v = 1});
    list->glyphs = atlas;
    for (int i = 0; i < atlas->size / 16 * (atlas->size / 16); i++)
        draw_quad(list, (Quad){.x = (float)(40 + i % 40 * 18), .y = (float)(545 + i / 40 * 18),
                               .w = 15, .h = 16, .color = i % 2 ? 0xFFF0F0F0 : 0xC07C9CFF,
                               .kind = QUAD_GLYPH, .u = (float)(i % (atlas->size / 16) * 16),
                               .v = (float)(i / (atlas->size / 16) * 16)});
}

static void save(const char *folder, const char *name, const uint32_t *pixels)
{
    char path[1000];
    snprintf(path, sizeof path, "%s/%s.ppm", folder, name);
    FILE *file = fopen(path, "wb");
    if (!file)
        return;
    fprintf(file, "P6 %d %d 255\n", W, H);
    for (int i = 0; i < W * H; i++)
        for (int shift = 16; shift >= 0; shift -= 8)
            fputc((int)(pixels[i] >> shift & 255), file);
    fclose(file);
}

static bool compare(float scale, GlyphAtlas *atlas, const char *folder)
{
    uint32_t *cpu = new_pixels(W * H), *gpu = new_pixels(W * H);
    Image image = new_image();
    DrawList list;
    describe(&list, &image, atlas, scale);
    cpu_render(&list, cpu, W); // first: the other one takes the pixels of the picture
    while (!test_renderer.render(&list))
        ;
    bool error = !test_renderer.read(gpu);
    double sum = 0;
    int far_off = 0;
    for (int i = 0; i < W * H; i++) {
        int most = 0;
        for (int shift = 0; shift < 24; shift += 8) {
            int difference = abs((int)(cpu[i] >> shift & 255) - (int)(gpu[i] >> shift & 255));
            most = difference > most ? difference : most;
        }
        sum += most;
        far_off += most > 16;
    }
    double average = sum / (W * H), part = 100.0 * far_off / (W * H);
    bool ok = !error && average < 1.5 && part < 0.5;
    printf("scale %g: average difference %.2f of 255, %.2f%% of the pixels far off%s%s\n",
           (double)scale, average, part, error ? ", with an error" : "", ok ? "" : ": FAILED");
    if (folder) {
        char name[32];
        snprintf(name, sizeof name, "cpu-%g", (double)scale);
        save(folder, name, cpu);
        snprintf(name, sizeof name, "gpu-%g", (double)scale);
        save(folder, name, gpu);
    }
    image_free(&image);
    draw_list_free(&list);
    free(cpu);
    free(gpu);
    return ok;
}

// What render_part gives, put on top of the rest, must look like all of it drawn at once.
static bool compare_part(void)
{
    enum { X = 150, Y = 90, PART_W = 500, PART_H = 380, AREA = PART_W * PART_H };
    uint32_t *whole = new_pixels(W * H), *under = new_pixels(W * H);
    uint32_t *all = new_pixels(W * H), *part = new_pixels(AREA);
    Image image = new_image();
    DrawList list = {.width = W, .height = H, .scale = 1, .background = 0xFF16161C};
    draw_quad(&list, (Quad){.x = 100, .y = 40, .w = 400, .h = 256, .color = 0xFFE04030});
    const int below = list.count;
    draw_quad(&list, (Quad){.x = 200, .y = 100, .w = 200, .h = 300, .radius = 30,
                            .color = 0x80FFFFFF});
    draw_quad(&list, (Quad){.x = 300, .y = 200, .w = 256, .h = 200, .radius = 12,
                            .color = 0xC0000000, .kind = QUAD_IMAGE, .image = &image});
    draw_quad(&list, (Quad){.x = 160.5f, .y = 380, .w = 200, .h = 50, .radius = 25,
                            .color = 0x6020E040});
    while (!test_renderer.render(&list))
        ;
    bool read = test_renderer.read(whole);
    DrawList top = list;
    top.quads += below;
    top.count -= below;
    // One that is larger first, so that the memory for it does not have the same size.
    bool complete = test_renderer.render_part(&top, 0, 0, W, H, all);
    complete = test_renderer.render_part(&top, X, Y, PART_W, PART_H, part) && complete;
    bool same = true;
    for (int y = 0; y < PART_H; y++)
        for (int x = 0; x < PART_W; x++)
            same = same && part[y * PART_W + x] == all[(y + Y) * W + x + X];
    list.count = below;
    complete = test_renderer.render(&list) && complete; // the window still works
    read = test_renderer.read(under) && read;
    int most = 0;
    for (int y = 0; y < PART_H; y++) {
        for (int x = 0; x < PART_W; x++) {
            uint32_t over = part[y * PART_W + x];
            int at = (y + Y) * W + x + X, rest = 255 - (int)(over >> 24);
            for (int shift = 0; shift < 24; shift += 8) {
                int mixed = (int)(over >> shift & 255) +
                            ((int)(under[at] >> shift & 255) * rest + 127) / 255;
                int difference = abs(mixed - (int)(whole[at] >> shift & 255));
                most = difference > most ? difference : most;
            }
        }
    }
    bool ok = read && complete && same && most <= 3 && part[0] == 0;
    printf("part: largest difference %d of 255%s\n", most, ok ? "" : ": FAILED");
    image_free(&image);
    draw_list_free(&list);
    free(whole);
    free(under);
    free(part);
    free(all);
    return ok;
}

int main(int argc, char **argv)
{
    if (!test_renderer.open(W, H)) {
        fprintf(stderr, "There is no %s here\n", test_renderer.name);
        return EXIT_FAILURE;
    }
    const char *folder = argc > 1 ? argv[1] : NULL;
    // First with new letters, then with some more, and then with room for more.
    GlyphAtlas small = new_atlas(64), large = new_atlas(128);
    bool ok = compare(1, &small, folder);
    draw_letters(&small, 32, 64);
    ok = compare(2, &small, folder) && ok;
    ok = compare(3, &large, folder) && ok;
    free(small.pixels);
    free(large.pixels);
    if (test_renderer.render_part)
        ok = compare_part() && ok;
    test_renderer.close();
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
