// Experiment: is it worth using the GPU for the UI?
//
// One scene, described once as a list of quads, drawn by either renderer:
//   gpu_ui            GPU: one instanced draw call through OpenGL 3.3
//   gpu_ui --cpu      CPU: the app's current software path (src/present_*.c)
//   gpu_ui --bench    draw fixed animations as fast as possible, print timings, exit
//
// Mouse wheel scrolls (or zooms the page), the card under the cursor grows,
// Tab switches between library grid and reader page, Escape quits.
#include "../src/present.h"

#define GLAD_GL_IMPLEMENTATION
#include <glad/gl.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    COVER_W = 256, COVER_H = 384, COVERS = 40,
    PAGE_W = 1600, PAGE_H = 2400,
    CARDS = 400, GAP = 32,
    MAX_QUADS = 256, BENCH_FRAMES = 200, BENCH_WARMUP = 20,
};
#define BACKGROUND 0x16161Cu

// ---------------------------------------------------------------- Scene

enum { QUAD_SHADOW = -1, QUAD_PAGE = COVERS }; // otherwise a cover index

typedef struct {
    float x, y, w, h;
    float radius;
    float softness; // shadow blur in pixels
    float image;
    float opacity;
} Quad;

static Quad quads[MAX_QUADS];
static int quad_count;

static uint32_t *covers[COVERS];
static uint32_t *page;

static struct {
    bool reader;
    float scroll, scroll_target;
    float zoom, zoom_target;
    float grow[CARDS];
    double mouse_x, mouse_y;
} ui = {.zoom = 1, .zoom_target = 1};

static uint32_t rgb(float r, float g, float b)
{
    return (uint32_t)(r * 255) << 16 | (uint32_t)(g * 255) << 8 | (uint32_t)(b * 255);
}

static void make_images(void)
{
    for (int i = 0; i < COVERS; i++) {
        covers[i] = malloc(COVER_W * COVER_H * 4);
        float hue = (float)i * 0.61803f * 6.28318f;
        for (int y = 0; y < COVER_H; y++)
            for (int x = 0; x < COVER_W; x++) {
                float v = 0.35f + 0.5f * (float)y / COVER_H;
                if ((x + y + i * 13) / 24 % 4 == 0)
                    v *= 0.8f;
                covers[i][y * COVER_W + x] =
                    rgb(v * (0.6f + 0.4f * cosf(hue)), v * (0.6f + 0.4f * cosf(hue + 2.1f)),
                        v * (0.6f + 0.4f * cosf(hue + 4.2f)));
            }
    }
    // Black line art on white: the worst case for bad scaling, like real manga.
    page = malloc(PAGE_W * PAGE_H * 4);
    for (int y = 0; y < PAGE_H; y++)
        for (int x = 0; x < PAGE_W; x++) {
            bool border = x % 780 < 10 || y % 790 < 10;
            bool lines = (x * 3 + y * 2) % 47 < 3 && (x / 390 + y / 395) % 2;
            page[y * PAGE_W + x] = border || lines ? 0x101010 : 0xF4F4F4;
        }
}

static void push(Quad q)
{
    if (quad_count < MAX_QUADS)
        quads[quad_count++] = q;
}

