#include "render_gl.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

#define GLAD_GL_IMPLEMENTATION
#include <glad/gl.h>

enum { UPLOADS_PER_FRAME = 4 };

// Every shape is one instance of a four-corner strip. Only a different picture
// needs a new draw call. The fragment shader rounds and smooths the edges.
static const char *vertex_source =
    "#version 330 core\n"
    "layout(location = 0) in vec4 rect;\n"
    "layout(location = 1) in float radius;\n"
    "layout(location = 2) in vec4 color;\n"
    "layout(location = 3) in int kind;\n"
    "layout(location = 4) in vec2 glyph;\n"
    "uniform vec2 view;\n"
    "out vec2 pos;\n"
    "flat out vec2 half_size;\n"
    "flat out float corner;\n"
    "flat out vec4 fill;\n"
    "flat out int what;\n"
    "flat out vec2 letter;\n"
    "void main() {\n"
    "    vec2 side = vec2(gl_VertexID & 1, gl_VertexID >> 1);\n"
    "    vec2 p = rect.xy - 1.0 + side * (rect.zw + 2.0);\n" // room for smooth edges
    "    half_size = rect.zw * 0.5;\n"
    "    corner = radius;\n"
    "    fill = color;\n"
    "    what = kind;\n"
    "    letter = glyph;\n"
    "    pos = p - rect.xy - half_size;\n"
    "    gl_Position = vec4(p.x / view.x * 2.0 - 1.0, 1.0 - p.y / view.y * 2.0, 0.0, 1.0);\n"
    "}\n";

static const char *fragment_source =
    "#version 330 core\n"
    "in vec2 pos;\n"
    "flat in vec2 half_size;\n"
    "flat in float corner;\n"
    "flat in vec4 fill;\n"
    "flat in int what;\n"
    "flat in vec2 letter;\n"
    "uniform sampler2D picture;\n"
    "uniform sampler2D atlas;\n"
    "out vec4 result;\n"
    "void main() {\n"
    "    vec2 q = abs(pos) - half_size + corner;\n"
    "    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - corner;\n"
    "    float cover = clamp(0.5 - d, 0.0, 1.0);\n"
    "    vec2 at = pos + half_size;\n"
    "    vec3 image = texture(picture, at / (half_size * 2.0)).rgb;\n"
    "    if (what == 2)\n"
    "        cover *= texelFetch(atlas, ivec2(letter + at), 0).r;\n"
    "    result = vec4(what == 1 ? image : fill.rgb, fill.a * cover);\n"
    "}\n";

static struct {
    GLint view;
    GLuint atlas;
    int atlas_size;
    bool started;
} r;

static GLuint compile(GLenum type, const char *source)
{
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    GLint ok;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(shader, sizeof log, NULL, log);
        fprintf(stderr, "manga-reader: shader error: %s\n", log);
    }
    return shader;
}

// Makes the next draw call begin with this shape. (Drawing from a given
// instance directly needs GL 4.2, which macOS does not have.)
static void point_at(int first)
{
    size_t base = (size_t)first * sizeof(Quad);
    GLsizei step = sizeof(Quad);
#define AT(field) (void *)(base + offsetof(Quad, field))
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, step, AT(x));
    glVertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, step, AT(radius));
    // GL_BGRA matches 0xAARRGGBB as stored on little-endian machines.
    glVertexAttribPointer(2, GL_BGRA, GL_UNSIGNED_BYTE, GL_TRUE, step, AT(color));
    glVertexAttribIPointer(3, 1, GL_INT, step, AT(kind));
    glVertexAttribPointer(4, 2, GL_FLOAT, GL_FALSE, step, AT(u));
#undef AT
}

