// Draws the same list with OpenGL and with the CPU, and compares: they must give the same
// picture. Needs a screen and a driver, so it is not one of the usual tests. With the name
// of a folder it leaves both pictures there.
#include "../src/draw.h"
#include "../src/render_cpu.h"
#include "../src/render_gl.h"

#include <glad/gl.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <math.h>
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

static void describe(DrawList *list, Image *image, float scale)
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

static bool compare(float scale, const char *folder)
{
    uint32_t *cpu = new_pixels(W * H), *read = new_pixels(W * H), *gpu = new_pixels(W * H);
    Image image = new_image();
    DrawList list;
    describe(&list, &image, scale);
    cpu_render(&list, cpu, W); // first: the other one takes the pixels of the picture
    while (!gl_render(&list))
        ;
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, W, H, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, read);
    GLenum error = glGetError();
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            gpu[y * W + x] = read[(H - 1 - y) * W + x];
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
           (double)scale, average, part, error ? ", OpenGL error" : "", ok ? "" : ": FAILED");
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
    free(read);
    free(gpu);
    return ok;
}

int main(int argc, char **argv)
{
    if (!glfwInit())
        return EXIT_FAILURE;
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
    glfwWindowHint(GLFW_COCOA_RETINA_FRAMEBUFFER, GLFW_FALSE);
    GLFWwindow *window = glfwCreateWindow(W, H, "render_test", NULL, NULL);
    if (!window) {
        fprintf(stderr, "There is no OpenGL 3.3 here\n");
        glfwTerminate();
        return EXIT_FAILURE;
    }
    glfwMakeContextCurrent(window);
    bool ok = gl_init(glfwGetProcAddress);
    if (ok) {
        printf("%s\n", (const char *)glGetString(GL_RENDERER));
        const char *folder = argc > 1 ? argv[1] : NULL;
        ok = compare(1, folder);
        ok = compare(2, folder) && ok;
    }
    glfwTerminate();
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