// Advances animations by dt seconds. Returns whether anything is still moving.
static bool animate(float dt, int width, int height)
{
    float k = 1 - expf(-dt * 16);
    bool moving = false;
    quad_count = 0;

    if (ui.reader) {
        ui.zoom += (ui.zoom_target - ui.zoom) * k;
        moving = fabsf(ui.zoom_target - ui.zoom) > 0.0005f;
        float w = PAGE_W * ui.zoom, h = PAGE_H * ui.zoom;
        push((Quad){((float)width - w) / 2, ((float)height - h) / 2, w, h, 0, 0, QUAD_PAGE, 1});
        return moving;
    }

    int columns = (width - GAP) / (COVER_W + GAP);
    if (columns < 1)
        columns = 1;
    int rows = (CARDS + columns - 1) / columns;
    float limit = (float)(rows * (COVER_H + GAP) + GAP - height);
    ui.scroll_target = fmaxf(0, fminf(ui.scroll_target, limit));
    ui.scroll += (ui.scroll_target - ui.scroll) * k;
    moving = fabsf(ui.scroll_target - ui.scroll) > 0.05f;

    float left = (float)(width - columns * (COVER_W + GAP) + GAP) / 2;
    for (int i = 0; i < CARDS; i++) {
        float x = left + (float)(i % columns * (COVER_W + GAP));
        float y = GAP + (float)(i / columns * (COVER_H + GAP)) - ui.scroll;
        bool hover = ui.mouse_x >= x && ui.mouse_x < x + COVER_W && ui.mouse_y >= y &&
                     ui.mouse_y < y + COVER_H;
        ui.grow[i] += ((float)hover - ui.grow[i]) * k;
        if (fabsf((float)hover - ui.grow[i]) > 0.002f)
            moving = true;
        else
            ui.grow[i] = (float)hover;
        if (y > (float)height + GAP || y + COVER_H < -GAP)
            continue;
        float g = ui.grow[i] * 10;
        push((Quad){x - g, y - g + 6, COVER_W + 2 * g, COVER_H + 2 * g, 12, 14 + g, QUAD_SHADOW,
                    0.55f});
        push((Quad){x - g, y - g, COVER_W + 2 * g, COVER_H + 2 * g, 12, 0,
                    (float)(i % COVERS), 1});
    }
    return moving;
}

// Signed distance from a point (relative to the center) to a rounded box.
static float box_distance(float px, float py, float hw, float hh, float r)
{
    float qx = fabsf(px) - hw + r, qy = fabsf(py) - hh + r;
    float ox = fmaxf(qx, 0), oy = fmaxf(qy, 0);
    return sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0) - r;
}

// ---------------------------------------------------------------- CPU renderer

static uint32_t mix(uint32_t under, uint32_t over, uint32_t a) // a: 0..256
{
    uint32_t rb = ((under & 0xFF00FF) * (256 - a) + (over & 0xFF00FF) * a) >> 8;
    uint32_t g = ((under & 0x00FF00) * (256 - a) + (over & 0x00FF00) * a) >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}

static uint32_t bilinear(const uint32_t *src, int sw, int sh, int u, int v) // 16.16
{
    u = u < 0 ? 0 : u;
    v = v < 0 ? 0 : v;
    int x = u >> 16, y = v >> 16;
    if (x > sw - 2)
        x = sw - 2;
    if (y > sh - 2)
        y = sh - 2;
    const uint32_t *p = src + y * sw + x;
    uint32_t fx = (uint32_t)(u >> 8) & 255, fy = (uint32_t)(v >> 8) & 255;
    return mix(mix(p[0], p[1], fx), mix(p[sw], p[sw + 1], fx), fy);
}

static void cpu_shadow(uint32_t *px, int stride, int width, int height, const Quad *q)
{
    int x0 = (int)fmaxf(q->x - q->softness, 0), y0 = (int)fmaxf(q->y - q->softness, 0);
    int x1 = (int)fminf(q->x + q->w + q->softness, (float)width);
    int y1 = (int)fminf(q->y + q->h + q->softness, (float)height);
    int inner0 = (int)(q->x + 14), inner1 = (int)(q->x + q->w - 14);
    for (int y = y0; y < y1; y++) {
        bool middle = (float)y > q->y + 14 && (float)y < q->y + q->h - 14;
        for (int x = x0; x < x1; x++) {
            if (middle && x == inner0 && inner1 > x)
                x = inner1; // hidden behind the card
            float d = box_distance((float)x + 0.5f - q->x - q->w / 2,
                                   (float)y + 0.5f - q->y - q->h / 2, q->w / 2, q->h / 2,
                                   q->radius);
            float t = fminf(fmaxf((q->softness - d) / (2 * q->softness), 0), 1);
            uint32_t a = (uint32_t)(t * t * (3 - 2 * t) * q->opacity * 256);
            px[y * stride + x] = mix(px[y * stride + x], 0, a);
        }
    }
}