bool gl_init(GlLoader load)
{
    int version = gladLoadGL((GLADloadfunc)load);
    if (version < GLAD_MAKE_VERSION(3, 3))
        return false;

    GLuint vertex = compile(GL_VERTEX_SHADER, vertex_source);
    GLuint fragment = compile(GL_FRAGMENT_SHADER, fragment_source);
    GLuint program = glCreateProgram();
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glLinkProgram(program);
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    GLint ok;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok)
        return false;
    glUseProgram(program);
    r.view = glGetUniformLocation(program, "view");
    glUniform1i(glGetUniformLocation(program, "picture"), 0);
    glUniform1i(glGetUniformLocation(program, "atlas"), 1);

    GLuint layout, buffer;
    glGenVertexArrays(1, &layout);
    glBindVertexArray(layout);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    for (GLuint i = 0; i < 5; i++) {
        glEnableVertexAttribArray(i);
        glVertexAttribDivisor(i, 1);
    }

    glEnable(GL_BLEND);
    // Keep the window itself opaque: only colors are blended, not its alpha.
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
    return glGetError() == GL_NO_ERROR;
}

static void upload_glyphs(GlyphAtlas *atlas)
{
    glActiveTexture(GL_TEXTURE1);
    if (atlas->size != r.atlas_size) { // new, or larger than before
        if (!r.atlas)
            glGenTextures(1, &r.atlas);
        r.atlas_size = atlas->size;
        glBindTexture(GL_TEXTURE_2D, r.atlas);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, atlas->size, atlas->size, 0, GL_RED,
                     GL_UNSIGNED_BYTE, atlas->pixels);
    } else if (atlas->dirty_top < atlas->dirty_bottom) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, atlas->dirty_top, atlas->size,
                        atlas->dirty_bottom - atlas->dirty_top, GL_RED, GL_UNSIGNED_BYTE,
                        atlas->pixels + atlas->dirty_top * atlas->size);
    }
    atlas->dirty_top = atlas->dirty_bottom = 0;
    glActiveTexture(GL_TEXTURE0);
}

static void upload_image(Image *image)
{
    glGenTextures(1, &image->texture);
    glBindTexture(GL_TEXTURE_2D, image->texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, image->width, image->height, 0, GL_BGRA,
                 GL_UNSIGNED_INT_8_8_8_8_REV, image->pixels);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    free(image->pixels);
    image->pixels = NULL;
}

bool gl_render(const DrawList *list)
{
    for (GLuint texture; (texture = image_next_dead_texture());)
        glDeleteTextures(1, &texture);

    glViewport(0, 0, list->width, list->height);
    glClearColor((float)(list->background >> 16 & 255) / 255,
                 (float)(list->background >> 8 & 255) / 255,
                 (float)(list->background & 255) / 255, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (list->glyphs)
        upload_glyphs(list->glyphs);
    // The first frame may replace one drawn by the CPU, so it must be complete.
    int budget = r.started ? UPLOADS_PER_FRAME : list->count;
    const int all = budget;
    r.started = true;

    glUniform2f(r.view, (float)list->width, (float)list->height);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)((size_t)list->count * sizeof *list->quads),
                 list->quads, GL_STREAM_DRAW);

    bool complete = true;
    GLuint bound = 0;
    int start = 0; // first shape that is not drawn yet
    for (int i = 0; i <= list->count; i++) {
        const Quad *q = i < list->count ? &list->quads[i] : NULL;
        Image *image = q && q->kind == QUAD_IMAGE ? q->image : NULL;
        if (q && (!image || (bound && image->texture == bound)))
            continue;
        if (i > start) {
            point_at(start);
            glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, i - start);
        }
        start = i;
        if (!image)
            continue;
        if (!image->texture && image->pixels && budget > 0) {
            upload_image(image);
            budget--;
        }
        if (image->texture) {
            glBindTexture(GL_TEXTURE_2D, image->texture);
            bound = image->texture;
        } else {
            complete = complete && !image->pixels;
            start = i + 1; // leave it out for now
        }
    }
    // One at a time, so that an animation in progress stays smooth.
    for (int i = 0; i < list->upcoming_count; i++) {
        Image *image = list->upcoming[i];
        if (image->texture || !image->pixels)
            continue;
        if (budget < all)
            return false;
        upload_image(image);
        budget--;
    }
    return complete;
}