static void cpu_image(uint32_t *px, int stride, int width, int height, const Quad *q)
{
    bool is_page = (int)q->image == QUAD_PAGE;
    const uint32_t *src = is_page ? page : covers[(int)q->image];
    int sw = is_page ? PAGE_W : COVER_W, sh = is_page ? PAGE_H : COVER_H;
    int left = (int)lroundf(q->x), top = (int)lroundf(q->y);
    int w = (int)lroundf(q->w), h = (int)lroundf(q->h), r = (int)q->radius;
    int x0 = left < 0 ? 0 : left, y0 = top < 0 ? 0 : top;
    int x1 = left + w > width ? width : left + w, y1 = top + h > height ? height : top + h;
    if (x0 >= x1)
        return;
    int du = (int)(((int64_t)sw << 16) / w), dv = (int)(((int64_t)sh << 16) / h);

    for (int y = y0; y < y1; y++) {
        uint32_t *row = px + y * stride;
        const uint32_t *src_row = src + (y - top) * sw;
        bool corner_row = y - top < r || top + h - y <= r;
        if (w == sw && h == sh && !corner_row) {
            memcpy(row + x0, src_row + (x0 - left), (size_t)(x1 - x0) * 4);
            continue;
        }
        int v = (y - top) * dv + dv / 2 - 32768;
        for (int x = x0; x < x1; x++) {
            uint32_t c = w == sw && h == sh
                             ? src_row[x - left]
                             : bilinear(src, sw, sh, (x - left) * du + du / 2 - 32768, v);
            if (corner_row && (x - left < r || left + w - x <= r)) {
                float d = box_distance((float)(x - left) + 0.5f - (float)w / 2,
                                       (float)(y - top) + 0.5f - (float)h / 2, (float)w / 2,
                                       (float)h / 2, (float)r);
                c = mix(row[x], c, (uint32_t)(fminf(fmaxf(0.5f - d, 0), 1) * 256));
            }
            row[x] = c;
        }
    }
}

static bool cpu_draw(int width, int height)
{
    int stride;
    uint32_t *px = present_acquire(width, height, &stride);
    if (!px)
        return false;
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++)
            px[y * stride + x] = BACKGROUND;
    for (int i = 0; i < quad_count; i++) {
        if (quads[i].image == QUAD_SHADOW)
            cpu_shadow(px, stride, width, height, &quads[i]);
        else
            cpu_image(px, stride, width, height, &quads[i]);
    }
    present_commit(width, height);
    return true;
}

// ---------------------------------------------------------------- GPU renderer

static const char *vertex_source =
    "#version 330 core\n"
    "layout(location=0) in vec4 rect;\n"
    "layout(location=1) in vec4 style;\n" // radius, softness, image, opacity
    "uniform vec2 view;\n"
    "out vec2 pos; out vec2 uv; flat out vec2 half_size; flat out vec4 look;\n"
    "void main() {\n"
    "  vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1);\n"
    "  float grow = style.y + 1.0;\n"
    "  vec2 p = rect.xy - grow + corner * (rect.zw + 2.0 * grow);\n"
    "  half_size = rect.zw * 0.5; look = style;\n"
    "  pos = p - rect.xy - half_size; uv = (p - rect.xy) / rect.zw;\n"
    "  gl_Position = vec4(p.x / view.x * 2.0 - 1.0, 1.0 - p.y / view.y * 2.0, 0, 1);\n"
    "}\n";

static const char *fragment_source =
    "#version 330 core\n"
    "in vec2 pos; in vec2 uv; flat in vec2 half_size; flat in vec4 look;\n"
    "uniform sampler2DArray covers; uniform sampler2D page; uniform float page_index;\n"
    "out vec4 result;\n"
    "void main() {\n"
    "  vec2 q = abs(pos) - half_size + look.x;\n"
    "  float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - look.x;\n"
    "  vec3 cover = texture(covers, vec3(uv, max(look.z, 0.0))).rgb;\n"
    "  vec3 whole = texture(page, uv).rgb;\n"
    "  if (look.z < 0.0)\n"
    "    result = vec4(0, 0, 0, (1.0 - smoothstep(-look.y, look.y, d)) * look.w);\n"
    "  else\n"
    "    result = vec4(look.z == page_index ? whole : cover, clamp(0.5 - d, 0.0, 1.0));\n"
    "}\n";

static GLint view_uniform;

static GLuint compile(GLenum type, const char *source)
{
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    return shader;
}

static bool gpu_init(void)
{
    if (!gladLoadGL(glfwGetProcAddress))
        return false;
    GLuint program = glCreateProgram();
    glAttachShader(program, compile(GL_VERTEX_SHADER, vertex_source));
    glAttachShader(program, compile(GL_FRAGMENT_SHADER, fragment_source));
    glLinkProgram(program);
    GLint ok;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(program, sizeof log, NULL, log);
        fprintf(stderr, "gpu_ui: shader link failed: %s\n", log);
        return false;
    }
    glUseProgram(program);
    view_uniform = glGetUniformLocation(program, "view");
    glUniform1i(glGetUniformLocation(program, "page"), 1);
    glUniform1f(glGetUniformLocation(program, "page_index"), QUAD_PAGE);

    GLuint array, buffer;
    glGenVertexArrays(1, &array);
    glBindVertexArray(array);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    for (GLuint i = 0; i < 2; i++) {
        glEnableVertexAttribArray(i);
        glVertexAttribPointer(i, 4, GL_FLOAT, GL_FALSE, sizeof(Quad), (void *)(uintptr_t)(16 * i));
        glVertexAttribDivisor(i, 1);
    }
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glClearColor((BACKGROUND >> 16) / 255.0f, (BACKGROUND >> 8 & 255) / 255.0f,
                 (BACKGROUND & 255) / 255.0f, 1);
    return true;
}

static void gpu_upload_images(void)
{
    GLuint textures[2];
    glGenTextures(2, textures);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D_ARRAY, textures[0]);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, COVER_W, COVER_H, COVERS, 0, GL_BGRA,
                 GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
    for (int i = 0; i < COVERS; i++)
        glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, i, COVER_W, COVER_H, 1, GL_BGRA,
                        GL_UNSIGNED_INT_8_8_8_8_REV, covers[i]);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, textures[1]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, PAGE_W, PAGE_H, 0, GL_BGRA,
                 GL_UNSIGNED_INT_8_8_8_8_REV, page);
    GLenum targets[] = {GL_TEXTURE_2D_ARRAY, GL_TEXTURE_2D};
    for (int i = 0; i < 2; i++) {
        glActiveTexture(GL_TEXTURE0 + (GLenum)i);
        glGenerateMipmap(targets[i]);
        glTexParameteri(targets[i], GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(targets[i], GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(targets[i], GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(targets[i], GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
}

static void gpu_draw(int width, int height)
{
    glViewport(0, 0, width, height);
    glUniform2f(view_uniform, (float)width, (float)height);
    glClear(GL_COLOR_BUFFER_BIT);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof *quads * (size_t)quad_count), quads,
                 GL_STREAM_DRAW);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, quad_count);
}

// ---------------------------------------------------------------- Window

static bool dirty = true;

static void on_scroll(GLFWwindow *window, double dx, double dy)
{
    (void)window, (void)dx;
    if (ui.reader)
        ui.zoom_target = fmaxf(0.3f, fminf(ui.zoom_target * powf(1.15f, (float)dy), 4));
    else
        ui.scroll_target -= (float)dy * 160;
    dirty = true;
}

static void on_cursor(GLFWwindow *window, double x, double y)
{
    int ww, wh, fw, fh;
    glfwGetWindowSize(window, &ww, &wh);
    glfwGetFramebufferSize(window, &fw, &fh);
    ui.mouse_x = x * fw / (ww ? ww : 1);
    ui.mouse_y = y * fh / (wh ? wh : 1);
    dirty = true;
}

static void on_key(GLFWwindow *window, int key, int code, int action, int mods)
{
    (void)code, (void)mods;
    if (action != GLFW_PRESS)
        return;
    if (key == GLFW_KEY_ESCAPE)
        glfwSetWindowShouldClose(window, GLFW_TRUE);
    if (key == GLFW_KEY_TAB)
        ui.reader = !ui.reader;
    dirty = true;
}

static void on_refresh(GLFWwindow *window)
{
    (void)window;
    dirty = true;
}

static int compare(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void bench(GLFWwindow *window, bool cpu)
{
    static double wall[BENCH_FRAMES], busy[BENCH_FRAMES];
    for (int scene = 0; scene < 2; scene++) {
        ui.reader = scene;
        int width = 0, height = 0;
        for (int i = -BENCH_WARMUP; i < BENCH_FRAMES; i++) {
            glfwPollEvents();
            glfwGetFramebufferSize(window, &width, &height);
            float t = (float)(i + BENCH_WARMUP) / 60;
            ui.scroll_target = ui.scroll = t * 1500;
            ui.zoom_target = ui.zoom = 1.2f + 0.4f * sinf(t * 2);
            ui.mouse_x = width / 2.0; // keeps some cards growing and shrinking
            ui.mouse_y = height / 2.0;
            animate(1 / 60.0f, width, height);

            double start = glfwGetTime(), submitted;
            if (cpu) {
                cpu_draw(width, height);
                submitted = glfwGetTime();
            } else {
                gpu_draw(width, height);
                submitted = glfwGetTime();
                glFinish(); // wait, so the GPU's own work is counted
            }
            if (i >= 0) {
                busy[i] = (submitted - start) * 1e3;
                wall[i] = (glfwGetTime() - start) * 1e3;
            }
            if (!cpu)
                glfwSwapBuffers(window);
        }
        qsort(wall, BENCH_FRAMES, sizeof *wall, compare);
        qsort(busy, BENCH_FRAMES, sizeof *busy, compare);
        printf("%s %-6s %dx%d  frame median %6.2f ms  p95 %6.2f ms  |  cpu part median %6.2f ms\n",
               cpu ? "CPU" : "GPU", scene ? "page" : "grid", width, height,
               wall[BENCH_FRAMES / 2], wall[BENCH_FRAMES * 95 / 100], busy[BENCH_FRAMES / 2]);
    }
}

int main(int argc, char **argv)
{
    bool cpu = false, benchmark = false;
    for (int i = 1; i < argc; i++) {
        cpu |= !strcmp(argv[i], "--cpu");
        benchmark |= !strcmp(argv[i], "--bench");
    }

    glfwInitHint(GLFW_WAYLAND_LIBDECOR, GLFW_WAYLAND_DISABLE_LIBDECOR);
    if (!glfwInit())
        return EXIT_FAILURE;
    if (cpu) {
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    } else {
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
        glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
        glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE); // required on macOS
        glfwWindowHint(GLFW_DEPTH_BITS, 0);
        glfwWindowHint(GLFW_STENCIL_BITS, 0);
    }
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
    GLFWwindow *window =
        glfwCreateWindow(1280, 800, cpu ? "UI experiment: CPU" : "UI experiment: GPU", NULL, NULL);
    if (!window) {
        fprintf(stderr, "gpu_ui: could not create a window\n");
        return EXIT_FAILURE;
    }

    make_images();
    if (cpu) {
        if (!present_init(window))
            return EXIT_FAILURE;
    } else {
        glfwMakeContextCurrent(window);
        glfwSwapInterval(benchmark ? 0 : 1);
        if (!gpu_init())
            return EXIT_FAILURE;
        double start = glfwGetTime();
        gpu_upload_images();
        glFinish();
        printf("renderer: %s\nupload %d covers and 1 page: %.1f ms\n", glGetString(GL_RENDERER),
               COVERS, (glfwGetTime() - start) * 1e3);
    }

    // Wait until the compositor lets us draw.
    while (!glfwGetWindowAttrib(window, GLFW_VISIBLE))
        glfwWaitEvents();

    if (benchmark) {
        bench(window, cpu);
        if (cpu)
            present_shutdown();
        glfwTerminate();
        return EXIT_SUCCESS;
    }

    glfwSetScrollCallback(window, on_scroll);
    glfwSetCursorPosCallback(window, on_cursor);
    glfwSetKeyCallback(window, on_key);
    glfwSetWindowRefreshCallback(window, on_refresh);

    double last = glfwGetTime();
    while (!glfwWindowShouldClose(window)) {
        if (!dirty) {
            glfwWaitEvents(); // idle: no CPU or GPU use
            last = glfwGetTime();
            continue; // drawing on every event would itself cause more events
        }
        double start = glfwGetTime();
        float dt = fminf((float)(start - last), 0.05f);
        last = start;

        int width, height;
        glfwGetFramebufferSize(window, &width, &height);
        dirty = animate(dt, width, height);
        if (cpu) {
            if (!cpu_draw(width, height))
                break;
            // The software path has no vsync yet, so pace it by hand.
            double left = 1 / 60.0 - (glfwGetTime() - start);
            if (dirty && left > 0)
                glfwWaitEventsTimeout(left);
            else
                glfwPollEvents();
        } else {
            gpu_draw(width, height);
            glfwSwapBuffers(window);
            glfwPollEvents();
        }
    }

    if (cpu)
        present_shutdown();
    glfwTerminate();
    return EXIT_SUCCESS;
}
